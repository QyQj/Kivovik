module;
#include <d3d11.h>
#include <dxva.h>
#include <wrl/client.h>
#include <QLoggingCategory>

module kivovik.video:d3d11va_video_context_proxy;

import :h264_au_tracker;
import :ffmpeg;
import std;

namespace kivovik {
namespace {
using Microsoft::WRL::ComPtr;

class D3d11vaVideoContextProxy final : public ID3D11VideoContext {
public:
    D3d11vaVideoContextProxy(ID3D11VideoContext& inner, H264AuTracker& tracker)
        : inner_(&inner), tracker_(tracker) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override
    {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(ID3D11DeviceChild)
            && iid != __uuidof(ID3D11VideoContext)) return E_NOINTERFACE;
        *object = static_cast<ID3D11VideoContext*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto remaining = --refCount_;
        if (!remaining) delete this;
        return remaining;
    }

    void STDMETHODCALLTYPE GetDevice(ID3D11Device** device) override { inner_->GetDevice(device); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* size, void* data) override
    { return inner_->GetPrivateData(guid, size, data); }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT size, const void* data) override
    { return inner_->SetPrivateData(guid, size, data); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* data) override
    { return inner_->SetPrivateDataInterface(guid, data); }

    HRESULT STDMETHODCALLTYPE GetDecoderBuffer(ID3D11VideoDecoder* decoder, D3D11_VIDEO_DECODER_BUFFER_TYPE type,
        UINT* size, void** buffer) override
    {
        const auto result = inner_->GetDecoderBuffer(decoder, type, size, buffer);
        if (SUCCEEDED(result) && type == D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS) {
            activePicParams_ = *buffer;
            activePicParamsSize_ = *size;
        }
        return result;
    }

    HRESULT STDMETHODCALLTYPE ReleaseDecoderBuffer(ID3D11VideoDecoder* decoder, D3D11_VIDEO_DECODER_BUFFER_TYPE type) override
    {
        if (type == D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS) {
            if (activePicParams_ && activePicParamsSize_ >= sizeof(DXVA_PicParams_H264))
                markMissing(*static_cast<DXVA_PicParams_H264*>(activePicParams_));
            activePicParams_ = nullptr;
            activePicParamsSize_ = 0;
        }
        return inner_->ReleaseDecoderBuffer(decoder, type);
    }

