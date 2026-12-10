ByteAddressBuffer Worklist : register(t4);

cbuffer Surface : register(b1) {
    uint Width;
    uint Height;
};

struct VSOut {
    float4               position    : SV_Position;
    nointerpolation uint singleOwner : TEXCOORD0;
};

VSOut main(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    static const uint2 corners[6] = {
        uint2(0, 0), uint2(1, 0), uint2(0, 1),
        uint2(0, 1), uint2(1, 0), uint2(1, 1)
    };
    const uint2  entry = Worklist.Load2(16u + 8u * instance);
    const uint2  tile  = uint2(entry.x & 65535u, entry.x >> 16u);
    const uint2  first = uint2(entry.y & 15u, (entry.y >> 4u) & 15u);
    const uint2  last  = uint2((entry.y >> 8u) & 15u, (entry.y >> 12u) & 15u);
    const uint2  pixel = tile * 8u + first + corners[vertex] * (last - first);
    const float2 uv    = float2(pixel) / float2(Width, Height);

    VSOut result;
    result.position    = float4(2.0 * uv.x - 1.0, 1.0 - 2.0 * uv.y, 0.0, 1.0);
    result.singleOwner = (entry.y >> 16u) & 255u;
    return result;
}
