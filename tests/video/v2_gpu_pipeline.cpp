module;
#include <windows.h>
#include <d3d11_4.h>
#include <winrt/base.h>

module kivovik.video;
import std;
import :capture_gpu;
import :capture_source;
import :gpu_nv12_fused;
import :surface_pool;
import :preprocess_readback;

namespace {
using namespace kivovik;

void requireGpu(bool success, std::string_view message)
{
    if (!success) throw std::runtime_error(std::string(message));
}

void checkBusyReadback()
{
    unsigned busy = 0;
    const auto recovered = mapReadback([&] { return busy ? S_OK : DXGI_ERROR_WAS_STILL_DRAWING; }, busy);
    requireGpu(recovered == S_OK && busy == 1, "Retry a transiently busy staging resource");
    busy = 0;
    const auto failure = mapReadback([] { return DXGI_ERROR_DEVICE_REMOVED; }, busy);
    requireGpu(failure == DXGI_ERROR_DEVICE_REMOVED && !busy, "Never retry or hide device removal");
    const auto pending = mapReadback([] { return DXGI_ERROR_WAS_STILL_DRAWING; }, busy);
    requireGpu(pending == DXGI_ERROR_WAS_STILL_DRAWING && busy, "Stop waiting for a persistently busy mask");
}

class OffscreenPreprocess {
public:
    OffscreenPreprocess(CaptureGpu& gpu, GpuNv12Fused& shader, DisplayResolution size)
        : gpu_(gpu), shader_(shader), size_(size), surfaces_(gpu.device(), size), readback_(gpu, size) {}

    void dispatch(ID3D11ShaderResourceView& source, DisplayResolution sourceSize, std::uint64_t epoch,
        const FusedCursor& cursor = {}, ID3D11Query* start = nullptr, ID3D11Query* end = nullptr)
    {
        auto next = surfaces_.acquire();
        const auto idx = static_cast<unsigned>(epoch & 1);
        if (start) gpu_.context().End(start);
        shader_.dispatch(gpu_, source, sourceSize, size_, cursor, *next, previous_.get(),
            readback_.dirtyUav(idx), !previous_ || epoch != epoch_);
        if (end) gpu_.context().End(end);
        readback_.stageDirty(gpu_, idx);
        previous_ = std::move(next);
        epoch_ = epoch;
    }

    void submit(DisplayResolution sourceSize, std::span<const std::uint32_t> pixels,
        std::uint64_t epoch, const FusedCursor& cursor = {})
    {
        const auto texture = createBgraTexture(gpu_, sourceSize, pixels);
        const auto view = createBgraView(gpu_, *texture.get());
        std::uint64_t fence;
        {
            std::scoped_lock lock(gpu_);
            dispatch(*view.get(), sourceSize, epoch, cursor);
            readback_.allocateNv12(gpu_, static_cast<unsigned>(epoch & 1), *previous_);
            readback_.stageNv12(gpu_, static_cast<unsigned>(epoch & 1), *previous_);
            fence = gpu_.signal();
        }
        gpu_.wait(fence);
        readback_.readNv12(gpu_, static_cast<unsigned>(epoch & 1), nv12);
        std::chrono::steady_clock::duration lockWait{};
        unsigned busy = 0;
        dirtyCount = readback_.readDirty(gpu_, static_cast<unsigned>(epoch & 1), dirty, lockWait, busy).value();
    }

    unsigned y(int x, int y) const { return std::to_integer<unsigned>(nv12[y * size_.width + x]); }

    unsigned uv(int x, int y, int channel) const
    {
        return std::to_integer<unsigned>(nv12[(size_.height + y) * size_.width + 2 * x + channel]);
    }

