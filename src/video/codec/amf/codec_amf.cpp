module;
#include <windows.h>
#include <d3d11.h>
#include <core/Factory.h>
#include <components/ColorSpace.h>
#include <components/VideoEncoderVCE.h>
#include <QLoggingCategory>
#include <QScopeGuard>
using amf::AMFFactory;
using amf::AMFContext;
using amf::AMF_MEMORY_TYPE;
using amf::AMF_SURFACE_FORMAT;
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext_amf.h>
}

module kivovik.video:amf_encoder;

import std;
import kivovik.video;
import :d3d11_encoder;
import :ffmpeg;
import :frame_payload;

namespace kivovik {
namespace {
amf::AMFFactory* amfFactory()
{
    static auto* factory = []() -> amf::AMFFactory* {
        const auto runtime = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!runtime) return nullptr;
        const auto query = reinterpret_cast<AMFQueryVersion_Fn>(GetProcAddress(runtime, AMF_QUERY_VERSION_FUNCTION_NAME));
        const auto init = reinterpret_cast<AMFInit_Fn>(GetProcAddress(runtime, AMF_INIT_FUNCTION_NAME));
        amf_uint64 version = 0;
        amf::AMFFactory* result = nullptr;
        if (query && init && query(&version) == AMF_OK
            && init(std::min(version, amf_uint64(AMF_FULL_VERSION)), &result) == AMF_OK) return result;
        FreeLibrary(runtime);
        return nullptr;
    }();
    return factory;
}

void checkAmf(AMF_RESULT result, std::string_view operation)
{
    if (result != AMF_OK) throw std::runtime_error(std::format("{} (AMF {})", operation, int(result)));
}
void terminateAmf(amf::AMFComponentPtr& encoder, amf::AMFContextPtr& context)
{
    if (encoder) {
        encoder->Terminate();
        encoder = nullptr;
    }
    if (context) context->Terminate();
}

amf::AMFSurfacePtr importanceMap(amf::AMFContext1& context, int width, int height,
                                 std::span<const VideoRectangle> changes)
{
    constexpr int blockSide = 16;
    const int columns = (width + blockSide - 1) / blockSide;
    const int rows = (height + blockSide - 1) / blockSide;
    // Give AMF a per-frame map. It may retain the surface with the input.
    amf::AMFSurfacePtr importance;
    checkAmf(context.AllocSurfaceEx(amf::AMF_MEMORY_HOST, amf::AMF_SURFACE_GRAY32, columns, rows,
        static_cast<amf::AMF_SURFACE_USAGE>(amf::AMF_SURFACE_USAGE_DEFAULT | amf::AMF_SURFACE_USAGE_LINEAR),
        amf::AMF_MEMORY_CPU_DEFAULT, &importance), "Allocate AMF importance map");
    auto* plane = importance->GetPlaneAt(0);
    auto* firstRow = static_cast<std::byte*>(plane->GetNative());
    const auto rowAt = [&](int y) {
        return reinterpret_cast<std::uint32_t*>(firstRow + y * plane->GetHPitch());
    };
    for (int y = 0; y < rows; ++y) std::fill_n(rowAt(y), columns, 10u);
    for (const auto& rect : changes) {
        const int left = rect.x / blockSide;
        const int right = (rect.x + rect.width + blockSide - 1) / blockSide;
        const int bottom = (rect.y + rect.height + blockSide - 1) / blockSide;
        for (int y = rect.y / blockSide; y < bottom; ++y)
            std::fill_n(rowAt(y) + left, right - left, 0u);
    }

    return importance;
}
}

bool amfRoiAvailable(ID3D11Device& device)
{
    auto* factory = amfFactory();
    if (!factory) return false;
    amf::AMFContextPtr context;
    amf::AMFComponentPtr encoder;
    const auto cleanup = qScopeGuard([&] { terminateAmf(encoder, context); });
    amf::AMFCapsPtr caps;
    amf_bool available = false;
    return factory->CreateContext(&context) == AMF_OK && context && context->InitDX11(&device) == AMF_OK
        && factory->CreateComponent(context, AMFVideoEncoderVCE_AVC, &encoder) == AMF_OK
        && encoder && encoder->GetCaps(&caps) == AMF_OK && caps && caps->GetProperty(AMF_VIDEO_ENCODER_CAP_ROI, &available) == AMF_OK
        && available;
}

