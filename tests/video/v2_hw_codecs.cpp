#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QUdpSocket>

import std;
import kivovik.video;
import kivovik.tests;
import kivovik.transport;
import kivovik.stream_transport;

namespace kivovik::tests {
namespace {
using Microsoft::WRL::ComPtr;

ComPtr<ID3D11Device> amdDevice()
{
    ComPtr<IDXGIFactory1> factory;
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "Create DXGI factory");
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        require(adapter && SUCCEEDED(adapter->GetDesc1(&desc)), "Read DXGI adapter");
        if (desc.VendorId != 0x1002) continue;
        ComPtr<ID3D11Device> device;
        require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)), "Open an offscreen D3D11 device");
        std::wcout << L"Offscreen adapter: " << desc.Description << std::endl;
        return device;
    }
    throw std::runtime_error("AMD hardware codec test requires an AMD adapter");
}

ComPtr<ID3D11Texture2D> nv12Texture(ID3D11Device& device, DisplayResolution size)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_NV12;
    ComPtr<ID3D11Texture2D> texture;
    require(SUCCEEDED(device.CreateTexture2D(&desc, nullptr, &texture)), "Create the offscreen NV12 encoder input");
    return texture;
}

void fillNv12(ID3D11DeviceContext& context, ID3D11Texture2D& texture, DisplayResolution size,
    int y, int u, int v, bool textured = false, int blocks = 0)
{
    const auto plane = static_cast<std::size_t>(size.width) * size.height;
    std::vector<std::uint8_t> nv12(plane * 3 / 2, static_cast<std::uint8_t>(y));
    for (auto index = plane; index < nv12.size(); index += 2) {
        nv12[index] = static_cast<std::uint8_t>(u);
        nv12[index + 1] = static_cast<std::uint8_t>(v);
    }
    if (textured) {
        for (int row = size.height / 4; row < size.height * 3 / 4; ++row) {
            for (int col = size.width / 4; col < size.width * 3 / 4; ++col)
                nv12[row * size.width + col] = static_cast<std::uint8_t>(16 + ((row ^ (col * 19)) % 220));
        }
    }
    if (blocks) {
        for (int row = size.height - 128; row < size.height; ++row)
            std::fill_n(nv12.begin() + row * size.width + size.width - 128, 128, 235);
        for (int row = size.height / 2 - 64; row < size.height / 2; ++row)
            std::fill_n(nv12.begin() + plane + row * size.width + size.width - 128, 128, 128);
    }
    if (blocks == 2) {
        for (int row = 0; row < 128; ++row) std::fill_n(nv12.begin() + row * size.width, 128, 200);
    }
    context.UpdateSubresource(&texture, 0, nullptr, nv12.data(), size.width, 0);
    context.Flush();
}

