#pragma once

#include <Framework/Common/Defines.h>

#include <d3d12.h>
#include <dxgi1_6.h>

#include <string>

// What the device can do. Queried once, right after the device is created.
struct DX12_FW_API DeviceCaps
{
    // The framework's minimums: shaders are SM 6.6, and FL 12_1 is the highest level WARP supports
    // (InitializeHeadless runs on WARP).
    static constexpr D3D_FEATURE_LEVEL MinFeatureLevel = D3D_FEATURE_LEVEL_12_1;
    static constexpr D3D_SHADER_MODEL  MinShaderModel  = D3D_SHADER_MODEL_6_6;

    std::string                 AdapterName;
    D3D_FEATURE_LEVEL           FeatureLevel         = MinFeatureLevel;
    D3D_SHADER_MODEL            ShaderModel          = D3D_SHADER_MODEL_5_1;
    D3D_ROOT_SIGNATURE_VERSION  RootSignatureVersion = D3D_ROOT_SIGNATURE_VERSION_1_0;
    D3D12_RESOURCE_BINDING_TIER ResourceBindingTier  = D3D12_RESOURCE_BINDING_TIER_1;
    D3D12_RAYTRACING_TIER       RaytracingTier       = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    bool                        TearingSupported     = false;   // From DXGI, not D3D12: see QueryTearingSupport (Device.cpp).

    // RayQuery from any shader stage (DXR 1.1). Not required until Stage 9.
    bool SupportsInlineRaytracing() const { return RaytracingTier >= D3D12_RAYTRACING_TIER_1_1; }

    static std::string MinFeatureLevelName();

    static DeviceCaps Query(IDXGIAdapter1* adapter, ID3D12Device* device);

    // Throws with the actual values if the device is below the minimums.
    void ThrowIfBelowMinimum() const;

    // Text lines for the current ImGui window or menu.
    void DrawGUI() const;
};
