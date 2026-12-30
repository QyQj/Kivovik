module;
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <ffnvcodec/nvEncodeAPI.h>
#include <QScopeGuard>

module kivovik.video;
import :encoder_backend;
import :frame_payload;
import std;

namespace kivovik {
namespace {
void checkNv(NVENCSTATUS status, const char* operation)
{
    if (status != NV_ENC_SUCCESS)
        throw std::runtime_error(std::format("NVENC {} failed ({})", operation, int(status)));
}

const NV_ENCODE_API_FUNCTION_LIST& nvencApi()
{
    static const auto api = [] {
        // The table remains valid while the driver DLL stays loaded.
        const auto dll = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) throw std::runtime_error("NVIDIA encoder driver unavailable");
        auto cleanup = qScopeGuard([&] { FreeLibrary(dll); });
        const auto create = reinterpret_cast<decltype(&NvEncodeAPICreateInstance)>(
            GetProcAddress(dll, "NvEncodeAPICreateInstance"));
        if (!create) throw std::runtime_error("Missing NvEncodeAPICreateInstance");
        NV_ENCODE_API_FUNCTION_LIST table{NV_ENCODE_API_FUNCTION_LIST_VER};
        checkNv(create(&table), "load API");
        cleanup.dismiss();
        return table;
    }();
    return api;
}

void signalBt709(NV_ENC_CONFIG_H264_VUI_PARAMETERS& vui)
{
    vui.videoSignalTypePresentFlag = 1;
    vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
    vui.videoFullRangeFlag = 0;
    vui.colourDescriptionPresentFlag = 1;
    vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
    vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
}

class NvencEncoder final : public VideoEncoderBackend {
public:
    explicit NvencEncoder(const EncoderConfig& config) : config_(config)
    {
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
        open.device = config.nativeD3d11Device;
        open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        open.apiVersion = NVENCAPI_VERSION;
        checkNv(api_.nvEncOpenEncodeSessionEx(&open, &session_), "open D3D11 session");
        auto cleanup = qScopeGuard([&] { close(); });
        init_.encodeGUID = config.codec == VideoCodec::h264 ? NV_ENC_CODEC_H264_GUID
            : config.codec == VideoCodec::hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_AV1_GUID;
        init_.presetGUID = config.codec == VideoCodec::h264 && config.pairedChroma
            ? NV_ENC_PRESET_P1_GUID : NV_ENC_PRESET_P3_GUID;
        init_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init_.encodeWidth = init_.darWidth = init_.maxEncodeWidth = config.width;
        init_.encodeHeight = init_.darHeight = init_.maxEncodeHeight = config.height;
        init_.frameRateNum = config.pictureRate();
        init_.frameRateDen = init_.enablePTD = 1;
        init_.encodeConfig = &settings_;
        NV_ENC_PRESET_CONFIG preset{NV_ENC_PRESET_CONFIG_VER};
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        checkNv(api_.nvEncGetEncodePresetConfigEx(session_, init_.encodeGUID, init_.presetGUID,
            init_.tuningInfo, &preset), "query low-delay preset");
        settings_ = preset.presetCfg;
        configureCodec();
        setRate(settings_.rcParams, config.bitrateBps);
        if (config.regionalWeights && config.regionalChroma && config.codec != VideoCodec::av1) {
            settings_.rcParams.qpMapMode = NV_ENC_QP_MAP_DELTA;
        }
        auto status = api_.nvEncInitializeEncoder(session_, &init_);
        if (settings_.rcParams.qpMapMode == NV_ENC_QP_MAP_DELTA &&
            (status == NV_ENC_ERR_INVALID_PARAM || status == NV_ENC_ERR_UNSUPPORTED_PARAM)) {
            settings_.rcParams.qpMapMode = NV_ENC_QP_MAP_DISABLED;
            status = api_.nvEncInitializeEncoder(session_, &init_);
        }
        checkNv(status, "initialize");
        NV_ENC_CREATE_BITSTREAM_BUFFER bitstream{NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
        checkNv(api_.nvEncCreateBitstreamBuffer(session_, &bitstream), "create output");
        output_ = bitstream.bitstreamBuffer;
        cleanup.dismiss();
    }

    ~NvencEncoder() override { close(); }

    EncoderBackendCaps caps() const noexcept override
    {
        return {.inputMemory = config_.native444 ? EncoderInputMemory::GpuD3d11Rgb : EncoderInputMemory::GpuD3d11Nv12,
            .roiBlockSize = static_cast<std::uint16_t>(settings_.rcParams.qpMapMode == NV_ENC_QP_MAP_DELTA
                ? (config_.codec == VideoCodec::hevc ? 32 : 16) : 0),
            .supportsLiveBitrate = true, .reportsFrameQp = config_.codec != VideoCodec::av1};
    }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> destination) override
    {
        auto* texture = static_cast<ID3D11Texture2D*>(config_.native444
            ? input.gpuD3d11RgbTexture : input.gpuD3d11Nv12Texture);
        if (!texture || destination.empty()) return {};
        const auto start = std::chrono::steady_clock::now();
        if (params.targetBitrateBps && params.targetBitrateBps != config_.bitrateBps)
            updateRate(params.targetBitrateBps);
        NV_ENC_MAP_INPUT_RESOURCE map{NV_ENC_MAP_INPUT_RESOURCE_VER};
        map.registeredResource = registerTexture(*texture);
        checkNv(api_.nvEncMapInputResource(session_, &map), "map input");
        const auto unmap = qScopeGuard([&] { api_.nvEncUnmapInputResource(session_, map.mappedResource); });
        NV_ENC_PIC_PARAMS picture{NV_ENC_PIC_PARAMS_VER};
        picture.inputWidth = init_.encodeWidth;
        picture.inputHeight = init_.encodeHeight;
        picture.inputTimeStamp = sequence_;
        picture.inputDuration = 1;
        picture.inputBuffer = map.mappedResource;
        picture.bufferFmt = map.mappedBufferFmt;
        picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        picture.outputBitstream = output_;
        const bool force = !sequence_ || params.refMode == ReferenceMode::ForceKeyFrame;
        if (force) picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        const unsigned cell = caps().roiBlockSize;
        if (!force && cell && !params.roiBlocks.empty()
            && params.roiBlocks.size() == std::size_t((init_.encodeWidth + cell - 1) / cell)
                * ((init_.encodeHeight + cell - 1) / cell)) {
            qpOffsets_.resize(params.roiBlocks.size());
            std::ranges::transform(params.roiBlocks, qpOffsets_.begin(), [](RoiBlockClass block) -> std::int8_t {
                return block == RoiBlockClass::StaticRefine ? -6 : 0;
            });
            picture.qpDeltaMap = qpOffsets_.data();
            picture.qpDeltaMapSize = static_cast<std::uint32_t>(qpOffsets_.size());
        }
        checkNv(api_.nvEncEncodePicture(session_, &picture), "encode picture");

        NV_ENC_LOCK_BITSTREAM lock{NV_ENC_LOCK_BITSTREAM_VER};
        lock.outputBitstream = output_;
        checkNv(api_.nvEncLockBitstream(session_, &lock), "lock output");
        const auto unlock = qScopeGuard([&] { api_.nvEncUnlockBitstream(session_, output_); });
        if (lock.outputTimeStamp != sequence_ || !lock.bitstreamBufferPtr || !lock.bitstreamSizeInBytes
            || lock.bitstreamSizeInBytes > destination.size()) throw std::runtime_error("Invalid NVENC access unit");
        ++sequence_;
        const auto data = std::span(static_cast<const std::byte*>(lock.bitstreamBufferPtr), lock.bitstreamSizeInBytes);
        const bool key = independentPicture(config_.codec, data);
        if (force && !key) throw std::runtime_error("NVENC did not return an independent picture");
        std::memcpy(destination.data(), data.data(), data.size());
        const auto elapsed = std::chrono::steady_clock::now() - start;
        return EncodeFrameResult{.payloadBytes = data.size(), .isKeyFrame = key, .isHardware = true,
            .avgQp = static_cast<std::uint8_t>(lock.frameAvgQP),
            .encodeTimeUs = static_cast<unsigned>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()),
            .appliedBitrateBps = config_.bitrateBps, .roiAttached = picture.qpDeltaMap != nullptr,
            .qpReported = config_.codec != VideoCodec::av1 && lock.frameAvgQP <= 51};
    }

private:
    void configureCodec()
    {
        settings_.gopLength = NVENC_INFINITE_GOPLENGTH;
        settings_.frameIntervalP = 1;
        settings_.rcParams.enableLookahead = 0;
        settings_.rcParams.lookaheadDepth = 0;
        settings_.rcParams.zeroReorderDelay = 1;
        if (config_.codec == VideoCodec::h264) {
            settings_.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
            auto& avc = settings_.encodeCodecConfig.h264Config;
            avc.idrPeriod = settings_.gopLength;
            avc.repeatSPSPPS = 1;
            avc.chromaFormatIDC = 1;
            signalBt709(avc.h264VUIParameters);
        } else if (config_.codec == VideoCodec::hevc) {
            settings_.profileGUID = config_.native444 ? NV_ENC_HEVC_PROFILE_FREXT_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
            auto& hevc = settings_.encodeCodecConfig.hevcConfig;
            hevc.idrPeriod = settings_.gopLength;
            hevc.repeatSPSPPS = 1;
            hevc.chromaFormatIDC = config_.native444 ? 3 : 1;
            signalBt709(hevc.hevcVUIParameters);
        } else {
            settings_.profileGUID = NV_ENC_AV1_PROFILE_MAIN_GUID;
            auto& av1 = settings_.encodeCodecConfig.av1Config;
            av1.idrPeriod = settings_.gopLength;
            av1.repeatSeqHdr = 1;
            av1.chromaFormatIDC = 1;
            av1.colorPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
            av1.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
            av1.matrixCoefficients = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        }
    }

