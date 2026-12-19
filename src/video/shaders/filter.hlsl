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
