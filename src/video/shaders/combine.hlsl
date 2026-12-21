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

#ifndef FULL_FRAME_ONLY
Buffer<uint> tiles : register(t4);
RWByteAddressBuffer history : register(u1);
#endif

uint packUV(float2 uv)
{
    uint2 b = uint2(round(255 * uv));
    return b.x | (b.y << 8);
}

float2 unpackUV(uint packed)
{
    return float2(packed & 255, (packed >> 8) & 255);
}

void writePixel(uint2 p, uint value, float2 uv)
{
    float y = (float(value & 255) - 16) / 219;
    uv = (uv - 128) / 224;
    float r = y + uv.y * 1.5748, b = y + uv.x * 1.8556;
    float g = (y - 0.2126 * r - 0.0722 * b) / 0.7152;
    image[p] = float4(saturate(float3(r, g, b)), 1);
}

[numthreads(8, 8, 1)]
void combine(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    image.GetDimensions(w, h);
    uint2 p = id.xy * 2;
    if (p.x >= w || p.y >= h) return;
    uint codedWidth = (w + 15) & ~15;
    uint4 cell = 0;
#ifdef FULL_FRAME_ONLY
    const uint mode = 0;
    const bool updateMain = true, updateAux = true;
#else
    uint block = (p.y / 16) * (codedWidth / 16) + p.x / 16;
    uint words = ((codedWidth / 16) * ((h + 15) / 16) + 31) / 32;
    uint mask = 1u << (block % 32);
    uint mode = tiles[0];
    bool updateMain = !mode || (tiles[1 + block / 32] & mask);
    bool updateAux = !mode || (tiles[1 + words + block / 32] & mask);
    uint offset = (id.y * (w / 2) + id.x) * 16;
    if (mode) cell = history.Load4(offset);
#endif
    if (updateMain) {
        uint4 y = uint4(round(255 * float4(mainY.Load(int4(p, 0, 0)), mainY.Load(int4(p + uint2(1,0), 0, 0)),
            mainY.Load(int4(p + uint2(0,1), 0, 0)), mainY.Load(int4(p + uint2(1,1), 0, 0)))));
        cell.x = y.x | (y.y << 8) | (y.z << 16) | (y.w << 24);
        cell.y = packUV(mainUV.Load(int4(id.xy, 0, 0)));
    }
    if (updateAux) {
        if (!mode || (mode & 2)) {
            cell.z = packUV(otherChroma(p + uint2(1,0), codedWidth))
                | (packUV(otherChroma(p + uint2(0,1), codedWidth)) << 16);
            cell.w = packUV(otherChroma(p + uint2(1,1), codedWidth));
        } else cell.w = 0x10000;
    }
#ifndef FULL_FRAME_ONLY
    if (updateMain || updateAux) history.Store4(offset, cell);
#endif
    float2 avg = unpackUV(cell.y);
    bool pending = cell.w == 0x10000;
    float2 a = pending ? avg : unpackUV(cell.z);
    float2 b = pending ? avg : unpackUV(cell.z >> 16);
    float2 c = pending ? avg : unpackUV(cell.w);
    writePixel(p, cell.x, clamp(4 * avg - a - b - c, 0, 255));
    writePixel(p + uint2(1,0), cell.x >> 8, a);
    writePixel(p + uint2(0,1), cell.x >> 16, b);
    writePixel(p + uint2(1,1), cell.x >> 24, c);
}
