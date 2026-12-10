Texture2D<uint>   OccupiedTiles : register(t0);
RWByteAddressBuffer Worklist    : register(u0);

cbuffer QueueParams : register(b0) {
    uint MaxRadius;
};

groupshared uint GroupCount;
groupshared uint GroupOffset;

[numthreads(8, 8, 1)]
void main(uint3 thread : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    if (lane == 0u) GroupCount = 0u;
    GroupMemoryBarrierWithGroupSync();

    uint2 size;
    OccupiedTiles.GetDimensions(size.x, size.y);

    int2 first       = int2(8, 8);
    int2 last        = int2(0, 0);
    uint singleOwner = 0u;

    if (all(thread.xy < size)) {
        const int radius         = int(MaxRadius);
        uint      firstUniform   = 0u;
        bool      allUniformSame = thread.x > 0u && thread.y > 0u && thread.x + 1u < size.x && thread.y + 1u < size.y;

        [unroll]
        for (int y = -1; y <= 1; ++y) {
            [unroll]
            for (int x = -1; x <= 1; ++x) {
                const int2 relative    = int2(x, y);
                const uint data        = OccupiedTiles.Load(int3(int2(thread.xy) + relative, 0));
                const uint tileUniform = (data >> 16u) & 255u;
                if (x == -1 && y == -1) {
                    firstUniform = tileUniform;
                } else if (tileUniform != firstUniform) {
                    allUniformSame = false;
                }
                if (tileUniform == 0u) {
                    allUniformSame = false;
                }
                if (!data) continue;

                const uint tileOwner = data >> 24u;
                if (tileOwner == 0u || tileOwner == 255u) {
                    singleOwner = 255u;
                } else if (singleOwner == 0u) {
                    singleOwner = tileOwner;
                } else if (singleOwner != tileOwner) {
                    singleOwner = 255u;
                }

                const int2 base = relative * 8;
                const int2 lo   = max(0, base + int2(data & 15u, (data >> 4u) & 15u) - radius);
                const int2 hi   = min(8, base + int2((data >> 8u) & 15u, (data >> 12u) & 15u) + radius);
                if (all(lo < hi)) {
                    first = min(first, lo);
                    last  = max(last, hi);
                }
            }
        }

        if (allUniformSame) {
            first = int2(8, 8);
            last  = int2(0, 0);
        }
    }

    const bool active        = all(first < last);
    uint       offsetInGroup = 0u;
    if (active) InterlockedAdd(GroupCount, 1u, offsetInGroup);
    GroupMemoryBarrierWithGroupSync();

    if (lane == 0u && GroupCount != 0u) Worklist.InterlockedAdd(4u, GroupCount, GroupOffset);
    GroupMemoryBarrierWithGroupSync();

    if (active) {
        const uint packedTile   = thread.x | (thread.y << 16u);
        const uint packedSingle = (singleOwner > 0u && singleOwner < 255u) ? singleOwner : 0u;
        const uint bounds       = uint(first.x) | (uint(first.y) << 4u) | (uint(last.x) << 8u) | (uint(last.y) << 12u)
                                | (packedSingle << 16u);
        Worklist.Store2(16u + 8u * (GroupOffset + offsetInGroup), uint2(packedTile, bounds));
    }
}