    HRESULT STDMETHODCALLTYPE DecoderBeginFrame(ID3D11VideoDecoder* pDecoder, ID3D11VideoDecoderOutputView* pView,
        UINT ContentKeySize, const void* pContentKey) override
    { return inner_->DecoderBeginFrame(pDecoder, pView, ContentKeySize, pContentKey); }
    HRESULT STDMETHODCALLTYPE DecoderEndFrame(ID3D11VideoDecoder* pDecoder) override
    { return inner_->DecoderEndFrame(pDecoder); }
    HRESULT STDMETHODCALLTYPE SubmitDecoderBuffers(ID3D11VideoDecoder* pDecoder, UINT NumBuffers,
        const D3D11_VIDEO_DECODER_BUFFER_DESC* pBufferDesc) override
    { return inner_->SubmitDecoderBuffers(pDecoder, NumBuffers, pBufferDesc); }
    HRESULT STDMETHODCALLTYPE DecoderExtension(ID3D11VideoDecoder* pDecoder,
        const D3D11_VIDEO_DECODER_EXTENSION* pExtensionData) override
    { return inner_->DecoderExtension(pDecoder, pExtensionData); }
    void STDMETHODCALLTYPE VideoProcessorSetOutputTargetRect(ID3D11VideoProcessor* pVideoProcessor, BOOL Enable,
        const RECT* pRect) override
    { inner_->VideoProcessorSetOutputTargetRect(pVideoProcessor, Enable, pRect); }
    void STDMETHODCALLTYPE VideoProcessorSetOutputBackgroundColor(ID3D11VideoProcessor* pVideoProcessor, BOOL YCbCr,
        const D3D11_VIDEO_COLOR* pColor) override
    { inner_->VideoProcessorSetOutputBackgroundColor(pVideoProcessor, YCbCr, pColor); }
    void STDMETHODCALLTYPE VideoProcessorSetOutputColorSpace(ID3D11VideoProcessor* pVideoProcessor,
        const D3D11_VIDEO_PROCESSOR_COLOR_SPACE* pColorSpace) override
    { inner_->VideoProcessorSetOutputColorSpace(pVideoProcessor, pColorSpace); }
    void STDMETHODCALLTYPE VideoProcessorSetOutputAlphaFillMode(ID3D11VideoProcessor* pVideoProcessor,
        D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE AlphaFillMode, UINT StreamIndex) override
    { inner_->VideoProcessorSetOutputAlphaFillMode(pVideoProcessor, AlphaFillMode, StreamIndex); }
    void STDMETHODCALLTYPE VideoProcessorSetOutputConstriction(ID3D11VideoProcessor* pVideoProcessor, BOOL Enable,
        SIZE Size) override
    { inner_->VideoProcessorSetOutputConstriction(pVideoProcessor, Enable, Size); }
    void STDMETHODCALLTYPE VideoProcessorSetOutputStereoMode(ID3D11VideoProcessor* pVideoProcessor, BOOL Enable) override
    { inner_->VideoProcessorSetOutputStereoMode(pVideoProcessor, Enable); }
    HRESULT STDMETHODCALLTYPE VideoProcessorSetOutputExtension(ID3D11VideoProcessor* pVideoProcessor,
        const GUID* pExtensionGuid, UINT DataSize, void* pData) override
    { return inner_->VideoProcessorSetOutputExtension(pVideoProcessor, pExtensionGuid, DataSize, pData); }
    void STDMETHODCALLTYPE VideoProcessorGetOutputTargetRect(ID3D11VideoProcessor* pVideoProcessor, BOOL* Enabled,
        RECT* pRect) override
    { inner_->VideoProcessorGetOutputTargetRect(pVideoProcessor, Enabled, pRect); }
    void STDMETHODCALLTYPE VideoProcessorGetOutputBackgroundColor(ID3D11VideoProcessor* pVideoProcessor, BOOL* pYCbCr,
        D3D11_VIDEO_COLOR* pColor) override
    { inner_->VideoProcessorGetOutputBackgroundColor(pVideoProcessor, pYCbCr, pColor); }
    void STDMETHODCALLTYPE VideoProcessorGetOutputColorSpace(ID3D11VideoProcessor* pVideoProcessor,
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE* pColorSpace) override
    { inner_->VideoProcessorGetOutputColorSpace(pVideoProcessor, pColorSpace); }
    void STDMETHODCALLTYPE VideoProcessorGetOutputAlphaFillMode(ID3D11VideoProcessor* pVideoProcessor,
        D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE* pAlphaFillMode, UINT* pStreamIndex) override
    { inner_->VideoProcessorGetOutputAlphaFillMode(pVideoProcessor, pAlphaFillMode, pStreamIndex); }
    void STDMETHODCALLTYPE VideoProcessorGetOutputConstriction(ID3D11VideoProcessor* pVideoProcessor, BOOL* pEnabled,
        SIZE* pSize) override
    { inner_->VideoProcessorGetOutputConstriction(pVideoProcessor, pEnabled, pSize); }
    void STDMETHODCALLTYPE VideoProcessorGetOutputStereoMode(ID3D11VideoProcessor* pVideoProcessor, BOOL* pEnabled) override
    { inner_->VideoProcessorGetOutputStereoMode(pVideoProcessor, pEnabled); }
    HRESULT STDMETHODCALLTYPE VideoProcessorGetOutputExtension(ID3D11VideoProcessor* pVideoProcessor,
        const GUID* pExtensionGuid, UINT DataSize, void* pData) override
    { return inner_->VideoProcessorGetOutputExtension(pVideoProcessor, pExtensionGuid, DataSize, pData); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamFrameFormat(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_FRAME_FORMAT FrameFormat) override
    { inner_->VideoProcessorSetStreamFrameFormat(pVideoProcessor, StreamIndex, FrameFormat); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamColorSpace(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        const D3D11_VIDEO_PROCESSOR_COLOR_SPACE* pColorSpace) override
    { inner_->VideoProcessorSetStreamColorSpace(pVideoProcessor, StreamIndex, pColorSpace); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamOutputRate(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_PROCESSOR_OUTPUT_RATE OutputRate, BOOL RepeatFrame, const DXGI_RATIONAL* pCustomRate) override
    { inner_->VideoProcessorSetStreamOutputRate(pVideoProcessor, StreamIndex, OutputRate, RepeatFrame, pCustomRate); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamSourceRect(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, const RECT* pRect) override
    { inner_->VideoProcessorSetStreamSourceRect(pVideoProcessor, StreamIndex, Enable, pRect); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamDestRect(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, const RECT* pRect) override
    { inner_->VideoProcessorSetStreamDestRect(pVideoProcessor, StreamIndex, Enable, pRect); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamAlpha(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, FLOAT Alpha) override
    { inner_->VideoProcessorSetStreamAlpha(pVideoProcessor, StreamIndex, Enable, Alpha); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamPalette(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        UINT Count, const UINT* pEntries) override
    { inner_->VideoProcessorSetStreamPalette(pVideoProcessor, StreamIndex, Count, pEntries); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamPixelAspectRatio(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, const DXGI_RATIONAL* pSourceAspectRatio, const DXGI_RATIONAL* pDestinationAspectRatio) override
    { inner_->VideoProcessorSetStreamPixelAspectRatio(pVideoProcessor, StreamIndex, Enable, pSourceAspectRatio, pDestinationAspectRatio); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamLumaKey(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, FLOAT Lower, FLOAT Upper) override
    { inner_->VideoProcessorSetStreamLumaKey(pVideoProcessor, StreamIndex, Enable, Lower, Upper); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamStereoFormat(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, D3D11_VIDEO_PROCESSOR_STEREO_FORMAT Format, BOOL LeftViewFrame0, BOOL BaseViewFrame0,
        D3D11_VIDEO_PROCESSOR_STEREO_FLIP_MODE FlipMode, int MonoOffset) override
    { inner_->VideoProcessorSetStreamStereoFormat(pVideoProcessor, StreamIndex, Enable, Format, LeftViewFrame0, BaseViewFrame0, FlipMode, MonoOffset); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamAutoProcessingMode(ID3D11VideoProcessor* pVideoProcessor,
        UINT StreamIndex, BOOL Enable) override
    { inner_->VideoProcessorSetStreamAutoProcessingMode(pVideoProcessor, StreamIndex, Enable); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamFilter(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_PROCESSOR_FILTER Filter, BOOL Enable, int Level) override
    { inner_->VideoProcessorSetStreamFilter(pVideoProcessor, StreamIndex, Filter, Enable, Level); }
    HRESULT STDMETHODCALLTYPE VideoProcessorSetStreamExtension(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        const GUID* pExtensionGuid, UINT DataSize, void* pData) override
    { return inner_->VideoProcessorSetStreamExtension(pVideoProcessor, StreamIndex, pExtensionGuid, DataSize, pData); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamFrameFormat(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_FRAME_FORMAT* pFrameFormat) override
    { inner_->VideoProcessorGetStreamFrameFormat(pVideoProcessor, StreamIndex, pFrameFormat); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamColorSpace(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE* pColorSpace) override
    { inner_->VideoProcessorGetStreamColorSpace(pVideoProcessor, StreamIndex, pColorSpace); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamOutputRate(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_PROCESSOR_OUTPUT_RATE* pOutputRate, BOOL* pRepeatFrame, DXGI_RATIONAL* pCustomRate) override
    { inner_->VideoProcessorGetStreamOutputRate(pVideoProcessor, StreamIndex, pOutputRate, pRepeatFrame, pCustomRate); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamSourceRect(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnabled, RECT* pRect) override
    { inner_->VideoProcessorGetStreamSourceRect(pVideoProcessor, StreamIndex, pEnabled, pRect); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamDestRect(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnabled, RECT* pRect) override
    { inner_->VideoProcessorGetStreamDestRect(pVideoProcessor, StreamIndex, pEnabled, pRect); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamAlpha(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnabled, FLOAT* pAlpha) override
    { inner_->VideoProcessorGetStreamAlpha(pVideoProcessor, StreamIndex, pEnabled, pAlpha); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamPalette(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        UINT Count, UINT* pEntries) override
    { inner_->VideoProcessorGetStreamPalette(pVideoProcessor, StreamIndex, Count, pEntries); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamPixelAspectRatio(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnabled, DXGI_RATIONAL* pSourceAspectRatio, DXGI_RATIONAL* pDestinationAspectRatio) override
    { inner_->VideoProcessorGetStreamPixelAspectRatio(pVideoProcessor, StreamIndex, pEnabled, pSourceAspectRatio, pDestinationAspectRatio); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamLumaKey(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnabled, FLOAT* pLower, FLOAT* pUpper) override
    { inner_->VideoProcessorGetStreamLumaKey(pVideoProcessor, StreamIndex, pEnabled, pLower, pUpper); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamStereoFormat(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnable, D3D11_VIDEO_PROCESSOR_STEREO_FORMAT* pFormat, BOOL* pLeftViewFrame0, BOOL* pBaseViewFrame0,
        D3D11_VIDEO_PROCESSOR_STEREO_FLIP_MODE* pFlipMode, int* MonoOffset) override
    { inner_->VideoProcessorGetStreamStereoFormat(pVideoProcessor, StreamIndex, pEnable, pFormat, pLeftViewFrame0, pBaseViewFrame0, pFlipMode, MonoOffset); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamAutoProcessingMode(ID3D11VideoProcessor* pVideoProcessor,
        UINT StreamIndex, BOOL* pEnabled) override
    { inner_->VideoProcessorGetStreamAutoProcessingMode(pVideoProcessor, StreamIndex, pEnabled); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamFilter(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        D3D11_VIDEO_PROCESSOR_FILTER Filter, BOOL* pEnabled, int* pLevel) override
    { inner_->VideoProcessorGetStreamFilter(pVideoProcessor, StreamIndex, Filter, pEnabled, pLevel); }
    HRESULT STDMETHODCALLTYPE VideoProcessorGetStreamExtension(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        const GUID* pExtensionGuid, UINT DataSize, void* pData) override
    { return inner_->VideoProcessorGetStreamExtension(pVideoProcessor, StreamIndex, pExtensionGuid, DataSize, pData); }
    HRESULT STDMETHODCALLTYPE VideoProcessorBlt(ID3D11VideoProcessor* pVideoProcessor,
        ID3D11VideoProcessorOutputView* pView, UINT OutputFrame, UINT StreamCount,
        const D3D11_VIDEO_PROCESSOR_STREAM* pStreams) override
    { return inner_->VideoProcessorBlt(pVideoProcessor, pView, OutputFrame, StreamCount, pStreams); }
    HRESULT STDMETHODCALLTYPE NegotiateCryptoSessionKeyExchange(ID3D11CryptoSession* pCryptoSession, UINT DataSize,
        void* pData) override
    { return inner_->NegotiateCryptoSessionKeyExchange(pCryptoSession, DataSize, pData); }
    void STDMETHODCALLTYPE EncryptionBlt(ID3D11CryptoSession* pCryptoSession, ID3D11Texture2D* pSrcSurface,
        ID3D11Texture2D* pDstSurface, UINT IVSize, void* pIV) override
    { inner_->EncryptionBlt(pCryptoSession, pSrcSurface, pDstSurface, IVSize, pIV); }
    void STDMETHODCALLTYPE DecryptionBlt(ID3D11CryptoSession* pCryptoSession, ID3D11Texture2D* pSrcSurface,
        ID3D11Texture2D* pDstSurface, D3D11_ENCRYPTED_BLOCK_INFO* pEncryptedBlockInfo, UINT ContentKeySize,
        const void* pContentKey, UINT IVSize, void* pIV) override
    { inner_->DecryptionBlt(pCryptoSession, pSrcSurface, pDstSurface, pEncryptedBlockInfo, ContentKeySize, pContentKey, IVSize, pIV); }
    void STDMETHODCALLTYPE StartSessionKeyRefresh(ID3D11CryptoSession* pCryptoSession, UINT RandomNumberSize,
        void* pRandomNumber) override
    { inner_->StartSessionKeyRefresh(pCryptoSession, RandomNumberSize, pRandomNumber); }
    void STDMETHODCALLTYPE FinishSessionKeyRefresh(ID3D11CryptoSession* pCryptoSession) override
    { inner_->FinishSessionKeyRefresh(pCryptoSession); }
    HRESULT STDMETHODCALLTYPE GetEncryptionBltKey(ID3D11CryptoSession* pCryptoSession, UINT KeySize,
        void* pReadbackKey) override
    { return inner_->GetEncryptionBltKey(pCryptoSession, KeySize, pReadbackKey); }
    HRESULT STDMETHODCALLTYPE NegotiateAuthenticatedChannelKeyExchange(ID3D11AuthenticatedChannel* pChannel, UINT DataSize,
        void* pData) override
    { return inner_->NegotiateAuthenticatedChannelKeyExchange(pChannel, DataSize, pData); }
    HRESULT STDMETHODCALLTYPE QueryAuthenticatedChannel(ID3D11AuthenticatedChannel* pChannel, UINT InputSize,
        const void* pInput, UINT OutputSize, void* pOutput) override
    { return inner_->QueryAuthenticatedChannel(pChannel, InputSize, pInput, OutputSize, pOutput); }
    HRESULT STDMETHODCALLTYPE ConfigureAuthenticatedChannel(ID3D11AuthenticatedChannel* pChannel, UINT InputSize,
        const void* pInput, D3D11_AUTHENTICATED_CONFIGURE_OUTPUT* pOutput) override
    { return inner_->ConfigureAuthenticatedChannel(pChannel, InputSize, pInput, pOutput); }
    void STDMETHODCALLTYPE VideoProcessorSetStreamRotation(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL Enable, D3D11_VIDEO_PROCESSOR_ROTATION Rotation) override
    { inner_->VideoProcessorSetStreamRotation(pVideoProcessor, StreamIndex, Enable, Rotation); }
    void STDMETHODCALLTYPE VideoProcessorGetStreamRotation(ID3D11VideoProcessor* pVideoProcessor, UINT StreamIndex,
        BOOL* pEnable, D3D11_VIDEO_PROCESSOR_ROTATION* pRotation) override
    { inner_->VideoProcessorGetStreamRotation(pVideoProcessor, StreamIndex, pEnable, pRotation); }

private:
    void markMissing(DXVA_PicParams_H264& params)
    {
        std::array<std::uint16_t, 16> retained{};
        std::size_t count = 0;
        for (unsigned i = 0; i < retained.size(); ++i) {
            const auto entry = params.RefFrameList[i];
            const auto frameNum = params.FrameNumList[i];
            if (entry.bPicEntry == 0xff || entry.AssociatedFlag
                || !(params.UsedForReferenceFlags & (3u << (2 * i))) || !tracker_.missing(frameNum)) continue;
            const auto flag = static_cast<USHORT>(1u << i);
            if (!(params.NonExistingFrameFlags & flag)) ++tracker_.patched;
            params.NonExistingFrameFlags |= flag;
            retained[count++] = frameNum;
        }
        tracker_.retainMissing(std::span(retained).first(count));
        if (tracker_.patched)
            qInfo("D3D11VA LTR: frame_num=%u modulus=%u patched=%u poc_type=%u", tracker_.picture.frameNum,
                tracker_.picture.modulus, tracker_.patched, tracker_.picture.pocType);
    }

    std::atomic<ULONG> refCount_{1};
    ComPtr<ID3D11VideoContext> inner_;
    H264AuTracker& tracker_;
    void* activePicParams_ = nullptr;
    UINT activePicParamsSize_ = 0;
};
}

ComPtr<ID3D11VideoContext> makeD3d11vaVideoContextProxy(ID3D11DeviceContext& context, H264AuTracker& tracker)
{
    ComPtr<ID3D11VideoContext> inner, proxy;
    check(context.QueryInterface(IID_PPV_ARGS(&inner)), "Get D3D11 video context for FFmpeg");
    proxy.Attach(new D3d11vaVideoContextProxy(*inner.Get(), tracker));
    return proxy;
}
}
