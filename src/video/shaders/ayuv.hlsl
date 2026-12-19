Texture2D<float4> pixels : register(t0);
Buffer<float> planes : register(t1);
RWTexture2D<float4> outputImage : register(u0);

float4 decode709(float3 yuv)
{
    float3 c = (yuv * 255.0 - float3(16, 128, 128)) / float3(219, 224, 224);
    return float4(c.x + 1.5748 * c.z, c.x - 0.187324 * c.y - 0.468124 * c.z, c.x + 1.8556 * c.y, 1);
}

[numthreads(8, 8, 1)]
void packAyuv(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    outputImage.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    pixels.GetDimensions(w, h);
    float3 rgb = pixels.Load(int3(min(id.xy, uint2(w-1, h-1)), 0)).rgb;
    float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    float u = (rgb.b - y) / 1.8556;
    float v = (rgb.r - y) / 1.5748;
    // DXGI AYUV aliases R8G8B8A8 in V, U, Y, A byte order.
    outputImage[id.xy] = float4(128 + 224*v, 128 + 224*u, 16 + 219*y, 255) / 255.0;
}

[numthreads(8, 8, 1)]
void unpackAyuv(uint3 id : SV_DispatchThreadID)
{
    uint w, h;
    outputImage.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    outputImage[id.xy] = decode709(pixels.Load(int3(id.xy, 0)).bgr);
}

[numthreads(8, 8, 1)]
void unpackPlanes(uint3 id : SV_DispatchThreadID)
{
    uint w, h, count;
    outputImage.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    planes.GetDimensions(count);
    uint plane = count / 3;
    uint offset = id.y * (plane / h) + id.x;
    outputImage[id.xy] = decode709(float3(planes[offset], planes[plane + offset], planes[2 * plane + offset]));
}
