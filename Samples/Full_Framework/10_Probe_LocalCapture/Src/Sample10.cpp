#include "Sample10.h"
#include "Stages/DeferredStages.h"
#include "Stages/SSAOStages.h"

#include <Framework/Application.h>
#include <Framework/CommandQueue.h>
#include <Framework/CommandList.h>

#include <Framework/Gameplay/Light.h>
#include <Framework/Material/Material.h>

#include <Framework/Common/Helpers.h>

#include <wrl.h>
using namespace Microsoft::WRL;

#include <Framework/3RD_Party/D3D/d3dx12.h>
#include <DirectXColors.h>
#include <DirectXMath.h>

using namespace DirectX;

#include <algorithm> // For std::min and std::max.
#include <cfloat>
#include <cmath>
#include <cstring>   // For memcmp.
#include <random>
#include <tuple>
#include <unordered_map>
#if defined(min)
#undef min
#endif

#if defined(max)
#undef max
#endif


// =====================================================================================
//								        Structs
// =====================================================================================


struct Mat
{
    XMMATRIX ModelMatrix;
    XMMATRIX ModelViewMatrix;
    XMMATRIX InverseTransposeModelMatrix;
    XMMATRIX ModelViewProjectionMatrix;
};

struct DeferredLightingCommon
{
    XMMATRIX InverseViewProjectionMatrix;
    
    XMFLOAT3 CameraPositionWS;
	uint32_t LightingViewMode;

    DirectionalLight Sun; // 32 bytes, mirrors DirectionalLight in DeferredLighting_PS.hlsl

    uint32_t NumPointLights;
    uint32_t NumSpotLights;
	uint32_t _Padding[2]; // Pad to 16-byte boundary
};
static_assert(sizeof(DeferredLightingCommon) == 128, "Must match DeferredLightingCommon in DeferredLighting_PS.hlsl");

// Mirrors ShadowParams in SunShadow.hlsli (96 bytes).
struct ShadowParams
{
    XMMATRIX ShadowViewProjection;

    float    DepthBias;          // shadow depth units [0,1]
    float    NormalOffsetWS;     // world units
    float    PCFRadiusTexels;
    float    InvShadowMapSize;

    uint32_t ShadowsEnabled;
    uint32_t _Pad[3];
};
static_assert(sizeof(ShadowParams) == 96, "Must match ShadowParams in SunShadow.hlsli");

// Mirrors cbuffer ShadowDepthMat in ShadowDepth_VS.hlsl.
struct ShadowDepthMat
{
    XMMATRIX WorldLightViewProjection;
};

// Mirrors cbuffer SSAOParams in SSAO_PS.hlsl.
struct SSAOParams
{
    XMMATRIX InvProjection;
    XMMATRIX View;
    XMMATRIX Projection;

    XMFLOAT2 NoiseScale;
    float    Radius;
    float    Bias;

    float    Power;
    float    Intensity;
    XMFLOAT2 _Pad0;

    XMFLOAT4 Kernel[SSAO_KERNEL_SIZE];
};

// Mirrors cbuffer BlurParams in SSAOBlur_PS.hlsl.
struct SSAOBlurParams
{
    XMFLOAT2 TexelSize;
    XMFLOAT2 Direction;

    float SpatialSigma;
    float DepthSigma;
    float NormalSigma;
    float _Pad0;
};

enum TonemapMethod : uint32_t
{
    TM_Linear,
    TM_Reinhard,
    TM_ReinhardSq,
    TM_ACESFilmic,
};

struct TonemapParameters
{
    TonemapParameters()
        : TonemapMethod(TM_Reinhard)
        , Exposure(0.0f)
        , MaxLuminance(1.0f)
        , K(1.0f)
        , A(0.22f)
        , B(0.3f)
        , C(0.1f)
        , D(0.2f)
        , E(0.01f)
        , F(0.3f)
        , LinearWhite(11.2f)
        , Gamma(2.2f)
    {}

    // The method to use to perform tonemapping.
    TonemapMethod TonemapMethod;
    // Exposure should be expressed as a relative exposure value (-2, -1, 0, +1, +2 )
    float Exposure;

    // The maximum luminance to use for linear tonemapping.
    float MaxLuminance;

    // Reinhard constant. Generally this is 1.0.
    float K;

    // ACES Filmic parameters
    // See: https://www.slideshare.net/ozlael/hable-john-uncharted2-hdr-lighting/142
    float A; // Shoulder strength
    float B; // Linear strength
    float C; // Linear angle
    float D; // Toe strength
    float E; // Toe Numerator
    float F; // Toe denominator
    // Note E/F = Toe angle.
    float LinearWhite;
    float Gamma;
};


// =====================================================================================
//								        Globals
// =====================================================================================


TonemapParameters g_TonemapParameters;


// =====================================================================================
//								      Helper Funcs
// =====================================================================================


// Clamp a value between a min and max range.
template<typename T>
constexpr const T& clamp(const T& val, const T& min = T(0), const T& max = T(1))
{
    return val < min ? min : val > max ? max : val;
}

// Builds a look-at (world) matrix from a point, up and direction vectors.
XMMATRIX XM_CALLCONV LookAtMatrix(FXMVECTOR Position, FXMVECTOR Direction, FXMVECTOR Up)
{
    assert(!XMVector3Equal(Direction, XMVectorZero()));
    assert(!XMVector3IsInfinite(Direction));
    assert(!XMVector3Equal(Up, XMVectorZero()));
    assert(!XMVector3IsInfinite(Up));

    XMVECTOR R2 = XMVector3Normalize(Direction);

    XMVECTOR R0 = XMVector3Cross(Up, R2);
    R0 = XMVector3Normalize(R0);

    XMVECTOR R1 = XMVector3Cross(R2, R0);

    XMMATRIX M(R0, R1, R2, Position);

    return M;
}


// Fit of the sun's orthographic shadow map to the scene.
struct DirectionalShadowFit
{
    XMMATRIX ViewProjection;     // world -> shadow clip space
    float    TexelWorldSize;     // world units per shadow texel (the larger of the two sides)
    float    DepthRangeWorld;    // world length of the box along the light direction
};

// Builds the sun's view-projection from the scene's world bounds and the direction TOWARD the sun.
// 1. A function of (bounds, direction) on purpose: it is called every frame, so a scene whose bounds or sun change
//    (animation, later stages) needs no other code.
// 2. The 8 corners of the world AABB are moved into the sun camera's space (x right, y up, z away from the sun);
//    their min/max form the orthographic box. Its near plane (lo.z) touches the AABB corner closest to the sun,
//    its far plane (hi.z) the corner furthest from it; they become shadow depth 0 and 1.
//    A bounding sphere would keep the map's world size constant while the sun rotates, but it covers more area for
//    Sponza (a long, flat hall): about 35% more at the default sun, up to ~2.5x for a high sun. Every texel would
//    be coarser.
// 3. The map is square but the box is not, so a texel is rectangular in world units. TexelWorldSize is the larger
//    side: the biases are given in texels and must cover the coarser axis.
// 4. Margins (padTexels on x/y, 1% on z): see the comments where they are applied.
static DirectionalShadowFit FitDirectionalShadow(const BoundingBox& boundsWS, FXMVECTOR towardSun, uint32_t mapSize, float padTexels)
{
    const XMVECTOR dir = XMVector3Normalize(towardSun);
    // Looking straight down (or up) makes (0,1,0) a degenerate up vector.
    const XMVECTOR up  = std::fabs(XMVectorGetY(dir)) > 0.99f ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
    const XMMATRIX view = XMMatrixLookToLH(XMLoadFloat3(&boundsWS.Center), XMVectorNegate(dir), up);

    XMFLOAT3 corners[BoundingBox::CORNER_COUNT];
    boundsWS.GetCorners(corners);

    XMVECTOR mn = XMVectorReplicate(FLT_MAX);
    XMVECTOR mx = XMVectorReplicate(-FLT_MAX);
    for (const XMFLOAT3& corner : corners)
    {
        const XMVECTOR p = XMVector3TransformCoord(XMLoadFloat3(&corner), view);
        mn = XMVectorMin(mn, p);
        mx = XMVectorMax(mx, p);
    }

    XMFLOAT3 lo, hi;
    XMStoreFloat3(&lo, mn);
    XMStoreFloat3(&hi, mx);

    const float texelX = (hi.x - lo.x) / mapSize;
    const float texelY = (hi.y - lo.y) / mapSize;
    // Margin on x/y, in texels because the PCF kernel's reach is in texels: the taps of a point at the box's edge
    // stay inside the map (see the call site for the budget). If a tap still lands outside, the SAMPLER returns its
    // white border (1.0 = lit), so that border must stay white. The shadow result is the same either way: the border
    // equals an empty texel, and nothing casts a shadow beyond the scene's box.
    lo.x -= padTexels * texelX;  hi.x += padTexels * texelX;
    lo.y -= padTexels * texelY;  hi.y += padTexels * texelY;

    // Margin on z, a fraction of the range because the concern is floating-point rounding, not a sampling footprint.
    // The box is exact, so a point exactly on the near or far plane could end up just outside depth [0, 1]. Both
    // outcomes would be light leaks, not holes: near side, a caster is clipped in the shadow pass, so receivers behind
    // it stay lit; far side, a receiver hits the "behind the far plane" early-out in SunShadowFactor, which returns
    // 1.0 (lit; the pixel is still shaded, not discarded).
    const float padZ = 0.01f * (hi.z - lo.z);
    lo.z -= padZ;                hi.z += padZ;

    DirectionalShadowFit fit;
    fit.ViewProjection  = view * XMMatrixOrthographicOffCenterLH(lo.x, hi.x, lo.y, hi.y, lo.z, hi.z);
    fit.TexelWorldSize  = (std::max)(hi.x - lo.x, hi.y - lo.y) / mapSize;
    fit.DepthRangeWorld = hi.z - lo.z;
    return fit;
}