std::array<int, 4> readPixel(ID3D11Device& device, const DecodedPresentFrame& frame, UINT x, UINT y)
{
    require(frame.hardwareDecoded && frame.d3d11RgbaTexture, "Present a hardware decoded RGBA texture");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    require(SUCCEEDED(device.CreateTexture2D(&desc, nullptr, &staging)), "Allocate pixel readback");
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    const D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0,
        static_cast<ID3D11Texture2D*>(frame.d3d11RgbaTexture.get()), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    require(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Read GPU display pixel");
    const auto* pixel = static_cast<const std::uint8_t*>(mapped.pData);
    const std::array<int, 4> result{pixel[0], pixel[1], pixel[2], pixel[3]};
    context->Unmap(staging.Get(), 0);
    return result;
}

void expectColor(ID3D11Device& device, const DecodedPresentFrame& frame, std::array<int, 4> expected)
{
    for (const auto x : {1, frame.width / 2, frame.width - 2}) {
        for (const auto y : {1, frame.height / 2, frame.height - 2}) {
            const auto rgba = readPixel(device, frame, x, y);
            if (!std::ranges::equal(rgba, expected, [](int a, int e) { return std::abs(a - e) <= 12; })) {
                throw std::runtime_error(std::format("BT.709 at ({}, {}): got ({},{},{},{}), expected ({},{},{},{})",
                    x, y, rgba[0], rgba[1], rgba[2], rgba[3], expected[0], expected[1], expected[2], expected[3]));
            }
        }
    }
}

bool noFiller(std::span<const std::byte> bytes)
{
    for (std::size_t i = 3; i < bytes.size(); ++i) {
        if (bytes[i - 3] == std::byte{} && bytes[i - 2] == std::byte{} && bytes[i - 1] == std::byte{1}
            && (std::to_integer<unsigned>(bytes[i]) & 31) == 12) return false;
    }
    return true;
}

void checkBitrateQuantizers(ID3D11Device& device)
{
    constexpr DisplayResolution size{1280, 720};
    constexpr unsigned frames = 32, warmup = 8;
    EncoderRegistry registry;
    auto texture = nv12Texture(device, size);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    const auto lumaBytes = size.width * size.height;
    std::vector<std::byte> nv12(lumaBytes * 3 / 2, std::byte{128});
    std::vector<std::byte> buffer(maxDesktopFrameBytes);
    for (const auto preference : {EncoderPreference::hardware, EncoderPreference::software}) {
        const bool hardware = preference == EncoderPreference::hardware;
        const auto measure = [&](std::uint32_t bitrate) {
            auto encoder = registry.create({.width = size.width, .height = size.height, .bitrateBps = bitrate,
                .preference = preference, .adapterVendorId = 0x1002, .nativeD3d11Device = &device});
            require(encoder && encoder->caps().reportsFrameQp, "Open H.264 encoder with QP feedback");
            unsigned sum = 0, maxQp = 0;
            for (unsigned frame = 0; frame < frames; ++frame) {
                for (int y = 0; y < size.height; ++y) {
                    for (int x = 0; x < size.width; ++x) {
                        const auto band = static_cast<unsigned>(y) / 16;
                        const auto movedX = x + frame * (1 + band % 7);
                        std::uint32_t pattern = movedX * 619u ^ y * 691u ^ (movedX / 7) * (y / 5 + 43u);
                        if ((x / 32 + band + frame) % 11 == 0) pattern ^= frame * 3767u;
                        nv12[y * size.width + x] = static_cast<std::byte>(32 + (pattern % 193));
                    }
                }
                EncodeFrameInput input;
                if (hardware) {
                    context->UpdateSubresource(texture.Get(), 0, nullptr, nv12.data(), size.width, 0);
                    context->Flush();
                    input.gpuD3d11Nv12Texture = texture.Get();
                } else {
                    input.cpuNv12 = CpuNv12View::fromContiguous(nv12, size.width, size.height).value();
                }
                const auto result = encoder->encode(input, {}, buffer);
                require(result && result->qpReported && result->avgQp >= 1
                    && result->avgQp <= result->maxQp && result->maxQp <= 51,
                    "Complex texture reports valid nonzero QP for every H.264 access unit");
                if (frame >= warmup) {
                    sum += result->avgQp;
                    maxQp = std::max(maxQp, unsigned(result->maxQp));
                }
            }
            return std::pair{static_cast<double>(sum) / (frames - warmup), maxQp};
        };
        const auto [high, highMax] = measure(25'000'000);
        const auto [low, lowMax] = measure(1'500'000);
        std::cout << (hardware ? "AMF" : "libx264") << " textured QP (mean / peak): 25 Mbps "
            << high << " / " << highMax << ", 1.5 Mbps " << low << " / " << lowMax << std::endl;
        require(low >= high + 3, "Low bitrate raises mean QP by at least three on the same moving texture");
    }
}

void checkAmfCodec(ID3D11Device& device, VideoCodec codec, DisplayResolution size, int fps)
{
    EncoderRegistry registry;
    auto encoder = registry.create({.width = size.width, .height = size.height, .frameRate = fps, .bitrateBps = 8'000'000,
        .codec = codec, .preference = EncoderPreference::hardware,
        .adapterVendorId = 0x1002, .nativeD3d11Device = &device});
    require(encoder && encoder->caps().supportsLiveBitrate && !encoder->caps().maxLtrFrames,
        "Create native low-delay AMF encoder");
    auto texture = nv12Texture(device, size);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    VideoDecoder decoder(&device);
    std::vector<std::byte> buffer(maxDesktopFrameBytes);
    std::vector<unsigned> encodeUs, decodeUs;
    for (int n = 1; n <= 60; ++n) {
        fillNv12(*context.Get(), *texture.Get(), size, 70 + n, 128, 128, true);
        const unsigned rate = n < 15 ? 8'000'000 : 4'000'000;
        const bool refresh = n == 32;
        const auto result = encoder->encode({.gpuD3d11Nv12Texture = texture.Get()},
            {.targetBitrateBps = rate, .refMode = refresh ? ReferenceMode::ForceKeyFrame : ReferenceMode::NormalP}, buffer);
        require(result && result->isHardware && result->isKeyFrame == (n == 1 || refresh)
            && result->appliedBitrateBps == rate && result->markedLtrSlot < 0, "AMF live rate and key frame");
        if (n == 31) continue;
        EncodedVideoFrame packet{size.width, size.height, {buffer.begin(), buffer.begin() + result->payloadBytes},
            result->isKeyFrame, VideoEncoder::hardware, n == 1, codec};
        packet.timing.number = n;
        packet.frameRate = fps;
        const auto image = decoder.decode(packet);
        require(image && image->hardwareDecoded && image->d3d11RgbaTexture
            && image->width == size.width && image->height == size.height, "D3D11VA visible rectangle");
        if (refresh) {
            const auto software = VideoDecoder{}.decode(packet);
            require(software && software->pixels && software->width == size.width && software->height == size.height,
                "Software decoder crops a standalone AMF key frame");
        }
        encodeUs.push_back(result->encodeTimeUs);
        decodeUs.push_back(image->decodeTimeUs);
    }
    std::ranges::sort(encodeUs);
    std::ranges::sort(decodeUs);
    std::cout << size.height << "p" << fps << (codec == VideoCodec::av1 ? " AMF AV1" : " AMF HEVC")
              << " + D3D11VA passed; P50/P95 us encode " << encodeUs[29] << "/" << encodeUs[56]
              << ", decode + submit " << decodeUs[29] << "/" << decodeUs[56] << "\n";
}

void checkAmf(ID3D11Device& device, VideoDecoderBackend& decoder)
{
    constexpr DisplayResolution size{1280, 720};
    EncoderRegistry registry;
    auto encoder = registry.create({.width = size.width, .height = size.height, .bitrateBps = 8'000'000,
        .preference = EncoderPreference::hardware, .adapterVendorId = 0x1002, .nativeD3d11Device = &device});
    require(encoder && encoder->caps().inputMemory == EncoderInputMemory::GpuD3d11Nv12
        && encoder->caps().reportsFrameQp, "Match vendor 0x1002 to native AMF H.264");
    auto texture = nv12Texture(device, size);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    std::vector<std::byte> buffer(maxDesktopFrameBytes);
    const auto blocks = static_cast<std::size_t>((size.width + 15) / 16) * ((size.height + 15) / 16);
    std::vector<RoiBlockClass> roi(blocks, RoiBlockClass::StaticNeutral);
    EncodeFrameParams params;
    std::uint32_t sequence = 0;
    const auto encode = [&] {
        const auto result = encoder->encode({.gpuD3d11Nv12Texture = texture.Get()}, params, buffer);
        require(result && result->isHardware && result->payloadBytes && result->maxQp >= result->avgQp,
            "Encode an AMF access unit with QP feedback");
        require(noFiller(std::span(buffer).first(result->payloadBytes)), "AMF output contains no Filler NAL");
        return *result;
    };
    const auto push = [&](VideoDecoderBackend& target, const EncodeFrameResult& packet) {
        require(target.decodePacket(std::span(buffer).first(packet.payloadBytes),
            {sequence, size.width * 2, size.height * 2, size.width, size.height, packet.isKeyFrame}),
            "Decoder advances over a complete Annex B access unit");
    };

    fillNv12(*context.Get(), *texture.Get(), size, 63, 102, 240);
    auto first = encode();
    require(first.isKeyFrame, "Start AMF with IDR");
    unsigned measuredQp = first.maxQp;
    unsigned qpReports = first.qpReported;
    push(decoder, first);
    VideoDecoder sessionDecoder(&device);
    const auto sessionFrame = [&](const EncodeFrameResult& packet) {
        const auto au = std::span(buffer).first(packet.payloadBytes);
        EncodedVideoFrame frame{size.width, size.height, {au.begin(), au.end()}, packet.isKeyFrame, VideoEncoder::hardware};
        frame.timing.number = sequence + 1;
        return frame;
    };
    const auto checkSessionDecode = [&](const EncodeFrameResult& packet) {
        const auto output = sessionDecoder.decode(sessionFrame(packet));
        require(output && output->hardwareDecoded, "VideoDecoder must present with D3D11VA");
    };
    checkSessionDecode(first);
    params.roiBlocks = roi;
    constexpr unsigned pPictures = 270;
    for (unsigned i = 1; i <= pPictures; ++i) {
        if (i == 2) {
            roi[0] = RoiBlockClass::MotionCompress;
            roi[1] = RoiBlockClass::StaticRefine;
        }
        if (i == 6) std::ranges::fill(roi, RoiBlockClass::StaticNeutral);
        if (i == 7) fillNv12(*context.Get(), *texture.Get(), size, 173, 42, 26);
        if (i == 12) {
            params.targetBitrateBps = 6'000'000;
            params.minQp = 24;
            fillNv12(*context.Get(), *texture.Get(), size, 173, 42, 26, true);
        }
        if (i == 13) {
            params.targetBitrateBps = 6'010'000;
            fillNv12(*context.Get(), *texture.Get(), size, 173, 42, 26);
        }
        ++sequence;
        const auto packet = encode();
        require(!packet.isKeyFrame, "AMF normal frames preserve the long GOP");
        measuredQp = std::max(measuredQp, unsigned(packet.maxQp));
        qpReports += packet.qpReported;
        require(packet.roiAttached == (encoder->caps().roiBlockSize && i >= 2 && i < 6),
            "AMF rotates ROI slots for mixed weights and bypasses equal weights");
        if (i >= 12) require(packet.appliedBitrateBps == 6'000'000 && packet.appliedMinQp == 24,
            "Apply live bitrate and MinQP, ignoring bitrate changes smaller than three percent");
        push(decoder, packet);
        if (i == 1) checkSessionDecode(packet);
        if (i == 3) {
            bool requiresIdr = false;
            try {
                sessionDecoder.decode(sessionFrame(packet));
            } catch (const KeyFrameRequired&) {
                requiresIdr = true;
            }
            require(requiresIdr, "VideoDecoder requests an IDR after a prediction gap");
        }
    }
    std::cout << "AMF GOP: first IDR, " << pPictures << " consecutive P pictures, QP " << unsigned(first.avgQp)
        << '/' << unsigned(first.maxQp) << ", QP reports " << qpReports << '/' << pPictures + 1 << ", highest reported QP "
        << measuredQp << std::endl;

    std::array<DecodedPresentFrame, 8> held;
    held[0] = decoder.presentLatest(size.width * 2, size.height * 2);
    require(held[0].width == size.width && held[0].height == size.height && held[0].sourceWidth == size.width * 2
        && held[0].sourceHeight == size.height * 2, "Keep encoded texture dimensions separate from source dimensions");
    expectColor(device, held[0], {0, 255, 0, 255});
    for (std::size_t i = 1; i < held.size(); ++i) held[i] = decoder.presentLatest(0, 0);
    for (std::size_t i = 0; i < held.size(); ++i) {
        require(held[i].d3d11RgbaTexture != nullptr, "Retained RGBA frames allocate eight slots");
        for (std::size_t j = i + 1; j < held.size(); ++j)
            require(held[i].d3d11RgbaTexture != held[j].d3d11RgbaTexture, "Retained RGBA frames use eight different slots");
    }
    require(!decoder.presentLatest(0, 0).d3d11RgbaTexture, "All busy RGBA slots are left untouched");
    const auto* released = held[0].d3d11RgbaTexture.get();
    held[0] = {};

    params.refMode = ReferenceMode::ForceKeyFrame;
    fillNv12(*context.Get(), *texture.Get(), size, 63, 102, 240);
    ++sequence;
    const auto forced = encode();
    require(forced.isKeyFrame, "Force an IDR while applying live rate control");
    push(decoder, forced);
    auto reused = decoder.presentLatest(0, 0);
    require(reused.d3d11RgbaTexture.get() == released, "The released RGBA slot is reused at the ninth presentation");
    expectColor(device, reused, {255, 0, 0, 255});
    expectColor(device, held[1], {0, 255, 0, 255});
    held = {};
    checkSessionDecode(forced);
    params.refMode = ReferenceMode::NormalP;
    ++sequence;
    const auto followingIdr = encode();
    require(!followingIdr.isKeyFrame, "Encode a P picture after the requested IDR");
    checkSessionDecode(followingIdr);
    std::cout << "VideoDecoder retains D3D11VA after a prediction gap, true IDR and following P picture\n";
}

thread_local unsigned patchCount, patchedFrameNum, patchedModulus, patchedPocType;
QtMessageHandler previousMessageHandler;

void recordPatch(QtMsgType type, const QMessageLogContext& log, const QString& message)
{
    if (message.startsWith(QStringLiteral("D3D11VA LTR:"))) {
        const auto fields = message.split(u' ');
        patchedFrameNum = fields[2].sliced(10).toUInt();
        patchedModulus = fields[3].sliced(8).toUInt();
        patchCount += fields[4].sliced(8).toUInt();
        patchedPocType = fields[5].sliced(9).toUInt();
    }
    if (previousMessageHandler) previousMessageHandler(type, log, message);
    else std::cerr << qFormatLogMessage(type, log, message).toStdString() << '\n';
}

std::vector<std::uint32_t> readBgra(ID3D11Device& device, const DecodedPresentFrame& frame)
{
    require(frame.hardwareDecoded && frame.d3d11RgbaTexture, "Present recovered hardware texture");
    auto* texture = static_cast<ID3D11Texture2D*>(frame.d3d11RgbaTexture.get());
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    require(SUCCEEDED(device.CreateTexture2D(&desc, nullptr, &staging)), "Allocate LTR pixel readback");
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    context->CopyResource(staging.Get(), texture);
    std::vector<std::uint32_t> output(desc.Width * desc.Height);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    require(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map LTR readback");
    for (unsigned row = 0; row < desc.Height; ++row) {
        const auto* pixels = reinterpret_cast<const std::uint32_t*>(
            static_cast<const std::byte*>(mapped.pData) + row * mapped.RowPitch);
        for (unsigned x = 0; x < desc.Width; ++x) {
            const auto rgba = pixels[x];
            output[row * desc.Width + x] = (rgba & 0xff00ff00u) | ((rgba & 0xffu) << 16) | ((rgba >> 16) & 0xffu);
        }
    }
    context->Unmap(staging.Get(), 0);
    return output;
}

void checkLtr(ID3D11Device& device, unsigned omitted, std::uint8_t slot, bool wrap)
{
    constexpr DisplayResolution size{1280, 720};
    constexpr std::array red{63, 102, 240}, blue{32, 240, 118}, green{173, 42, 26};
    const auto color = slot == 0 ? blue : green;
    auto encoder = EncoderRegistry{}.create({.width = size.width, .height = size.height, .bitrateBps = 8'000'000,
        .preference = EncoderPreference::hardware, .adapterVendorId = 0x1002, .nativeD3d11Device = &device});
    auto fullHw = makeD3d11vaDecoder(VideoCodec::h264, &device), lossHw = makeD3d11vaDecoder(VideoCodec::h264, &device);
    auto fullSw = makeSoftwareDecoder(VideoCodec::h264), lossSw = makeSoftwareDecoder(VideoCodec::h264);
    require(encoder && encoder->caps().maxLtrFrames == 2 && fullHw && lossHw && fullSw && lossSw,
        "Open AMF with 2 LTR slots and paired hardware and software decoders");
    auto texture = nv12Texture(device, size);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    std::vector<std::byte> bytes(maxDesktopFrameBytes);
    unsigned nextId = 1;
    FrameMeta meta{};
    std::span<const std::byte> au;
    const auto encode = [&](ReferenceMode mode, std::uint8_t index, const std::array<int, 3>& yuv, int blocks = 0) {
        fillNv12(*context.Get(), *texture.Get(), size, yuv[0], yuv[1], yuv[2], false, blocks);
        const auto result = encoder->encode({.gpuD3d11Nv12Texture = texture.Get()}, {.refMode = mode, .ltrSlot = index}, bytes);
        require(result && result->isKeyFrame == (nextId == 1), "Encode LTR sequence without unexpected IDR");
        meta = {nextId++, size.width, size.height, size.width, size.height, result->isKeyFrame};
        au = std::span(bytes).first(result->payloadBytes);
        return *result;
    };
    const auto push = [&](bool omit = false) {
        require(fullHw->decodePacket(au, meta) && fullSw->decodePacket(au, meta), "Decode complete LTR sequence");
        if (omit) return;
        if (!lossHw->decodePacket(au, meta)) throw std::runtime_error(std::format(
            "Hardware LTR decoder returned no output for AU {}", meta.frameId));
        if (!lossSw->decodePacket(au, meta)) throw std::runtime_error(std::format(
            "Software LTR decoder returned no output for AU {}", meta.frameId));
    };
    const auto mark = [&](std::uint8_t index) {
        const auto packet = encode(ReferenceMode::MarkLtr, index, index == 0 ? blue : green);
        if (packet.markedLtrSlot != index) throw std::runtime_error(std::format(
            "AMF marked actual LTR slot {} (requested {})", int(packet.markedLtrSlot), index));
        push();
    };

    require(encode(ReferenceMode::ForceKeyFrame, 0, red).markedLtrSlot == 0, "AMF IDR marks LTR slot 0");
    push();
    mark(1);
    mark(0);
    if (wrap) {
        while (nextId <= 13) {
            encode(ReferenceMode::NormalP, 0, red);
            push();
        }
        mark(1);
        mark(0);
    }
    for (unsigned i = 0; i < omitted; ++i) {
        encode(ReferenceMode::NormalP, 0, red);
        push(true);
    }
    const auto countBefore = patchCount;
    const auto recovered = encode(ReferenceMode::RecoverFromLtr, slot, color, 1);
    require(recovered.referencedLtrMask == (1u << slot), "AMF recovery references the selected LTR slot");
    if (omitted + 1 > maxH264LtrRecoveryDistance) {
        push(true);
        bool requiresIdr = false;
        try {
            lossHw->decodePacket(au, meta);
        } catch (const KeyFrameRequired&) {
            requiresIdr = true;
        }
        require(requiresIdr && !lossSw->decodePacket(au, meta), "Both decoders reject the out-of-range AMF recovery AU");
        std::cout << "AMF LTR distance " << omitted + 1 << ", slot " << unsigned(slot)
            << ", wrap start " << wrap << ": hardware requests IDR, software produces no picture\n";
        return;
    }
    push();
    require(patchCount > countBefore && patchedModulus == 16 && patchedFrameNum == (meta.frameId - 1) % 16,
        "Proxy patched missing short references at the expected 4-bit frame_num");
    if (wrap) require(patchedPocType == 0, "AMF emits POC type 0 for recovery across a missing frame_num 0");
    const auto recoveryPatches = patchCount - countBefore;
    const auto verify = [&](bool follow) {
        const auto hw = readBgra(device, lossHw->presentLatest(0, 0));
        const auto sw = lossSw->presentLatest(0, 0);
        const auto swContinuous = fullSw->presentLatest(0, 0);
        require(hw == readBgra(device, fullHw->presentLatest(0, 0)), "Every hardware pixel matches continuous hard decode");
        require(sw.pixels && swContinuous.pixels && std::ranges::equal(std::span(sw.pixels.get(), hw.size()),
            std::span(swContinuous.pixels.get(), hw.size())), "Every software pixel matches continuous soft decode");
        unsigned worst = 0;
        for (std::size_t i = 0; i < hw.size(); ++i) {
            for (unsigned shift : {0, 8, 16, 24}) {
                const auto a = static_cast<int>(hw[i] >> shift & 255);
                const auto b = static_cast<int>(sw.pixels[i] >> shift & 255);
                worst = std::max(worst, static_cast<unsigned>(std::abs(a - b)));
            }
        }
        if (worst > 4) throw std::runtime_error(std::format("Hardware/software pixel conversion differs by {}", worst));
        const auto center = hw[size.width * (size.height / 2) + size.width / 2];
        require(slot == 0 ? (center & 0xff) >= 243 : (center >> 8 & 0xff) >= 243, "Recovered the correct slot color");
        const auto white = hw[size.width * (size.height - 64) + size.width - 64];
        require((white & 0xf8f8f8) == 0xf8f8f8, "Recovered the 128 x 128 white residual");
        if (follow) require((hw[size.width * 64 + 64] & 0xffffff) != (center & 0xffffff),
            "Following P frame reconstructs its own top-left luma block");
    };

    verify(false);
    const unsigned following = wrap && omitted == 2 && slot == 0 ? 24 : 2;
    for (unsigned i = 0; i < following; ++i) {
        const auto before = patchCount;
        encode(ReferenceMode::NormalP, 0, color, 2);
        push();
        verify(true);
        if (i >= 2) require(patchCount == before, "No stale missing flags on subsequent frame_num reuse");
    }
    if (omitted == 1 && slot == 0) {
        encode(ReferenceMode::NormalP, 0, red);
        push(true);
        encode(ReferenceMode::NormalP, 0, red);
        bool rejected = false;
        try {
            lossHw->decodePacket(au, meta);
        } catch (const std::runtime_error& error) {
            rejected = std::string_view(error.what()).contains("missing access unit");
        }
        require(rejected, "Reject an ordinary P picture with a missing predecessor");
        std::cout << "D3D11VA ordinary P gap rejected\n";
    }
    std::cout << std::format("AMF LTR slot {}: {} omissions, {} recovery flags and {} total flags, {} following P frames{}\n",
        slot, omitted, recoveryPatches, patchCount - countBefore, following, wrap ? " across frame_num wrap" : "");
}

void checkTransportLtr(ID3D11Device& device, unsigned omitted)
{
    using namespace stream;
    constexpr DisplayResolution size{1280, 720};
    const QHostAddress address = QHostAddress::LocalHost;
    const UdpTransportConfig config{"127.0.0.1", deriveSessionKeys(std::array<std::byte, 32>{})};
    QUdpSocket toHost, toController;
    require(toHost.bind(address, 0) && toController.bind(address, 0), "Bind both LTR relay sockets to loopback");
    std::atomic<std::uint32_t> completed{}, lostFrame{}, completedBeforeLoss{};
    UdpReceiver receiver(config);
    UdpGsoSender sender(config, {config.localAddress, toHost.localPort()}, {
        [&](SenderFeedback report) { completed = report.wire.lastCompletedFrame; },
        [&](LossRecoverPayload loss) {
            completedBeforeLoss = loss.lastCompletedFrame;
            lostFrame = loss.lostFrameId;
        }});
    sender.setPacingRate(40'000'000);
    require(receiver.start({config.localAddress, toController.localPort()}), "Start the offscreen LTR receiver");
    unsigned firstDrop = 0, afterDrop = 0, discarded = 0;
    const auto forward = [&](QUdpSocket& from, QUdpSocket& to, quint16 port, bool media) {
        std::array<std::byte, maxProbeMtu> packet;
        while (from.hasPendingDatagrams()) {
            const auto bytes = from.readDatagram(reinterpret_cast<char*>(packet.data()), packet.size());
            require(bytes > 0, "Read a loopback LTR datagram");
            const auto header = readPacketHeader(std::span(packet).first(bytes));
            require(header.has_value(), "Parse the LTR relay packet header");
            if (media && header->frameId >= firstDrop && header->frameId < afterDrop
                && !(header->frameId == firstDrop && header->type == PacketType::Data && header->shardIndex == 0)) {
                ++discarded;
                continue;
            }
            require(to.writeDatagram(reinterpret_cast<const char*>(packet.data()), bytes, address, port) == bytes,
                "Forward a loopback LTR datagram");
        }
    };
    const auto wait = [&](auto ready, const char* failure) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        do {
            forward(toHost, toController, receiver.localPort(), true);
            forward(toController, toHost, sender.localPort(), false);
            if (ready()) return;
            std::this_thread::sleep_for(200us);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error(failure);
    };
    wait([&] { return sender.videoReady() && receiver.videoReady(); }, "Establish the LTR media path");

    CapturePipeline pipeline({.encoder = {.bitrateBps = 8'000'000, .preference = EncoderPreference::hardware}});
    auto continuous = makeD3d11vaDecoder(VideoCodec::h264, &device), recovered = makeD3d11vaDecoder(VideoCodec::h264, &device);
    require(continuous && recovered, "Open paired hardware decoders for the LTR relay");
    std::uint32_t id = 0;
    const auto encode = [&](std::vector<std::uint32_t> pixels) {
        pipeline.submitBgra(size, std::move(pixels));
        auto frame = pipeline.waitFrame(3s);
        require(frame && frame->result.isHardware, "Encode an offscreen AMF relay frame");
        return std::move(*frame);
    };
    const auto send = [&](const PipelineEncodedFrame& frame, bool drop = false, bool reject = false) {
        const auto flags = frame.result.isKeyFrame ? idrCodecFlag : frame.ltrRecovery ? ltrRecoveryCodecFlag : std::uint8_t{};
        const auto payload = frame.payload();
        wait([&] { return sender.hasSpace(); }, "Reserve a slot for an offscreen AMF frame");
        require(sender.enqueue({++id, {size.width, size.height, size.width, size.height, 60, flags},
            {payload.begin(), payload.end()}}) != reject, "Apply the UDP recovery gate to an offscreen AMF frame");
        require(continuous->decodePacket(payload, {id, size.width, size.height, size.width, size.height, frame.result.isKeyFrame}),
            "Decode the original AMF sequence");
        if (drop || reject) return;
        std::optional<TransportFrame> packet;
        wait([&] { packet = receiver.takeFrame(); return packet.has_value(); }, "Receive the offscreen H.264 frame");
        require(packet->frameId == id && packet->isIdr() == frame.result.isKeyFrame && packet->isLtrRecovery() == frame.ltrRecovery
            && std::ranges::equal(packet->bytes, payload), "Preserve the access unit and recovery flag across UDP");
        require(recovered->decodePacket(packet->bytes, {id, size.width, size.height, size.width, size.height, packet->isIdr()}),
            "Decode the offscreen AMF frame from UDP");
    };
    const auto pixels = [&](std::uint32_t color) {
        return std::vector<std::uint32_t>(size.width * size.height, color);
    };
    const auto start = encode(pixels(0xffe00000));
    require(start.result.isKeyFrame && start.result.markedLtrSlot == 0, "AMF IDR occupies slot 0");
    send(start);
    std::this_thread::sleep_for(780ms);
    const auto slot1 = encode(pixels(0xff00e000));
    require(slot1.result.markedLtrSlot == 1, "First rolling refresh uses slot 1");
    send(slot1);
    const auto slot = omitted == 1 ? 1 : 0;
    auto color = 0xff00e000u;
    VideoRecovery confirmation{{start.ltrToken, slot1.ltrToken}};
    if (slot == 0) {
        std::this_thread::sleep_for(780ms);
        color = 0xff0000e0;
        const auto slot0 = encode(pixels(color));
        require(slot0.result.markedLtrSlot == 0, "Second rolling refresh replaces slot 0");
        send(slot0);
        confirmation.confirmedLtr[0] = slot0.ltrToken;
    }
    wait([&] { return completed == id; }, "Confirm the LTR checkpoint in FEEDBACK");
    firstDrop = id + 1;
    afterDrop = firstDrop + omitted;
    for (unsigned i = 0; i < omitted; ++i) {
        auto noisy = pixels(0xff000000);
        std::mt19937 random(3 + i);
        for (auto& pixel : noisy) pixel |= random() & 0x00ffffff;
        const auto lost = encode(std::move(noisy));
        require(!lost.result.isKeyFrame && lost.payload().size() > maxProbeMtu, "Prepare a multi-shard prediction for loss");
        send(lost, true);
    }
    wait([&] { return lostFrame == firstDrop; }, "Return a LOSS_RECOVER request after discarding AMF predictions");
    require(completedBeforeLoss == firstDrop - 1 && discarded > 0, "Recover from the last complete frame");
    for (const auto shade : {0xff101010u, 0xff707070u}) {
        const auto inFlight = encode(pixels(shade));
        require(!inFlight.result.isKeyFrame, "Encode an in-flight P access unit before applying the recovery request");
        send(inFlight, false, true);
    }
    confirmation.ltrDistance = id + 1 - completedBeforeLoss;
    auto image = pixels(color);
    for (int row = size.height - 64; row < size.height; ++row)
        std::fill_n(image.begin() + (row + 1) * size.width - 64, 64, 0xffffffff);
    const auto patches = patchCount;
    pipeline.setPendingMs(1'000);
    pipeline.requestRecovery(confirmation);
    pipeline.submitBgra(size, std::move(image));
    wait([&] { return pipeline.stats().preprocessed > id; }, "Prepare the recovery source under send backpressure");
    pipeline.setPendingMs(sender.pendingMs());
    auto frame = pipeline.waitFrame(3s);
    require(frame && !frame->result.isKeyFrame && frame->ltrRecovery && frame->result.referencedLtrMask == (1u << slot)
        && frame->payload().size() < start.payload().size() && frame->payload().size() < 8'192,
        "Encode a small non-IDR recovery from the newest confirmed slot");
    send(*frame);
    require(patchCount > patches, "D3D11VA proxy filled the omitted short references");
    const auto actual = readBgra(device, recovered->presentLatest(0, 0));
    const auto expected = readBgra(device, continuous->presentLatest(0, 0));
    require(actual == expected && actual.size() == size.width * size.height,
        "Verify every hardware pixel after packet loss");
    require((actual.back() & 0xf0f0f0) == 0xf0f0f0 && (actual.front() & color & 0x00e0e0e0) != 0,
        "Recover the reference color and the new white residual");
    std::cout << "v2 UDP LTR omitted=" << omitted << " slot=" << slot << " idrBytes=" << start.payload().size()
        << " recoveryBytes=" << frame->payload().size() << " droppedDatagrams=" << discarded
        << " pixels=" << actual.size() << " differingPixels=0 patches=" << patchCount - patches
        << " rejectedInFlight=2 distance=" << confirmation.ltrDistance << '\n';
    confirmation.ltrDistance = maxH264LtrRecoveryDistance + 1;
    pipeline.requestRecovery(confirmation);
    const auto hard = encode(pixels(0xffc0c0c0u));
    require(hard.result.isKeyFrame && !hard.ltrRecovery, "The first out-of-range recovery distance forces IDR with valid LTR tokens");
    send(hard);
}

void checkSceneCut(ID3D11Device& device)
{
    constexpr DisplayResolution size{2560, 1440};
    auto encoder = EncoderRegistry{}.create({.width = size.width, .height = size.height, .frameRate = 30,
        .bitrateBps = 12'000'000, .preference = EncoderPreference::hardware,
        .adapterVendorId = 0x1002, .nativeD3d11Device = &device});
    auto continuous = makeD3d11vaDecoder(VideoCodec::h264, &device);
    auto recovered = makeD3d11vaDecoder(VideoCodec::h264, &device);
    require(encoder && encoder->caps().maxLtrFrames == 2 && continuous && recovered,
        "Open 1440p AMF and paired D3D11VA decoders for scene-cut recovery");
    auto texture = nv12Texture(device, size);
    ComPtr<ID3D11DeviceContext> context;
    device.GetImmediateContext(&context);
    std::vector<std::byte> bytes(maxDesktopFrameBytes);
    std::vector<RoiBlockClass> roi(160 * 90, RoiBlockClass::StaticNeutral);
    std::fill_n(roi.begin(), 160 * 32, RoiBlockClass::StaticRefine);
    for (std::uint32_t id = 1; id <= 6; ++id) {
        const bool sceneCut = id == 5;
        const bool newScene = id >= 5;
        fillNv12(*context.Get(), *texture.Get(), size, newScene ? 180 : id == 3 ? 96 : 54,
            newScene ? 180 : 102, newScene ? 54 : 220, newScene, id == 6 ? 1 : 0);
        const auto mode = id == 2 ? ReferenceMode::MarkLtr : sceneCut ? ReferenceMode::RecoverFromLtr : ReferenceMode::NormalP;
        const auto result = encoder->encode({.gpuD3d11Nv12Texture = texture.Get()},
            {.refMode = mode, .ltrSlot = 1, .roiBlocks = roi}, bytes);
        require(result && result->isKeyFrame == (id == 1) && result->roiAttached, "Encode 1440p AMF output with ROI");
        const auto data = std::span(bytes).first(result->payloadBytes);
        const FrameMeta meta{id, size.width, size.height, size.width, size.height, result->isKeyFrame};
        require(continuous->decodePacket(data, meta), "Decode the full scene-cut sequence");
        if (id == 2) require(result->markedLtrSlot == 1, "Mark the pre-cut long-term reference");
        if (sceneCut) {
            std::cout << "v2 1440p LTR scene cut bytes=" << data.size() << " reference mask="
                << unsigned(result->referencedLtrMask) << std::endl;
            require(data.size() >= 64'000, "Exercise a large non-IDR LTR scene cut");
        }
        if (id != 3 && id != 4) require(recovered->decodePacket(data, meta), "Decode the scene cut across missing pictures");
        if (sceneCut || id == 6)
            require(readBgra(device, continuous->presentLatest(0, 0)) == readBgra(device, recovered->presentLatest(0, 0)),
                "Recovered scene cut and subsequent prediction match continuous hardware decode pixel-for-pixel");
    }
}

void checkIdleLtr()
{
    constexpr DisplayResolution size{640, 360};
    const VideoCaptureRate rate{.bitrate = 8'000'000, .frameRate = 60};
    CapturePipeline pipeline({.encoder = {.frameRate = 60, .bitrateBps = rate.bitrate,
        .preference = EncoderPreference::hardware}, .externallyScheduled = true});
    pipeline.requestFrame(rate);
    pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, 0xffe00000));
    const auto first = pipeline.waitFrame(3s);
    require(first && first->result.isHardware && first->result.isKeyFrame && first->result.markedLtrSlot == 0,
        "Start scheduled AMF capture with an IDR in slot 0");

    pipeline.requestFrame(rate);
    std::this_thread::sleep_for(800ms);
    require(!pipeline.waitFrame(0ms), "No LTR access unit appears during the 800 ms idle interval");
    // Wake the encoder after the LTR deadline without making a new source frame available.
    pipeline.setPendingMs(0);
    require(!pipeline.waitFrame(50ms), "No idle LTR access unit on a scheduler wake");
    pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, 0xffe00000));
    require(!pipeline.waitFrame(50ms), "Duplicate source pixels do not consume an idle LTR ticket");

    pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, 0xff00e000));
    const auto changed = pipeline.waitFrame(1s);
    require(changed && changed->dirtyBlocks && !changed->result.isKeyFrame && changed->result.markedLtrSlot == 1,
        "The changed source promptly uses the retained ticket and marks LTR slot 1");
    std::cout << "v2 AMF idle LTR: no frame after 800 ms, scheduler wake or duplicate; change marks slot "
        << int(changed->result.markedLtrSlot) << ".\n";
}

