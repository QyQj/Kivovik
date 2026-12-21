module;
#include <windows.h>
#include <d3d11.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <winrt/base.h>

module video_lab.pattern;
import std;

namespace lab {
using winrt::check_hresult;
using winrt::com_ptr;

class GpuPattern {
public:
    explicit GpuPattern(int fps) : fps_(fps) {}

    void draw(ID3D11Texture2D* texture, std::uint64_t sequence)
    {
        if (texture != texture_.get()) bind(texture);
        const auto time = patternTime(sequence, fps_);
        const auto title = time >= 10 ? L"KIVOVIK    /    STATIC" : L"KIVOVIK    /    MOTION";
        SYSTEMTIME now{};
        GetLocalTime(&now);
        const auto stamp = std::format(L"FRAME  {:07}      {:02}:{:02}:{:02}.{:03}", sequence,
            now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);

        context_->BeginDraw();
        context_->Clear(D2D1::ColorF(time < 6 ? 0x0f1b2f : 0x351641));
        context_->DrawBitmap(grid_.get(), D2D1::RectF(0, 0, 1280, 720));
        brush_->SetColor(D2D1::ColorF(0x35e2c4));
        context_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(float(640 + 530 * std::sin(3.1 * time)),
            float(458 + 66 * std::cos(6.2 * time))), 45, 45), brush_.get());
        brush_->SetColor(D2D1::ColorF(0xffffff));
        text(title, large_.get(), 56, 59);
        text(resolution_, large_.get(), 875, 59);
        text(stamp, small_.get(), 56, 622);
        brush_->SetColor(D2D1::ColorF(0x50e6dc));
        text(L"细线与文字   RGB   0123456789", small_.get(), 730.f + float(std::trunc(std::sin(time) * 130)), 622);
        check_hresult(context_->EndDraw());
    }

private:
    void text(std::wstring_view value, IDWriteTextFormat* font, float x, float y)
    {
        context_->DrawText(value.data(), static_cast<UINT32>(value.size()), font,
            D2D1::RectF(x, y, 1280, 720), brush_.get());
    }

    void bind(ID3D11Texture2D* texture)
    {
        texture_.copy_from(texture);
        if (!context_) {
            const D2D1_CREATION_PROPERTIES properties{D2D1_THREADING_MODE_MULTI_THREADED};
            check_hresult(D2D1CreateDeviceContext(texture_.as<IDXGISurface>().get(), &properties, context_.put()));
            check_hresult(context_->CreateSolidColorBrush(D2D1::ColorF(0xffffff), brush_.put()));
            check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(write_.put())));
            auto font = [this](float size) {
                com_ptr<IDWriteTextFormat> format;
                check_hresult(write_->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", format.put()));
                return format;
            };
            large_ = font(35);
            small_ = font(24);
        }
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        resolution_ = std::format(L"{} x {}", desc.Width, desc.Height);
        const auto target = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(desc.Format, D2D1_ALPHA_MODE_IGNORE));
        com_ptr<ID2D1Bitmap1> surface;
        check_hresult(context_->CreateBitmapFromDxgiSurface(texture_.as<IDXGISurface>().get(), &target, surface.put()));
        context_->SetTarget(surface.get());
        context_->SetDpi(96, 96);
        context_->SetTransform(D2D1::Matrix3x2F::Scale(desc.Width / 1280.f, desc.Height / 720.f));

        // Cache the fine stripes at native resolution to avoid issuing 1168 draws on every frame.
        com_ptr<ID2D1BitmapRenderTarget> layer;
        check_hresult(context_->CreateCompatibleRenderTarget(layer.put()));
        layer->SetTransform(D2D1::Matrix3x2F::Scale(desc.Width / 1280.f, desc.Height / 720.f));
        layer->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        layer->BeginDraw();
        layer->Clear(D2D1::ColorF(0, 0.f));
        brush_->SetColor(D2D1::ColorF(0xffffff, 25.f / 255));
        for (int x = 0; x < 1280; x += 40)
            layer->FillRectangle(D2D1::RectF(x, 0, x + 1, 720), brush_.get());
        for (int y = 0; y < 720; y += 40)
            layer->FillRectangle(D2D1::RectF(0, y, 1280, y + 1), brush_.get());
        for (int i = 0; i < 8; ++i) {
            brush_->SetColor(D2D1::ColorF(bars[i]));
            layer->FillRectangle(D2D1::RectF(56 + i * 146, 136, 202 + i * 146, 280), brush_.get());
        }
        for (int x = 56; x < 1224; ++x) {
            brush_->SetColor(D2D1::ColorF((x / (1 + (x - 56) / 292)) % 2 ? 0xff0000 : 0x0000ff));
            layer->FillRectangle(D2D1::RectF(x, 288, x + 1, 332), brush_.get());
        }
        check_hresult(layer->EndDraw());
        grid_ = nullptr;
        check_hresult(layer->GetBitmap(grid_.put()));
    }

    int fps_;
    com_ptr<ID3D11Texture2D> texture_;
    com_ptr<ID2D1DeviceContext> context_;
    com_ptr<ID2D1SolidColorBrush> brush_;
    com_ptr<ID2D1Bitmap> grid_;
    com_ptr<IDWriteFactory> write_;
    com_ptr<IDWriteTextFormat> large_, small_;
    std::wstring resolution_;
};

std::function<void(void*, std::uint64_t)> gpuPattern(int fps)
{
    return [renderer = std::make_shared<GpuPattern>(fps)](void* texture, std::uint64_t sequence) {
        renderer->draw(static_cast<ID3D11Texture2D*>(texture), sequence);
    };
}
}