// =====================================================================================
//								        Sample
// =====================================================================================

XMMATRIX Sample10::SceneWorldMatrix()
{
    // See the comment at the declaration in Sample10.h.
    return XMMatrixScaling(0.1f, 0.1f, 0.1f);
}


Sample10::Sample10()
    : Game()
    , m_ScissorRect(CD3DX12_RECT(0, 0, LONG_MAX, LONG_MAX))
    , m_Forward(0)
    , m_Backward(0)
    , m_Left(0)
    , m_Right(0)
    , m_Up(0)
    , m_Down(0)
    , m_Pitch(0)
    , m_Yaw(0)
    , m_AnimateLights(false)
    , m_Shift(false)
    , m_Width(0)
    , m_Height(0)
    , m_RenderScale(1.0f)
{
    m_pAlignedCameraData = (CameraData*)_aligned_malloc(sizeof(CameraData), 16);
    if (m_pAlignedCameraData)
    {
        m_pAlignedCameraData->m_InitialCamPos = m_Camera.get_Translation();
        m_pAlignedCameraData->m_InitialCamRot = m_Camera.get_Rotation();
        m_pAlignedCameraData->m_InitialFov = m_Camera.get_FoV();
    }
}

Sample10::~Sample10()
{
    _aligned_free(m_pAlignedCameraData);
}

bool Sample10::Initialize(const wchar_t* windowTitle, int width, int height, bool vSync)
{
    if (!Game::Initialize(windowTitle, width, height, vSync)) return false;

    ResizeEventArgs resizeEventArgs(width, height);
    OnResize(resizeEventArgs);

    XMVECTOR cameraPos = XMVectorSet(10, 10, -20, 1);
    XMVECTOR cameraTarget = XMVectorSet(0, 5, 0, 1);
    XMVECTOR cameraUp = XMVectorSet(0, 1, 0, 0);

    m_Camera.set_LookAt(cameraPos, cameraTarget, cameraUp);
    m_Camera.set_Projection(45.0f, width / (float)height, 0.1f, 200.0f);

    return true;
}