void checkGuardedAmfPipeline(ID3D11Device& device)
{
    constexpr DisplayResolution size{2560, 1440};
    constexpr unsigned bitrate = 1'810'000;
    CapturePipeline pipeline({.encoder = {.frameRate = 30, .bitrateBps = bitrate,
        .preference = EncoderPreference::hardware}, .enableRoi = true});
    auto full = makeD3d11vaDecoder(VideoCodec::h264, &device), loss = makeD3d11vaDecoder(VideoCodec::h264, &device);
    require(full && loss, "Open paired decoders for the switched AMF stream");
    std::vector<std::uint32_t> pixels(size.width * size.height, 0xff303030u);
    const auto take = [&] {
        auto frame = pipeline.waitFrame(2s);
        require(frame && frame->result.isHardware, "Receive a hardware access unit");
        return std::move(*frame);
    };
    const auto submit = [&] {
        pipeline.submitBgra(size, pixels);
        return take();
    };
    std::uint32_t id = 0;
    const auto decode = [&](const PipelineEncodedFrame& frame, bool omit = false) {
        const FrameMeta meta{++id, size.width, size.height, size.width, size.height, frame.result.isKeyFrame};
        require(full->decodePacket(frame.payload(), meta), "Decode the continuous switched stream");
        if (!omit) require(loss->decodePacket(frame.payload(), meta), "Decode the switched stream with loss");
    };
    const auto switchTo = [&](int fps) {
        const auto before = pipeline.stats().preprocessed;
        const auto start = std::chrono::steady_clock::now();
        pipeline.setFrameRate(fps);
        const auto frame = take();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::cout << std::format("v2 AMF switch to {} FPS including first IDR: {:.3f} ms\n",
            fps, std::chrono::duration<double, std::milli>(elapsed).count());
        require(frame.result.isKeyFrame && frame.streamStart && frame.encodedFrameRate == fps && elapsed < 100ms
            && pipeline.stats().preprocessed == before, "Rebuild AMF on static capture in under 100 ms");
        decode(frame);
    };
    const auto checkSlots = [&](int fps) {
        std::array<std::uint64_t, 2> tokens{};
        for (std::uint8_t slot : {1, 0}) {
            pipeline.requestReference(ReferenceMode::MarkLtr, slot);
            const auto mark = take();
            require(!mark.result.isKeyFrame && mark.result.markedLtrSlot == slot && mark.ltrToken,
                "Mark each AMF slot on the switched stream");
            tokens[slot] = mark.ltrToken;
            decode(mark);
        }
        for (std::uint8_t slot : {0, 1}) {
            std::fill_n(pixels.end() - size.width, size.width, slot ? 0xffc0c0c0u : 0xff808080u);
            decode(submit(), true);
            VideoRecovery recovery{.ltrDistance = 2};
            recovery.confirmedLtr[slot] = tokens[slot];
            pipeline.requestRecovery(recovery);
            const auto restored = take();
            require(!restored.result.isKeyFrame && restored.ltrRecovery && restored.result.referencedLtrMask == (1u << slot),
                "Restore a missing picture using the selected AMF LTR slot");
            decode(restored);
            require(readBgra(device, full->presentLatest(0, 0)) == readBgra(device, loss->presentLatest(0, 0)),
                "LTR reconstruction matches continuous hardware decode pixel-for-pixel");
        }
        std::cout << "v2 AMF " << fps << " FPS LTR slots 0/1: omitted one P for each, differingPixels=0\n";
    };
    {
        const auto first = submit();
        require(first.encodedFrameRate == 30 && first.result.isKeyFrame, "Start the guarded AMF pipeline at 30 FPS");
        decode(first);
    }
    switchTo(60);
    checkSlots(60);
    switchTo(30);

    for (unsigned trial = 0; trial < 3; ++trial) {
        if (trial) {
            std::fill_n(pixels.begin(), pixels.size() / 2, 0xff303030u);
            decode(submit());
        }
        for (int i = 0; i < 5; ++i) {
            pixels.back() ^= 0x00ffffff;
            const auto quiet = submit();
            require(!quiet.result.isKeyFrame && quiet.dirtyBlocks == 1, "Establish five single-block AMF updates");
            decode(quiet);
        }
        require(!pipeline.waitFrame(250ms), "A stationary native surface produces no access units");
        // Reproducible rows of small high-contrast glyphs with a varying cell background.
        std::mt19937 rng(1604 + trial);
        for (int y = 0; y < size.height / 2; y += 16) {
            for (int x = 0; x < size.width; x += 8) {
                const auto background = 0xff000000u | ((rng() & 0x3f3f3f) + 0x404040);
                const auto glyph = rng();
                for (int row = 0; row < 16; ++row) {
                    for (int col = 0; col < 8; ++col) {
                        const bool ink = col < 5 && row < 12 && ((glyph >> ((row / 2 * 5 + col) % 32)) & 1u);
                        pixels[(y + row) * size.width + x + col] = ink ? 0xffeeeeeeu : background;
                    }
                }
            }
        }
        const auto cut = submit();
        const auto& result = cut.result;
        std::cout << std::format("v2 AMF 1440p30 half-screen #{}: {} bytes, AU target {}, min/avg/max QP {}/{}/{}, ROI {}, dirty {}/{}\n",
            trial + 1, result.payloadBytes, result.maxAuBytes, result.appliedMinQp, result.avgQp, result.maxQp,
            result.roiAttached, cut.dirtyBlocks, cut.totalBlocks);
        require(!result.isKeyFrame && !result.roiAttached && result.appliedMinQp == 48 && result.qpReported
            && result.maxAuBytes == 18'854 && cut.dirtyBlocks == 7'200 && cut.totalBlocks == 14'400
            && result.payloadBytes < 64 * 1024, "Keep the guarded half-screen P frame below 64 KiB");
        decode(cut);
        std::fill_n(pixels.begin(), pixels.size() / 2, 0xff808080u);
        const auto motion = submit();
        require(motion.dirtyBlocks == 7'200 && motion.result.appliedMinQp == 0 && !motion.result.roiAttached,
            "AMF releases MinQP on the very next half-screen change");
        std::cout << "v2 AMF next half-screen motion: " << motion.result.payloadBytes
                  << " bytes, MinQP " << int(motion.result.appliedMinQp) << "\n";
        decode(motion);
    }
    checkSlots(30);
}

