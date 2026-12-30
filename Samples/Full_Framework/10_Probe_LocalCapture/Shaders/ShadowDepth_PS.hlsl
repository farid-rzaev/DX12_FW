#include "AlphaTest.hlsli"

// Alpha test only: the depth comes from the rasterizer, there is no color output.
Texture2D    DiffuseTexture    : register(t0);
SamplerState LinearWrapSampler : register(s0);

void main(float2 TexCoord : TEXCOORD)
{
    // Mip 0 on purpose: a mip-filtered alpha drifts towards the texture's average. A leaf texture that is
    // mostly holes can still average e.g. 0.3, above ALPHA_TEST_THRESHOLD (0.1), and the smallest mip is a
    // single texel of that average. The test would then pass everywhere and the leaf would cast a solid quad.
    clip(DiffuseTexture.SampleLevel(LinearWrapSampler, TexCoord, 0).a - ALPHA_TEST_THRESHOLD);
}
