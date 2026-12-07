// Shows a single-channel texture as grayscale (AO_Raw / AO_Blurred / ShadowMap debug views).

struct PSIn
{
    float2 TexCoord : TEXCOORD;
    float4 Position : SV_Position;
};

Texture2D<float> Source : register(t0);
SamplerState PointClampSampler : register(s0);

float4 main(PSIn input) : SV_Target
{
    float value = Source.Sample(PointClampSampler, input.TexCoord);
    return float4(value.xxx, 1.0);
}
