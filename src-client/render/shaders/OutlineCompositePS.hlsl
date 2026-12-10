Texture2D<float4> Coverage : register(t0);
Texture2D<float>  Depth    : register(t1);
Texture2D<uint2>  Owner    : register(t2);

cbuffer OutlineParams : register(b0) {
    uint  ReverseDepth;
    float WidthBias;
    float WidthSlope;
    uint  MaxOwner;
    float WidthScale;
    float HaloIntensity;
};

cbuffer OutlinePalette : register(b2) {
    uint4 Palette[64];
};

static const bool DarkEdge = OUTLINE_DARK_EDGE != 0;
static const bool Halo     = OUTLINE_HALO != 0;
#ifndef OUTLINE_WIDE
#define OUTLINE_WIDE 0
#endif

struct Fragment {
    float depth;
    uint  owner;
    float alpha;
};

struct Peaks {
    Fragment mainLine;
    Fragment dark;
    Fragment halo;
};

float normalizedDepth(float rawZ) {
    return ReverseDepth ? (1.0 - rawZ) : rawZ;
}

Fragment readCenter(int2 pixel) {
    Fragment center = {1.0, 0u, 0.0};
    float    alpha  = Coverage.Load(int3(pixel, 0)).a;
    if (alpha > 0.0) {
        uint owner = Owner.Load(int3(pixel, 0)).g;
        if (owner != 0u && owner <= MaxOwner) {
            center.alpha = alpha;
            center.owner = owner;
            center.depth = normalizedDepth(Depth.Load(int3(pixel, 0)));
        }
    }
    return center;
}

void accumulate(Fragment neighbor, float coverage, float weight, inout Fragment peak) {
    neighbor.alpha = coverage * saturate(weight);
    if (neighbor.alpha > peak.alpha
        || (neighbor.alpha > 0.0 && neighbor.alpha == peak.alpha && neighbor.depth < peak.depth)) {
        peak = neighbor;
    }
}

void expandAt(int2 nPixel, Fragment center, int radius, int maxLineR, inout Peaks peaks) {
    const float nAlpha = Coverage.Load(int3(nPixel, 0)).a;
    if (nAlpha <= 0.0) return;

    const uint nOwner = Owner.Load(int3(nPixel, 0)).g;
    if (nOwner == 0u || nOwner > MaxOwner) return;

    const float nDepth = normalizedDepth(Depth.Load(int3(nPixel, 0)));
    const float maxW   = OUTLINE_WIDE ? clamp(2.0 * WidthScale, 2.0, 4.0) : 2.0;
    const float nWidth = clamp(abs(mad(nDepth, WidthSlope, WidthBias)) * WidthScale, 0.0, maxW);
    if (nWidth == 0.0) return;

    float coverage = nAlpha;
    if (nOwner == center.owner) {
        coverage = saturate(coverage - center.alpha);
    } else if (center.owner != 0u && nDepth > center.depth + 2.0 / 16777215.0) {
        // Foreground entities occlude every ring, regardless of the owner's line width.
        return;
    }
    if (coverage <= 0.0) return;

    const Fragment neighbor = {nDepth, nOwner, nAlpha};
    const float    weight   = nWidth - float(radius - 1);
    if (radius <= maxLineR) accumulate(neighbor, coverage, weight, peaks.mainLine);
    if (radius <= maxLineR + 1 && (DarkEdge || Halo)) accumulate(neighbor, coverage, weight + 1.0, peaks.dark);
    if (radius <= maxLineR + 2 && Halo) accumulate(neighbor, coverage, weight + 2.0, peaks.halo);
}

void expandSingleAt(
    int2        nPixel,
    float       centerAlpha,
    int         radius,
    int         maxLineR,
    inout float edge,
    inout float darkAlpha,
    inout float haloAlpha
) {
    const float nAlpha   = Coverage.Load(int3(nPixel, 0)).a;
    const float coverage = saturate(nAlpha - centerAlpha);
    if (coverage <= 0.0) return;

    const float nDepth = normalizedDepth(Depth.Load(int3(nPixel, 0)));
    const float maxW   = OUTLINE_WIDE ? clamp(2.0 * WidthScale, 2.0, 4.0) : 2.0;
    const float nWidth = clamp(abs(mad(nDepth, WidthSlope, WidthBias)) * WidthScale, 0.0, maxW);
    if (nWidth == 0.0) return;

    const float weight = nWidth - float(radius - 1);
    if (radius <= maxLineR) edge = max(edge, coverage * saturate(weight));
    if (radius <= maxLineR + 1 && (DarkEdge || Halo)) darkAlpha = max(darkAlpha, coverage * saturate(weight + 1.0));
    if (radius <= maxLineR + 2 && Halo) haloAlpha = max(haloAlpha, coverage * saturate(weight + 2.0));
}