void wrapAmfInput(AVFrame& frame, const EncoderSurface& texture,
                  std::optional<std::span<const VideoRectangle>> roi)
{
    const auto* frames = reinterpret_cast<AVHWFramesContext*>(frame.hw_frames_ctx->data);
    const auto* device = static_cast<AVAMFDeviceContext*>(frames->device_ctx->hwctx);
    amf::AMFSurfacePtr surface;
    checkAmf(device->context->CreateSurfaceFromDX11Native(texture.get(), &surface, nullptr),
             "Wrap NV12 texture for FFmpeg AMF");
    if (roi) {
        const amf::AMFContext1Ptr context(device->context);
        if (!context) throw std::runtime_error("AMF ROI requires AMFContext1");
        auto importance = importanceMap(*context, frame.width, frame.height, *roi);
        checkAmf(surface->SetProperty(AMF_VIDEO_ENCODER_ROI_DATA, importance.GetPtr()), "Set AMF block importance");
    }

    // FFmpeg keeps the AVFrame reference until the corresponding packet is returned.
    using InputOwner = std::pair<EncoderSurface, amf::AMFSurfacePtr>;
    frame.data[0] = reinterpret_cast<std::uint8_t*>(surface.GetPtr());
    auto owner = std::make_unique<InputOwner>(texture, std::move(surface));
    frame.buf[0] = allocated(av_buffer_create(frame.data[0], 1, [](void* value, std::uint8_t*) {
        delete static_cast<InputOwner*>(value);
    }, owner.get(), AV_BUFFER_FLAG_READONLY));
    owner.release();
}

