module;
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <winrt/base.h>
#include <QLoggingCategory>

module kivovik.video;

import std;
import :d3d11_encoder;

namespace kivovik {
namespace {
constexpr char filterSource[] = R"(
Texture2D<float4> desktop : register(t0);
RWTexture2D<float2> chroma : register(u0);

[numthreads(8, 8, 1)]
void filter(uint3 id : SV_DispatchThreadID)
{
    uint width, height;
    chroma.GetDimensions(width, height);
    if (id.x >= width || id.y >= height) return;

    uint x = id.x * 2, y = id.y * 2;
    uint left = max(1u, x) - 1u;
    // Center the horizontal filter on the left-sited chroma sample.
    float3 rgb = (desktop.Load(int3(left, y, 0)).rgb
        + 2.0 * desktop.Load(int3(x, y, 0)).rgb + desktop.Load(int3(x + 1, y, 0)).rgb
        + desktop.Load(int3(left, y + 1, 0)).rgb
        + 2.0 * desktop.Load(int3(x, y + 1, 0)).rgb + desktop.Load(int3(x + 1, y + 1, 0)).rgb) * 0.125;
    float luma = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    chroma[id.xy] = float2(128.0 + (rgb.b - luma) * (112.0 / 0.9278),
                           128.0 + (rgb.r - luma) * (112.0 / 0.7874)) / 255.0;
}
)";

bool unsupportedView(HRESULT result)
{
    return result == E_INVALIDARG || result == E_NOTIMPL || result == DXGI_ERROR_UNSUPPORTED;
}

template<class T>
std::shared_ptr<T> shareResource(winrt::com_ptr<T>& resource)
{
    if (!resource) return {};
    return {resource.detach(), [](T* value) { value->Release(); }};
}
}

struct Nv12Preprocessor::Impl {
    ID3D11Device& device;
    const UINT width, height;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<ID3D11VideoDevice> videoDevice;
    winrt::com_ptr<ID3D11VideoContext1> videoContext;
    winrt::com_ptr<ID3D11VideoProcessorEnumerator> enumerator;
    winrt::com_ptr<ID3D11VideoProcessor> processor;
    winrt::com_ptr<ID3D11Device3> planes;
    winrt::com_ptr<ID3D11Multithread> contextLock;
    winrt::com_ptr<ID3D11ComputeShader> shader;

    Impl(ID3D11Device& captureDevice, int frameWidth, int frameHeight, int frameRate)
        : device(captureDevice), width(static_cast<UINT>(frameWidth)), height(static_cast<UINT>(frameHeight))
    {
        device.GetImmediateContext(context.put());
        winrt::check_hresult(device.QueryInterface(IID_PPV_ARGS(videoDevice.put())));
        videoContext = context.as<ID3D11VideoContext1>();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputFrameRate = content.OutputFrameRate = {static_cast<UINT>(frameRate), 1};
        content.InputWidth = content.OutputWidth = width;
        content.InputHeight = content.OutputHeight = height;
        content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        winrt::check_hresult(videoDevice->CreateVideoProcessorEnumerator(&content, enumerator.put()));
        winrt::check_hresult(videoDevice->CreateVideoProcessor(enumerator.get(), 0, processor.put()));

        const RECT visible{0, 0, frameWidth, frameHeight};
        videoContext->VideoProcessorSetStreamSourceRect(processor.get(), 0, TRUE, &visible);
        videoContext->VideoProcessorSetStreamDestRect(processor.get(), 0, TRUE, &visible);
        videoContext->VideoProcessorSetOutputTargetRect(processor.get(), TRUE, &visible);
        videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.get(), 0, FALSE);
        videoContext->VideoProcessorSetStreamColorSpace1(processor.get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        videoContext->VideoProcessorSetOutputColorSpace1(processor.get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);

        if (device.GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0
            || FAILED(device.QueryInterface(IID_PPV_ARGS(planes.put())))) {
            qWarning("NV12 chroma filtering needs D3D11 planar compute views. Using video processor chroma.");
            return;
        }
        contextLock = context.as<ID3D11Multithread>();
        winrt::com_ptr<ID3DBlob> code, errors;
        const auto result = D3DCompile(filterSource, sizeof(filterSource) - 1, "NV12 chroma", nullptr, nullptr,
                                       "filter", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
        if (FAILED(result) && errors) throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
        winrt::check_hresult(result);
        winrt::check_hresult(device.CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
    }

    HRESULT createSurface(bool filtered, EncoderSurface& texture, Nv12SurfaceViews& views)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (filtered) desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        winrt::com_ptr<ID3D11Texture2D> nv12;
        auto result = device.CreateTexture2D(&desc, nullptr, nv12.put());
        if (FAILED(result)) return result;

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output{};
        output.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        winrt::com_ptr<ID3D11VideoProcessorOutputView> videoView;
        result = videoDevice->CreateVideoProcessorOutputView(nv12.get(), enumerator.get(), &output, videoView.put());
        if (FAILED(result)) return result;

        winrt::com_ptr<ID3D11UnorderedAccessView1> uv;
        if (filtered) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC1 chroma{};
            chroma.Format = DXGI_FORMAT_R8G8_UNORM;
            chroma.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            chroma.Texture2D.PlaneSlice = 1;
            result = planes->CreateUnorderedAccessView1(nv12.get(), &chroma, uv.put());
            if (FAILED(result)) return result;
        }
        texture = shareResource(nv12);
        views = {shareResource(videoView), shareResource(uv)};
        return S_OK;
    }