bool Sample10::LoadContent()
{
    auto& app = Application::Get();
    auto  device = app.GetDevice();

    auto& copyCommandQueue = app.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_COPY);
    auto  copyCommandList = copyCommandQueue.GetCommandList();

    auto& computeCommandQueue = app.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE);
    auto  computeCommandList = computeCommandQueue.GetCommandList();

    // Set solution dir as current working dirrectory
    std::wstring exePath = GetExePath();
    ThrowIfFailed(exePath.empty() == false, "Can't find the .exe path!");
    // --
    SetWorkingDirToSolutionDir(exePath);

    // Load some textures
    copyCommandList->LoadTextureFromFile(m_DefaultTexture, L"Assets/Textures/DefaultWhite.bmp");
    copyCommandList->LoadTextureFromFile(m_GraceCathedralPanoTexture, L"Assets/Textures/grace-new.hdr");

    // Create Meshes
    m_SphereMesh = Mesh::CreateSphere(*copyCommandList);
    m_ConeMesh = Mesh::CreateCone(*copyCommandList);

    // Create an inverted (reverse winding order) cube so the insides are not clipped.
    m_SkyboxMesh = Mesh::CreateCube(*copyCommandList, 1.0f, true);

	// Load Sponza model with multiple mesh parts, materials, and textures.
    {
        m_LoadedMeshParts = AssimpLoader::Load(*copyCommandList, L"Assets/Models/glTF/Sponza.gltf", m_DefaultTexture);

        // [OPT_2] Sort the loaded mesh parts by their textures to minimize texture binding changes when rendering.
        // Every part owns its own Texture object, so "same texture" means the same D3D12 resource (shared through
        // the texture cache when two parts use the same file).
        // The resources are numbered by first use instead of compared by address: addresses differ every run, and
        // where two parts overlap at exactly the same depth the draw order decides which one is visible.
        std::unordered_map<ID3D12Resource*, size_t> textureIds;
        for (const LoadedMeshPart& part : m_LoadedMeshParts)
        {
            for (const Texture* texture : { &part.diffuseTexture, &part.metalnessTexture, &part.roughnessTexture })
            {
                textureIds.emplace(texture->GetD3D12Resource().Get(), textureIds.size());
            }
        }

        auto textureKey = [&textureIds](const LoadedMeshPart& part)
        {
            return std::make_tuple(textureIds.at(part.diffuseTexture.GetD3D12Resource().Get()),
                                   textureIds.at(part.metalnessTexture.GetD3D12Resource().Get()),
                                   textureIds.at(part.roughnessTexture.GetD3D12Resource().Get()));
        };
        std::stable_sort(m_LoadedMeshParts.begin(), m_LoadedMeshParts.end(),
            [&textureKey](const LoadedMeshPart& a, const LoadedMeshPart& b)
            {
                return textureKey(a) < textureKey(b);
            });

        // World-space bounds of the whole scene: the sun's shadow map is fitted to them.
        const XMMATRIX world = SceneWorldMatrix();
        bool first = true;
        for (const LoadedMeshPart& part : m_LoadedMeshParts)
        {
            BoundingBox partBounds;
            part.boundingBox.Transform(partBounds, world);
            if (first) { m_SceneBoundsWS = partBounds; first = false; }
            else       { BoundingBox::CreateMerged(m_SceneBoundsWS, m_SceneBoundsWS, partBounds); }
        }
    }

    // Create a Cubemap for the HDR panorama.
    {
        auto cubemapDesc                = m_GraceCathedralPanoTexture.GetD3D12ResourceDesc();
        cubemapDesc.Width               = cubemapDesc.Height = 1024;
        cubemapDesc.DepthOrArraySize    = 6;
        cubemapDesc.MipLevels           = 0;   // FULL mip chain       

        m_GraceCathedralCubemap = Texture(cubemapDesc, nullptr, TextureUsage::Albedo, L"Grace Cathedral Cubemap");

        // Convert the 2D panorama to a 3D cubemap.
        computeCommandList->PanoToCubemap(m_GraceCathedralPanoTexture, m_GraceCathedralCubemap);
    }

	// IBL Precomputation 
    {
        BakeIBL(computeCommandList, m_GraceCathedralCubemap, m_IrradianceCubemap, m_SpecularPrefilterCubemap, m_BrdfLut);
    }
    
    // [Render Target] - create an HDR intermediate RT

    DXGI_FORMAT HDRFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    DXGI_FORMAT depthBufferFormat = DXGI_FORMAT_R32_TYPELESS;

    // Create an off-screen render target with a single color buffer and a depth buffer.
    // Array size of 1, and 1 mip level since this is an off-screen render target that won't be sampled from.
	auto colorDesc = CD3DX12_RESOURCE_DESC::Tex2D(HDRFormat, m_Width, m_Height, 1, 1);  
    colorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    D3D12_CLEAR_VALUE colorClearValue;
    colorClearValue.Format = colorDesc.Format;
    colorClearValue.Color[0] = 0.4f;
    colorClearValue.Color[1] = 0.6f;
    colorClearValue.Color[2] = 0.9f;
    colorClearValue.Color[3] = 1.0f;

    Texture HDRTexture = Texture(colorDesc, &colorClearValue, TextureUsage::RenderTarget, L"HDR Texture");

    // Create a depth buffer for the HDR render target.
    auto depthDesc = CD3DX12_RESOURCE_DESC::Tex2D(depthBufferFormat, m_Width, m_Height, 1, 1);
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE depthClearValue;
	depthClearValue.Format = depthDesc.Format;
    depthClearValue.DepthStencil = { 1.0f, 0 };

    // Making depth buffer shared_ptr as GBuffer RT and HDR RT are having shared ownership of the buffer
    std::shared_ptr<Texture> sharedDepthTexture = std::make_shared<Texture>(depthDesc, &depthClearValue, TextureUsage::Depth, L"Depth Render Target");

    // Attach the HDR texture to the HDR render target.
    m_HDRRenderTarget.AttachTexture(AttachmentPoint::Color0, HDRTexture);
    m_HDRRenderTarget.AttachTextureShared(AttachmentPoint::DepthStencil, sharedDepthTexture);

    m_HDRColorOnlyRT.AttachTextureShared(AttachmentPoint::Color0, m_HDRRenderTarget.GetTextures()[AttachmentPoint::Color0]);

    // [Render Target] - create G-Buffer RT with multiple color attachments
    {
        DXGI_FORMAT gbufferFormats[NUM_GBUFFER_RTS] = {
            DXGI_FORMAT_R8G8B8A8_UNORM,     // Albedo(RGB) + AO(A)
			DXGI_FORMAT_R10G10B10A2_UNORM,  // Oct-encoded world-space Normal(RG), unused(BA)
			DXGI_FORMAT_R8G8B8A8_UNORM,     // Roughness + Metalness + Emissive (RGB), unused (A)
        };

        // Just one mip is enough.
        auto colorDesc = CD3DX12_RESOURCE_DESC::Tex2D(gbufferFormats[0], m_Width, m_Height, 1, 1);
        colorDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        // --
        colorClearValue.Format = gbufferFormats[0];
        colorClearValue.Color[0] = 0.0f;
        colorClearValue.Color[1] = 0.0f;
        colorClearValue.Color[2] = 0.0f;
        colorClearValue.Color[3] = 0.0f;
        // --
        Texture gbufferRT0 = Texture(colorDesc, &colorClearValue, TextureUsage::RenderTarget, L"GBuffer RT0");
    
		colorDesc.Format = gbufferFormats[1];
        colorClearValue.Format = gbufferFormats[1];
        Texture gbufferRT1 = Texture(colorDesc, &colorClearValue, TextureUsage::RenderTarget, L"GBuffer RT1");

        colorDesc.Format = gbufferFormats[2];
        colorClearValue.Format = gbufferFormats[2];
        Texture gbufferRT2 = Texture(colorDesc, &colorClearValue, TextureUsage::RenderTarget, L"GBuffer RT2");

        // Create G-Buffer with multiple render targets
        m_GBufferRT.AttachTexture(AttachmentPoint::Color0, gbufferRT0);
        m_GBufferRT.AttachTexture(AttachmentPoint::Color1, gbufferRT1);
        m_GBufferRT.AttachTexture(AttachmentPoint::Color2, gbufferRT2);
        m_GBufferRT.AttachTextureShared(AttachmentPoint::DepthStencil, sharedDepthTexture);
    }

    // [Render Target] - the sun's shadow map: depth only, never resized.
    // R32_TYPELESS lets the same resource be a D32_FLOAT depth target and an R32_FLOAT shader resource.
    {
        auto shadowDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32_TYPELESS, SHADOW_MAP_SIZE, SHADOW_MAP_SIZE, 1, 1);
        shadowDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

        D3D12_CLEAR_VALUE shadowClear;
        shadowClear.Format = shadowDesc.Format;
        shadowClear.DepthStencil = { 1.0f, 0 };

        m_SunShadowMap.AttachTexture(AttachmentPoint::DepthStencil, Texture(shadowDesc, &shadowClear, TextureUsage::Depth, L"Sun Shadow Map"));
    }

    // [Render Target] - SSAO raw + blur ping-pong targets (R8_UNORM, no depth)
    {
        auto aoDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8_UNORM, m_Width, m_Height, 1, 1);
        aoDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_CLEAR_VALUE aoClearValue;
        aoClearValue.Format   = DXGI_FORMAT_R8_UNORM;
        aoClearValue.Color[0] = 1.0f;   // 1 = unoccluded
        aoClearValue.Color[1] = 1.0f;
        aoClearValue.Color[2] = 1.0f;
        aoClearValue.Color[3] = 1.0f;

        m_SSAORawRT.AttachTexture(AttachmentPoint::Color0, Texture(aoDesc, &aoClearValue, TextureUsage::RenderTarget, L"SSAO Raw"));
        m_SSAOBlurPingRT.AttachTexture(AttachmentPoint::Color0, Texture(aoDesc, &aoClearValue, TextureUsage::RenderTarget, L"SSAO Blur Ping"));
        m_SSAOBlurRT.AttachTexture(AttachmentPoint::Color0, Texture(aoDesc, &aoClearValue, TextureUsage::RenderTarget, L"SSAO Blurred"));
    }

    // [Texture] - 4x4 SSAO noise (random rotations in the tangent plane)
    {
        auto noiseDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, 4, 4, 1, 1);
        m_SSAONoiseTexture = Texture(noiseDesc, nullptr, TextureUsage::Albedo, L"SSAO Noise");

        // SSAO_PS decodes with *2-1, so store [0,1]; z = 0.5 decodes to 0 (tangent plane).
        std::mt19937 rng(1337);
        std::uniform_real_distribution<float> dist01(0.0f, 1.0f);

        XMFLOAT4 noise[16];
        for (auto& n : noise)
        {
            n = XMFLOAT4(dist01(rng), dist01(rng), 0.5f, 0.0f);
        }

        D3D12_SUBRESOURCE_DATA subresource;
        subresource.pData      = noise;
        subresource.RowPitch   = 4 * sizeof(XMFLOAT4);
        subresource.SlicePitch = subresource.RowPitch * 4;

        copyCommandList->CopyTextureSubresource(m_SSAONoiseTexture, 0, 1, &subresource);
    }

    // [SSAO] -   kernel in tangent space (+Z = surface normal)
    {
        std::mt19937 rng(42);
        std::uniform_real_distribution<float> dist01(0.0f, 1.0f);

        for (uint32_t i = 0; i < SSAO_KERNEL_SIZE; ++i)
        {
            XMVECTOR v = XMVectorSet(dist01(rng) * 2.0f - 1.0f,
                                     dist01(rng) * 2.0f - 1.0f,
                                     dist01(rng),
                                     0.0f);

            // Normalaize the vector to get a random direction on the UNIT hemisphere.
            // dist01(rng) - scales the unit vector by a random distance between 0 and 1.
            // We want samples distributed at varying distances from the surface, not just on the hemisphere's outer shell. 
            // This creates a volume of samples to check for occlusion.
            v = XMVector3Normalize(v) * dist01(rng);

            // Cluster samples near the origin - occluders close to the surface matter most.
            float scale = (float)i / SSAO_KERNEL_SIZE;
            scale = 0.1f + scale * scale * 0.9f;

            XMStoreFloat4(&m_SSAOKernel[i], v * scale);
        }
    }

    // [SKYBOX / G-BUFFER / LIGHTING / TONEMAP] - stages built from stage descs + shader reflection
    {
        m_SkyboxStage.Create(MakeSkyboxStageDesc(m_HDRRenderTarget));
        m_GBufferStage.Create(MakeGBufferStageDesc(m_GBufferRT));
        m_DeferredLightingStage.Create(MakeDeferredLightingStageDesc(m_HDRColorOnlyRT));
        m_TonemapStage.Create(MakeTonemapStageDesc(app.GetRenderTarget()));
    }

    // [SSAO / SHADOWS] - stages built from stage descs + shader reflection
    {
        m_SSAOStage.Create(MakeSSAOStageDesc(m_SSAORawRT));
        m_SSAOBlurStage.Create(MakeSSAOBlurStageDesc(m_SSAOBlurRT));

        // Shared by the SSAO debug views (AO_Raw / AO_Blurred) and the ShadowMap debug view.
        m_DebugGrayStage.Create(MakeDebugGrayStageDesc(m_HDRColorOnlyRT));

        m_ShadowDepthStage.Create(MakeShadowDepthStageDesc(m_SunShadowMap));
    }

    PixProfiler& profiler = Application::Get().GetPixProfiler();
    PIX_BEGIN_GPU_CAPTURE(profiler, g_CaptureGPUTraceOnLoadAssets);
    {
        auto fenceValue = copyCommandQueue.ExecuteCommandList(copyCommandList);
        copyCommandQueue.WaitForFenceValue(fenceValue);
        
        fenceValue = computeCommandQueue.ExecuteCommandList(computeCommandList);
        computeCommandQueue.WaitForFenceValue(fenceValue);

	    // Wait for Compute queue to finish the cubemap generation before we start rendering.
        //copyCommandQueue.Flush();
    }
    PIX_END_GPU_CAPTURE(profiler, g_CaptureGPUTraceOnLoadAssets);

    return true;
}

