module;
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <winrt/base.h>

module kivovik.video:dxgi_pipeline_source;
import std;
import kivovik.video;
import :capture_gpu;
import :capture_source;
import :gpu_nv12_fused;

namespace kivovik {
class DxgiPipelineSource {
    using Clock = std::chrono::steady_clock;
public:
    DxgiPipelineSource(CaptureGpu& gpu, IDXGIOutput1& output, bool localCursor, bool manualResize)
        : gpu_(gpu), includeCursor_(!localCursor), manualResize_(manualResize)
    {
        winrt::check_bool(QueryPerformanceFrequency(&sourceClockFrequency_));
        // A failed priority hint must not prevent capture on an otherwise supported adapter.
        winrt::com_ptr<IDXGIDevice> device;
        const auto result = gpu_.device().QueryInterface(__uuidof(IDXGIDevice), device.put_void());
        setup_.prioritySetResult = device ? device->SetGPUThreadPriority(1) : result;
        int priority = 0;
        setup_.priorityReadResult = device ? device->GetGPUThreadPriority(&priority) : result;
        if (SUCCEEDED(setup_.priorityReadResult)) setup_.gpuPriority = priority;
        winrt::check_hresult(output.DuplicateOutput(&gpu_.device(), duplication_.put()));
        DXGI_OUTDUPL_DESC desc{};
        duplication_->GetDesc(&desc);
        const auto refresh = desc.ModeDesc.RefreshRate;
        if (refresh.Numerator && refresh.Denominator)
            setup_.refreshMilliHz = static_cast<unsigned>(std::llround(1000.0 * refresh.Numerator / refresh.Denominator));
        else {
            DXGI_OUTPUT_DESC display{};
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (SUCCEEDED(output.GetDesc(&display))
                && EnumDisplaySettingsExW(display.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0)
                && mode.dmDisplayFrequency > 1)
                setup_.refreshMilliHz = 1000u * mode.dmDisplayFrequency;
        }
        interval_.dxgi = setup_;
        size_ = {static_cast<int>(desc.ModeDesc.Width), static_cast<int>(desc.ModeDesc.Height)};
        if (!validVideoSize(size_.width, size_.height))
            throw std::runtime_error("DXGI desktop dimensions are outside the supported video sizes");
    }

    ~DxgiPipelineSource()
    {
        if (frameHeld_) duplication_->ReleaseFrame();
    }

    void waitForPoll(HANDLE wake, DWORD timeoutMs)
    {
        const auto start = Clock::now();
        const DWORD result = WaitForSingleObject(wake, timeoutMs);
        winrt::check_bool(result != WAIT_FAILED);
        wokeAt_ = Clock::now();
        if (result == WAIT_TIMEOUT && timeoutMs) {
            const auto elapsed = elapsedUs(start, wokeAt_);
            auto& late = interval_.dxgi.maxWakeLateUs;
            late = std::max(late, std::max<std::int64_t>(0, elapsed - 1000LL * timeoutMs));
        }
    }

