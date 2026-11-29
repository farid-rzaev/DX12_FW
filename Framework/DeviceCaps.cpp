#include "DeviceCaps.h"

#include <Framework/3RD_Party/Helpers.h>
#include <Framework/3RD_Party/IMGUI/imgui.h>

#include <stdexcept>

namespace
{
    // Feature levels, shader models and ray-tracing tiers all encode "major.minor" in their values,
    // each with a different base.
    std::string MajorMinor(unsigned value, unsigned base)
    {
        return std::to_string(value / base) + "." + std::to_string(value % base);
    }

    std::string ToString(D3D_FEATURE_LEVEL level) { return MajorMinor(static_cast<unsigned>(level) >> 8, 0x10); }
    std::string ToString(D3D_SHADER_MODEL model)  { return MajorMinor(static_cast<unsigned>(model), 0x10); }

    std::string ToString(D3D12_RAYTRACING_TIER tier)
    {
        return tier == D3D12_RAYTRACING_TIER_NOT_SUPPORTED ? "not supported" : MajorMinor(static_cast<unsigned>(tier), 10);
    }
}

DeviceCaps DeviceCaps::Query(IDXGIAdapter1* adapter, ID3D12Device* device)
{
    DeviceCaps caps;

    DXGI_ADAPTER_DESC1 adapterDesc = {};
    ThrowIfFailed(adapter->GetDesc1(&adapterDesc));
    for (const wchar_t* c = adapterDesc.Description; *c; ++c)
    {
        caps.AdapterName += *c < 128 ? static_cast<char>(*c) : '?';   // the ImGui font is ASCII
    }

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2 };
    D3D12_FEATURE_DATA_FEATURE_LEVELS featureLevels = {};
    featureLevels.NumFeatureLevels        = _countof(levels);
    featureLevels.pFeatureLevelsRequested = levels;
    ThrowIfFailed(device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &featureLevels, sizeof(featureLevels)));
    caps.FeatureLevel = featureLevels.MaxSupportedFeatureLevel;

    // The query fails for models this runtime doesn't know yet, so walk down from the newest one.
    const D3D_SHADER_MODEL models[] = { D3D_SHADER_MODEL_6_8, D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6, D3D_SHADER_MODEL_6_5 };
    for (D3D_SHADER_MODEL model : models)
    {
        D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = { model };
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))))
        {
            caps.ShaderModel = shaderModel.HighestShaderModel;
            break;
        }
    }

    D3D12_FEATURE_DATA_ROOT_SIGNATURE rootSignature = { D3D_ROOT_SIGNATURE_VERSION_1_1 };
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE, &rootSignature, sizeof(rootSignature))))
    {
        caps.RootSignatureVersion = rootSignature.HighestVersion;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    ThrowIfFailed(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
    caps.ResourceBindingTier = options.ResourceBindingTier;

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
    {
        caps.RaytracingTier = options5.RaytracingTier;
    }

    return caps;
}

std::string DeviceCaps::MinFeatureLevelName()
{
    return ToString(MinFeatureLevel);
}

void DeviceCaps::ThrowIfBelowMinimum() const
{
    if (ShaderModel < MinShaderModel)
    {
        throw std::runtime_error("GPU '" + AdapterName + "' supports shader model " + ToString(ShaderModel) +
                                 ", the framework needs " + ToString(MinShaderModel) + ". Try a newer driver.");
    }
}

void DeviceCaps::DrawGUI() const
{
    ImGui::Text("GPU: %s", AdapterName.c_str());
    ImGui::Text("Feature level: %s", ToString(FeatureLevel).c_str());
    ImGui::Text("Shader model: %s", ToString(ShaderModel).c_str());
    ImGui::Text("Resource binding tier: %d", static_cast<int>(ResourceBindingTier));
    ImGui::Text("Ray tracing tier: %s%s", ToString(RaytracingTier).c_str(), SupportsInlineRaytracing() ? "" : " (Stages 9+ need 1.1)");
}