    std::vector<std::byte> nv12;
    std::vector<std::uint32_t> dirty;
    std::size_t dirtyCount = 0;

private:
    CaptureGpu& gpu_;
    GpuNv12Fused& shader_;
    DisplayResolution size_;
    SurfacePool surfaces_;
    PreprocessReadback readback_;
    std::shared_ptr<PreprocessedSurface> previous_;
    std::uint64_t epoch_ = 0;
};

void checkColorAndCursor(CaptureGpu& gpu, GpuNv12Fused& shader)
{
    constexpr DisplayResolution size{34, 18}; // Partial groups at the right and bottom.
    constexpr std::uint32_t white = 0xffffffff, gray = 0xff808080, red = 0xffff0000, black = 0xff000000;
    std::vector<std::uint32_t> bg(size.width * size.height, gray);
    bg[0] = bg[size.width] = bg[15] = bg[size.width + 15] = red;
    bg[2] = bg[3] = white;
    bg[4] = black;
    bg[5] = white;
    OffscreenPreprocess run(gpu, shader, size);
    run.submit(size, bg, 0);
    requireGpu(run.y(2, 0) == 235 && run.y(33, 17) == 126 && run.y(0, 0) == 63,
        "BT.709 studio luma for white, neutral gray and saturated red");
    requireGpu(run.uv(16, 8, 0) == 128 && run.uv(16, 8, 1) == 128,
        "Partial-group last chroma sample must stay neutral");
    requireGpu(run.uv(0, 0, 0) == 109 && run.uv(0, 0, 1) == 212,
        "Left-clamped [1,2,1] horizontal six-tap UV");
    requireGpu(run.uv(8, 0, 0) == 122 && run.uv(8, 0, 1) == 156,
        "The left halo at a tile boundary must read the preceding column");

    auto cursorTexture = createBgraTexture(gpu, {1, 1}, std::array{0x80800000u});
    FusedCursor cursor{createBgraView(gpu, *cursorTexture.get()), 4, 0, 1, 1, FusedCursorMode::premultiplied};
    run.submit(size, bg, 1, cursor);
    requireGpu(run.y(4, 0) == 39, "Premultiplied red pointer over black");

    cursorTexture = createBgraTexture(gpu, {3, 1}, std::array{0x00ffff00u, 0x00ffff00u, 0x00ffff00u});
    cursor = {createBgraView(gpu, *cursorTexture.get()), 4, 0, 3, 1, FusedCursorMode::monochrome};
    run.submit(size, bg, 2, cursor);
    requireGpu(run.y(4, 0) == 235 && run.y(5, 0) == 16 && run.y(6, 0) == 125,
        "Monochrome pointer XOR on black, white and gray");
    cursorTexture = createBgraTexture(gpu, {2, 1}, std::array{white, white});
    cursor = {createBgraView(gpu, *cursorTexture.get()), 4, 0, 2, 1, FusedCursorMode::maskedColor};
    run.submit(size, bg, 3, cursor);
    requireGpu(run.y(4, 0) == 235 && run.y(5, 0) == 16, "Masked-color pointer XOR on black and white");
}

void checkAccumulate(CaptureGpu& gpu, GpuNv12Fused& shader)
{
    constexpr DisplayResolution size{64, 32};
    constexpr auto red = 0xffff0000u;
    constexpr auto equalLumaGreen = 0xff004c00u;
    std::vector<std::uint32_t> pixels(size.width * size.height, red);
    OffscreenPreprocess run(gpu, shader, size);
    run.submit(size, pixels, 0);
    run.submit(size, pixels, 1);
    requireGpu(run.dirtyCount == 0, "Expected a clean bitmap for two equal frames");
    const auto paint = [&](int x, int y, std::uint32_t pixel) {
        for (int row = y; row < y + 8; ++row) std::fill_n(pixels.begin() + row * size.width + x, 8, pixel);
    };
    paint(2, 2, equalLumaGreen);
    run.submit(size, pixels, 1);
    requireGpu(run.y(3, 3) == 63 && run.dirtyCount == 1 && run.dirty[0] == 1,
        "Equal-luma chroma changes must mark macroblock A");
    paint(2, 2, red);
    paint(34, 18, equalLumaGreen);
    run.submit(size, pixels, 1);
    requireGpu(run.dirtyCount == 2 && run.dirty[0] == (1u | (1u << 6)),
        "Accumulation across overwrites must equal A union B including the reverted A");
    run.submit(size, pixels, 2);
    requireGpu(run.dirtyCount == 0 && run.dirty[0] == 0, "Next pick epoch must clear the other slot");
    run.submit(size, pixels, 3);
    requireGpu(run.dirtyCount == 0 && run.dirty[0] == 0, "Reusing the original slot must clear prior A union B");
}

void checkScale(CaptureGpu& gpu, GpuNv12Fused& shader, DisplayResolution size)
{
    const DisplayResolution down{size.width / 2, size.height / 2};
    std::vector<std::uint32_t> pixels(size.width * size.height);
    for (int y = 0; y < size.height; ++y)
        for (int x = 0; x < size.width; ++x)
            pixels[y * size.width + x] = ((x + y) % 2 == 0) ? 0xffffffffu : 0xff000000u;
    OffscreenPreprocess run(gpu, shader, down);
    run.submit(size, pixels, 0);
    const auto luma = std::span(run.nv12).first(down.width * down.height);
    requireGpu(run.nv12.size() == luma.size() * 3 / 2
        && std::ranges::all_of(luma, [](auto y) { return y == std::byte{126}; })
        && std::ranges::all_of(std::span(run.nv12).subspan(luma.size()), [](auto uv) { return uv == std::byte{128}; }),
        "2:1 DRS must average a black and white checkerboard uniformly with neutral UV");
}

void time1440p(CaptureGpu& gpu, GpuNv12Fused& shader)
{
    constexpr DisplayResolution size{2560, 1440};
    const std::vector<std::uint32_t> gray(size.width * size.height, 0xff808080u);
    const auto texture = createBgraTexture(gpu, size, gray);
    const auto view = createBgraView(gpu, *texture.get());
    OffscreenPreprocess run(gpu, shader, size);
    const auto query = [&](D3D11_QUERY type) {
        winrt::com_ptr<ID3D11Query> result;
        const D3D11_QUERY_DESC desc{type, 0};
        winrt::check_hresult(gpu.device().CreateQuery(&desc, result.put()));
        return result;
    };
    const auto disjoint = query(D3D11_QUERY_TIMESTAMP_DISJOINT);
    const auto start = query(D3D11_QUERY_TIMESTAMP);
    const auto end = query(D3D11_QUERY_TIMESTAMP);
    std::vector<double> gpuUs, submitUs;
    for (int i = 0; i < 44; ++i) {
        const auto before = std::chrono::steady_clock::now();
        std::uint64_t fence;
        {
            std::scoped_lock lock(gpu);
            gpu.context().Begin(disjoint.get());
            run.dispatch(*view.get(), size, i, {}, start.get(), end.get());
            gpu.context().End(disjoint.get());
            fence = gpu.signal();
        }
        const auto after = std::chrono::steady_clock::now();
        gpu.wait(fence);
        const auto get = [&](ID3D11Query* handle, auto& data) {
            const auto hr = gpu.context().GetData(handle, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH);
            requireGpu(hr == S_OK, "1440p timestamp query completed after fence");
        };
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};
        std::uint64_t first, last;
        get(disjoint.get(), timing);
        get(start.get(), first);
        get(end.get(), last);
        if (i < 4 || timing.Disjoint || !timing.Frequency || last < first) continue;
        gpuUs.push_back(static_cast<double>(last - first) * 1'000'000 / timing.Frequency);
        submitUs.push_back(std::chrono::duration<double, std::micro>(after - before).count());
    }
    requireGpu(gpuUs.size() >= 30, "At least 30 valid 1440p GPU timestamp samples");
    const auto percentile = [](std::vector<double>& samples, double p) {
        std::ranges::sort(samples);
        return samples[static_cast<std::size_t>(std::ceil(p * samples.size())) - 1];
    };
    const auto gpuP50 = percentile(gpuUs, 0.50), gpuP95 = percentile(gpuUs, 0.95);
    const auto cpuP50 = percentile(submitUs, 0.50), cpuP95 = percentile(submitUs, 0.95);
    std::cout << std::format("1440p native, {} samples: GPU P50 {:.1f} us, P95 {:.1f} us; "
        "CPU submit + flush P50 {:.1f} us, P95 {:.1f} us.\n", gpuUs.size(), gpuP50, gpuP95, cpuP50, cpuP95);
}
}

extern "C" void checkV2GpuPreprocess()
{
    try {
        checkBusyReadback();
        CaptureGpu gpu;
        GpuNv12Fused shader(gpu);
        checkColorAndCursor(gpu, shader);
        checkAccumulate(gpu, shader);
        checkScale(gpu, shader, {640, 360});
        checkScale(gpu, shader, {2560, 1440});
        time1440p(gpu, shader);
        std::cout << "Fused NV12 studio color, left-aligned UV, alpha/XOR, DRS and GPU bitmap checks passed.\n";
    } catch (const winrt::hresult_error& e) {
        throw std::runtime_error(std::format("Offline D3D11 test HRESULT 0x{:08x}",
            static_cast<std::uint32_t>(e.code().value)));
    }
}
