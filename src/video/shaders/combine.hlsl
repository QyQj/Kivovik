Texture2DArray<float> mainY : register(t0);
Texture2DArray<float2> mainUV : register(t1);
Texture2DArray<float> auxY : register(t2);
Texture2DArray<float2> auxUV : register(t3);
RWTexture2D<float4> image : register(u0);

float2 otherChroma(uint2 p, uint w)
{
    if (p.x & 1)
        return float2(auxY.Load(int4(p.x / 2, p.y, 0, 0)), auxY.Load(int4(p.x / 2 + w / 2, p.y, 0, 0)));
    float2 u = auxUV.Load(int4(p.x / 4, p.y / 2, 0, 0));
    float2 v = auxUV.Load(int4(p.x / 4 + w / 4, p.y / 2, 0, 0));
    return (p.x & 2) ? float2(u.y, v.y) : float2(u.x, v.x);
}

[numthreads(8, 8, 1)]
void combine(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    image.GetDimensions(w, h);
    uint2 p = id.xy;
    if (p.x >= w || p.y >= h) return;
    uint codedWidth = (w + 15) & ~15;
    float2 uv;
    if ((p.x | p.y) & 1) {
        uv = otherChroma(p, codedWidth);
    } else {
        float2 average = mainUV.Load(int4(p / 2, 0, 0));
        uv = saturate(4 * average - otherChroma(p + uint2(1, 0), codedWidth)
            - otherChroma(p + uint2(0, 1), codedWidth) - otherChroma(p + uint2(1, 1), codedWidth));
    }
    float y = (mainY.Load(int4(p, 0, 0)) * 255 - 16) / 219;
    uv = (uv * 255 - 128) / 224;
    float r = y + uv.y * 1.5748, b = y + uv.x * 1.8556;
    float g = (y - 0.2126 * r - 0.0722 * b) / 0.7152;
    image[p] = float4(saturate(float3(r, g, b)), 1);
}
