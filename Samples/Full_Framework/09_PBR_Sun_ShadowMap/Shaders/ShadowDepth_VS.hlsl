// Depth-only pass into the sun's shadow map: transforms by world * light view-projection.

struct ShadowDepthMat
{
    matrix WorldLightViewProjection;
};

ConstantBuffer<ShadowDepthMat> ShadowMatCB : register(b0);

// Same layout as Mesh::GetInputLayout(); the normal is unused here.
struct VertexPositionNormalTexture
{
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float2 TexCoord : TEXCOORD;
};

struct ShadowDepthVSOutput
{
    float2 TexCoord : TEXCOORD;
    float4 Position : SV_Position;
};

ShadowDepthVSOutput main(VertexPositionNormalTexture IN)
{
    ShadowDepthVSOutput OUT;
    OUT.Position = mul(ShadowMatCB.WorldLightViewProjection, float4(IN.Position, 1.0f));
    OUT.TexCoord = IN.TexCoord;
    return OUT;
}
