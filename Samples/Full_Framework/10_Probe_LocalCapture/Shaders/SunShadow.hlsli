#ifndef SUN_SHADOW_HLSLI
#define SUN_SHADOW_HLSLI

// Sun shadow lookup (one orthographic map fitted to the scene, standard depth, 1.0 = lit).
// The resources are passed in, so a later pass (probe capture, ray-traced comparison) can bind the map to its own registers.
// Lives in the Sample10 folder for now: the sample after this one copies it, and it moves to Framework/Shaders
// once a second sample needs it. The C++ mirror of ShadowParams is in Sample10.cpp.

struct ShadowParams
{
    matrix ShadowViewProjection;   // world space -> shadow clip space (orthographic, w == 1)
    //----------(16*4 byte boundary) -------
    float DepthBias;               // in shadow depth units [0,1] (the C++ side converts from texels)
    float NormalOffsetWS;          // world units, pushes the receiver along its normal
    float PCFRadiusTexels;         // 0 = a single bilinear compare tap
    float InvShadowMapSize;        // 1 / texels per side
    //----------(16 byte boundary) -------
    uint  ShadowsEnabled;          // 0 = everything is lit
    uint  _Pad0;
    uint  _Pad1;
    uint  _Pad2;
};

// Fraction of the sun that reaches posWS: 0 = fully shadowed, 1 = fully lit. NdotL is NOT included.
float SunShadowFactor(Texture2D<float> shadowMap, SamplerComparisonState shadowCmp, ShadowParams p, float3 posWS, float3 normalWS)
{
    if (p.ShadowsEnabled == 0)
    {
        return 1.0;
    }

    float4 clip = mul(p.ShadowViewProjection, float4(posWS + normalWS * p.NormalOffsetWS, 1.0));
    float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
    float refDepth = clip.z - p.DepthBias;

    // Depth >= 1 is outside the fitted box. The box contains the scene, so this only happens through rounding or the
    // normal offset; compared with the cleared 1.0 it would read as shadowed, so treat it as lit.
    if (refDepth >= 1.0)
    {
        return 1.0;
    }

    if (p.PCFRadiusTexels <= 0.0)
    {
        return shadowMap.SampleCmpLevelZero(shadowCmp, uv, refDepth);
    }

    // 4x4 taps, each already a bilinear 2x2 compare (hardware PCF): a smooth kernel about 5 texels wide at radius 1.5.
    // The tap spacing is radius / 1.5 texels, so above radius ~2.5 the taps get sparser than their footprint (ImGui stops there).
    float2 stepUV = (p.PCFRadiusTexels / 1.5) * p.InvShadowMapSize;
    float sum = 0.0;
    [unroll] for (int y = 0; y < 4; ++y)
    {
        [unroll] for (int x = 0; x < 4; ++x)
        {
            sum += shadowMap.SampleCmpLevelZero(shadowCmp, uv + (float2(x, y) - 1.5) * stepUV, refDepth);
        }
    }
    return sum / 16.0;
}

#endif