void checkQueuedDesktopFrameRate()
{
    std::binary_semaphore ready{0};
    DesktopVideo desktop;
    VideoSettings settings{.preference = EncoderPreference::hardware, .frameRate = 30, .capture = CaptureBackend::dxgi};
    desktop.setSettings(settings);
    std::optional<CapturePickup> pickup;
    std::string error;
    VideoCaptureRate rate{.bitrate = settings.bitrate, .frameRate = 30, .outputReady = [&] { ready.release(); }};
    require(!desktop.capture(pickup, error, rate) && ready.try_acquire_for(3s) && desktop.pipelineStats(),
        "Queue a real DXGI frame before the settings request");
    require(desktop.takeSetupTiming().dxgiMs >= 0, "Account for initial DXGI setup");

    settings.frameRate = rate.frameRate = 60;
    desktop.setSettings(settings);
    require(!desktop.capture(pickup, error, rate), "Discard the queued 30 FPS frame and request a 60 FPS ticket");
    require(ready.try_acquire_for(2s), "Wake the consumer for the first new-rate frame");
    const auto current = desktop.capture(pickup, error, {.outputOnly = true});
    const auto setup = desktop.takeSetupTiming();
    require(current && current->streamStart && current->keyFrame && current->frameRate == 60 && current->amfH264
        && current->amfH264->frameBudgetRate == 60 && setup.dxgiMs < 0 && setup.wgcMs < 0,
        "Publish only the new-rate IDR and keep DXGI setup intact");
    std::cout << "v2 DXGI settings: queued 30 FPS discarded, 60 FPS IDR delivered without new capture setup.\n";
}