    void disableFilter(const char* reason)
    {
        qWarning("NV12 chroma filtering unavailable: %s. Using video processor chroma.", reason);
        shader = nullptr;
    }
};

Nv12Preprocessor::Nv12Preprocessor(ID3D11Device& device, int width, int height, int frameRate)
    : impl(std::make_unique<Impl>(device, width, height, frameRate))
{
}

Nv12Preprocessor::~Nv12Preprocessor() = default;

EncoderSurface Nv12Preprocessor::createSurface(Nv12SurfaceViews& views)
{
    EncoderSurface texture;
    auto result = impl->createSurface(static_cast<bool>(impl->shader), texture, views);
    if (impl->shader && unsupportedView(result)) {
        impl->disableFilter("the driver cannot write the converted NV12 chroma plane");
        result = impl->createSurface(false, texture, views);
    }
    winrt::check_hresult(result);
    return texture;
}

bool Nv12Preprocessor::prepare(ID3D11Texture2D& bgra, const Nv12SurfaceViews& views)
{
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input{};
    input.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    winrt::com_ptr<ID3D11VideoProcessorInputView> videoInput;
    winrt::check_hresult(impl->videoDevice->CreateVideoProcessorInputView(&bgra, impl->enumerator.get(),
                                                                        &input, videoInput.put()));
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = videoInput.get();
    winrt::check_hresult(impl->videoContext->VideoProcessorBlt(impl->processor.get(), views.video.get(), 0, 1, &stream));

    if (!impl->shader || !views.chroma) return false;
    winrt::com_ptr<ID3D11ShaderResourceView> source;
    const auto result = impl->device.CreateShaderResourceView(&bgra, nullptr, source.put());
    if (unsupportedView(result)) {
        impl->disableFilter("the capture texture cannot be read by a shader");
        return false;
    }
    winrt::check_hresult(result);

    // Keep the shader, input and output bindings together on the shared immediate context.
    ID3D11ShaderResourceView* inputView = source.get();
    ID3D11UnorderedAccessView* outputView = views.chroma.get();
    auto& context = *impl->context.get();
    impl->contextLock->Enter();
    context.CSSetShader(impl->shader.get(), nullptr, 0);
    context.CSSetShaderResources(0, 1, &inputView);
    context.CSSetUnorderedAccessViews(0, 1, &outputView, nullptr);
    context.Dispatch((impl->width / 2 + 7) / 8, (impl->height / 2 + 7) / 8, 1);
    inputView = nullptr;
    outputView = nullptr;
    context.CSSetUnorderedAccessViews(0, 1, &outputView, nullptr);
    context.CSSetShaderResources(0, 1, &inputView);
    context.CSSetShader(nullptr, nullptr, 0);
    impl->contextLock->Leave();
    return true;
}
}
