Texture2D<float4> desktop : register(t0);
RWTexture2D<float> mainLuma : register(u0);
RWTexture2D<float> auxLuma : register(u1);
RWTexture2D<float2> mainPlane : register(u0);
RWTexture2D<float2> auxPlane : register(u1);
float3 yuv(uint2 p)
{
    uint w, h;
    desktop.GetDimensions(w, h);
    float3 rgb = desktop.Load(int3(clamp(int2(p), int2(0, 0), int2(w - 1, h - 1)), 0)).rgb;
    float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    return round(float3(16.0 + y * 219.0, 128.0 + (rgb.b - y) * (112.0 / 0.9278),
                       128.0 + (rgb.r - y) * (112.0 / 0.7874))) / 255.0;
}

[numthreads(8, 8, 1)]
void luma(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    mainLuma.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    uint2 p = id.xy;
    mainLuma[p] = yuv(p).x;
    float2 uv = yuv(uint2((p.x % (w / 2)) * 2 + 1, p.y)).yz;
    auxLuma[p] = p.x < w / 2 ? uv.x : uv.y;
}

[numthreads(8, 8, 1)]
void chroma(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    mainPlane.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    uint2 p = id.xy * 2;
    mainPlane[id.xy] = (yuv(p).yz + yuv(p + uint2(1, 0)).yz
        + yuv(p + uint2(0, 1)).yz + yuv(p + uint2(1, 1)).yz) * 0.25;
    uint2 q = uint2(id.x % (w / 2) * 4, p.y + 1);
    float2 a = yuv(q).yz, b = yuv(q + uint2(2, 0)).yz;
    auxPlane[id.xy] = id.x < w / 2 ? float2(a.x, b.x) : float2(a.y, b.y);
}
