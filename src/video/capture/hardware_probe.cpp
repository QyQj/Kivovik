module;
#include <windows.h>
#include <d3d11_4.h>
#include <winrt/base.h>
#include <QCoreApplication>
#include <QLoggingCategory>

module kivovik.video:hardware_probe;

import kivovik.video;
import :graphics_capture;
import :encoder_cache;
import :d3d11_encoder;
import :ffmpeg_encoder;
import std;

namespace kivovik {
namespace {
// A stage may return its own flags only. An abnormal exit never contributes capabilities.
constexpr DWORD stageOk = 0x100;
constexpr DWORD dxgiFlag = 1, cursorFlag = 2, pairedFlag = 4, nativeFlag = 8, compatibilityFlag = 16;
constexpr DWORD firstFramePending = 32, supportedFlag = 1;

DWORD checkStage(std::string_view stage)
{
    if (stage == "capture") {
        GraphicsDesktop graphics(VideoSettings{});
        auto& device = graphics.captureDeviceNative();
        const auto path = hardwarePath(adapterVendor(device));
        const auto target = duplicationTarget(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY));
        std::optional<CapturePickup> pickup = std::nullopt;
        // A still desktop need not deliver a picture just to test the encoders.
        constexpr bool mayWait = true, hardwareInput = true;
        const bool ready = graphics.capture(mayWait, hardwareInput, pickup);
        return stageOk | (ready ? 0 : firstFramePending) | (target.output ? dxgiFlag : 0)
            | (graphics.canHideCursor() ? cursorFlag : 0) | (canWriteNv12Planes(device) ? pairedFlag : 0)
            | (path == HardwarePath::nativeGpu ? nativeFlag : 0)
            | (path == HardwarePath::compatibility ? compatibilityFlag : 0);
    }

    winrt::com_ptr<ID3D11Device> device;
    winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
        D3D11_SDK_VERSION, device.put(), nullptr, nullptr));
    device.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
    return stageOk | (probeEncoderFeature(*device.get(), stage) ? supportedFlag : 0);
}

std::optional<DWORD> runStage(std::string_view stage, DWORD timeoutMs, DWORD flags, std::string& error,
                              unsigned timeoutRetries = 0)
{
    const auto executable = QCoreApplication::applicationFilePath().toStdWString();
    auto command = L"\"" + executable + L"\" --probe-video-hardware " + std::wstring(stage.begin(), stage.end());
    STARTUPINFOW startup = {sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child = {};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &child)) {
        error = std::format("{} check could not start (Windows error {})", stage, GetLastError());
        return {};
    }
    const winrt::handle process{child.hProcess};
    CloseHandle(child.hThread);
    const DWORD wait = WaitForSingleObject(process.get(), timeoutMs);
    DWORD result = 0;
    if (wait == WAIT_OBJECT_0) {
        if (GetExitCodeProcess(process.get(), &result) && (result & ~flags) == stageOk) return result & flags;
        error = std::format("{} check exited with 0x{:08X}", stage, result);
    } else {
        // Driver teardown can outlive the child. Never wait for teardown on the capture thread.
        TerminateProcess(process.get(), 1);
        if (wait == WAIT_TIMEOUT && timeoutRetries)
            return runStage(stage, timeoutMs, flags, error, timeoutRetries - 1);
        error = wait == WAIT_TIMEOUT ? std::format("{} unknown after {} ms", stage, timeoutMs)
                                     : std::format("{} check wait failed", stage);
    }
    return {};
}
}

int probeVideoStage(std::string_view stage)
{
    try {
        return int(checkStage(stage));
    } catch (const winrt::hresult_error& error) {
        qWarning("D3D11 startup: %s", winrt::to_string(error.message()).c_str());
    } catch (const std::exception& error) {
        qWarning("Hardware startup: %s", error.what());
    }
    return 1;
}

bool checkEncoders(VideoCapabilities& caps, HardwarePath path, std::stop_token stop)
{
    bool complete = true;
    const auto supported = [&](std::string_view stage, DWORD timeoutMs) {
        if (stop.stop_requested()) return false;
        std::string reason;
        const auto result = runStage(stage, timeoutMs, supportedFlag, reason);
        if (!result) {
            complete = false;
            qWarning("%s", reason.c_str());
        }
        return result.value_or(0) == supportedFlag;
    };
    if (supported("h264", 1200)) caps.hardwareCodecs |= codecBit(VideoCodec::h264);
    if (supported("hevc", 900)) caps.hardwareCodecs |= codecBit(VideoCodec::hevc);
    if (supported("av1", 900)) caps.hardwareCodecs |= codecBit(VideoCodec::av1);
    if (path == HardwarePath::nativeGpu && (caps.hardwareCodecs & codecBit(VideoCodec::hevc)))
        caps.nativeHevc444 = supported("hevc444", 900);
    if (path == HardwarePath::amf && (caps.hardwareCodecs & codecBit(VideoCodec::h264)))
        caps.canUseH264Roi = supported("roi", 900);
    if (path == HardwarePath::amf && (caps.hardwareCodecs & codecBit(VideoCodec::hevc)))
        caps.canUseHevcRoi = supported("hevc-roi", 900);
    return complete && !stop.stop_requested();
}

std::jthread prepareVideoEncoders(const std::wstring& directory)
{
    encoderCache().configure(directory);
    return std::jthread([](std::stop_token stop) {
        VideoCapabilities caps;
        encoderCache().resolve(caps, std::nullopt, checkEncoders, stop);
    });
}

static std::uint64_t adapterId(HardwarePath expected)
{
    winrt::com_ptr<IDXGIFactory1> factory;
    winrt::com_ptr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()))
        || FAILED(factory->EnumAdapters1(0, adapter.put())) || FAILED(adapter->GetDesc1(&desc))
        || hardwarePath(desc.VendorId) != expected) return 0;
    return std::bit_cast<std::uint64_t>(desc.AdapterLuid);
}

bool probeVideoHardware(VideoCapabilities& caps, HardwarePath& path, std::string& error, SessionEncoders* known)
{
    const auto capture = runStage("capture", 1500,
        dxgiFlag | cursorFlag | pairedFlag | nativeFlag | compatibilityFlag | firstFramePending, error, 1);
    if (!capture) return false;
    path = *capture & nativeFlag ? HardwarePath::nativeGpu
        : *capture & compatibilityFlag ? HardwarePath::compatibility : HardwarePath::amf;
    caps.canUseDxgi = *capture & dxgiFlag;
    caps.canRenderLocalCursor = *capture & cursorFlag;
    if (*capture & firstFramePending) qInfo("WGC initialized, first frame still pending");

    const auto adapter = known ? adapterId(path) : 0;
    if (adapter && known->adapter == adapter && !(known->codecs & ~allVideoCodecs)) {
        caps.hardwareCodecs = known->codecs;
        caps.nativeHevc444 = path == HardwarePath::nativeGpu && known->nativeHevc444
            && (caps.hardwareCodecs & codecBit(VideoCodec::hevc));
        caps.canUseH264Roi = path == HardwarePath::amf && known->h264Roi;
        caps.canUseHevcRoi = path == HardwarePath::amf && known->hevcRoi;
    } else {
        encoderCache().resolve(caps, path, checkEncoders);
        if (known) *known = {adapter, caps.hardwareCodecs, caps.nativeHevc444, caps.canUseH264Roi, caps.canUseHevcRoi};
    }
    if (*capture & pairedFlag) caps.paired444Codecs = caps.hardwareCodecs;
    return true;
}
}
