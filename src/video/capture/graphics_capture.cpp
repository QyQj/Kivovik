module;
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QSize>

module kivovik.video:graphics_capture;

import kivovik.video;
import :d3d11_encoder;
import :desktop_cursor;
import kivovik.desktop_geometry;
import :dirty_roi;
import :capture_apartment;
import std;

namespace kivovik {

struct DuplicationTarget {
    winrt::com_ptr<IDXGIAdapter1> adapter;
    winrt::com_ptr<IDXGIOutput1> output;
};

HMONITOR captureMonitor()
{
    const auto monitor = reinterpret_cast<HMONITOR>(desktopMonitor());
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info)) throw std::runtime_error("所选屏幕已不可用。");
    return monitor;
}

DuplicationTarget duplicationTarget(HMONITOR monitor)
{
    winrt::com_ptr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()))) return {};
    for (UINT a = 0;; ++a) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(a, adapter.put()))) return {};
        for (UINT o = 0;; ++o) {
            winrt::com_ptr<IDXGIOutput> output;
            if (FAILED(adapter->EnumOutputs(o, output.put()))) break;
            DXGI_OUTPUT_DESC description{};
            if (FAILED(output->GetDesc(&description)) || description.Monitor != monitor
                || !description.AttachedToDesktop) continue;
            // shortcut: WGC handles rotated screens until the DXGI path can rotate its source texture.
            if (description.Rotation != DXGI_MODE_ROTATION_IDENTITY) return {};
            return {std::move(adapter), output.try_as<IDXGIOutput1>()};
        }
    }
}