    std::optional<CaptureSourceFrame> acquire()
    {
        const bool releasing = frameHeld_;
        if (frameHeld_) {
            const auto start = Clock::now();
            if (releaseFence_) gpu_.wait(releaseFence_);
            const auto ready = Clock::now();
            frameHeld_ = false;
            winrt::check_hresult(duplication_->ReleaseFrame());
            interval_.releaseWait += ready - start;
            releasedAt_ = Clock::now();
            interval_.release += releasedAt_ - ready;
            releaseFence_ = 0;
            borrowed_ = false;
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        winrt::com_ptr<IDXGIResource> resource;
        // A blocking acquire can keep AMF from using this D3D11 device.
        const auto start = Clock::now();
        const auto hr = duplication_->AcquireNextFrame(0, &info, resource.put());
        const auto acquiredAt = Clock::now();
        LARGE_INTEGER acquiredTicks{};
        if (hr == S_OK && info.LastPresentTime.QuadPart) QueryPerformanceCounter(&acquiredTicks);
        interval_.acquire += acquiredAt - start;
        auto& timing = interval_.dxgi;
        if (releasing) timing.releaseToPollUs = elapsedUs(releasedAt_, start);
        if (lastPoll_ != Clock::time_point{}) {
            timing.pollGapUs = elapsedUs(lastPoll_, start);
            timing.maxPollGapUs = std::max(timing.maxPollGapUs, timing.pollGapUs);
        }
        lastPoll_ = start;
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            ++interval_.timeouts;
            return {};
        }
        winrt::check_hresult(hr);
        frameHeld_ = true;

        const auto present = info.LastPresentTime.QuadPart;
        timing.acquireCallUs = elapsedUs(start, acquiredAt);
        if (wokeAt_ != Clock::time_point{}) timing.wakeToPollUs = elapsedUs(wokeAt_, start);
        if (releasedAt_ != Clock::time_point{}) timing.releaseToAcquireUs = elapsedUs(releasedAt_, acquiredAt);
        // DXGI timestamps use QPC. Mouse-only updates do not advance desktop cadence.
        if (present) {
            if (acquiredTicks.QuadPart >= present) timing.presentAgeUs = ticksUs(acquiredTicks.QuadPart - present);
            if (lastPresent_ && present > lastPresent_) timing.presentGapUs = ticksUs(present - lastPresent_);
            lastPresent_ = present;
        }
        const auto timestamp = present ? present : info.LastMouseUpdateTime.QuadPart;
        sourceTime_.reset();
        accumulatedFrames_ = present ? info.AccumulatedFrames : 0;
        if (timestamp)
            sourceTime_ = std::chrono::microseconds(ticksUs(timestamp));
        const bool desktopChanged = present != 0;
        if (includeCursor_) updatePointer(info);
        if (!desktopChanged && (!desktop_ || !includeCursor_ || !info.LastMouseUpdateTime.QuadPart)) return {};
        auto cursor = pointer_;
        if (!pointerVisible_) cursor.mode = FusedCursorMode::none;
        return CaptureSourceFrame{desktopChanged ? resource.as<ID3D11Texture2D>() : desktop_, size_,
                                  std::move(cursor), acquiredAt};
    }

    // Called after DRS selects the output dimensions. Only owned pixels may outlive ReleaseFrame.
    winrt::com_ptr<ID3D11ShaderResourceView> prepareInput(CaptureSourceFrame& source, bool scaled,
        winrt::com_ptr<ID3D11Texture2D>& copyFrom, GpuFrameTiming& timing)
    {
        timing = std::exchange(interval_, GpuFrameTiming{.dxgi = setup_});
        if (source.texture.get() == desktop_.get()) {
            timing.input = DxgiInput::retained;
            return createBgraView(gpu_, *desktop_.get());
        }
        const bool native = !includeCursor_ && !manualResize_ && !scaled;
        if (native && !directUnavailable_) {
            D3D11_TEXTURE2D_DESC desc{};
            source.texture->GetDesc(&desc);
            if (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) {
                winrt::com_ptr<ID3D11ShaderResourceView> view;
                const auto hr = gpu_.device().CreateShaderResourceView(source.texture.get(), nullptr, view.put());
                if (SUCCEEDED(hr)) {
                    timing.input = DxgiInput::direct;
                    borrowed_ = true;
                    return view;
                }
                if (hr != E_INVALIDARG && hr != DXGI_ERROR_UNSUPPORTED) winrt::check_hresult(hr);
            }
            directUnavailable_ = true;
        }
        if (!desktop_) desktop_ = createBgraTexture(gpu_, size_);
        copyFrom = std::exchange(source.texture, desktop_);
        timing.input = native ? DxgiInput::unsupported : DxgiInput::copy;
        return createBgraView(gpu_, *desktop_.get());
    }

    void excludeCursor()
    {
        includeCursor_ = false;
        pointerVisible_ = false;
        pointer_ = {};
    }