#if OUTLINE_WIDE
void expandLoop(int2 pixel, Fragment center, int radius, int maxLineR, inout Peaks peaks) {
    [loop]
    for (int x = -radius; x <= radius; ++x) {
        expandAt(pixel + int2(x, -radius), center, radius, maxLineR, peaks);
        expandAt(pixel + int2(x, radius), center, radius, maxLineR, peaks);
    }
    [loop]
    for (int y = 1 - radius; y < radius; ++y) {
        expandAt(pixel + int2(-radius, y), center, radius, maxLineR, peaks);
        expandAt(pixel + int2(radius, y), center, radius, maxLineR, peaks);
    }
}

void expandSingleLoop(
    int2        pixel,
    float       centerAlpha,
    int         radius,
    int         maxLineR,
    inout float edge,
    inout float darkAlpha,
    inout float haloAlpha
) {
    [loop]
    for (int x = -radius; x <= radius; ++x) {
        expandSingleAt(pixel + int2(x, -radius), centerAlpha, radius, maxLineR, edge, darkAlpha, haloAlpha);
        expandSingleAt(pixel + int2(x, radius), centerAlpha, radius, maxLineR, edge, darkAlpha, haloAlpha);
    }
    [loop]
    for (int y = 1 - radius; y < radius; ++y) {
        expandSingleAt(pixel + int2(-radius, y), centerAlpha, radius, maxLineR, edge, darkAlpha, haloAlpha);
        expandSingleAt(pixel + int2(radius, y), centerAlpha, radius, maxLineR, edge, darkAlpha, haloAlpha);
    }
}
#else
void expand(int2 pixel, Fragment center, int radius, inout Peaks peaks) {
    [unroll]
    for (int x = -radius; x <= radius; ++x) {
        expandAt(pixel + int2(x, -radius), center, radius, 2, peaks);
        expandAt(pixel + int2(x, radius), center, radius, 2, peaks);
    }
    [unroll]
    for (int y = 1 - radius; y < radius; ++y) {
        expandAt(pixel + int2(-radius, y), center, radius, 2, peaks);
        expandAt(pixel + int2(radius, y), center, radius, 2, peaks);
    }
}

void expandSingle(
    int2        pixel,
    float       centerAlpha,
    int         radius,
    inout float edge,
    inout float darkAlpha,
    inout float haloAlpha
) {
    [unroll]
    for (int x = -radius; x <= radius; ++x) {
        expandSingleAt(pixel + int2(x, -radius), centerAlpha, radius, 2, edge, darkAlpha, haloAlpha);
        expandSingleAt(pixel + int2(x, radius), centerAlpha, radius, 2, edge, darkAlpha, haloAlpha);
    }
    [unroll]
    for (int y = 1 - radius; y < radius; ++y) {
        expandSingleAt(pixel + int2(-radius, y), centerAlpha, radius, 2, edge, darkAlpha, haloAlpha);
        expandSingleAt(pixel + int2(radius, y), centerAlpha, radius, 2, edge, darkAlpha, haloAlpha);
    }
}
#endif