void Sample10::RescaleRenderTargets(float scale)
{
    uint32_t width = static_cast<uint32_t>(m_Width * scale);
    uint32_t height = static_cast<uint32_t>(m_Height * scale);
    
    width = clamp<uint32_t>(width, 1, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    height = clamp<uint32_t>(height, 1, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);

    m_HDRRenderTarget.Resize(width, height);
    m_HDRColorOnlyRT.Resize(width, height);   // texture already resized above; this just updates the RT size
    m_GBufferRT.Resize(width, height);
    m_SSAORawRT.Resize(width, height);
    m_SSAOBlurPingRT.Resize(width, height);
    m_SSAOBlurRT.Resize(width, height);
}

void Sample10::OnResize(ResizeEventArgs& e)
{
    Game::OnResize(e);

    if (m_Width != e.Width || m_Height != e.Height)
    {
        m_Width = std::max(1, e.Width);
        m_Height = std::max(1, e.Height);

        float fov = m_Camera.get_FoV();
        float aspectRatio = m_Width / (float)m_Height;
        m_Camera.set_Projection(fov, aspectRatio, 0.1f, 200.0f);

        RescaleRenderTargets(m_RenderScale);
    }
}

void Sample10::UnloadContent()
{
}

static double g_FPS = 0.0;

void Sample10::OnUpdate()
{
    static uint64_t frameCount = 0;
    static double totalTime = 0.0;

    Game::OnUpdate();

    double elapsedTime = Game::GetUpdateDeltaSeconds();

    totalTime += elapsedTime;
    frameCount++;

    if (totalTime > 1.0)
    {
        g_FPS = frameCount / totalTime;

        frameCount = 0;
        totalTime = 0.0;
    }

    // Update the camera.
    float speedMultipler = (m_Shift ? 16.0f : 4.0f);

    XMVECTOR cameraTranslate = XMVectorSet(m_Right - m_Left, 0.0f, m_Forward - m_Backward, 1.0f) * speedMultipler * static_cast<float>(elapsedTime);
    XMVECTOR cameraPan = XMVectorSet(0.0f, m_Up - m_Down, 0.0f, 1.0f) * speedMultipler * static_cast<float>(elapsedTime);
    m_Camera.Translate(cameraTranslate, Space::Local);
    m_Camera.Translate(cameraPan, Space::Local);

    XMVECTOR cameraRotation = XMQuaternionRotationRollPitchYaw(XMConvertToRadians(m_Pitch), XMConvertToRadians(m_Yaw), 0.0f);
    m_Camera.set_Rotation(cameraRotation);

    XMMATRIX viewMatrix = m_Camera.get_ViewMatrix();

    const int numPointLights = 4;
    const int numSpotLights = 4;

    static const XMVECTORF32 LightColors[] =
    {
        Colors::White, Colors::Orange, Colors::Yellow, Colors::Green, Colors::Blue, Colors::Indigo, Colors::Violet, Colors::White
    };

    static float lightAnimTime = 0.0f;
    if (m_AnimateLights)
    {
        lightAnimTime += static_cast<float>(elapsedTime) * 0.5f * XM_PI;
    }

    const float radius = 8.0f;
    const float offset = 2.0f * XM_PI / numPointLights;
    const float offset2 = offset + (offset / 2.0f);

    // Setup the light buffers.
    m_PointLights.resize(numPointLights);
    for (int i = 0; i < numPointLights; ++i)
    {
        PointLight& l = m_PointLights[i];

        l.PositionWS = {
            static_cast<float>(std::sin(lightAnimTime + offset * i)) * radius,
            9.0f,
            static_cast<float>(std::cos(lightAnimTime + offset * i)) * radius,
            1.0f
        };

        l.Color = XMFLOAT4(LightColors[i]);
        l.Intensity = 1.0f;
        l.Attenuation = 0.0f;
    }

    m_SpotLights.resize(numSpotLights);
    for (int i = 0; i < numSpotLights; ++i)
    {
        SpotLight& l = m_SpotLights[i];

        l.PositionWS = {
            static_cast<float>(std::sin(lightAnimTime + offset * i + offset2)) * radius,
            9.0f,
            static_cast<float>(std::cos(lightAnimTime + offset * i + offset2)) * radius,
            1.0f
        };

        XMVECTOR positionWS = XMLoadFloat4(&l.PositionWS);
        XMVECTOR directionWS = XMVector3Normalize(XMVectorSetW(XMVectorNegate(positionWS), 0));
        XMStoreFloat4(&l.DirectionWS, directionWS);

        l.Color = XMFLOAT4(LightColors[numPointLights + i]);
        l.Intensity = 1.0f;
        l.SpotAngle = XMConvertToRadians(45.0f);
        l.Attenuation = 0.0f;
    }

    // Sun: direction TOWARD the sun from azimuth (from +Z toward +X) and elevation (above the horizon).
    {
        const float azimuth   = XMConvertToRadians(m_SunAzimuthDeg);
        const float elevation = XMConvertToRadians(m_SunElevationDeg);
        const XMVECTOR towardSun = XMVectorSet(std::cos(elevation) * std::sin(azimuth), std::sin(elevation), std::cos(elevation) * std::cos(azimuth), 0.0f);

        XMStoreFloat3(&m_Sun.DirectionWS, towardSun);
        m_Sun.Color     = m_SunColor;
        m_Sun.Intensity = m_SunIntensity;

        // Margin of 2 + PCF radius texels. The outermost PCF tap sits PCFRadius texels from the lookup point, and its
        // bilinear compare (a 2x2 block of texels) needs the tap to be at least 0.5 texel inside the map. The remaining
        // 1.5 texels cover the normal offset in SunShadowFactor() (SunShadow.hlsli), which shifts the lookup: enough for
        // its default of 1 texel (about 1.14 on the finer axis, as the offset is converted with the larger texel side).
        // A larger offset only means some taps read the white border; see FitDirectionalShadow.
        const DirectionalShadowFit fit = FitDirectionalShadow(m_SceneBoundsWS, towardSun, SHADOW_MAP_SIZE, 2.0f + m_PCFRadiusTexels);
        m_ShadowViewProjection  = fit.ViewProjection;
        m_ShadowTexelWorldSize  = fit.TexelWorldSize;
        m_ShadowDepthRangeWorld = fit.DepthRangeWorld;
    }
}

// Helper to display a little (?) mark which shows a tooltip when hovered.
static void ShowHelpMarker(const char* desc)
{
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
        ImGui::TextUnformatted(desc);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// Number of values to plot in the tonemapping curves.
static const int VALUES_COUNT = 256;
// Maximum HDR value to normalize the plot samples.
static const float HDR_MAX = 12.0f;

float LinearTonemapping(float HDR, float max)
{
    if (max > 0.0f)
    {
        return clamp(HDR / max);
    }
    return HDR;
}

float LinearTonemappingPlot(void*, int index)
{
    return LinearTonemapping(index / (float)VALUES_COUNT * HDR_MAX, g_TonemapParameters.MaxLuminance);
}

// Reinhard tone mapping.
// See: http://www.cs.utah.edu/~reinhard/cdrom/tonemap.pdf
float ReinhardTonemapping(float HDR, float k)
{
    return HDR / (HDR + k);
}

float ReinhardTonemappingPlot(void*, int index)
{
    return ReinhardTonemapping(index / (float)VALUES_COUNT * HDR_MAX, g_TonemapParameters.K);
}

float ReinhardSqrTonemappingPlot(void*, int index)
{
    float reinhard = ReinhardTonemapping(index / (float)VALUES_COUNT * HDR_MAX, g_TonemapParameters.K);
    return reinhard * reinhard;
}

// ACES Filmic
// See: https://www.slideshare.net/ozlael/hable-john-uncharted2-hdr-lighting/142
float ACESFilmicTonemapping(float x, float A, float B, float C, float D, float E, float F)
{
    return (((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - (E / F));
}

float ACESFilmicTonemappingPlot(void*, int index)
{
    float HDR = index / (float)VALUES_COUNT * HDR_MAX;
    return ACESFilmicTonemapping(HDR, g_TonemapParameters.A, g_TonemapParameters.B, g_TonemapParameters.C, g_TonemapParameters.D, g_TonemapParameters.E, g_TonemapParameters.F) /
        ACESFilmicTonemapping(g_TonemapParameters.LinearWhite, g_TonemapParameters.A, g_TonemapParameters.B, g_TonemapParameters.C, g_TonemapParameters.D, g_TonemapParameters.E, g_TonemapParameters.F);
}

void Sample10::OnGUI()
{
    static bool showDemoWindow = false;
    static bool showOptions = true;
    static bool showSSAOOptions = true;
    static bool showSunOptions = true;

    if (ImGui::BeginMainMenuBar())
    {
        if (ImGui::BeginMenu("File"))
        {
            if (ImGui::MenuItem("Exit", "Esc"))
            {
                PostQuitMessage(0);
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("View"))
        {
            ImGui::MenuItem("ImGui Demo", nullptr, &showDemoWindow);
            ImGui::MenuItem("Tonemapping", nullptr, &showOptions);
            ImGui::MenuItem("SSAO", nullptr, &showSSAOOptions);
            ImGui::MenuItem("Sun & Shadows", nullptr, &showSunOptions);

            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Options") )
        {
            auto& app = Application::Get();

            bool vSync = app.IsVSync();
            if (ImGui::MenuItem("V-Sync", "V", &vSync))
            {
                app.SetVSync(vSync);
            }

            bool fullscreen = app.IsFullscreen();
            if (ImGui::MenuItem("Full screen", "Alt+Enter", &fullscreen) )
            {
                app.SetFullscreen(fullscreen);
            }

            // Only Debug builds load the PIX capturer, so the item is greyed out in Release.
            PixProfiler& pix = app.GetPixProfiler();
            bool pixHud = pix.IsHudVisible();
            if (ImGui::MenuItem("PIX HUD", nullptr, &pixHud, pix.Loaded()))
            {
                pix.SetHudVisible(pixHud);
            }

            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Device"))
        {
            Application::Get().GetDeviceCaps().DrawGUI();
            ImGui::EndMenu();
        }

        char buffer[256];

        {
            // Output a slider to scale the resolution of the HDR render target.
            float renderScale = m_RenderScale;
            ImGui::PushItemWidth(300.0f);
            ImGui::SliderFloat("Resolution Scale", &renderScale, 0.1f, 2.0f);
            // Using Ctrl+Click on the slider, the user can set values outside of the 
            // specified range. Make sure to clamp to a sane range to avoid creating
            // giant render targets.
            renderScale = clamp(renderScale, 0.0f, 2.0f);

            // Output current resolution of render target.
            auto size = m_HDRRenderTarget.GetSize();
            ImGui::SameLine();
            sprintf_s(buffer, _countof(buffer), "(%ux%u)", size.x, size.y);
            ImGui::Text(buffer);

            // Resize HDR render target if the scale changed.
            if (renderScale != m_RenderScale)
            {
                m_RenderScale = renderScale;
                RescaleRenderTargets(m_RenderScale);
            }
        }

        {
            const char* modes[] = { "Final", "Albedo", "Normals", "PBR", "Depth",
                                    "DirectDiffuse", "DirectSpecular", "IndirectDiffuseIBL + IndirectSpecularIBL",
                                    "IndirectDiffuseIBL", "IndirectSpecularIBL",
                                    "AO Raw", "AO Blurred", "ShadowMap", "ShadowFactor"};
            static_assert(_countof(modes) == static_cast<size_t>(LightingViewMode::Count), "View mode names out of sync with LightingViewMode");
            int current = static_cast<int>(m_LightingViewMode);

            if (ImGui::Combo("View Mode", &current, modes, static_cast<int>(LightingViewMode::Count)))
            {
                m_LightingViewMode = static_cast<LightingViewMode>(current);
            }

            ImGui::SameLine();
            ShowHelpMarker("Final - Normal lit output;\n Albedo - [RT0] Raw albedo;\n Normals - [RT1] World-space normals;\n PBR - [RT2] Roughness/Metalness/Emissive;\n Depth - Linear or Raw depth;\n DirectDiffuse;\n DirectSpecular;\n IndirectDiffuseIBL + IndirectSpecularIBL;\n IndirectDiffuseIBL;\n IndirectSpecularIBL;\n AO Raw - SSAO before blur;\n AO Blurred - SSAO after bilateral blur;\n ShadowMap - the sun's shadow map (depth, brightest = empty);\n ShadowFactor - sun shadow factor (brightest = lit). Like every view mode, these go through the tonemapper.");
        }

        {
            sprintf_s(buffer, _countof(buffer), "FPS: %.2f (%.2f ms)  ", g_FPS, 1.0 / g_FPS * 1000.0);
            auto fpsTextSize = ImGui::CalcTextSize(buffer);
            ImGui::SameLine(ImGui::GetWindowWidth() - fpsTextSize.x);
            ImGui::Text(buffer);
        }

        ImGui::EndMainMenuBar();
    }

    if (showDemoWindow)
    {
        ImGui::ShowDemoWindow(&showDemoWindow);
    }

    if (showOptions)
    {
        ImGui::Begin("Tonemapping", &showOptions);
        {
            ImGui::TextWrapped("Use the Exposure slider to adjust the overall exposure of the HDR scene.");
            ImGui::SliderFloat("Exposure", &g_TonemapParameters.Exposure, -10.0f, 10.0f);
            ImGui::SameLine(); ShowHelpMarker("Adjust the overall exposure of the HDR scene.");
            ImGui::SliderFloat("Gamma", &g_TonemapParameters.Gamma, 0.01f, 5.0f);
            ImGui::SameLine(); ShowHelpMarker("Adjust the Gamma of the output image.");

            const char* toneMappingMethods[] = {
                "Linear",
                "Reinhard",
                "Reinhard Squared",
                "ACES Filmic"
            };

            ImGui::Combo("Tonemapping Methods", (int*)(&g_TonemapParameters.TonemapMethod), toneMappingMethods, 4);

            switch (g_TonemapParameters.TonemapMethod)
            {
            case TonemapMethod::TM_Linear:
                ImGui::PlotLines("Linear Tonemapping", &LinearTonemappingPlot, nullptr, VALUES_COUNT, 0, nullptr, 0.0f, 1.0f, ImVec2(0, 250));
                ImGui::SliderFloat("Max Brightness", &g_TonemapParameters.MaxLuminance, 1.0f, 10.0f);
                ImGui::SameLine(); ShowHelpMarker("Linearly scale the HDR image by the maximum brightness.");
                break;
            case TonemapMethod::TM_Reinhard:
                ImGui::PlotLines("Reinhard Tonemapping", &ReinhardTonemappingPlot, nullptr, VALUES_COUNT, 0, nullptr, 0.0f, 1.0f, ImVec2(0, 250));
                ImGui::SliderFloat("Reinhard Constant", &g_TonemapParameters.K, 0.01f, 10.0f);
                ImGui::SameLine(); ShowHelpMarker("The Reinhard constant is used in the denominator.");
                break;
            case TonemapMethod::TM_ReinhardSq:
                ImGui::PlotLines("Reinhard Squared Tonemapping", &ReinhardSqrTonemappingPlot, nullptr, VALUES_COUNT, 0, nullptr, 0.0f, 1.0f, ImVec2(0, 250));
                ImGui::SliderFloat("Reinhard Constant", &g_TonemapParameters.K, 0.01f, 10.0f);
                ImGui::SameLine(); ShowHelpMarker("The Reinhard constant is used in the denominator.");
                break;
            case TonemapMethod::TM_ACESFilmic:
                ImGui::PlotLines("ACES Filmic Tonemapping", &ACESFilmicTonemappingPlot, nullptr, VALUES_COUNT, 0, nullptr, 0.0f, 1.0f, ImVec2(0, 250));
                ImGui::SliderFloat("Shoulder Strength", &g_TonemapParameters.A, 0.01f, 5.0f);
                ImGui::SliderFloat("Linear Strength", &g_TonemapParameters.B, 0.0f, 100.0f);
                ImGui::SliderFloat("Linear Angle", &g_TonemapParameters.C, 0.0f, 1.0f);
                ImGui::SliderFloat("Toe Strength", &g_TonemapParameters.D, 0.01f, 1.0f);
                ImGui::SliderFloat("Toe Numerator", &g_TonemapParameters.E, 0.0f, 10.0f);
                ImGui::SliderFloat("Toe Denominator", &g_TonemapParameters.F, 1.0f, 10.0f);
                ImGui::SliderFloat("Linear White", &g_TonemapParameters.LinearWhite, 1.0f, 120.0f);
                break;
            default:
                break;
            }
        }

        if (ImGui::Button("Reset to Defaults"))
        {
            TonemapMethod method = g_TonemapParameters.TonemapMethod;
            g_TonemapParameters = TonemapParameters();
            g_TonemapParameters.TonemapMethod = method;
        }

        ImGui::End();
    }

    if (showSSAOOptions)
    {
        ImGui::Begin("SSAO", &showSSAOOptions);
        {
            ImGui::SliderFloat("Radius", &m_SSAORadius, 0.05f, 3.0f);
            ImGui::SameLine(); ShowHelpMarker("View-space radius of the sampling hemisphere.");
            ImGui::SliderFloat("Bias", &m_SSAOBias, 0.0f, 0.2f);
            ImGui::SameLine(); ShowHelpMarker("Depth bias against self-occlusion (acne) on flat surfaces.");
            ImGui::SliderFloat("Power", &m_SSAOPower, 0.5f, 8.0f);
            ImGui::SameLine(); ShowHelpMarker("Contrast curve applied to the final AO.");
            ImGui::SliderFloat("Intensity", &m_SSAOIntensity, 0.0f, 2.0f);
        }
        ImGui::End();
    }

    if (showSunOptions)
    {
        ImGui::Begin("Sun & Shadows", &showSunOptions);
        {
            ImGui::SliderFloat("Azimuth", &m_SunAzimuthDeg, 0.0f, 360.0f, "%.0f deg");
            ImGui::SameLine(); ShowHelpMarker("Direction of the sun, measured from +Z toward +X.");
            ImGui::SliderFloat("Elevation", &m_SunElevationDeg, 5.0f, 90.0f, "%.0f deg");
            ImGui::SameLine(); ShowHelpMarker("Height of the sun above the horizon (90 = straight down).");
            ImGui::ColorEdit3("Sun color", &m_SunColor.x);
            ImGui::SliderFloat("Sun intensity", &m_SunIntensity, 0.0f, 30.0f);
            ImGui::SameLine(); ShowHelpMarker("Like the point lights: color * intensity, no attenuation. 0 turns the sun off.");

            ImGui::Separator();
            ImGui::Checkbox("Shadows", &m_ShadowsEnabled);
            ImGui::SameLine(); ShowHelpMarker("Off skips the shadow pass and lights everything (A/B for its cost).");
            ImGui::SliderFloat("Depth bias (texels)", &m_ShadowBiasTexels, 0.0f, 5.0f);
            ImGui::SameLine(); ShowHelpMarker("Receiver-side constant bias. Too small: acne (stripes on lit surfaces). Too large: peter-panning (light under objects). The slope-scaled bias is fixed in the pipeline state.");
            ImGui::SliderFloat("Normal offset (texels)", &m_NormalOffsetTexels, 0.0f, 5.0f);
            ImGui::SameLine(); ShowHelpMarker("Moves the lookup point along the surface normal before the comparison; fights acne on slanted surfaces.");
            ImGui::SliderFloat("PCF radius (texels)", &m_PCFRadiusTexels, 0.0f, 2.5f);
            ImGui::SameLine(); ShowHelpMarker("Softness of the shadow edge. 0 = one bilinear compare tap.");
            ImGui::Text("Shadow texel: %.3f world units, depth range: %.0f", m_ShadowTexelWorldSize, m_ShadowDepthRangeWorld);

            ImGui::Separator();
            ImGui::Checkbox("Exclude point/spot lights", &m_ExcludeLocalLights);
            ImGui::SameLine(); ShowHelpMarker("Leaves the point and spot lights out of the lighting, as a probe capture will: they are unshadowed and would leak into global illumination.");
        }
        ImGui::End();
    }
}

void XM_CALLCONV ComputeMatrices(FXMMATRIX model, CXMMATRIX view, CXMMATRIX viewProjection, Mat& mat)
{
    mat.ModelMatrix = model;
    mat.ModelViewMatrix = model * view;
    mat.InverseTransposeModelMatrix = XMMatrixTranspose(XMMatrixInverse(nullptr, model));
    mat.ModelViewProjectionMatrix = model * viewProjection;
}

void Sample10::OnRender()
{
    Game::OnRender();

    auto& app = Application::Get();
    auto& commandQueue = app.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_DIRECT);
    auto commandList = commandQueue.GetCommandList();
    PixProfiler& profiler = app.GetPixProfiler();


    // 0. Sun shadow map: depth-only, alpha-tested, from the sun's point of view.
    //    Skipped when shadows are OFF, except for the ShadowMap debug view (which needs the map).
    if (m_ShadowsEnabled || m_LightingViewMode == LightingViewMode::ShadowMap)
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"SHADOW_MAP");

        commandList->ClearDepthStencilTexture(*m_SunShadowMap.GetTexture(AttachmentPoint::DepthStencil), D3D12_CLEAR_FLAG_DEPTH);
        commandList->SetRenderTarget(m_SunShadowMap);
        commandList->SetViewport(m_SunShadowMap.GetViewport());
        commandList->SetScissorRect(m_ScissorRect);

        m_ShadowDepthStage.Bind(*commandList);

        ShadowDepthMat shadowMat;
        shadowMat.WorldLightViewProjection = SceneWorldMatrix() * m_ShadowViewProjection;
        m_ShadowDepthStage.SetCB(*commandList, "ShadowMatCB", shadowMat);

        // No frustum culling: the map covers the whole scene so probe captures (any direction) can use it.
        // Parts are sorted by texture, so the diffuse texture only changes between groups.
        ID3D12Resource* currentDiffuse = nullptr;
        for (auto& part : m_LoadedMeshParts)
        {
            ID3D12Resource* const diffuse = part.diffuseTexture.GetD3D12Resource().Get();
            if (diffuse != currentDiffuse)
            {
                m_ShadowDepthStage.SetSRV(*commandList, "DiffuseTexture", part.diffuseTexture);
                currentDiffuse = diffuse;
            }

            part.mesh->Draw(*commandList);
        }
    }

    // 1. Clear the render targets.
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"CLEAR - RTV & DSV");
        
        FLOAT clearColor[] = { 0.4f, 0.6f, 0.9f, 1.0f };

        commandList->ClearTexture(*m_HDRRenderTarget.GetTexture(AttachmentPoint::Color0), clearColor);
        commandList->ClearDepthStencilTexture(*m_HDRRenderTarget.GetTexture(AttachmentPoint::DepthStencil), D3D12_CLEAR_FLAG_DEPTH);
    }

    commandList->SetRenderTarget(m_HDRRenderTarget);
    commandList->SetViewport(m_HDRRenderTarget.GetViewport());
    commandList->SetScissorRect(m_ScissorRect);

    // 2. Render the skybox.
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"SKYBOX");

        // The view matrix should only consider the camera's rotation, but not the translation.
        auto viewMatrix = XMMatrixTranspose(XMMatrixRotationQuaternion(m_Camera.get_Rotation()));
        auto projMatrix = m_Camera.get_ProjectionMatrix();
        XMMATRIX viewProjMatrix = viewMatrix * projMatrix;

        m_SkyboxStage.Bind(*commandList);
        m_SkyboxStage.SetCB(*commandList, "MatCB", viewProjMatrix);
        m_SkyboxStage.SetSRV(*commandList, "SkyboxTexture", m_GraceCathedralCubemap);   // default view: cube, all mips

        m_SkyboxMesh->Draw(*commandList);
    }

	// 3. Render the scene (model + debug shapes) in HDR to an off-screen render target, using either forward or deferred rendering.
    {
        XMMATRIX viewMatrix = m_Camera.get_ViewMatrix();
        XMMATRIX viewProjectionMatrix = viewMatrix * m_Camera.get_ProjectionMatrix();

        RenderDeferred(commandList, viewMatrix, viewProjectionMatrix);
    }

    // 4. FSQ Posteffect: perform HDR -> SDR tonemapping directly to the Window's render target.
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"HDR_to_SDR");

        commandList->SetRenderTarget(app.GetRenderTarget());
        commandList->SetViewport(app.GetRenderTarget().GetViewport());
        commandList->SetScissorRect(m_ScissorRect);

        m_TonemapStage.Bind(*commandList);
        m_TonemapStage.SetCB(*commandList, "TonemapParametersCB", g_TonemapParameters);
        m_TonemapStage.SetSRV(*commandList, "HDRTexture", *m_HDRRenderTarget.GetTexture(Color0));

        m_TonemapStage.DrawFullscreenTriangle(*commandList);
    }

	// 5. Execute the command list.
    commandQueue.ExecuteCommandList(commandList);

    // 6. Render GUI.
    OnGUI();

    // 7. Present
    app.Present();
}