void checkDxgiCopyFence()
{
    CapturePipeline pipeline({.encoder = {.frameRate = 30, .bitrateBps = 12'000'000,
        .preference = EncoderPreference::hardware}, .desktopSource = CaptureBackend::dxgi,
        .localCursor = false, .allowDynamicResolution = true, .externallyScheduled = true});
    const VideoCaptureRate rate{.bitrate = 12'000'000, .frameRate = 30};
    pipeline.requestFrame(rate);
    const auto native = pipeline.waitFrame(3s);
    require(native && native->result.isKeyFrame && native->timing.gpu.input == DxgiInput::copy
        && native->timing.gpu.splitFence, "Desktop cursor capture releases the source at the copy fence");
    const auto& g = native->timing.gpu;
    require(g.copyUs >= 0 && g.shaderUs >= 0 && g.totalUs >= g.shaderUs && g.totalUs >= g.copyUs,
        "Resolve independent GPU copy and NV12 timestamps on the retained path");
    const DisplayResolution half{native->sourceSize.width / 4 * 2, native->sourceSize.height / 4 * 2};
    pipeline.setEncodedSize(half);
    const auto expectSize = [&](DisplayResolution expected) {
        const auto until = std::chrono::steady_clock::now() + 3s;
        do {
            pipeline.requestFrame(rate);
            const auto changed = pipeline.waitFrame(1s);
            if (changed && changed->encodedSize == expected)
                return changed->result.isKeyFrame && changed->sourceSize == native->sourceSize;
        } while (std::chrono::steady_clock::now() < until);
        return false;
    };
    require(expectSize(half), "Scale the owned desktop after releasing the DXGI source");
    pipeline.setEncodedSize({});
    require(expectSize(native->sourceSize), "Restore the original desktop from the retained texture");
    std::cout << "DXGI retained: copy=" << g.copyUs << " us, shader=" << g.shaderUs
        << " us, split fence and resize round trip passed.\n";
}

