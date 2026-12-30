#pragma once

#include <Framework/Material/IndexBuffer.h>
#include <Framework/Material/VertexBuffer.h>
#include <Framework/Material/Texture.h>
#include <Framework/Material/RenderTarget.h>
#include <Framework/Material/Mesh.h>
// --
#include <Framework/Stages/PipelineStage.h>

#include <Framework/Gameplay/AssimpLoader.h>
#include <Framework/Gameplay/Camera.h>
#include <Framework/Gameplay/Light.h>

#include <Framework/Game.h>

#include <DirectXMath.h>
#include <DirectXCollision.h>

#include <Framework/Shaders/LightingViewModes.hlsli>

// The values come from the one list shared with HLSL (LightingViewModes.hlsli); add new modes there.
enum class LightingViewMode : uint32_t
{
    Final                = LVM_FINAL,                   // Normal lit output
    Albedo               = LVM_ALBEDO,                  // [RT0] Raw albedo - catches texture/material issues
    Normals              = LVM_NORMALS,                 // [RT1] World-space normals as color - catches normal bugs
    PBR                  = LVM_PBR,                     // [RT2] Roughness/Metalness/Emissive
    Depth                = LVM_DEPTH,                   // Linear or Raw depth
    DirectDiffuse        = LVM_DIRECT_DIFFUSE,          // Lighting: Direct Diffuse  term only
    DirectSpecular       = LVM_DIRECT_SPECULAR,         // Lighting: Direct Specular term only
    IndirectDiffSpecIBL  = LVM_INDIRECT_DIFF_SPEC_IBL,  // Lighting: IndirectDiffuseIBL + IndirectSpecularIBL from image-based lighting
    IndirectDiffuseIBL   = LVM_INDIRECT_DIFFUSE_IBL,    // Lighting: Indirect Diffuse from image-based lighting
    IndirectSpecularIBL  = LVM_INDIRECT_SPECULAR_IBL,   // Lighting: Indirect Specular from image-based lighting
    AO_Raw               = LVM_AO_RAW,                  // AmbientOcclusion: Raw
    AO_Blurred           = LVM_AO_BLURRED,              // AmbientOcclusion: Blurred
    ShadowMap            = LVM_SHADOW_MAP,              // The sun's shadow map (depth; brightest = empty)
    ShadowFactor         = LVM_SHADOW_FACTOR,           // Sun shadow factor (brightest = lit)
    Count                = LVM_COUNT
};

const bool g_CaptureGPUTraceOnLoadAssets = false;

// Must match SSAO_KERNEL_SIZE in SSAO_PS.hlsl (a mismatch fails the cbuffer size check on bind).
const uint32_t SSAO_KERNEL_SIZE = 32;

class Sample10 : public Game
{
public:
    Sample10();
    virtual ~Sample10();

    virtual bool Initialize(const wchar_t* windowTitle, int width, int height, bool vSync = false)  override;

    virtual bool LoadContent() override;
    virtual void UnloadContent() override;

protected:
    virtual void OnUpdate() override;
    virtual void OnRender() override;

    void RenderDeferred(std::shared_ptr<CommandList> commandList, DirectX::CXMMATRIX viewMatrix, DirectX::CXMMATRIX viewProjectionMatrix);

    // Invoked by the registered window when a key is pressed while the window has focus.
    virtual void OnKeyPressed(KeyEventArgs& e) override;

    // Invoked when a key on the keyboard is released.
    virtual void OnKeyReleased(KeyEventArgs& e);

    // Invoked when the mouse is moved over the registered window.
    virtual void OnMouseMoved(MouseMotionEventArgs& e);

    // Invoked when the mouse wheel is scrolled while the registered window has focus.
    virtual void OnMouseWheel(MouseWheelEventArgs& e) override;

    void RescaleRenderTargets(float scale);
    virtual void OnResize(ResizeEventArgs& e) override; 

    void OnGUI();

    // World matrix of the whole scene: a uniform scale of 0.1.
    // Sponza.gltf is modelled about 10x larger than the units this sample's camera speed and clip planes are tuned for.
    // The G-buffer pass, the shadow pass and m_SceneBoundsWS all use it, so the scale lives in one place.
    static DirectX::XMMATRIX SceneWorldMatrix();

private: /* IBL - Indirect Diffuse and Specular IBLs */
    Texture m_IrradianceCubemap;
    Texture m_SpecularPrefilterCubemap;
    Texture m_BrdfLut;

private: /* DEFERRED RENDERING */
    
	// Lighting view mode switch - for DEBUG
    LightingViewMode m_LightingViewMode = LightingViewMode::Final;

    static const int NUM_GBUFFER_RTS = 3;   // GBuff RTs: RT0=AlbedoAO, RT1=Normal, RT2=Roughness,Metalness,EmissiveMask
	RenderTarget m_GBufferRT;               // Will hold multiple Color attachment Textures and a Depth buffer for the G-Buffer pass.