void Sample10::RenderDeferred(std::shared_ptr<CommandList> commandList, DirectX::CXMMATRIX viewMatrix, DirectX::CXMMATRIX viewProjectionMatrix)
{
    auto& app = Application::Get();
    PixProfiler& profiler = app.GetPixProfiler();

    // === PASS 1: G-Buffer Generation ===
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"G-BUFFER");

        commandList->SetRenderTarget(m_GBufferRT);
        commandList->SetViewport(m_GBufferRT.GetViewport());
        commandList->SetScissorRect(m_ScissorRect);

        // Clear G-Buffer
        FLOAT clearColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        commandList->ClearTexture(*m_GBufferRT.GetTexture(AttachmentPoint::Color0), clearColor);
        commandList->ClearTexture(*m_GBufferRT.GetTexture(AttachmentPoint::Color1), clearColor);
        commandList->ClearTexture(*m_GBufferRT.GetTexture(AttachmentPoint::Color2), clearColor);
        commandList->ClearDepthStencilTexture(*m_GBufferRT.GetTexture(AttachmentPoint::DepthStencil), D3D12_CLEAR_FLAG_DEPTH);

        // Bindings persist across draws, so per-part resources are only set when they change.
        m_GBufferStage.Bind(*commandList);

        // Render meshes into G-Buffer (same loop as forward, but no lights needed)
        // RENDER MODEL
        {
            XMMATRIX worldMatrix = SceneWorldMatrix();

            Mat matrices;
            ComputeMatrices(worldMatrix, viewMatrix, viewProjectionMatrix, matrices);
            // --
            m_GBufferStage.SetCB(*commandList, "MatCB", matrices);

            // Returns the frustum in view (camera) space
            // --
            // The projection matrix transforms from view space -> clip/projection space.
            // So when you create a frustum from the projection matrix, the resulting planes represent the 
            // view volume boundaries in the coordinate system where the camera is at the origin � which is view space.
            DirectX::BoundingFrustum cameraFrustum;
            DirectX::BoundingFrustum::CreateFromMatrix(cameraFrustum, m_Camera.get_ProjectionMatrix());

            // Transform the Frustum from View to World space
            XMMATRIX inverseView = XMMatrixInverse(nullptr, viewMatrix);
            cameraFrustum.Transform(cameraFrustum, inverseView);

            // What is bound right now. Every part owns its own Material / Texture objects, so "same" means
            // same contents (material) or same underlying D3D12 resource (textures) - not same object address.
            const Material* currentMaterial = nullptr;

            ID3D12Resource* currentDiffuse = nullptr;
            ID3D12Resource* currentRoughness = nullptr;
            ID3D12Resource* currentMetalness = nullptr;

            for (auto& part : m_LoadedMeshParts)
            {
                // Transform the mesh part's bounding box to World space
                DirectX::BoundingBox worldBounds;
                part.boundingBox.Transform(worldBounds, worldMatrix);

                // [OPT_1] Frustum culling in World space - cameraFrustum vs AABB of mesh part
                if (!worldBounds.Intersects(cameraFrustum))
                    continue;

                // [OPT_2] Only change material and textures if different

                if (!currentMaterial || memcmp(&part.material, currentMaterial, sizeof(Material)) != 0)
                {
                    m_GBufferStage.SetCB(*commandList, "MaterialCB", part.material);
                    currentMaterial = &part.material;
                }

                ID3D12Resource* const diffuse   = part.diffuseTexture.GetD3D12Resource().Get();
                ID3D12Resource* const roughness = part.roughnessTexture.GetD3D12Resource().Get();
                ID3D12Resource* const metalness = part.metalnessTexture.GetD3D12Resource().Get();

                if (diffuse != currentDiffuse)
                {
                    m_GBufferStage.SetSRV(*commandList, "DiffuseTexture", part.diffuseTexture);
                    currentDiffuse = diffuse;
                }

                if (roughness != currentRoughness)
                {
                    // Usinng TrySetSRV as - GBuffer_PS reads roughness from the ORM (metalness) texture, so the compiler strips RoughnessTexture cuz it's not used in the shader.
                    m_GBufferStage.TrySetSRV(*commandList, "RoughnessTexture", part.roughnessTexture);
                    currentRoughness = roughness;
                }

                if (metalness != currentMetalness)
                {
                    m_GBufferStage.SetSRV(*commandList, "MetalnessTexture", part.metalnessTexture);
                    currentMetalness = metalness;
                }

                part.mesh->Draw(*commandList);
            }
        }
    }

    // === PASS 2: SSAO (raw) ===
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"SSAO");

        commandList->SetRenderTarget(m_SSAORawRT);
        commandList->SetViewport(m_SSAORawRT.GetViewport());
        commandList->SetScissorRect(m_ScissorRect);

        m_SSAOStage.Bind(*commandList);

        const XMMATRIX projection = m_Camera.get_ProjectionMatrix();
        const auto     aoSize     = m_SSAORawRT.GetSize();

        SSAOParams ssaoParams;
        ssaoParams.InvProjection = XMMatrixInverse(nullptr, projection);
        ssaoParams.View          = viewMatrix;
        ssaoParams.Projection    = projection;
        ssaoParams.NoiseScale    = XMFLOAT2(aoSize.x / 4.0f, aoSize.y / 4.0f);   // noise texture is 4x4
        ssaoParams.Radius        = m_SSAORadius;
        ssaoParams.Bias          = m_SSAOBias;
        ssaoParams.Power         = m_SSAOPower;
        ssaoParams.Intensity     = m_SSAOIntensity;
        ssaoParams._Pad0         = XMFLOAT2(0.0f, 0.0f);
        memcpy(ssaoParams.Kernel, m_SSAOKernel, sizeof(m_SSAOKernel));

        m_SSAOStage.SetCB(*commandList, "SSAOParams", ssaoParams);
        m_SSAOStage.SetSRV(*commandList, "DepthTex",  *m_GBufferRT.GetTexture(AttachmentPoint::DepthStencil));
        m_SSAOStage.SetSRV(*commandList, "NormalTex", *m_GBufferRT.GetTexture(AttachmentPoint::Color1));
        m_SSAOStage.SetSRV(*commandList, "NoiseTex",  m_SSAONoiseTexture);

        m_SSAOStage.DrawFullscreenTriangle(*commandList);
    }

    // === PASS 3: SSAO bilateral blur (horizontal, then vertical) ===
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"SSAO_BLUR");

        const auto aoSize = m_SSAORawRT.GetSize();

        SSAOBlurParams blurParams;
        blurParams.TexelSize    = XMFLOAT2(1.0f / aoSize.x, 1.0f / aoSize.y);
        blurParams.SpatialSigma = 2.0f;
        blurParams.DepthSigma   = 0.02f;
        blurParams.NormalSigma  = 32.0f;
        blurParams._Pad0        = 0.0f;

        m_SSAOBlurStage.Bind(*commandList);

        struct BlurPass { const RenderTarget& src; const RenderTarget& dst; XMFLOAT2 direction; };
        const BlurPass passes[] = {
            { m_SSAORawRT,      m_SSAOBlurPingRT, XMFLOAT2(1.0f, 0.0f) },
            { m_SSAOBlurPingRT, m_SSAOBlurRT,     XMFLOAT2(0.0f, 1.0f) },
        };

        for (const BlurPass& pass : passes)
        {
            commandList->SetRenderTarget(pass.dst);
            commandList->SetViewport(pass.dst.GetViewport());
            commandList->SetScissorRect(m_ScissorRect);

            blurParams.Direction = pass.direction;
            m_SSAOBlurStage.SetCB(*commandList, "BlurParams", blurParams);
            m_SSAOBlurStage.SetSRV(*commandList, "AOInput",   *pass.src.GetTexture(AttachmentPoint::Color0));
            m_SSAOBlurStage.SetSRV(*commandList, "DepthTex",  *m_GBufferRT.GetTexture(AttachmentPoint::DepthStencil));
            m_SSAOBlurStage.SetSRV(*commandList, "NormalTex", *m_GBufferRT.GetTexture(AttachmentPoint::Color1));

            m_SSAOBlurStage.DrawFullscreenTriangle(*commandList);
        }
    }

    // === DEBUG: AO_Raw / AO_Blurred / ShadowMap - show one channel as grayscale and skip lighting ===
    if (m_LightingViewMode == LightingViewMode::AO_Raw || m_LightingViewMode == LightingViewMode::AO_Blurred ||
        m_LightingViewMode == LightingViewMode::ShadowMap)
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"GRAY_DEBUG_VIEW");

        commandList->SetRenderTarget(m_HDRColorOnlyRT);
        commandList->SetViewport(m_HDRColorOnlyRT.GetViewport());
        commandList->SetScissorRect(m_ScissorRect);

        m_DebugGrayStage.Bind(*commandList);

        if (m_LightingViewMode == LightingViewMode::ShadowMap)
        {
            // The map is square: show it as a centered square (black bars around), not stretched to the window.
            const FLOAT black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            commandList->ClearTexture(*m_HDRColorOnlyRT.GetTexture(AttachmentPoint::Color0), black);

            const XMUINT2 size = m_HDRColorOnlyRT.GetSize();
            const float side = static_cast<float>((std::min)(size.x, size.y));
            commandList->SetViewport(CD3DX12_VIEWPORT((size.x - side) * 0.5f, (size.y - side) * 0.5f, side, side));

            m_DebugGrayStage.SetSRV(*commandList, "Source", *m_SunShadowMap.GetTexture(AttachmentPoint::DepthStencil));
        }
        else
        {
            const RenderTarget& aoSource = (m_LightingViewMode == LightingViewMode::AO_Raw) ? m_SSAORawRT : m_SSAOBlurRT;
            m_DebugGrayStage.SetSRV(*commandList, "Source", *aoSource.GetTexture(AttachmentPoint::Color0));
        }

        m_DebugGrayStage.DrawFullscreenTriangle(*commandList);

        return;
    }

    // === PASS 4: Deferred Lighting ===
    {
        PIX_SCOPE_MARKER(profiler, commandList->GetGraphicsCommandList().Get(), L"DEFERRED_LIGHTING");

        commandList->SetRenderTarget(m_HDRColorOnlyRT);
        commandList->SetViewport(m_HDRColorOnlyRT.GetViewport());
        commandList->SetScissorRect(m_ScissorRect);

        m_DeferredLightingStage.Bind(*commandList);

        DeferredLightingCommon deferredLightingCommon;
        // The light buffers are uploaded even when excluded (an empty upload throws): only the counts go to 0.
        deferredLightingCommon.NumPointLights = m_ExcludeLocalLights ? 0u : static_cast<uint32_t>(m_PointLights.size());
        deferredLightingCommon.NumSpotLights = m_ExcludeLocalLights ? 0u : static_cast<uint32_t>(m_SpotLights.size());
        deferredLightingCommon.Sun = m_Sun;
        deferredLightingCommon.InverseViewProjectionMatrix = XMMatrixInverse(nullptr, viewProjectionMatrix);
        XMStoreFloat3(&deferredLightingCommon.CameraPositionWS, m_Camera.get_Translation()); // set deferredLightingCommon.CameraPositionW
        deferredLightingCommon.LightingViewMode = static_cast<uint32_t>(m_LightingViewMode);

        // CBs:
        m_DeferredLightingStage.SetCB(*commandList, "LightPropertiesCB", deferredLightingCommon);

        // Sun shadow: always bound (a stage must have every binding), ShadowsEnabled = 0 makes the lookup return 1.
        ShadowParams shadowParams;
        shadowParams.ShadowViewProjection = m_ShadowViewProjection;
        shadowParams.DepthBias            = m_ShadowBiasTexels * m_ShadowTexelWorldSize / m_ShadowDepthRangeWorld;
        shadowParams.NormalOffsetWS       = m_NormalOffsetTexels * m_ShadowTexelWorldSize;
        shadowParams.PCFRadiusTexels      = m_PCFRadiusTexels;
        shadowParams.InvShadowMapSize     = 1.0f / SHADOW_MAP_SIZE;
        shadowParams.ShadowsEnabled       = m_ShadowsEnabled ? 1u : 0u;
        shadowParams._Pad[0] = shadowParams._Pad[1] = shadowParams._Pad[2] = 0;
        m_DeferredLightingStage.SetCB(*commandList, "ShadowCB", shadowParams);
        m_DeferredLightingStage.SetSRV(*commandList, "ShadowMap", *m_SunShadowMap.GetTexture(AttachmentPoint::DepthStencil));

        // Light buffers
        m_DeferredLightingStage.UploadAndSetSRV(*commandList, "PointLights", m_PointLights);
        m_DeferredLightingStage.UploadAndSetSRV(*commandList, "SpotLights", m_SpotLights);

        // G-Buffer textures
        m_DeferredLightingStage.SetSRV(*commandList, "GBufferAlbedo", *m_GBufferRT.GetTexture(AttachmentPoint::Color0));
        m_DeferredLightingStage.SetSRV(*commandList, "GBufferNormal", *m_GBufferRT.GetTexture(AttachmentPoint::Color1));
        m_DeferredLightingStage.SetSRV(*commandList, "GBufferPBR",    *m_GBufferRT.GetTexture(AttachmentPoint::Color2));
        m_DeferredLightingStage.SetSRV(*commandList, "Depth",         *m_GBufferRT.GetTexture(AttachmentPoint::DepthStencil));

        // IBL textures (default views: cubes with all mips - irradiance has 1, the prefilter needs all)
        m_DeferredLightingStage.SetSRV(*commandList, "AmbientIrradianceCube", m_IrradianceCubemap);
        m_DeferredLightingStage.SetSRV(*commandList, "SpecularPrefilterCube", m_SpecularPrefilterCubemap);
        m_DeferredLightingStage.SetSRV(*commandList, "BrdfLut",               m_BrdfLut);

        // Screen-space AO (blurred)
        m_DeferredLightingStage.SetSRV(*commandList, "ScreenSpaceAO", *m_SSAOBlurRT.GetTexture(AttachmentPoint::Color0));

        m_DeferredLightingStage.DrawFullscreenTriangle(*commandList);
    }
}