    void setRate(NV_ENC_RC_PARAMS& rc, unsigned bps) const
    {
        if (bps < minEncoderBitrate || bps > maxVideoBitrate) throw std::runtime_error("Invalid NVENC rate");
        rc.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        rc.averageBitRate = rc.maxBitRate = bps;
        rc.vbvBufferSize = config_.vbvBufferBits ? config_.vbvBufferBits : std::max(3 * bps / init_.frameRateNum, bps / 16);
        rc.vbvInitialDelay = rc.vbvBufferSize;
    }

    void updateRate(unsigned bps)
    {
        auto next = settings_;
        setRate(next.rcParams, bps);
        NV_ENC_RECONFIGURE_PARAMS update{NV_ENC_RECONFIGURE_PARAMS_VER};
        update.reInitEncodeParams = init_;
        update.reInitEncodeParams.encodeConfig = &next;
        // Rate changes keep reference pictures, including the main picture of a pair.
        checkNv(api_.nvEncReconfigureEncoder(session_, &update), "change bitrate");
        settings_ = next;
        config_.bitrateBps = bps;
    }

    NV_ENC_REGISTERED_PTR registerTexture(ID3D11Texture2D& texture)
    {
        if (const auto it = inputs_.find(&texture); it != inputs_.end()) return it->second.second;
        D3D11_TEXTURE2D_DESC desc{};
        texture.GetDesc(&desc);
        if (desc.Width != init_.encodeWidth || desc.Height != init_.encodeHeight
            || (config_.native444 ? desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM
                                      : desc.Format != DXGI_FORMAT_NV12))
            throw std::runtime_error("NVENC texture format or size mismatch");
        NV_ENC_REGISTER_RESOURCE resource{NV_ENC_REGISTER_RESOURCE_VER};
        resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        resource.resourceToRegister = &texture;
        resource.width = desc.Width;
        resource.height = desc.Height;
        resource.bufferFormat = desc.Format == DXGI_FORMAT_NV12 ? NV_ENC_BUFFER_FORMAT_NV12
            : desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? NV_ENC_BUFFER_FORMAT_ARGB : NV_ENC_BUFFER_FORMAT_ABGR;
        resource.bufferUsage = NV_ENC_INPUT_IMAGE;
        // The capture pool can be replaced even when the encoded dimensions stay unchanged.
        if (inputs_.size() >= 8) clearInputs();
        checkNv(api_.nvEncRegisterResource(session_, &resource), "register D3D11 texture");
        inputs_.try_emplace(&texture, &texture, resource.registeredResource);
        return resource.registeredResource;
    }

    void clearInputs()
    {
        for (const auto& [texture, input] : inputs_) api_.nvEncUnregisterResource(session_, input.second);
        inputs_.clear();
    }

    void close()
    {
        clearInputs();
        if (output_) api_.nvEncDestroyBitstreamBuffer(session_, output_);
        api_.nvEncDestroyEncoder(session_);
    }

    const NV_ENCODE_API_FUNCTION_LIST& api_ = nvencApi();
    EncoderConfig config_;
    std::vector<std::int8_t> qpOffsets_;
    NV_ENC_INITIALIZE_PARAMS init_{NV_ENC_INITIALIZE_PARAMS_VER};
    NV_ENC_CONFIG settings_{NV_ENC_CONFIG_VER};
    void* session_ = nullptr;
    NV_ENC_OUTPUT_PTR output_ = nullptr;
    std::map<ID3D11Texture2D*, std::pair<Microsoft::WRL::ComPtr<ID3D11Texture2D>, NV_ENC_REGISTERED_PTR>> inputs_;
    std::uint64_t sequence_ = 0;
};
}

std::unique_ptr<VideoEncoderBackend> makeNvencEncoder(const EncoderConfig& config)
{
    return std::make_unique<NvencEncoder>(config);
}
}
