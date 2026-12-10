Texture2D<float4> Coverage : register(t0);
Texture2D<uint2>  Owner    : register(t1);
SamplerState      PointClamp : register(s0);

uint main(float4 position : SV_Position) : SV_Target {
    uint2 size;
    Coverage.GetDimensions(size.x, size.y);
    const uint2  base  = uint2(position.xy) * 8u;
    const float2 texel = 1.0 / float2(size);

    uint2 first     = uint2(8u, 8u);
    uint2 last      = uint2(0u, 0u);
    bool  allOpaque = true;

    [unroll]
    for (uint y = 1u; y < 8u; y += 2u) {
        [unroll]
        for (uint x = 1u; x < 8u; x += 2u) {
            const uint2  center = uint2(x, y);
            const float4 g      = Coverage.GatherAlpha(PointClamp, (base + center) * texel);
            if (any(g > 0.0)) {
                first = min(first, center - 1u);
                last  = max(last, center + 1u);
            }
            allOpaque = allOpaque && all(g >= 254.5 / 255.0);
        }
    }

    if (!last.x) return 0u;

    uint uniformOwner    = 0u;
    uint tileSingleOwner = 0u;
    if (allOpaque && all(base + 8u <= size)) {
        const uint candidate = Owner.Load(int3(base, 0)).g;
        if (candidate != 0u && candidate <= 254u) {
            bool same = true;
            for (uint oy = 0u; oy < 8u && same; ++oy) {
                for (uint ox = 0u; ox < 8u; ++ox) {
                    if (Owner.Load(int3(base + uint2(ox, oy), 0)).g != candidate) {
                        same = false;
                        break;
                    }
                }
            }
            if (same) {
                uniformOwner    = candidate;
                tileSingleOwner = candidate;
            } else {
                tileSingleOwner = 255u;
            }
        } else {
            tileSingleOwner = 255u;
        }
    } else {
        const uint2 bound = min(last, size - base);
        for (uint oy = first.y; oy < bound.y && tileSingleOwner != 255u; ++oy) {
            for (uint ox = first.x; ox < bound.x; ++ox) {
                const int3 coord = int3(base + uint2(ox, oy), 0);
                if (Coverage.Load(coord).a > 0.0) {
                    const uint owner = Owner.Load(coord).g;
                    if (owner == 0u || owner > 254u) {
                        tileSingleOwner = 255u;
                        break;
                    }
                    if (tileSingleOwner == 0u) {
                        tileSingleOwner = owner;
                    } else if (tileSingleOwner != owner) {
                        tileSingleOwner = 255u;
                        break;
                    }
                }
            }
        }
    }

    return first.x | (first.y << 4u) | (last.x << 8u) | (last.y << 12u) | (uniformOwner << 16u)
         | (tileSingleOwner << 24u);
}