    PipelineStage m_GBufferStage;
    PipelineStage m_DeferredLightingStage;

private: /* SUN + SHADOW MAP */

    // One orthographic depth map fitted to the whole scene (not the camera):
    //    Probe captures in later stages look in every direction from anywhere, so the map must not depend on the camera.
    //    Never resized with the render scale.
    static const uint32_t SHADOW_MAP_SIZE = 4096;
    RenderTarget m_SunShadowMap;                    // depth-only, D32_FLOAT (resource R32_TYPELESS), SRV R32_FLOAT
    PipelineStage m_ShadowDepthStage;
    PipelineStage m_DebugGrayStage;                 // single-channel texture as gray: AO views and the ShadowMap view

    DirectX::BoundingBox m_SceneBoundsWS;           // world-space union of every mesh part's bounds (set in LoadContent)

    // Sun. Direction angles: azimuth from +Z toward +X, elevation above the horizon.
    float m_SunAzimuthDeg    = 200.0f;
    float m_SunElevationDeg  = 70.0f;
    DirectX::XMFLOAT3 m_SunColor = DirectX::XMFLOAT3(1.0f, 0.95f, 0.85f);
    float m_SunIntensity     = 8.0f;
    DirectionalLight m_Sun;                         // filled in OnUpdate from the values above

    // Shadow controls (texels = texels of the shadow map).
    bool  m_ShadowsEnabled     = true;
    float m_ShadowBiasTexels   = 1.0f;
    float m_NormalOffsetTexels = 1.0f;
    float m_PCFRadiusTexels    = 1.5f;
    DirectX::XMMATRIX m_ShadowViewProjection;       // light view-projection of the fit, without the world matrix
    float m_ShadowTexelWorldSize = 0.0f;            // world units per shadow texel (the larger of the two sides)
    float m_ShadowDepthRangeWorld = 1.0f;           // world length of the box along the light direction

    // Preview of what a probe capture sees: the point and spot lights are left out (they are unshadowed and would leak into GI).
    bool m_ExcludeLocalLights = false;

private: /* SSAO */

    RenderTarget m_SSAORawRT;       // R8_UNORM Color0 - SSAO_PS output
    RenderTarget m_SSAOBlurPingRT;  // R8_UNORM Color0 - horizontal blur output
    RenderTarget m_SSAOBlurRT;      // R8_UNORM Color0 - vertical blur output (final AO)

    PipelineStage m_SSAOStage;
    PipelineStage m_SSAOBlurStage;

    // 4x4 R32G32B32A32_FLOAT, tiled random rotation vectors
    Texture m_SSAONoiseTexture;

    // Tangent-space hemisphere sample offsets, generated once in LoadContent.
    DirectX::XMFLOAT4 m_SSAOKernel[SSAO_KERNEL_SIZE];

    // Runtime tuning (cbuffer values, not PSO state)
    float m_SSAORadius    = 0.5f;
    float m_SSAOBias      = 0.025f;
    float m_SSAOPower     = 2.0f;
    float m_SSAOIntensity = 1.0f;

private:
    // Some geometry to render.
    std::unique_ptr<Mesh> m_SphereMesh;
    std::unique_ptr<Mesh> m_ConeMesh;

    std::unique_ptr<Mesh> m_SkyboxMesh;

    Texture m_DefaultTexture;
    Texture m_GraceCathedralPanoTexture;
    Texture m_GraceCathedralCubemap;

    // HDR Render target
    RenderTarget m_HDRRenderTarget;
    // Same HDR color texture, no depth: full-screen passes that sample G-buffer depth as an SRV
    // can't also have it bound as DSV (SetRenderTarget would transition it back to DEPTH_WRITE).
    RenderTarget m_HDRColorOnlyRT;

    PipelineStage m_SkyboxStage;
    // HDR -> SDR tone mapping into the window's render target.
    PipelineStage m_TonemapStage;

    D3D12_RECT m_ScissorRect;

    Camera m_Camera;
    struct alignas( 16 ) CameraData
    {
        DirectX::XMVECTOR m_InitialCamPos;
        DirectX::XMVECTOR m_InitialCamRot;
        float m_InitialFov;
    };
    CameraData* m_pAlignedCameraData;

    // Camera controller
    float m_Forward;
    float m_Backward;
    float m_Left;
    float m_Right;
    float m_Up;
    float m_Down;

    float m_Pitch;
    float m_Yaw;

    // Rotate the lights in a circle.
    bool m_AnimateLights;
    // Set to true if the Shift key is pressed.
    bool m_Shift;

    int m_Width;
    int m_Height;

    // Scale the HDR render target to a fraction of the window size.
    float m_RenderScale;

    // Define some lights.
    std::vector<PointLight> m_PointLights;
    std::vector<SpotLight> m_SpotLights;

    std::vector<LoadedMeshPart> m_LoadedMeshParts;
};