namespace {
constexpr int dxgiSourceGapMs(std::int64_t gapUs, std::int64_t pickupDelayUs, unsigned accumulatedFrames)
{
    if (accumulatedFrames != 1 || pickupDelayUs < 0 || pickupDelayUs >= 20'000
        || gapUs <= 0 || gapUs > std::int64_t(std::numeric_limits<int>::max()) * 1'000)
        return 0;
    return static_cast<int>((gapUs + 500) / 1'000);
}

static_assert(dxgiSourceGapMs(16'667, 80, 1) == 17);
static_assert(dxgiSourceGapMs(109'700, 80, 1) == 110 && dxgiSourceGapMs(109'700, 5'000, 1) == 110);
static_assert(dxgiSourceGapMs(109'700, 80, 2) == 0 && dxgiSourceGapMs(109'700, 25'000, 1) == 0);
}

class GraphicsDesktop {
public:
    explicit GraphicsDesktop(VideoSettings settings)
    {
        const auto monitor = captureMonitor();
        const auto target = captureTarget(settings.capture, monitor);
        winrt::check_hresult(D3D11CreateDevice(target.adapter.get(),
            target.adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
        context.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
        QueryPerformanceFrequency(&qpcFrequency);
        startCapture(settings, monitor, target);
    }

    ~GraphicsDesktop() { closeCapture(); }

    bool restartCapture(VideoSettings settings)
    {
        if (FAILED(device->GetDeviceRemovedReason())) return false;
        const auto monitor = captureMonitor();
        const auto target = captureTarget(settings.capture, monitor);
        if (target.adapter) {
            winrt::com_ptr<IDXGIAdapter> current;
            winrt::check_hresult(device.as<IDXGIDevice>()->GetAdapter(current.put()));
            DXGI_ADAPTER_DESC currentDesc{};
            DXGI_ADAPTER_DESC1 targetDesc{};
            winrt::check_hresult(current->GetDesc(&currentDesc));
            winrt::check_hresult(target.adapter->GetDesc1(&targetDesc));
            if (currentDesc.AdapterLuid.HighPart != targetDesc.AdapterLuid.HighPart
                || currentDesc.AdapterLuid.LowPart != targetDesc.AdapterLuid.LowPart) return false;
        }

        closeCapture();
        output = {};
        startCapture(settings, monitor, target);
        return true;
    }

    QSize size() const { return output; }
    std::span<const VideoRectangle> roiChanges() const
    {
        return changes ? std::span<const VideoRectangle>(changes->rectangles) : std::span<const VideoRectangle>{};
    }
    const DirtyRegionStats& roiStats() const { return changes->stats; }
    void setRoi(bool enabled)
    {
        if (enabled && !changes && !output.isEmpty()) changes.emplace(*device.get(), output.width(), output.height());
        if (!enabled) changes.reset();
        mapRoi = enabled;
    }
    bool canHideCursor() const
    {
        return duplication || session.try_as<winrt::Windows::Graphics::Capture::IGraphicsCaptureSession2>();
    }
    ID3D11Device& captureDeviceNative() const { return *device.get(); }
    const EncoderSurfaces& textures() const { return latest; }
    void releasePreprocessingSource() { preprocessingSource = nullptr; }

    bool capture(bool mayWait, bool hardwareInput, std::optional<CapturePickup>& pickup)
    {
        if (duplication) return captureDxgi(mayWait, hardwareInput, pickup);
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::milliseconds(50);
        winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame frame{nullptr};
        bool waited = false;
        for (;;) {
            // Reset before looking in the pool so an arrival between the check and the wait stays signaled.
            winrt::check_bool(ResetEvent(signal->event.get()));
            frame = pool.TryGetNextFrame();
            if (frame) break;
            const auto waitStart = Clock::now();
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - waitStart).count();
            if (!mayWait || remaining <= 0) return false;
            waited = true;
            const auto result = WaitForSingleObject(signal->event.get(), static_cast<DWORD>(remaining));
            if (result == WAIT_TIMEOUT) {
                frameWait += deadline - waitStart;
                return false;
            }
            winrt::check_bool(result == WAIT_OBJECT_0);
            frameWait += std::max(Clock::duration{}, signal->notified.load() - waitStart);
        }
        bool replacedOlder = false;
        for (int queued = 1; queued < captureBufferCount; ++queued) {
            auto newer = pool.TryGetNextFrame();
            if (!newer) break;
            frame = std::move(newer);
            replacedOlder = true;
        }
        const auto notified = signal->notified.load();
        LARGE_INTEGER counter;
        QueryPerformanceCounter(&counter);
        const auto pickedAt = Clock::now();
        const auto sourceUs = std::chrono::duration_cast<std::chrono::microseconds>(frame.SystemRelativeTime()).count();
        pickup = CapturePickup{pickedAt, sourceUs, counterUs(counter.QuadPart) - sourceUs, waited, replacedOlder, notified};
        const auto previousSource = std::exchange(previousSourceUs, sourceUs);
        const auto sourceGap = sourceUs - previousSource;
        const auto waitedUs = std::chrono::duration_cast<std::chrono::microseconds>(std::exchange(frameWait, {})).count();
        const bool normalUpdate = sourceGap > 0 && sourceGap < 89'500;
        const bool waitedForSource = waited && pickedAt - notified < std::chrono::milliseconds(2)
            && sourceGap >= 90'000 && sourceGap <= std::int64_t(std::numeric_limits<int>::max()) * 1000 && waitedUs >= sourceGap * 3 / 4;
        if (previousSource && !replacedOlder && (normalUpdate || waitedForSource))
            pickup->sourceGapMs = static_cast<int>((sourceGap + 500) / 1000);
        const auto size = frame.ContentSize();
        if (size.Width != source.Width || size.Height != source.Height) {
            source = size;
            output = {};
            frame.Close();
            pool.Recreate(captureDevice, pixelFormat, captureBufferCount, source);
            return false;
        }
        const auto surface = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
        return convertFrame(*texture.get(), hardwareInput, std::move(frame));
    }

    std::span<const std::byte> readNv12()
    {
        const QSize size = output;
        if (!staging || readbackSize != size) {
            staging = nullptr;
            D3D11_TEXTURE2D_DESC description{};
            latest[0]->GetDesc(&description);
            description.BindFlags = 0;
            description.Usage = D3D11_USAGE_STAGING;
            description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            winrt::check_hresult(device->CreateTexture2D(&description, nullptr, staging.put()));
            pixels.resize(static_cast<std::size_t>(size.width()) * size.height() * 3 / 2);
            readbackSize = size;
        }
        context->CopyResource(staging.get(), latest[0].get());

        D3D11_MAPPED_SUBRESOURCE mapped{};
        winrt::check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
        const auto unmap = qScopeGuard([&] { context->Unmap(staging.get(), 0); });
        const auto* from = static_cast<const std::byte*>(mapped.pData);
        auto* to = pixels.data();
        for (int row = 0; row < size.height() * 3 / 2; ++row) {
            std::copy_n(from, size.width(), to);
            from += mapped.RowPitch;
            to += size.width();
        }
        return pixels;
    }

private:
    static constexpr auto pixelFormat = winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    int frameRate = 0;
    bool chroma444 = false;
    bool native444 = false;
    bool includeCursor = true;
    bool mapRoi = false;
    static constexpr int captureBufferCount = 2;
    std::optional<DirtyRoi> changes;
    bool identicalDesktop = false;
    bool separateCursor = false;
    bool dxgiFrameHeld = false;
    LARGE_INTEGER qpcFrequency{};
    std::int64_t previousSourceUs = 0;
    std::chrono::steady_clock::duration frameWait{};
    struct FrameSignal {
        winrt::handle event;
        std::atomic<std::chrono::steady_clock::time_point> notified{};
    };
    std::shared_ptr<FrameSignal> signal;
    CaptureApartment apartment;
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<IDXGIOutputDuplication> duplication;
    winrt::com_ptr<ID3D11Texture2D> desktopTexture;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice captureDevice{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame preprocessingSource{nullptr};
    winrt::Windows::Graphics::SizeInt32 source{};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::FrameArrived_revoker arrival;
    QSize output;
    std::optional<Nv12Preprocessor> nv12Preprocessor;
    struct ConversionSurface {
        EncoderSurfaces textures;
        Nv12SurfaceViews nv12;
    };
    // Four submitted frames, the latest desktop image and one free conversion target.
    std::array<ConversionSurface, 6> surfaces;
    EncoderSurfaces latest;
    std::optional<Chroma444Packer> packer;
    QSize readbackSize;
    winrt::com_ptr<ID3D11Texture2D> staging;
    std::vector<std::byte> pixels;

    static DuplicationTarget captureTarget(CaptureBackend backend, HMONITOR monitor)
    {
        if (backend == CaptureBackend::wgc) return {};
        auto target = duplicationTarget(monitor);
        if (!target.output) throw winrt::hresult_error(DXGI_ERROR_UNSUPPORTED);
        return target;
    }

    void closeCapture() noexcept
    {
        const auto close = [](auto& resource) {
            // Closing an invalid capture object must not throw during desktop recovery.
            if (const auto closable = resource.template try_as<ABI::Windows::Foundation::IClosable>())
                closable->Close();
            resource = nullptr;
        };
        arrival.revoke();
        close(session);
        close(preprocessingSource);
        close(pool);
        releaseDxgiFrame();
        duplication = nullptr;
        desktopTexture = nullptr;
        captureDevice = nullptr;
        signal.reset();
    }

    void startCapture(VideoSettings settings, HMONITOR monitor, const DuplicationTarget& target)
    {
        frameRate = settings.frameRate;
        chroma444 = settings.chroma444;
        native444 = settings.native444;
        includeCursor = !settings.localCursor;
        previousSourceUs = 0;
        frameWait = {};
        separateCursor = false;
        changes.reset();
        setRoi(settings.roiEnabled);
        if (target.output) startDxgi(*target.output.get());
        else startWgc(monitor);
    }

    void startWgc(HMONITOR monitor)
    {
        using namespace winrt::Windows::Graphics::Capture;
        if (!GraphicsCaptureSession::IsSupported()) throw winrt::hresult_error(E_NOTIMPL);
        const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(factory->CreateForMonitor(monitor, winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)));

        const auto dxgiDevice = device.as<IDXGIDevice>();
        winrt::com_ptr<::IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), inspectable.put()));
        captureDevice = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
        source = item.Size();
        pool = Direct3D11CaptureFramePool::CreateFreeThreaded(captureDevice, pixelFormat, captureBufferCount, source);
        session = pool.CreateCaptureSession(item);
#ifdef NTDDI_WIN11_GE
        if (const auto timing = session.try_as<IGraphicsCaptureSession5>()) {
            // Windows rounds capture intervals to display refreshes. The session paces the output.
            try {
                timing.MinUpdateInterval(std::chrono::microseconds(500'000 / frameRate));
            } catch (const winrt::hresult_error& error) {
                qWarning("Using the default desktop capture interval: %ls", error.message().c_str());
            }
        }
#endif
        if (!includeCursor) session.IsCursorCaptureEnabled(false);
        signal = std::make_shared<FrameSignal>();
        signal->event.attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        winrt::check_bool(static_cast<bool>(signal->event));
        arrival = pool.FrameArrived(winrt::auto_revoke, [signal = signal](auto&&, auto&&) noexcept {
            signal->notified.store(std::chrono::steady_clock::now());
            SetEvent(signal->event.get());
        });
        session.StartCapture();
        CaptureApartment::keepWgcRuntimeLoaded();
    }

    void startDxgi(IDXGIOutput1& display)
    {
        winrt::check_hresult(display.DuplicateOutput(device.get(), duplication.put()));
        DXGI_OUTDUPL_DESC description{};
        duplication->GetDesc(&description);
        source = {static_cast<int>(description.ModeDesc.Width), static_cast<int>(description.ModeDesc.Height)};
        if (!validVideoSize(source.Width, source.Height))
            throw std::runtime_error("The selected display size is outside the supported video dimensions");

        // Own the BGRA surface after ReleaseFrame and let both existing conversion paths read it.
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = description.ModeDesc.Width;
        texture.Height = description.ModeDesc.Height;
        texture.MipLevels = texture.ArraySize = 1;
        texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        texture.SampleDesc.Count = 1;
        texture.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (includeCursor) texture.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
        winrt::check_hresult(device->CreateTexture2D(&texture, nullptr, desktopTexture.put()));
    }

    HRESULT releaseDxgiFrame() noexcept
    {
        return std::exchange(dxgiFrameHeld, false) ? duplication->ReleaseFrame() : S_OK;
    }

    std::int64_t counterUs(std::int64_t value) const
    {
        const auto frequency = qpcFrequency.QuadPart;
        return value / frequency * 1'000'000 + value % frequency * 1'000'000 / frequency;
    }

    bool captureDxgi(bool mayWait, bool hardwareInput, std::optional<CapturePickup>& pickup)
    {
        // DXGI can track updates without copying them while we still hold the previous frame.
        winrt::check_hresult(releaseDxgiFrame());
        DXGI_OUTDUPL_FRAME_INFO info{};
        winrt::com_ptr<IDXGIResource> resource;
        auto result = duplication->AcquireNextFrame(0, &info, resource.put());
        const bool waited = result == DXGI_ERROR_WAIT_TIMEOUT && mayWait;
        if (waited) result = duplication->AcquireNextFrame(50, &info, resource.put());
        if (result == DXGI_ERROR_WAIT_TIMEOUT) return false;
        winrt::check_hresult(result);
        dxgiFrameHeld = true;

        // DXGI reports a separate cursor only when it is outside the acquired desktop image.
        if (info.LastMouseUpdateTime.QuadPart) separateCursor = info.PointerPosition.Visible != FALSE;
        // A pointer-only update may arrive before DXGI has supplied any desktop pixels.
        const auto desktopTime = info.LastPresentTime.QuadPart;
        if (!desktopTime && (output.isEmpty() || !includeCursor)) return false;
        LARGE_INTEGER counter;
        QueryPerformanceCounter(&counter);
        const auto sourceUs = counterUs(desktopTime ? desktopTime : info.LastMouseUpdateTime.QuadPart);
        pickup = CapturePickup{std::chrono::steady_clock::now(), sourceUs, counterUs(counter.QuadPart) - sourceUs,
                               waited, info.AccumulatedFrames > 1, {}, 0, desktopTime ? info.AccumulatedFrames : 0};

        context->CopyResource(desktopTexture.get(), resource.as<ID3D11Texture2D>().get());
        if (includeCursor && separateCursor) {
            const auto surface = desktopTexture.as<IDXGISurface1>();
            HDC dc;
            winrt::check_hresult(surface->GetDC(FALSE, &dc));
            if (const auto layout = desktopGeometry(); layout && layout->shared.width() == source.Width
                && layout->shared.height() == source.Height)
                drawDesktopCursor(dc, layout->shared, {source.Width, source.Height});
            winrt::check_hresult(surface->ReleaseDC(nullptr));
        }
        const bool converted = convertFrame(*desktopTexture.get(), hardwareInput);
        if (desktopTime) {
            if (converted && previousSourceUs)
                pickup->sourceGapMs = dxgiSourceGapMs(sourceUs - previousSourceUs, pickup->sourceDeltaUs, info.AccumulatedFrames);
            if (converted) previousSourceUs = sourceUs;
            else if (!identicalDesktop || info.AccumulatedFrames > 1) previousSourceUs = 0;
        }
        return converted;
    }

    bool convertFrame(ID3D11Texture2D& texture, bool hardwareInput,
                      winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame frame = nullptr)
    {
        const bool previousWasIdentical = std::exchange(identicalDesktop, false);
        if (output.isEmpty()) configureProcessor();
        const auto next = std::find_if(surfaces.begin(), surfaces.end(), [&](const auto& slot) {
            if (!slot.textures[0]) return true;
            if (slot.textures[0] == latest[0]) return !hardwareInput && slot.textures[0].use_count() == 2;
            return slot.textures[0].use_count() == 1 && (!slot.textures[1] || slot.textures[1].use_count() == 1);
        });
        if (next == surfaces.end()) return false;
        const auto prepareSurface = [&] {
            if (!next->textures[0]) allocateSurface(*next);
            bool retainSource = false;
            if (native444) context->CopyResource(next->textures[0].get(), &texture);
            else if (chroma444) packer->pack(texture, next->textures);
            else retainSource = nv12Preprocessor->prepare(texture, next->nv12);
            if (frame && retainSource) preprocessingSource = std::move(frame);
        };

        // Submit both GPU passes before waiting for the mask during high-rate motion.
        const bool prepareBeforeReadback = changes && frameRate >= 90 && !previousWasIdentical;
        if (changes) {
            changes->submit(texture);
            if (prepareBeforeReadback) prepareSurface();
            changes->finish();
            if (changes->rectangles.empty() && latest[0]) {
                identicalDesktop = true;
                return false;
            }
        }

        if (!prepareBeforeReadback) prepareSurface();
        latest = next->textures;
        return true;
    }

    void configureProcessor()
    {
        if (!validVideoSize(source.Width, source.Height))
            throw std::runtime_error("The selected display size is outside the supported video dimensions");
        output = {source.Width, source.Height};
        surfaces = {};
        latest = {};
        staging = nullptr;
        if (mapRoi) changes.emplace(*device.get(), output.width(), output.height());
        if (chroma444 && !native444 && !packer) packer.emplace(*device.get());
        if (!chroma444) nv12Preprocessor.emplace(*device.get(), output.width(), output.height(), frameRate);
    }

    void allocateSurface(ConversionSurface& surface)
    {
        if (!chroma444) {
            surface.textures[0] = nv12Preprocessor->createSurface(surface.nv12);
            return;
        }

        D3D11_TEXTURE2D_DESC texture{};
        if (native444) {
            texture.Width = output.width();
            texture.Height = output.height();
            texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
            texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            winrt::com_ptr<ID3D11Texture2D> bgra;
            winrt::check_hresult(device->CreateTexture2D(&texture, nullptr, bgra.put()));
            surface.textures[0] = EncoderSurface(bgra.detach(), [](ID3D11Texture2D* value) { value->Release(); });
            return;
        }
        texture.Width = chroma444Dimension(output.width());
        texture.Height = chroma444Dimension(output.height());
        texture.MipLevels = texture.ArraySize = 1;
        texture.Format = DXGI_FORMAT_NV12;
        texture.SampleDesc.Count = 1;
        texture.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        for (auto& target : surface.textures) {
            winrt::com_ptr<ID3D11Texture2D> nv12;
            winrt::check_hresult(device->CreateTexture2D(&texture, nullptr, nv12.put()));
            target = EncoderSurface(nv12.detach(), [](ID3D11Texture2D* value) { value->Release(); });
        }
    }
};
}
