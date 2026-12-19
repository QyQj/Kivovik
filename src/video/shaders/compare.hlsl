Texture2D<float4> desktop : register(t0);
RWTexture2D<uint> previous : register(u0);
RWTexture2D<uint> changed : register(u1);
groupshared uint tileMask;

[numthreads(16, 16, 1)]
void compare(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    if (index == 0) tileMask = 0;
    GroupMemoryBarrierWithGroupSync();

    uint w, h;
    previous.GetDimensions(w, h);
    uint2 start = group.xy * 64;
    uint mask = 0;
    for (uint y = thread.y; y < 64; y += 16) {
        for (uint x = thread.x; x < 64; x += 16) {
            uint2 p = start + uint2(x, y);
            if (any(p >= uint2(w, h))) continue;
            uint3 rgb = uint3(round(desktop.Load(int3(p, 0)).rgb * 255));
            uint color = rgb.x | (rgb.y << 8) | (rgb.z << 16);
            if (previous[p] == color) continue;
            previous[p] = color;
            mask |= 1u << (4 * (y / 16) + x / 16);
        }
    }
    if (mask) InterlockedOr(tileMask, mask);
    GroupMemoryBarrierWithGroupSync();
    if (index == 0) changed[group.xy] = tileMask;
}