class AmfH264Encoder {
public:
    AmfH264Encoder(ID3D11Device& device, int width, int height, VideoSettings settings)
        : width(width), height(height), requestedFrameRate(settings.frameRate),
          picturesPerFrame(settings.chroma444 ? 2 : 1)
    {
        if (!validVideoSize(width, height) || !validVideoSettings(settings, minEncoderBitrate)
            || settings.codec != VideoCodec::h264)
            throw std::invalid_argument("Invalid native AMF H.264 encoder configuration");
        const int textureWidth = settings.chroma444 ? chroma444Dimension(width) : width;
        const int textureHeight = settings.chroma444 ? chroma444Dimension(height) : height;
        texturePixels = textureWidth * textureHeight;
        frameBudgetRate = requestedFrameRate * picturesPerFrame;
        auto* factory = amfFactory();
        if (!factory) throw std::runtime_error("AMD AMF runtime unavailable");
        auto cleanup = qScopeGuard([this] { terminateAmf(encoder, context); });
        checkAmf(factory->CreateContext(&context), "Create AMF context");
        checkAmf(context->InitDX11(&device), "Share capture D3D11 device with AMF");
        checkAmf(factory->CreateComponent(context, AMFVideoEncoderVCE_AVC, &encoder), "Create AMF H.264 encoder");
        set(AMF_VIDEO_ENCODER_USAGE, amf_int64(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
        set(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, amf_int64(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR));
        updateBitrate(settings.bitrate);
        set(AMF_VIDEO_ENCODER_ENFORCE_HRD, true);
        // Large IDRs can exceed the AMF access-unit target at low rates.
        if (std::uint64_t(texturePixels) > std::uint64_t(amfH264AccessUnitBits(settings.bitrate)) * 8) {
            set(AMF_VIDEO_ENCODER_MIN_QP, amf_int64(48));
            minQp = 48;
        }
        set(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(frameBudgetRate, 1));
        set(AMF_VIDEO_ENCODER_B_PIC_PATTERN, amf_int64(0));
        // Keep periodic IDRs on a main picture even in long AVC444v2 sessions.
        set(AMF_VIDEO_ENCODER_IDR_PERIOD, amf_int64(settings.chroma444 ? 65534 : 65535));
        set(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
        set(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, amf_int64(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
        set(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, amf_int64(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
        set(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, amf_int64(AMF_COLOR_PRIMARIES_BT709));
        amf::AMFCapsPtr caps;
        amf_bool supportsOutputWait = false;
        waitsForOutput = encoder->GetCaps(&caps) == AMF_OK && caps
            && caps->GetProperty(AMF_VIDEO_ENCODER_CAP_QUERY_TIMEOUT_SUPPORT, &supportsOutputWait) == AMF_OK
            && supportsOutputWait && encoder->SetProperty(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, amf_int64(2)) == AMF_OK;
        checkAmf(encoder->Init(amf::AMF_SURFACE_NV12, textureWidth, textureHeight), "Start AMF CBR encoder");
        cleanup.dismiss();
    }

    ~AmfH264Encoder() { terminateAmf(encoder, context); }

    void updateBitrate(unsigned bitrate, bool frameBudgetChanged = false)
    {
        if (!frameBudgetChanged && bitrate == targetBitrate) return;
        const bool lowBitsPerPixel = amfH264LowBitsPerPixel(bitrate, frameBudgetRate, texturePixels);
        const std::array<std::pair<const wchar_t*, amf_int64>, 4> properties{{
            {AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate},
            {AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate},
            {AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, amfH264BufferBits(bitrate, frameBudgetRate, lowBitsPerPixel)},
            {AMF_VIDEO_ENCODER_MAX_AU_SIZE, amfH264AccessUnitBits(bitrate, frameBudgetRate)}
        }};
        for (const auto& [property, value] : properties) set(property, value);
        for (const auto& [property, value] : properties) {
            amf_int64 applied = 0;
            checkAmf(encoder->GetProperty(property, &applied), "Read back AMF H.264 rate control");
            if (applied != value) throw std::runtime_error("AMF did not apply the requested rate control");
        }
        targetBitrate = bitrate;
    }

    std::optional<EncodedVideoFrame> encode(ID3D11Texture2D& texture,
        std::optional<std::span<const VideoRectangle>> roi, bool refresh, const VideoCaptureRate& rate)
    {
        using namespace std::chrono_literals;
        const auto start = std::chrono::steady_clock::now();

        amf::AMFSurfacePtr input;
        checkAmf(context->CreateSurfaceFromDX11Native(&texture, &input, nullptr), "Wrap NV12 texture for AMF");
        input->SetPts(nextPts);
        if (statisticsFeedback)
            statisticsFeedback = input->SetProperty(AMF_VIDEO_ENCODER_STATISTICS_FEEDBACK, true) == AMF_OK;
        if (roi) {
            const amf::AMFContext1Ptr extended(context);
            if (!extended) throw std::runtime_error("AMF ROI requires AMFContext1");
            auto importance = importanceMap(*extended, width, height, *roi);
            checkAmf(input->SetProperty(AMF_VIDEO_ENCODER_ROI_DATA, importance.GetPtr()), "Set AMF block importance");
        }
        const bool first = sequence == 0;
        const int captureFrameRate = sequence >= picturesPerFrame && rate.frameRate > 0 ? rate.frameRate : requestedFrameRate;
        const int pictureRate = captureFrameRate * picturesPerFrame;
        // Apply a rate change once, before either picture of the desktop frame is submitted.
        if (!first && sequence % picturesPerFrame == 0) {
            updateFrameBudget(pictureRate);
            updateMinQp(rate.minQp);
        }
        if (first || refresh) {
            const auto result = requestIdr(*input.GetPtr());
            if (first) checkAmf(result, "Start AMF stream with an IDR and parameter sets");
            else if (result != AMF_OK) return {};
        }
        checkAmf(encoder->SubmitInput(input), "Submit frame to AMF");
        ++sequence;
        nextPts += AMF_SECOND / pictureRate;
        amf::AMFDataPtr output;
        for (;;) {
            const auto result = encoder->QueryOutput(&output);
            if (result == AMF_OK && output) break;
            if (result != AMF_REPEAT) checkAmf(result, "Read AMF packet");
            if (std::chrono::steady_clock::now() - start >= 250ms)
                throw std::runtime_error("AMF did not produce a low-delay frame");
            if (!waitsForOutput) std::this_thread::sleep_for(1ms);
        }
        amf_int64 pictureType = 0;
        checkAmf(output->GetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, &pictureType), "Read AMF picture type");
        amf::AMFBufferPtr packet(output);
        const auto* bytes = static_cast<const std::byte*>(packet->GetNative());
        const std::span payload(bytes, packet->GetSize());
        if (output->GetPts() != input->GetPts())
            throw std::runtime_error("AMF reordered the low-delay stream");
        if (first && !hasIndependentH264Picture(payload))
            throw std::runtime_error("AMF did not start with an independent frame");
        if (refresh && !hasIndependentH264Picture(payload)) {
            // A consumed main picture without its partner invalidates the AVC444v2 reference chain.
            if (picturesPerFrame == 2) throw std::runtime_error("AMF missed the AVC444v2 refresh");
            return {};
        }
        EncodedVideoFrame frame{width, height, {payload.begin(), payload.end()},
            refresh || pictureType == AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR, VideoEncoder::hardware};
        frame.encodeTimeUs = static_cast<std::uint32_t>(std::max<std::int64_t>(1,
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()));
        frame.frameRate = requestedFrameRate;
        frame.amfH264.emplace(AmfH264FrameStats{.frameBudgetRate = frameBudgetRate, .minQp = minQp,
            .canChangeMinQp = canChangeMinQp, .targetBitrate = targetBitrate, .outputBytes = payload.size()});
        amf_int64 qp = 0;
        if (statisticsFeedback && output->GetProperty(AMF_VIDEO_ENCODER_STATISTIC_AVERAGE_QP, &qp) == AMF_OK
            && qp > 0 && qp <= 51) frame.amfH264->averageQp = static_cast<int>(qp);
        return frame;
    }

private:
    const int width, height, requestedFrameRate, picturesPerFrame;
    int texturePixels, frameBudgetRate, minQp = 0;
    unsigned targetBitrate = 0;
    bool canChangeFrameBudget = true, canChangeMinQp = true, statisticsFeedback = true;
    bool waitsForOutput = false;
    amf_pts sequence = 0, nextPts = 0;
    amf::AMFContextPtr context;
    amf::AMFComponentPtr encoder;

    void updateFrameBudget(int requested)
    {
        if (!canChangeFrameBudget || frameBudgetRate == requested) return;
        const int previous = std::exchange(frameBudgetRate, requested);
        // Radeon 780M can terminate the process during a live FrameRate change.
        try {
            updateBitrate(targetBitrate, true);
        } catch (const std::runtime_error& error) {
            canChangeFrameBudget = false;
            frameBudgetRate = previous;
            qWarning("Native AMF H.264 frame budget update failed: %s", error.what());
            try {
                updateBitrate(targetBitrate, true);
            } catch (const std::runtime_error& restoreError) {
                qWarning("Native AMF H.264 frame budget restore failed: %s", restoreError.what());
            }
        }
    }

    void updateMinQp(int requested)
    {
        if (!canChangeMinQp) requested = 0;
        if (minQp == requested) return;
        if (encoder->SetProperty(AMF_VIDEO_ENCODER_MIN_QP, amf_int64(requested)) == AMF_OK) {
            minQp = requested;
        } else if (std::exchange(canChangeMinQp, false)) {
            qWarning("Native AMF H.264 MinQP update failed");
        }
    }

    static AMF_RESULT requestIdr(amf::AMFSurface& input)
    {
        auto result = input.SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, amf_int64(AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR));
        if (result == AMF_OK) result = input.SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
        if (result == AMF_OK) result = input.SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
        return result;
    }

    void set(const wchar_t* property, auto value)
    {
        checkAmf(encoder->SetProperty(property, value), "Configure AMF H.264 encoder");
    }
};
}
