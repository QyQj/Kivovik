module;
#include <windows.h>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

module kivovik.video:cpu_pixels;

import kivovik.video;
import std;

namespace kivovik {

namespace {
int red(std::uint32_t color) { return (color >> 16) & 255; }
int green(std::uint32_t color) { return (color >> 8) & 255; }
int blue(std::uint32_t color) { return color & 255; }

int luma(std::uint32_t color)
{
    return ((47 * red(color) + 157 * green(color) + 16 * blue(color) + 128) >> 8) + 16;
}


std::uint32_t rgb(int y, int redOffset, int greenOffset, int blueOffset)
{
    const auto channel = [y](int offset) { return static_cast<std::uint32_t>(std::clamp((y + offset) >> 8, 0, 255)); };
    return 0xff000000u | channel(redOffset) << 16 | channel(greenOffset) << 8 | channel(blueOffset);
}

#if defined(_M_X64)
void convertEightPixels(const BYTE* luma, const BYTE* chroma, std::uint32_t* pixels)
{
    const auto zero = _mm_setzero_si128();
    const auto yBytes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(luma));
    const auto uvBytes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(chroma));
    const auto y = _mm_sub_epi16(_mm_unpacklo_epi8(yBytes, zero), _mm_set1_epi16(16));
    const auto uv = _mm_sub_epi16(_mm_unpacklo_epi8(uvBytes, zero), _mm_set1_epi16(128));
    const auto lowUV = _mm_unpacklo_epi32(uv, uv);
    const auto highUV = _mm_unpackhi_epi32(uv, uv);
    const auto scale = _mm_set1_epi16(298);
    const auto round = _mm_set1_epi32(128);
    const auto lowY = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(y, zero), scale), round);
    const auto highY = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(y, zero), scale), round);

    const auto channel = [&](short u, short v) {
        const auto factors = _mm_setr_epi16(u, v, u, v, u, v, u, v);
        const auto low = _mm_srai_epi32(_mm_add_epi32(lowY, _mm_madd_epi16(lowUV, factors)), 8);
        const auto high = _mm_srai_epi32(_mm_add_epi32(highY, _mm_madd_epi16(highUV, factors)), 8);
        return _mm_packus_epi16(_mm_packs_epi32(low, high), zero);
    };
    const auto blueGreen = _mm_unpacklo_epi8(channel(541, 0), channel(-55, -136));
    const auto redAlpha = _mm_unpacklo_epi8(channel(0, 459), _mm_set1_epi8(-1));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(pixels), _mm_unpacklo_epi16(blueGreen, redAlpha));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(pixels + 4), _mm_unpackhi_epi16(blueGreen, redAlpha));
}
#endif
}

void toNv12(std::span<const std::uint32_t> pixels, BYTE* target, int width, int height)
{
    BYTE* chroma = target + width * height;
    for (int y = 0; y < height; y += 2) {
        const auto* top = pixels.data() + y * width;
        const auto* bottom = top + width;
        auto* topY = target + y * width;
        auto* bottomY = topY + width;
        for (int x = 0; x < width; x += 2) {
            const auto a = top[x], b = top[x + 1], c = bottom[x], d = bottom[x + 1];
            topY[x] = static_cast<BYTE>(luma(a));
            topY[x + 1] = static_cast<BYTE>(luma(b));
            bottomY[x] = static_cast<BYTE>(luma(c));
            bottomY[x + 1] = static_cast<BYTE>(luma(d));
            const int r = red(a) + red(b) + red(c) + red(d);
            const int g = green(a) + green(b) + green(c) + green(d);
            const int bSum = blue(a) + blue(b) + blue(c) + blue(d);
            chroma[x] = static_cast<BYTE>(((-26 * r - 86 * g + 112 * bSum + 512) >> 10) + 128);
            chroma[x + 1] = static_cast<BYTE>(((112 * r - 102 * g - 10 * bSum + 512) >> 10) + 128);
        }
        chroma += width;
    }
}

void fromNv12(const BYTE* lumaPlane, const BYTE* chromaPlane, int stride, DecodedVideoFrame& image)
{
    image.pixels = std::make_unique_for_overwrite<std::uint32_t[]>(image.width * image.height);
    for (int y = 0; y < image.height; ++y) {
        const auto* luma = lumaPlane + y * stride;
        const auto* chroma = chromaPlane + (y / 2) * stride;
        auto* pixels = image.pixels.get() + y * image.width;
        int x = 0;
#if defined(_M_X64)
        for (; x + 8 <= image.width; x += 8)
            convertEightPixels(luma + x, chroma + x, pixels + x);
#endif
        for (; x < image.width; x += 2) {
            const int u = chroma[x] - 128;
            const int v = chroma[x + 1] - 128;
            const int redOffset = 459 * v + 128;
            const int greenOffset = -55 * u - 136 * v + 128;
            const int blueOffset = 541 * u + 128;
            pixels[x] = rgb(298 * (luma[x] - 16), redOffset, greenOffset, blueOffset);
            pixels[x + 1] = rgb(298 * (luma[x + 1] - 16), redOffset, greenOffset, blueOffset);
        }
    }
}
}