static bool g_AllowFullscreenToggle = true;

void Sample10::OnKeyPressed(KeyEventArgs& e)
{
    Game::OnKeyPressed(e);

    Application* pApp = &Application::Get();

    if (pApp && !ImGui::GetIO().WantCaptureKeyboard)
    {
        switch (e.Key)
        {
        case KeyCode::Escape:
            PostQuitMessage(0);
            break;
        case KeyCode::Enter:
            if (e.Alt)
            {
        case KeyCode::F11:
            if (g_AllowFullscreenToggle)
            {
                pApp->ToggleFullscreen();
                g_AllowFullscreenToggle = false;
            }
            break;
            }
        case KeyCode::V:
            pApp->ToggleVSync();
            break;
        case KeyCode::R:
            // Reset camera transform
            m_Camera.set_Translation(m_pAlignedCameraData->m_InitialCamPos);
            m_Camera.set_Rotation(m_pAlignedCameraData->m_InitialCamRot);
            m_Camera.set_FoV(m_pAlignedCameraData->m_InitialFov);
            m_Pitch = 0.0f;
            m_Yaw = 0.0f;
            break;
        case KeyCode::Up:
        case KeyCode::W:
            m_Forward = 1.0f;
            break;
        case KeyCode::Left:
        case KeyCode::A:
            m_Left = 1.0f;
            break;
        case KeyCode::Down:
        case KeyCode::S:
            m_Backward = 1.0f;
            break;
        case KeyCode::Right:
        case KeyCode::D:
            m_Right = 1.0f;
            break;
        case KeyCode::Q:
            m_Down = 1.0f;
            break;
        case KeyCode::E:
            m_Up = 1.0f;
            break;
        case KeyCode::Space:
            m_AnimateLights = !m_AnimateLights;
            break;
        case KeyCode::ShiftKey:
            m_Shift = true;
            break;
        }
    }
}

