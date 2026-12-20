Texture2D<float4> desktop : register(t0);
Texture2D<float4> pointer : register(t1);
#ifdef FULL_CHROMA
Texture2D<float4> previousRgb : register(t2);
RWTexture2D<float4> outputRgb : register(u0);
#else
Texture2D<float> previousY : register(t2);
Texture2D<float2> previousUv : register(t3);
RWTexture2D<float> outputY : register(u0);
RWTexture2D<float2> outputUv : register(u1);
#endif
RWByteAddressBuffer dirtyBlocks : register(u2);

cbuffer Parameters : register(b0) {
    int2 sourceSize;
    int2 outputSize;
    int2 cursorOrigin;
    int2 cursorSize;
    uint cursorMode;
    uint enableRoi;
};

groupshared float3 ldsRgb[16][17];
groupshared uint blockChanged;

float3 readSource(int2 p)
{
    p = clamp(p, int2(0, 0), sourceSize - 1);
    float3 bg = desktop.Load(int3(p, 0)).rgb;
    int2 q = p - cursorOrigin;
    if (cursorMode == 0 || any(q < 0) || any(q >= cursorSize)) return bg;
    float4 fg = pointer.Load(int3(q, 0));
    if (cursorMode == 1) return saturate(fg.rgb + bg * (1.0 - fg.a));
    if (cursorMode == 2) return lerp(bg, fg.rgb, fg.a);
    if (cursorMode == 3) {
        float3 masked = fg.r >= 0.5 ? bg : float3(0, 0, 0);
        return fg.g >= 0.5 ? 1.0 - masked : masked;
    }
    if (fg.a < 0.5) return fg.rgb;
    return float3(uint3(round(bg * 255.0)) ^ uint3(round(fg.rgb * 255.0))) / 255.0;
}

float3 sampleRgb(int2 p)
{
    p = clamp(p, int2(0, 0), outputSize - 1);
    if (all(outputSize == sourceSize)) return readSource(p);
    float2 uv = (float2(p) + 0.5) * float2(sourceSize) / float2(outputSize) - 0.5;
    int2 lo = int2(floor(uv));
    float2 f = frac(uv);
    return lerp(lerp(readSource(lo), readSource(lo + int2(1, 0)), f.x),
        lerp(readSource(lo + int2(0, 1)), readSource(lo + int2(1, 1)), f.x), f.y);
}

#ifdef FULL_CHROMA
// Keep full-resolution RGB for native HEVC or paired subframe packing.
[numthreads(16, 16, 1)]
void convert(uint3 group : SV_GroupID, uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) blockChanged = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(int2(id.xy) < outputSize)) {
        float3 rgb = sampleRgb(int2(id.xy));
        outputRgb[id.xy] = float4(rgb, 1);
        if (enableRoi == 2) {
            float3 prev = previousRgb.Load(int3(id.xy, 0)).rgb;
            float3 curr = round(rgb * 255.0) / 255.0;
            float y = dot(curr, float3(0.2126, 0.7152, 0.0722));
            float oldY = dot(prev, float3(0.2126, 0.7152, 0.0722));
            float2 scale = float2(112.0 / 0.9278, 112.0 / 0.7874);
            float2 uv = round(128.0 + (curr.br - y) * scale);
            float2 oldUv = round(128.0 + (prev.br - oldY) * scale);
            ldsRgb[id.y % 16][id.x % 16] = float3(uv - oldUv, 0);
            if (round(16 + 219 * y) != round(16 + 219 * oldY))
                InterlockedOr(blockChanged, 1);
            if (((id.x | id.y) & 1) && any(uv != oldUv))
                InterlockedOr(blockChanged, 2);
        } else if (enableRoi && any(abs(previousRgb.Load(int3(id.xy, 0)).rgb - rgb) > 0.5 / 255.0))
            InterlockedOr(blockChanged, 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (enableRoi == 2 && !((id.x | id.y) & 1) && all(int2(id.xy) < outputSize)) {
        uint x = id.x % 16, y = id.y % 16;
        float2 delta = ldsRgb[y][x].xy + ldsRgb[y][x+1].xy + ldsRgb[y+1][x].xy + ldsRgb[y+1][x+1].xy;
        if (any(delta != 0)) InterlockedOr(blockChanged, 1);
    }
#else
float luma(float3 rgb)
{
    return dot(rgb, float3(0.2126, 0.7152, 0.0722));
}

bool writeY(int2 p, float3 rgb)
{
    float y = round(16.0 + 219.0 * luma(rgb));
    outputY[p] = y / 255.0;
    return enableRoi && abs(y - previousY.Load(int3(p, 0)) * 255.0) > 0.5;
}

[numthreads(8, 8, 1)]
void convert(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    int2 tile = int2(group.xy) * 16;
    int2 offset = int2(thread.xy) * 2;
    int2 p = tile + offset;
    int x = offset.x + 1;
    int y = offset.y;
    ldsRgb[y][x] = sampleRgb(p);
    ldsRgb[y][x + 1] = sampleRgb(p + int2(1, 0));
    ldsRgb[y + 1][x] = sampleRgb(p + int2(0, 1));
    ldsRgb[y + 1][x + 1] = sampleRgb(p + int2(1, 1));
    if (x == 1) {
        ldsRgb[y][0] = sampleRgb(p + int2(-1, 0));
        ldsRgb[y + 1][0] = sampleRgb(p + int2(-1, 1));
    }
    if (index == 0) blockChanged = 0;
    GroupMemoryBarrierWithGroupSync();

    if (all(p < outputSize)) {
        bool changed = writeY(p, ldsRgb[y][x]);
        changed = writeY(p + int2(1, 0), ldsRgb[y][x + 1]) || changed;
        changed = writeY(p + int2(0, 1), ldsRgb[y + 1][x]) || changed;
        changed = writeY(p + int2(1, 1), ldsRgb[y + 1][x + 1]) || changed;

        float3 rgb = (ldsRgb[y][x - 1] + 2.0 * ldsRgb[y][x] + ldsRgb[y][x + 1]
            + ldsRgb[y + 1][x - 1] + 2.0 * ldsRgb[y + 1][x] + ldsRgb[y + 1][x + 1]) * 0.125;
        float y709 = luma(rgb);
        float2 uv = round(128.0 + (rgb.br - y709) * float2(112.0 / 0.9278, 112.0 / 0.7874));
        outputUv[p / 2] = uv / 255.0;
        if (enableRoi && (changed || any(abs(uv - previousUv.Load(int3(p / 2, 0)) * 255.0) > 0.5)))
            InterlockedOr(blockChanged, 1);
    }
#endif
    GroupMemoryBarrierWithGroupSync();
    if (index == 0 && blockChanged) {
        uint2 grid = (uint2(outputSize) + 15u) / 16u;
        uint block = group.y * grid.x + group.x;
        if (blockChanged & 1) dirtyBlocks.InterlockedOr((block / 32) * 4, 1u << (block % 32));
#ifdef FULL_CHROMA
        uint words = (grid.x * grid.y + 31) / 32;
        if (blockChanged & 2) dirtyBlocks.InterlockedOr((words + block / 32) * 4, 1u << (block % 32));
#endif
    }
}