float4 main(float4 position : SV_Position, nointerpolation uint singleOwner : TEXCOORD0) : SV_Target {
    const int2 pixel = int2(position.xy);
#if OUTLINE_WIDE
    const int maxLineR  = (WidthScale > 1.5) ? 4 : 3;
    const int maxTotalR = Halo ? (maxLineR + 2) : (DarkEdge ? (maxLineR + 1) : maxLineR);
#endif

    if (singleOwner != 0u) {
        if (singleOwner > MaxOwner) discard;

        const uint index  = singleOwner - 1u;
        const uint packed = Palette[index >> 2u][index & 3u];
        if (!(packed & 0x01000000u)) discard;

        const float centerAlpha = Coverage.Load(int3(pixel, 0)).a;
        if (centerAlpha >= 1.0) discard;

        float edge      = 0.0;
        float darkAlpha = 0.0;
        float haloAlpha = 0.0;

#if OUTLINE_WIDE
        [loop]
        for (int r = 1; r <= maxTotalR; ++r) {
            expandSingleLoop(pixel, centerAlpha, r, maxLineR, edge, darkAlpha, haloAlpha);
            if (edge >= 1.0) break;
            if (r >= maxLineR && !Halo && darkAlpha >= 1.0) break;
            if (r >= maxLineR + 1 && Halo && darkAlpha >= 1.0 && haloAlpha >= 1.0) break;
        }
#else
        expandSingle(pixel, centerAlpha, 1, edge, darkAlpha, haloAlpha);
        if (edge < 1.0) {
            expandSingle(pixel, centerAlpha, 2, edge, darkAlpha, haloAlpha);
#if OUTLINE_DARK_EDGE || OUTLINE_HALO
            if (edge < 1.0 && darkAlpha < 1.0) {
                expandSingle(pixel, centerAlpha, 3, edge, darkAlpha, haloAlpha);
#if OUTLINE_HALO
                if (haloAlpha < 1.0) {
                    expandSingle(pixel, centerAlpha, 4, edge, darkAlpha, haloAlpha);
                }
#endif
            }
#endif
        }
#endif

        const float dark  = DarkEdge ? saturate(darkAlpha - edge) * 0.72 : 0.0;
        const float halo  = Halo
            ? saturate((saturate(haloAlpha - darkAlpha) * 0.13 + saturate(darkAlpha - edge) * 0.23) * HaloIntensity)
            : 0.0;
        const float tint  = saturate(edge + halo * (1.0 - edge) * (1.0 - dark));
        const float alpha = saturate(tint + dark * (1.0 - edge));
        if (alpha <= 0.0) discard;

        const uint  alphaBits  = (packed >> 25u) & 127u;
        const float ownerAlpha = alphaBits != 0u ? (float(alphaBits) / 127.0) : 1.0;
        const float outAlpha   = alpha * ownerAlpha;
        if (outAlpha <= 0.0) discard;

        const float3 color = float3((packed >> 16u) & 255u, (packed >> 8u) & 255u, packed & 255u) / 255.0;
        return float4(color * tint / alpha, outAlpha);
    }

    const Fragment center = readCenter(pixel);
    const Fragment empty  = {1.0, 0u, 0.0};
    Peaks          peaks  = {empty, empty, empty};

#if OUTLINE_WIDE
    [loop]
    for (int r = 1; r <= maxTotalR; ++r) {
        expandLoop(pixel, center, r, maxLineR, peaks);
        if (r >= 2 && peaks.mainLine.alpha >= 1.0) break;
    }
#else
    expand(pixel, center, 1, peaks);
    expand(pixel, center, 2, peaks);
#if OUTLINE_DARK_EDGE || OUTLINE_HALO
    if (peaks.mainLine.alpha < 1.0) {
        expand(pixel, center, 3, peaks);
#if OUTLINE_HALO
        expand(pixel, center, 4, peaks);
#endif
    }
#endif
#endif

    const float edge  = peaks.mainLine.alpha;
    const float dark  = DarkEdge ? saturate(peaks.dark.alpha - edge) * 0.72 : 0.0;
    const float halo  = Halo
        ? saturate((saturate(peaks.halo.alpha - peaks.dark.alpha) * 0.13 + saturate(peaks.dark.alpha - edge) * 0.23) * HaloIntensity)
        : 0.0;
    const uint  owner = edge > 0.0 ? peaks.mainLine.owner : (peaks.dark.alpha > 0.0 ? peaks.dark.owner : peaks.halo.owner);
    const float tint  = saturate(edge + halo * (1.0 - edge) * (1.0 - dark));
    const float alpha = saturate(tint + dark * (1.0 - edge));
    if (alpha <= 0.0 || owner == 0u || owner > MaxOwner) discard;

    const uint index  = owner - 1u;
    const uint packed = Palette[index >> 2u][index & 3u];
    if (!(packed & 0x01000000u)) discard;

    const uint  alphaBits  = (packed >> 25u) & 127u;
    const float ownerAlpha = alphaBits != 0u ? (float(alphaBits) / 127.0) : 1.0;
    const float outAlpha   = alpha * ownerAlpha;
    if (outAlpha <= 0.0) discard;

    const float3 color = float3((packed >> 16u) & 255u, (packed >> 8u) & 255u, packed & 255u) / 255.0;
    return float4(color * tint / alpha, outAlpha);
}
