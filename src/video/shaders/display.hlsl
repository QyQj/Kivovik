Texture2DArray<float> luma : register(t0);
Texture2DArray<float2> chroma : register(t1);
RWTexture2D<float4> rgba : register(u0);

[numthreads(16, 16, 1)]
void convert(uint3 pixel : SV_DispatchThreadID)
{
    uint width, height;
    rgba.GetDimensions(width, height);
    if (pixel.x >= width || pixel.y >= height) return;
    float y = (luma.Load(int4(pixel.xy, 0, 0)) * 255 - 16) / 219;
    float2 uv = (chroma.Load(int4(pixel.xy / 2, 0, 0)) * 255 - 128) / 224;
    rgba[pixel.xy] = float4(saturate(y + float3(1.5748 * uv.y,
        -0.187324 * uv.x - 0.468124 * uv.y, 1.8556 * uv.x)), 1);
}