void checkDxgiEncodeCadence()
{
    CapturePipeline pipeline({.encoder = {.frameRate = 30, .bitrateBps = 12'000'000,
        .preference = EncoderPreference::hardware}, .desktopSource = CaptureBackend::dxgi,
        .localCursor = true, .allowDynamicResolution = true, .enableRoi = true,
        .externallyScheduled = true, .enableAutoDrs = true});
    const VideoCaptureRate rate{.bitrate = 12'000'000, .frameRate = 30};
    std::array<unsigned, 16> encodeUs{};
    DisplayResolution size;
    for (std::size_t i = 0; i < encodeUs.size(); ++i) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(100 + 30 * (i % 5)));
        pipeline.requestRecovery({});
        pipeline.requestFrame(rate);
        auto frame = pipeline.waitFrame(2s);
        require(frame && frame->result.isHardware && frame->result.isKeyFrame,
            "Return an AMF IDR while the shared DXGI device waits for desktop changes");
        const auto& g = frame->timing.gpu;
        if (!frame->timing.reused) {
            const auto& dx = g.dxgi;
            require(g.input != DxgiInput::direct || (!g.splitFence && g.copyUs == 0),
                "Direct reads use the final fence even with dirty staging");
            require(dx.acquireCallUs >= 0 && dx.maxPollGapUs >= dx.pollGapUs
                && (dx.priorityReadResult < 0 ? dx.gpuPriority == -8
                    : (dx.prioritySetResult < 0 || dx.gpuPriority == 1)),
                "Report the active GPU priority and DXGI polling interval");
        }
        if (!i) {
            const bool direct = g.input == DxgiInput::direct;
            require((direct || g.input == DxgiInput::unsupported) && g.shaderUs >= 0
                && g.totalUs >= g.shaderUs && (direct ? !g.copyUs : g.splitFence),
                "Native auto DRS reads the DXGI surface directly when the driver permits SRVs");
            std::cout << "DXGI native: direct=" << direct << ", copy=" << g.copyUs
                << " us, shader=" << g.shaderUs << " us, split=" << g.splitFence
                << ", GPU priority=" << g.dxgi.gpuPriority << ", refresh=" << g.dxgi.refreshMilliHz
                << " mHz, present age=" << g.dxgi.presentAgeUs << " us.\n";
        }
        encodeUs[i] = frame->result.encodeTimeUs;
        size = frame->encodedSize;
    }
    std::ranges::sort(encodeUs);
    std::cout << "v2 DXGI + AMF 30 FPS " << size.width << 'x' << size.height
        << ", 100-220 ms submission intervals: P50=" << encodeUs[7] << " us, P95=" << encodeUs.back() << " us\n";
    require(encodeUs.back() < 50'000, "DXGI waiting must not block AMF for 50 ms");
}