    void releaseAfter(std::uint64_t fence) { releaseFence_ = fence; }

    std::optional<std::chrono::microseconds> sourceTime() const { return sourceTime_; }
    unsigned accumulatedFrames() const { return accumulatedFrames_; }
    bool hasRetainedFrame() const { return !borrowed_; }

private:
    static std::int64_t elapsedUs(Clock::time_point from, Clock::time_point to)
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(to - from).count();
    }

    std::int64_t ticksUs(std::int64_t ticks) const
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::duration<double>(double(ticks) / sourceClockFrequency_.QuadPart)).count();
    }

    void updatePointer(const DXGI_OUTDUPL_FRAME_INFO& info)
    {
        if (info.LastMouseUpdateTime.QuadPart) {
            pointerVisible_ = info.PointerPosition.Visible != FALSE;
            pointer_.x = info.PointerPosition.Position.x;
            pointer_.y = info.PointerPosition.Position.y;
        }
        if (!info.PointerShapeBufferSize) return;
        bytes_.resize(info.PointerShapeBufferSize);
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
        UINT written = 0;
        winrt::check_hresult(duplication_->GetFramePointerShape(static_cast<UINT>(bytes_.size()),
            bytes_.data(), &written, &shape));
        const bool mono = shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
        const auto height = mono ? shape.Height / 2 : shape.Height;
        const auto rowBytes = mono ? (shape.Width + 7) / 8 : std::uint64_t(shape.Width) * 4;
        if (!shape.Width || !height || shape.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION
            || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || shape.Pitch < rowBytes
            || std::uint64_t(shape.Pitch) * shape.Height > written || written > bytes_.size())
            throw std::runtime_error("DXGI supplied invalid pointer shape dimensions");
        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(shape.Width) * height);
        for (UINT y = 0; y < height; ++y) {
            const auto* row = bytes_.data() + std::size_t(y) * shape.Pitch;
            auto* dest = pixels.data() + std::size_t(y) * shape.Width;
            if (!mono) {
                std::memcpy(dest, row, static_cast<std::size_t>(shape.Width) * 4);
                continue;
            }
            const auto* xorRow = row + std::size_t(height) * shape.Pitch;
            for (UINT x = 0; x < shape.Width; ++x) {
                const auto bit = 0x80 >> (x % 8);
                dest[x] = ((row[x / 8] & bit) ? 0x00ff0000u : 0) | ((xorRow[x / 8] & bit) ? 0x0000ff00u : 0);
            }
        }
        const auto texture = createBgraTexture(gpu_, {static_cast<int>(shape.Width), static_cast<int>(height)}, pixels);
        pointer_.view = createBgraView(gpu_, *texture.get());
        pointer_.width = shape.Width;
        pointer_.height = height;
        pointer_.mode = mono ? FusedCursorMode::monochrome
            : shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR ? FusedCursorMode::maskedColor
            : FusedCursorMode::straightAlpha;
    }

    CaptureGpu& gpu_;
    LARGE_INTEGER sourceClockFrequency_{};
    DxgiFrameTiming setup_;
    Clock::time_point lastPoll_{}, wokeAt_{}, releasedAt_{};
    std::int64_t lastPresent_ = 0;
    std::optional<std::chrono::microseconds> sourceTime_;
    unsigned accumulatedFrames_ = 0;
    bool includeCursor_;
    bool manualResize_;
    bool directUnavailable_ = false;
    bool borrowed_ = false;
    std::uint64_t releaseFence_ = 0;
    GpuFrameTiming interval_;
    bool frameHeld_ = false;
    bool pointerVisible_ = false;
    DisplayResolution size_;
    winrt::com_ptr<IDXGIOutputDuplication> duplication_;
    winrt::com_ptr<ID3D11Texture2D> desktop_;
    FusedCursor pointer_;
    std::vector<unsigned char> bytes_;
};
}
