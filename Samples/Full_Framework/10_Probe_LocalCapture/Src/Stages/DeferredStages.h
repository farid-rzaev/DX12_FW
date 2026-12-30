#pragma once

#include "FullscreenStage.h"

#include <Framework/Material/Mesh.h>
#include <Framework/Stages/StageDesc.h>

// Deferred-path pipeline stages (skybox, G-buffer, lighting, tonemap). Only non-deducible state
// is listed here; root signature, binding slots and static samplers come from shader reflection.
// To tweak per sample: copy the returned desc and mutate fields before PipelineStage::Create.

// Inverted cube drawn first into the HDR target. Nothing depth-tests against the HDR depth
// afterwards (lighting writes to the color-only RT), so depth stays disabled.
inline GraphicsStageDesc MakeSkyboxStageDesc(const RenderTarget& output)
{
    GraphicsStageDesc d;
    d.Name = L"Skybox";
    d.VS   = L"Skybox_VS.hlsl";
    d.PS   = L"Skybox_PS.hlsl";
    d.SetInputLayout(Mesh::GetInputLayout());
    d.SetOutputs(output);
    return d;
}

inline GraphicsStageDesc MakeGBufferStageDesc(const RenderTarget& output)
{
    GraphicsStageDesc d;
    d.Name = L"G-Buffer";
    d.VS   = L"GBuffer_VS.hlsl";
    d.PS   = L"GBuffer_PS.hlsl";
    d.SetInputLayout(Mesh::GetInputLayout());
    d.SetOutputs(output);

    d.Depth.Enabled = true;
    d.Depth.Write   = true;
    d.Depth.Func    = D3D12_COMPARISON_FUNC_LESS;
    return d;
}

inline GraphicsStageDesc MakeDeferredLightingStageDesc(const RenderTarget& output)
{
    GraphicsStageDesc d = MakeFullscreenStageDesc(L"Deferred Lighting", L"DeferredLighting_PS.hlsl", output);

    // Comparison sampler for the sun's shadow map (s2). Needs an explicit desc: only the four preset samplers are deduced.
    // Bilinear compare = 2x2 hardware PCF per tap. The white border makes everything outside the map lit.
    d.StaticSamplers.push_back(
        CD3DX12_STATIC_SAMPLER_DESC(
            2, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
            D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
            0.0f, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL, D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE,
            0.0f, D3D12_FLOAT32_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 0)
    );
    return d;
}

// Depth-only pass into the sun's shadow map. The pixel shader only alpha-tests (clip), so foliage casts holes, not quads.
// Cull mode NONE: curtains, leaves and chains are single-sided planes that must cast from both sides.
// The slope-scaled bias and its clamp are pipeline state, fixed at Create; the ImGui bias is a receiver-side constant in the lighting pass.
inline GraphicsStageDesc MakeShadowDepthStageDesc(const RenderTarget& output)
{
    GraphicsStageDesc d;
    d.Name = L"Shadow Depth";
    d.VS   = L"ShadowDepth_VS.hlsl";
    d.PS   = L"ShadowDepth_PS.hlsl";
    d.SetInputLayout(Mesh::GetInputLayout());
    d.SetOutputs(output);

    d.Depth.Enabled = true;
    d.Depth.Write   = true;
    d.Depth.Func    = D3D12_COMPARISON_FUNC_LESS;

    d.Rasterizer.CullMode             = D3D12_CULL_MODE_NONE;
    d.Rasterizer.DepthBias            = 0;
    d.Rasterizer.SlopeScaledDepthBias = 2.0f;
    d.Rasterizer.DepthBiasClamp       = 0.001f;   // keeps near-grazing walls from getting a huge offset (peter-panning)
    return d;
}

// Shows a single-channel texture as grayscale in the HDR target: AO_Raw / AO_Blurred / ShadowMap view modes.
inline GraphicsStageDesc MakeDebugGrayStageDesc(const RenderTarget& output)
{
    return MakeFullscreenStageDesc(L"Debug Gray", L"DebugGray_PS.hlsl", output);
}

// HDR -> SDR into the window's render target.
inline GraphicsStageDesc MakeTonemapStageDesc(const RenderTarget& output)
{
    return MakeFullscreenStageDesc(L"HDR to SDR", L"HDRtoSDR_PS.hlsl", output);
}