void checkPipeline(ID3D11Device& device, VideoDecoderBackend& decoder)
{
    CapturePipeline pipeline({.encoder = {.bitrateBps = 16'000'000, .preference = EncoderPreference::hardware},
        .allowDynamicResolution = true});
    ComPtr<ID3D11Device5> fenceDevice;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID3D11DeviceContext4> context;
    ComPtr<ID3D11Fence> fence;
    device.GetImmediateContext(&immediate);
    require(SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(&fenceDevice))) && SUCCEEDED(immediate.As(&context))
        && SUCCEEDED(fenceDevice->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "Create benchmark GPU fence");
    const std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
    require(static_cast<bool>(event), "Create benchmark GPU wait event");
    std::vector<unsigned> encodeUs, decodeUs, gpuDecodeUs;
    std::uint32_t id = 0;
    const auto run = [&](DisplayResolution size, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            pipeline.submitBgra(size, std::vector<std::uint32_t>(size.width * size.height, i % 2 ? 0xff1954d8 : 0xff297244));
            auto frame = pipeline.waitFrame(3s);
            require(frame && frame->result.isHardware && frame->sourceSize == size
                && frame->payload().data() == frame->slab.get() + 24, "Capture pipeline supplies AMF output at slab +24 B");
            const auto [width, height] = frame->encodedSize;
            const auto start = std::chrono::steady_clock::now();
            require(decoder.decodePacket(frame->payload(), {++id, size.width, size.height, width, height, frame->result.isKeyFrame}),
                "Decode the AMF pipeline output");
            auto image = decoder.presentLatest(size.width, size.height);
            require(image.d3d11RgbaTexture && image.width == width && image.height == height,
                "Present the latest AMF pipeline picture");
            if (size.width == 2560 && i >= 4) {
                encodeUs.push_back(frame->result.encodeTimeUs);
                decodeUs.push_back(image.decodeTimeUs);
                require(SUCCEEDED(context->Signal(fence.Get(), id)), "Signal completion of D3D11VA decode and conversion");
                context->Flush();
                require(SUCCEEDED(fence->SetEventOnCompletion(id, event.get()))
                    && WaitForSingleObject(event.get(), 3000) == WAIT_OBJECT_0, "Wait for offscreen GPU display output");
                gpuDecodeUs.push_back(static_cast<unsigned>(std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - start).count()));
            }
        }
    };
    constexpr DisplayResolution source{1280, 720};
    VideoDecoder drsDecoder(&device);
    const auto checkDrsPicture = [&](const PipelineEncodedFrame& frame) {
        const auto [width, height] = frame.encodedSize;
        const auto bytes = frame.payload();
        EncodedVideoFrame packet{width, height, {bytes.begin(), bytes.end()}, frame.result.isKeyFrame,
            VideoEncoder::hardware, frame.streamStart};
        packet.sourceWidth = frame.sourceSize.width;
        packet.sourceHeight = frame.sourceSize.height;
        packet.timing.number = id;
        require(drsDecoder.decodePacket(packet), "Decode a DRS IDR through the public VideoDecoder");
        const auto image = drsDecoder.presentLatest(packet);
        require(image && image->hardwareDecoded && image->d3d11RgbaTexture
            && image->sourceWidth == source.width && image->sourceHeight == source.height
            && image->width == width && image->height == height, "Hardware presentation carries both dimensions");
        ComPtr<ID3D11Device> textureDevice;
        static_cast<ID3D11Texture2D*>(image->d3d11RgbaTexture.get())->GetDevice(&textureDevice);
        require(textureDevice.Get() == &device, "Reuse the D3D11 display device at each DRS size");
    };
    run(source, 1);
    pipeline.setEncoderRate(12'000'000, 22);
    pipeline.requestReference(ReferenceMode::ForceKeyFrame);
    auto refresh = pipeline.waitFrame(3s);
    require(refresh && refresh->result.isKeyFrame && !refresh->streamStart && refresh->result.appliedBitrateBps == 12'000'000
        && refresh->result.appliedMinQp == 22, "Static pipeline refresh applies live AMF rate and MinQP without restarting");
    require(decoder.decodePacket(refresh->payload(), {++id, 1280, 720, 1280, 720, true}),
        "Decode the static pipeline refresh");
    pipeline.setEncodedSize({640, 360});
    auto scaled = pipeline.waitFrame(3s);
    require(scaled && scaled->result.isKeyFrame && scaled->encodedSize == DisplayResolution{640, 360},
        "Offscreen DRS shrinks the encoded dimensions");
    require(scaled->result.isHardware && scaled->sourceSize == source, "Scaled IDR uses AMF and retains source dimensions");
    require(decoder.decodePacket(scaled->payload(), {++id, 1280, 720, 640, 360, true}),
        "Reconfigure D3D11VA to 640 x 360");
    expectColor(device, decoder.presentLatest(0, 0), {41, 114, 68, 255});
    checkDrsPicture(*scaled);
    pipeline.setEncodedSize({});
    auto restored = pipeline.waitFrame(3s);
    require(restored && restored->result.isKeyFrame && restored->encodedSize == source
        && decoder.decodePacket(restored->payload(), {++id, 1280, 720, 1280, 720, true}),
        "Restore D3D11VA to 1280 x 720 on the same backend");
    expectColor(device, decoder.presentLatest(0, 0), {41, 114, 68, 255});
    require(restored->result.isHardware && restored->sourceSize == source, "Restored IDR uses AMF and retains source dimensions");
    checkDrsPicture(*restored);
    std::cout << "v2 AMF DRS: 1280x720 -> 640x360 -> 1280x720 IDRs, D3D11VA device reused, source 1280x720.\n";
    run({2560, 1440}, 44);
    const auto print = [](const char* name, std::vector<unsigned>& values) {
        std::ranges::sort(values);
        std::cout << name << " (n=" << values.size() << "): P50=" << values[(values.size() - 1) / 2]
            << " us, P95=" << values[(95 * values.size() + 99) / 100 - 1] << " us\n";
    };
    print("1440p AMF encode", encodeUs);
    print("1440p D3D11VA decode + GPU conversion submission", decodeUs);
    print("1440p D3D11VA decode + conversion through GPU fence", gpuDecodeUs);
}
}