void Sample10::OnKeyReleased(KeyEventArgs& e)
{
    Game::OnKeyReleased(e);

    if (!ImGui::GetIO().WantCaptureKeyboard)
    {
        switch (e.Key)
        {
        case KeyCode::Enter:
            if (e.Alt)
            {
        case KeyCode::F11:
            g_AllowFullscreenToggle = true;
            }
            break;
        case KeyCode::F3:
            m_LightingViewMode = static_cast<LightingViewMode>
                (
                    (static_cast<int>(m_LightingViewMode) + 1) % static_cast<int>(LightingViewMode::Count)
                );
            break;
        case KeyCode::Up:
        case KeyCode::W:
            m_Forward = 0.0f;
            break;
        case KeyCode::Left:
        case KeyCode::A:
            m_Left = 0.0f;
            break;
        case KeyCode::Down:
        case KeyCode::S:
            m_Backward = 0.0f;
            break;
        case KeyCode::Right:
        case KeyCode::D:
            m_Right = 0.0f;
            break;
        case KeyCode::Q:
            m_Down = 0.0f;
            break;
        case KeyCode::E:
            m_Up = 0.0f;
            break;
        case KeyCode::ShiftKey:
            m_Shift = false;
            break;
        }
    }
}

void Sample10::OnMouseMoved(MouseMotionEventArgs& e)
{
    Game::OnMouseMoved(e);

    const float mouseSpeed = 0.1f;
    if (!ImGui::GetIO().WantCaptureMouse)
    {
        if (e.LeftButton)
        {
            m_Pitch += e.RelY * mouseSpeed;

            m_Pitch = clamp(m_Pitch, -90.0f, 90.0f);

            m_Yaw += e.RelX * mouseSpeed;
        }
    }
}


void Sample10::OnMouseWheel(MouseWheelEventArgs& e)
{
    Game::OnMouseWheel(e);

    if (!ImGui::GetIO().WantCaptureMouse)
    {
        auto fov = m_Camera.get_FoV();

        fov -= e.WheelDelta;
        fov = clamp(fov, 12.0f, 90.0f);

        m_Camera.set_FoV(fov);

        char buffer[256];
        sprintf_s(buffer, "FoV: %f\n", fov);
        OutputDebugStringA(buffer);
    }
}