void checkV2HwCodecs()
{
    auto device = amdDevice();
    auto decoder = makeD3d11vaDecoder(VideoCodec::h264, device.Get());
    require(static_cast<bool>(decoder), "Open an offscreen D3D11VA decoder");
    for (auto codec : {VideoCodec::hevc, VideoCodec::av1}) {
        for (const auto size : {DisplayResolution{1920, 1080}, DisplayResolution{2560, 1440}})
            for (const int fps : {60, 90, 120}) checkAmfCodec(*device.Get(), codec, size, fps);
    }
    // AMF AV1 can pad both dimensions on non-aligned DRS outputs.
    checkAmfCodec(*device.Get(), VideoCodec::av1, {1366, 768}, 60);
    checkAmfCodec(*device.Get(), VideoCodec::av1, {1600, 900}, 60);
    checkDxgiCopyFence();
    checkDxgiEncodeCadence();
    checkGuardedAmfPipeline(*device.Get());
    checkQueuedDesktopFrameRate();
    checkIdleLtr();
    checkSceneCut(*device.Get());
    checkAmf(*device.Get(), *decoder);
    checkBitrateQuantizers(*device.Get());
    decoder = makeD3d11vaDecoder(VideoCodec::h264, device.Get());
    require(static_cast<bool>(decoder), "Open an offscreen decoder for CapturePipeline");
    checkPipeline(*device.Get(), *decoder);
    {
        previousMessageHandler = qInstallMessageHandler(recordPatch);
        const auto restoreLog = qScopeGuard([] { qInstallMessageHandler(previousMessageHandler); });
        for (unsigned omitted = 1; omitted <= 13; ++omitted) {
            for (const bool wrap : {false, true})
                for (std::uint8_t slot : {0, 1}) checkLtr(*device.Get(), omitted, slot, wrap);
        }
        for (unsigned omitted : {1u, 2u, unsigned(maxH264LtrRecoveryDistance - 3)})
            checkTransportLtr(*device.Get(), omitted);
    }
    std::cout << "v2 hardware codecs passed\n";
}
}
