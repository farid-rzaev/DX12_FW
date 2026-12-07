#include "PipelineStage.h"

#include <Framework/Device.h>
#include <Framework/CommandList.h>
#include <Framework/DynamicDescriptorHeap.h>
#include <Framework/Material/Resource.h>
#include <Framework/Material/Texture.h>
#include <Framework/Material/UploadBuffer.h>
#include <Framework/ShaderCompiler/ShaderCompiler.h>
#include <Framework/ShaderCompiler/ShaderReflection.h>
#include <Framework/Stages/StageHotReload.h>
#include <Framework/Stages/StageViews.h>

#include <Framework/Common/Helpers.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

#include <d3d12sdklayers.h>

using Microsoft::WRL::ComPtr;

// =====================================================================================
//									   HELPERs 
// =====================================================================================

namespace
{
    using ReflectedResource = PipelineStage::ReflectedResource;

    struct FormatInfo
    {
        uint32_t                    ComponentCount;   // 0 = format not known to the validation below
        D3D_REGISTER_COMPONENT_TYPE ComponentType;    // what the VS sees (UNORM/SNORM/FLOAT read as float)
    };

    FormatInfo VertexFormatInfo(DXGI_FORMAT format)
    {
        const auto F = D3D_REGISTER_COMPONENT_FLOAT32;
        const auto U = D3D_REGISTER_COMPONENT_UINT32;
        const auto S = D3D_REGISTER_COMPONENT_SINT32;

        switch (format)
        {
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return { 4, F };
        case DXGI_FORMAT_R32G32B32A32_UINT:  return { 4, U };
        case DXGI_FORMAT_R32G32B32A32_SINT:  return { 4, S };
        case DXGI_FORMAT_R32G32B32_FLOAT:    return { 3, F };
        case DXGI_FORMAT_R32G32B32_UINT:     return { 3, U };
        case DXGI_FORMAT_R32G32B32_SINT:     return { 3, S };
        case DXGI_FORMAT_R32G32_FLOAT:       return { 2, F };
        case DXGI_FORMAT_R32G32_UINT:        return { 2, U };
        case DXGI_FORMAT_R32G32_SINT:        return { 2, S };
        case DXGI_FORMAT_R32_FLOAT:          return { 1, F };
        case DXGI_FORMAT_R32_UINT:           return { 1, U };
        case DXGI_FORMAT_R32_SINT:           return { 1, S };

        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_SNORM: return { 4, F };
        case DXGI_FORMAT_R16G16B16A16_UINT:  return { 4, U };
        case DXGI_FORMAT_R16G16B16A16_SINT:  return { 4, S };
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_SNORM:       return { 2, F };
        case DXGI_FORMAT_R16G16_UINT:        return { 2, U };
        case DXGI_FORMAT_R16G16_SINT:        return { 2, S };
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_R16_SNORM:          return { 1, F };
        case DXGI_FORMAT_R16_UINT:           return { 1, U };
        case DXGI_FORMAT_R16_SINT:           return { 1, S };

        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_SNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM:  return { 4, F };
        case DXGI_FORMAT_R8G8B8A8_UINT:
        case DXGI_FORMAT_R10G10B10A2_UINT:   return { 4, U };
        case DXGI_FORMAT_R8G8B8A8_SINT:      return { 4, S };
        case DXGI_FORMAT_R11G11B10_FLOAT:    return { 3, F };
        case DXGI_FORMAT_R8G8_UNORM:
        case DXGI_FORMAT_R8G8_SNORM:         return { 2, F };
        case DXGI_FORMAT_R8G8_UINT:          return { 2, U };
        case DXGI_FORMAT_R8G8_SINT:          return { 2, S };
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_SNORM:           return { 1, F };
        case DXGI_FORMAT_R8_UINT:            return { 1, U };
        case DXGI_FORMAT_R8_SINT:            return { 1, S };

        default:                             return { 0, D3D_REGISTER_COMPONENT_UNKNOWN };
        }
    }

    // The desc owns the vertex buffer layout; the VS signature only says what the shader reads.
    // Catches what D3D12 rejects with a bare E_INVALIDARG (missing semantic) and what it accepts
    // silently (too few components get filled with 0/1, float vs integer reinterpretation).
    void ValidateInputLayout(const std::string& stageName, const std::vector<ShaderReflection::VertexInput>& vertexInputs,
                             const std::vector<D3D12_INPUT_ELEMENT_DESC>& inputLayout)
    {
        for (const ShaderReflection::VertexInput& input : vertexInputs)
        {
            const std::string inputName = input.SemanticName + std::to_string(input.SemanticIndex);

            auto element = std::find_if(inputLayout.begin(), inputLayout.end(),
                [&](const D3D12_INPUT_ELEMENT_DESC& e)
                {
                    return e.SemanticName && ToLowerAscii(e.SemanticName) == ToLowerAscii(input.SemanticName) &&
                           e.SemanticIndex == input.SemanticIndex;
                });

            if (element == inputLayout.end())
            {
                throw std::runtime_error("PipelineStage '" + stageName + "': VS input '" + inputName + "' is missing from the input layout.");
            }

            const FormatInfo format = VertexFormatInfo(element->Format);
            if (format.ComponentCount == 0)
            {
                continue;
            }

            if (format.ComponentCount < input.ComponentCount)
            {
                throw std::runtime_error("PipelineStage '" + stageName + "': input layout element '" + inputName + "' has " +
                                         std::to_string(format.ComponentCount) + " components, the VS reads " +
                                         std::to_string(input.ComponentCount) + ".");
            }

            if (format.ComponentType != input.ComponentType)
            {
                throw std::runtime_error("PipelineStage '" + stageName + "': input layout element '" + inputName +
                                         "' has a different base type (float/uint/int) than the VS input.");
            }
        }
    }

    // Adds one shader's resources to the stage's. Resources are shared between shaders by NAME only.
    // Different names on the same register (e.g. VS b0 + PS b0) stay separate, stage-visible bindings.
    void AddResources(const ShaderReflection& reflection, D3D12_SHADER_VISIBILITY visibility,
                      std::vector<ReflectedResource>& inOutResources)
    {
        for (const ShaderReflection::Resource& current : reflection.Resources)
        {
            if (current.BindCount == 0)
            {
                throw std::runtime_error("PipelineStage: unbounded resource array '" + current.Name + "' is not supported.");
            }

            auto existing = std::find_if(inOutResources.begin(), inOutResources.end(),
                [&](const ReflectedResource& resource)
                {
                    return resource.Name == current.Name;
                });

            if (existing == inOutResources.end())
            {
                inOutResources.push_back({ current, visibility });
                continue;
            }

            const bool isSameDeclaration = existing->Type      == current.Type      &&
                                           existing->Dimension == current.Dimension &&
                                           existing->BindPoint == current.BindPoint &&
                                           existing->Space     == current.Space     &&
                                           existing->BindCount == current.BindCount &&
                                           existing->ByteSize  == current.ByteSize  &&
                                           existing->Layout    == current.Layout;
            if (!isSameDeclaration)
            {
                throw std::runtime_error("PipelineStage: incompatible shared declaration '" + current.Name + "'.");
            }

            if (!current.IsLayoutComplete)
            {
                throw std::runtime_error("PipelineStage: cannot validate shared structured buffer layout '" + current.Name + "'.");
            }

            existing->Visibility = D3D12_SHADER_VISIBILITY_ALL;
        }
    }

    D3D12_STATIC_SAMPLER_DESC SamplerFromName(const ReflectedResource& resource)
    {
        const std::string lowerName = ToLowerAscii(resource.Name);

        const bool isPoint  = lowerName == "pointclampsampler"  || lowerName == "pointwrapsampler";
        const bool isLinear = lowerName == "linearclampsampler" || lowerName == "linearwrapsampler";
        const bool isWrap   = lowerName == "pointwrapsampler"   || lowerName == "linearwrapsampler";
        if ((!isPoint && !isLinear) || resource.BindCount != 1 || resource.IsComparisonSampler)
        {
            throw std::runtime_error("PipelineStage: declare an explicit static sampler for '" + resource.Name + "'.");
        }

        const D3D12_TEXTURE_ADDRESS_MODE address = isWrap ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;

        CD3DX12_STATIC_SAMPLER_DESC sampler(
            resource.BindPoint,
            isPoint ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            address, address, address);

        sampler.RegisterSpace    = resource.Space;
        sampler.ShaderVisibility = resource.Visibility;
        return sampler;
    }

    D3D12_RESOURCE_STATES SRVState(bool isCompute, D3D12_SHADER_VISIBILITY visibility)
    {
        // Compute command lists reject PIXEL_SHADER_RESOURCE.
        if (isCompute)                                   return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (visibility == D3D12_SHADER_VISIBILITY_PIXEL) return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        if (visibility == D3D12_SHADER_VISIBILITY_ALL)   return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }

    // PSO topology TYPE for a command-list topology. Patch lists are rejected: stage descs have no HS/DS.
    D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyTypeFor(D3D_PRIMITIVE_TOPOLOGY topology)
    {
        switch (topology)
        {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
            return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        default:
            throw std::runtime_error("PipelineStage: unsupported primitive topology " + std::to_string((int)topology) + ".");
        }
    }

    std::vector<ShaderDesc> ShadersOf(const GraphicsStageDesc& desc)
    {
        ThrowIfFailed(!desc.VS.empty(), "PipelineStage: graphics stage requires a VS.");

        std::vector<ShaderDesc> shaders = { { desc.VS, ShaderType::Vertex, desc.Defines } };
        if (!desc.PS.empty())
        {
            shaders.push_back({ desc.PS, ShaderType::Pixel, desc.Defines });
        }
        return shaders;
    }

    std::vector<ShaderDesc> ShadersOf(const ComputeStageDesc& desc)
    {
        ThrowIfFailed(!desc.CS.empty(), "PipelineStage: compute stage requires a CS.");

        return { { desc.CS, ShaderType::Compute, desc.Defines } };
    }

    void Append(const ShaderSources& sources, ShaderSources& inOutSources)
    {
        inOutSources.Files.insert(inOutSources.Files.end(), sources.Files.begin(), sources.Files.end());
        inOutSources.MissingPaths.insert(inOutSources.MissingPaths.end(), sources.MissingPaths.begin(), sources.MissingPaths.end());
    }

    // Debug builds break on every D3D12 warning or error, which ends a process without a debugger.
    // While rebuilding a pipeline from an edited shader (say, a PS input the VS doesn't write) they are
    // expected, so they are collected instead. Finds nothing without the debug layer.
    class D3D12MessageCollector
    {
    public:
        D3D12MessageCollector()
        {
            if (FAILED(Device::Get().GetD3D12Device()->QueryInterface(IID_PPV_ARGS(&m_InfoQueue))))
            {
                return;
            }

            for (size_t i = 0; i < std::size(kSeverities); ++i)
            {
                m_WasBreaking[i] = m_InfoQueue->GetBreakOnSeverity(kSeverities[i]);
                m_InfoQueue->SetBreakOnSeverity(kSeverities[i], FALSE);
            }
            m_InfoQueue->ClearStoredMessages();   // they are in the Output window already
        }

        ~D3D12MessageCollector()
        {
            for (size_t i = 0; m_InfoQueue && i < std::size(kSeverities); ++i)
            {
                m_InfoQueue->SetBreakOnSeverity(kSeverities[i], m_WasBreaking[i]);
            }
        }

        D3D12MessageCollector(const D3D12MessageCollector&)            = delete;
        D3D12MessageCollector& operator=(const D3D12MessageCollector&) = delete;

        std::string GetMessages() const
        {
            std::string text;

            const UINT64 numMessages = m_InfoQueue ? m_InfoQueue->GetNumStoredMessages() : 0;
            for (UINT64 i = 0; i < numMessages; ++i)
            {
                SIZE_T size = 0;
                if (FAILED(m_InfoQueue->GetMessage(i, nullptr, &size)))
                {
                    continue;
                }

                std::vector<char> storage(size);
                D3D12_MESSAGE*    message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                if (FAILED(m_InfoQueue->GetMessage(i, message, &size)))
                {
                    continue;
                }

                // The queue belongs to the device: a message about anything else isn't ours.
                const bool isOurs = message->Category == D3D12_MESSAGE_CATEGORY_STATE_CREATION || message->Category == D3D12_MESSAGE_CATEGORY_SHADER;
                if (isOurs && message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
                {
                    text += std::string(message->pDescription) + "\n";
                }
            }

            return text;
        }

    private:
        static constexpr D3D12_MESSAGE_SEVERITY kSeverities[] = { D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_SEVERITY_WARNING };

        ComPtr<ID3D12InfoQueue> m_InfoQueue;
        BOOL                    m_WasBreaking[std::size(kSeverities)] = {};
    };
}

// =====================================================================================
//									   PipelineStage 
// =====================================================================================

PipelineStage::~PipelineStage()
{
    StageHotReload::Get().Remove(this);
}

void PipelineStage::Create(const GraphicsStageDesc& desc)
{
    CreateFrom(desc);

    m_IsCompute = false;
    m_Topology  = desc.Topology;
}

void PipelineStage::Create(const ComputeStageDesc& desc)
{
    CreateFrom(desc);

    m_IsCompute = true;
}

template<typename Desc>
void PipelineStage::CreateFrom(const Desc& desc)
{
    if (m_Pipeline)
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(m_Name) + "': Create was called twice.");
    }

    std::vector<Shader> shaders;
    ShaderSources       sources;
    for (const ShaderDesc& shaderDesc : ShadersOf(desc))
    {
        shaders.push_back(ShaderCompiler::Get().Compile(shaderDesc));
        Append(shaders.back().GetSources(), sources);
    }

    std::unique_ptr<Pipeline> pipeline = BuildPipeline(desc, shaders);

    m_Name      = desc.Name;
    m_Desc      = desc;
    m_Interface = pipeline->Resources;
    m_Sources   = std::move(sources);

    if (desc.HotReload)
    {
        StageHotReload::Get().Add(this);
    }

    m_Pipeline = std::move(pipeline);
}

const RootSignature& PipelineStage::GetRootSignature() const
{
    ThrowIfFailed(m_Pipeline != nullptr, "PipelineStage: used before Create.");
    return m_Pipeline->Signature;
}

std::string PipelineStage::Reload()
{
    std::string error;
    try
    {
        if (const auto* graphicsDesc = std::get_if<GraphicsStageDesc>(&m_Desc))
        {
            error = ReloadFrom(*graphicsDesc);
        }
        else if (const auto* computeDesc = std::get_if<ComputeStageDesc>(&m_Desc))
        {
            error = ReloadFrom(*computeDesc);
        }
    }
    catch (const std::exception& exception)
    {
        error = *exception.what() ? exception.what() : "unknown error";
    }

    LogMessage(error.empty() ? "[Shader] reloaded stage '" + ToUtf8(m_Name) + "'\n"
                             : "[Shader] can't reload stage '" + ToUtf8(m_Name) + "': " + error + "\n");
    return error;
}

template<typename Desc>
std::string PipelineStage::ReloadFrom(const Desc& desc)
{
    std::vector<Shader> shaders;
    ShaderSources       sources;
    std::string         errors;
    for (const ShaderDesc& shaderDesc : ShadersOf(desc))
    {
        ShaderCompileResult result = ShaderCompiler::Get().TryCompile(shaderDesc);

        Append(result.Sources, sources);
        shaders.push_back(result.Shader);
        if (!result.Shader.IsValid())
        {
            errors += result.Messages;
        }
    }

    // Of this attempt, whatever comes of it: the same files would only fail the same way again.
    m_Sources = std::move(sources);

    if (!errors.empty())
    {
        return errors;
    }

    std::unique_ptr<Pipeline> pipeline;
    {
        D3D12MessageCollector collector;
        try
        {
            pipeline = BuildPipeline(desc, shaders);
        }
        catch (const std::exception& exception)
        {
            return std::string(exception.what()) + "\n" + collector.GetMessages();
        }

        // A warning here is one that would have stopped Create in a debug build.
        const std::string messages = collector.GetMessages();
        if (!messages.empty())
        {
            return messages;
        }
    }

    const std::string change = FindInterfaceChange(pipeline->Resources);
    if (!change.empty())
    {
        return change;
    }

    // Command lists in flight keep the old PSO and root signature alive.
    m_Pipeline = std::move(pipeline);
    return {};
}

std::string PipelineStage::FindInterfaceChange(const std::vector<ReflectedResource>& newResources) const
{
    std::string changes;

    for (const ReflectedResource& resource : newResources)
    {
        // Static samplers are part of the pipeline, the C++ code doesn't bind them.
        if (resource.Type == D3D_SIT_SAMPLER)
        {
            continue;
        }

        auto known = std::find_if(m_Interface.begin(), m_Interface.end(),
            [&](const ReflectedResource& other) { return other.Name == resource.Name; });

        if (known == m_Interface.end())
        {
            changes += "'" + resource.Name + "' is new. Restart to use it.\n";
            continue;
        }

        // Not comparable (an array of StructuredBuffers): reordered members of the same total size go unnoticed.
        const bool isLayoutComparable = known->IsLayoutComplete && resource.IsLayoutComplete;
        const bool isSameInterface    = known->Type      == resource.Type      &&
                                        known->Dimension == resource.Dimension &&
                                        known->BindCount == resource.BindCount &&
                                        known->ByteSize  == resource.ByteSize  &&
                                        (!isLayoutComparable || known->Layout == resource.Layout);
        if (!isSameInterface)
        {
            changes += "The declaration of '" + resource.Name + "' changed. Restart to use it.\n";
        }
    }

    return changes;
}

std::unique_ptr<PipelineStage::Pipeline> PipelineStage::BuildPipeline(const GraphicsStageDesc& desc, const std::vector<Shader>& shaders)
{
    const Shader vs = shaders.at(0);
    const Shader ps = shaders.size() > 1 ? shaders[1] : Shader();

    const D3D12_PRIMITIVE_TOPOLOGY_TYPE topologyType = TopologyTypeFor(desc.Topology);
    // A pixel shader needs somewhere to write: a color target, or a depth target (alpha-tested depth-only pass, e.g. a shadow map).
    // Forgetting SetOutputs leaves both empty and is still caught here.
    ThrowIfFailed(desc.PS.empty() || !desc.RTVFormats.empty() || desc.Depth.Format != DXGI_FORMAT_UNKNOWN,
                  "PipelineStage: RTVFormats and the depth format are empty - call GraphicsStageDesc::SetOutputs or set them explicitly.");
    ThrowIfFailed(desc.RTVFormats.size() <= D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT, "PipelineStage: too many RTVFormats.");

    auto pipeline = std::make_unique<Pipeline>();

    AddResources(vs.GetReflection(), D3D12_SHADER_VISIBILITY_VERTEX, pipeline->Resources);
    if (ps.IsValid())
    {
        AddResources(ps.GetReflection(), D3D12_SHADER_VISIBILITY_PIXEL, pipeline->Resources);
    }

    const auto& vertexInputs   = vs.GetReflection().VertexInputs;
    const bool  hasInputLayout = !desc.InputLayout.empty();
    if (!vertexInputs.empty() && !hasInputLayout)
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(desc.Name) +
                                 "': VS has vertex inputs but the desc has no InputLayout (use GraphicsStageDesc::SetInputLayout).");
    }
    ValidateInputLayout(ToUtf8(desc.Name), vertexInputs, desc.InputLayout);
    pipeline->HasVertexInputs = !vertexInputs.empty();

    D3D12_ROOT_SIGNATURE_FLAGS rootSignatureFlags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                                                    D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                                                    D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    if (hasInputLayout)
    {
        rootSignatureFlags |= D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    }

    BuildRootSignature(desc.Name, desc.StaticSamplers, rootSignatureFlags, *pipeline);

    struct PipelineStateStream
    {
        CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE        pRootSignature;
        CD3DX12_PIPELINE_STATE_STREAM_INPUT_LAYOUT          InputLayout;
        CD3DX12_PIPELINE_STATE_STREAM_PRIMITIVE_TOPOLOGY    PrimitiveTopologyType;
        CD3DX12_PIPELINE_STATE_STREAM_VS                    VS;
        CD3DX12_PIPELINE_STATE_STREAM_PS                    PS;
        CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_DESC           Samples;
        CD3DX12_PIPELINE_STATE_STREAM_BLEND_DESC            Blend;
        CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER            Rasterizer;
        CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL1        DepthStencil;
        CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL_FORMAT  DSVFormat;
        CD3DX12_PIPELINE_STATE_STREAM_RENDER_TARGET_FORMATS RTVFormats;
    } stream;

    CD3DX12_DEPTH_STENCIL_DESC1 depthStencil(D3D12_DEFAULT);
    depthStencil.DepthEnable    = desc.Depth.Enabled ? TRUE : FALSE;
    depthStencil.DepthWriteMask = desc.Depth.Write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    depthStencil.DepthFunc      = desc.Depth.Func;

    D3D12_RT_FORMAT_ARRAY rtvFormats = {};
    rtvFormats.NumRenderTargets = (UINT)desc.RTVFormats.size();
    for (size_t i = 0; i < desc.RTVFormats.size(); ++i)
    {
        rtvFormats.RTFormats[i] = desc.RTVFormats[i];
    }

    stream.pRootSignature        = pipeline->Signature.GetRootSignature().Get();
    stream.InputLayout           = { hasInputLayout ? desc.InputLayout.data() : nullptr, (UINT)desc.InputLayout.size() };
    stream.PrimitiveTopologyType = topologyType;
    stream.VS                    = CD3DX12_SHADER_BYTECODE(vs.GetBytecode());
    stream.PS                    = CD3DX12_SHADER_BYTECODE(ps.GetBytecode());
    stream.Samples               = desc.Samples;
    stream.Blend                 = desc.Blend;
    stream.Rasterizer            = desc.Rasterizer;
    stream.DepthStencil          = depthStencil;
    stream.DSVFormat             = desc.Depth.Format;
    stream.RTVFormats            = rtvFormats;

    ID3D12Device5* device = Device::Get().GetD3D12Device();

    D3D12_PIPELINE_STATE_STREAM_DESC streamDesc = { sizeof(PipelineStateStream), &stream };
    ThrowIfFailed(device->CreatePipelineState(&streamDesc, IID_PPV_ARGS(&pipeline->State)),
                  "PipelineStage: CreatePipelineState failed (the D3D12 debug layer says why).");
    pipeline->State->SetName(desc.Name.c_str());

    return pipeline;
}

std::unique_ptr<PipelineStage::Pipeline> PipelineStage::BuildPipeline(const ComputeStageDesc& desc, const std::vector<Shader>& shaders)
{
    const Shader cs = shaders.at(0);

    auto pipeline = std::make_unique<Pipeline>();

    AddResources(cs.GetReflection(), D3D12_SHADER_VISIBILITY_ALL, pipeline->Resources);
    std::copy(std::begin(cs.GetReflection().ThreadGroupSize), std::end(cs.GetReflection().ThreadGroupSize), pipeline->ThreadGroupSize);

    BuildRootSignature(desc.Name, desc.StaticSamplers, D3D12_ROOT_SIGNATURE_FLAG_NONE, *pipeline);

    struct PipelineStateStream
    {
        CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE pRootSignature;
        CD3DX12_PIPELINE_STATE_STREAM_CS             CS;
    } stream;

    stream.pRootSignature = pipeline->Signature.GetRootSignature().Get();
    stream.CS             = CD3DX12_SHADER_BYTECODE(cs.GetBytecode());

    ID3D12Device5* device = Device::Get().GetD3D12Device();

    D3D12_PIPELINE_STATE_STREAM_DESC streamDesc = { sizeof(PipelineStateStream), &stream };
    ThrowIfFailed(device->CreatePipelineState(&streamDesc, IID_PPV_ARGS(&pipeline->State)),
                  "PipelineStage: CreatePipelineState failed (the D3D12 debug layer says why).");
    pipeline->State->SetName(desc.Name.c_str());

    return pipeline;
}

void PipelineStage::BuildRootSignature(const std::wstring& name, const std::vector<D3D12_STATIC_SAMPLER_DESC>& explicitSamplers,
                                       D3D12_ROOT_SIGNATURE_FLAGS flags, Pipeline& pipeline)
{
    std::vector<CD3DX12_ROOT_PARAMETER1>   rootParameters;
    std::vector<CD3DX12_DESCRIPTOR_RANGE1> ranges;
    std::vector<D3D12_STATIC_SAMPLER_DESC> staticSamplers;
    uint32_t                               rootCostDwords = 0;

    // Root parameters keep pointers into this vector - it must never reallocate.
    ranges.reserve(pipeline.Resources.size());

    for (const ReflectedResource& resource : pipeline.Resources)
    {
        // Samplers -> static samplers (explicit desc by register/space/visibility, otherwise a named preset).
        if (resource.Type == D3D_SIT_SAMPLER)
        {
            for (UINT i = 0; i < resource.BindCount; ++i)
            {
                auto explicitSampler = std::find_if(explicitSamplers.begin(), explicitSamplers.end(),
                    [&](const D3D12_STATIC_SAMPLER_DESC& sampler)
                    {
                        return sampler.ShaderRegister == resource.BindPoint + i &&
                               sampler.RegisterSpace  == resource.Space &&
                               (sampler.ShaderVisibility == resource.Visibility ||
                                sampler.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL);
                    });

                if (explicitSampler != explicitSamplers.end())
                {
                    staticSamplers.push_back(*explicitSampler);
                }
                else
                {
                    staticSamplers.push_back(SamplerFromName(resource));
                }
            }
            continue;
        }

        SlotKind kind;
        switch (resource.Type)
        {
        case D3D_SIT_CBUFFER:
            kind = SlotKind::RootCBV;
            break;
        case D3D_SIT_STRUCTURED:
        case D3D_SIT_TEXTURE:
        case D3D_SIT_TBUFFER:
        case D3D_SIT_BYTEADDRESS:
            kind = SlotKind::TableSRV;
            break;
        case D3D_SIT_UAV_RWTYPED:
        case D3D_SIT_UAV_RWSTRUCTURED:
        case D3D_SIT_UAV_RWBYTEADDRESS:
            kind = SlotKind::TableUAV;
            break;
        default:
            throw std::runtime_error("PipelineStage: unsupported resource type for '" + resource.Name + "'.");
        }

        const Slot slot = { kind, (uint32_t)rootParameters.size(), resource.BindCount, resource.ByteSize,
                            resource.Dimension, resource.Visibility, (uint32_t)pipeline.BindingDescs.size() };
        pipeline.Slots.emplace_back(resource.Name, slot);

        // BindCount > 1 is a contiguous array of descriptors in the table, but each element is a separate binding for the stage.
        // Example: Texture2D Cascades[4] : register(t0);  => BindCount = 4
        for (UINT i = 0; i < resource.BindCount; ++i)
        {
            pipeline.BindingDescs.push_back({ resource.Name, i });
        }

        CD3DX12_ROOT_PARAMETER1 rootParameter;
        if (kind == SlotKind::RootCBV)
        {
            if (resource.BindCount != 1)
            {
                throw std::runtime_error("PipelineStage: cbuffer arrays are not supported yet ('" + resource.Name + "').");
            }

            rootParameter.InitAsConstantBufferView(resource.BindPoint, resource.Space, D3D12_ROOT_DESCRIPTOR_FLAG_NONE, resource.Visibility);
            rootCostDwords += 2;
        }
        else
        {
            // One stage-visible table per resource, so unrelated VS/PS resources may both use e.g. t0.
            // Arrays occupy one contiguous range of the table.
            const D3D12_DESCRIPTOR_RANGE_TYPE rangeType = kind == SlotKind::TableSRV ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV
                                                                                     : D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            ranges.emplace_back(rangeType, resource.BindCount, resource.BindPoint, resource.Space);

            rootParameter.InitAsDescriptorTable(1, &ranges.back(), resource.Visibility);
            rootCostDwords += 1;
        }
        rootParameters.push_back(rootParameter);
    }

    // 64 DWORDs is the D3D12 limit; DynamicDescriptorHeap tracks tables in a 32-bit root-index mask.
    if (rootCostDwords > 64 || rootParameters.size() > 32)
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(name) + "': root signature exceeds D3D12/framework limits.");
    }

    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC rootSignatureDescription;
    rootSignatureDescription.Init_1_1((UINT)rootParameters.size(), rootParameters.data(),
                                      (UINT)staticSamplers.size(), staticSamplers.data(), flags);

    // SetRootSignatureDesc deep-copies parameters, ranges and samplers.
    pipeline.Signature.SetRootSignatureDesc(rootSignatureDescription.Desc_1_1, Device::Get().GetCaps().RootSignatureVersion);
    pipeline.Signature.GetRootSignature()->SetName(name.c_str());
}

void PipelineStage::Bind(CommandList& commandList) const
{
    ThrowIfFailed((bool)m_Pipeline, "PipelineStage: Create must be called before Bind.");

    const D3D12_COMMAND_LIST_TYPE commandListType = commandList.GetCommandListType();
    if (commandListType == D3D12_COMMAND_LIST_TYPE_COPY ||
        (!m_IsCompute && commandListType != D3D12_COMMAND_LIST_TYPE_DIRECT))
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(m_Name) + "': incompatible command list type.");
    }

    commandList.SetPipelineState(m_Pipeline->State);
    if (m_IsCompute)
    {
        commandList.SetComputeRootSignature(m_Pipeline->Signature);
    }
    else
    {
        commandList.SetGraphicsRootSignature(m_Pipeline->Signature);
        commandList.SetPrimitiveTopology(m_Topology);
    }

    // No re-parse of an unchanged root signature is needed: StartStage clears every binding, so
    // each descriptor of every table is staged again before the next Draw/Dispatch.
    commandList.StartStage(this, m_IsCompute, m_Pipeline->BindingDescs);
}

bool PipelineStage::HasBinding(const char* name) const
{
    return LookupSlot(name) != nullptr;
}

const PipelineStage::Slot* PipelineStage::LookupSlot(const char* name) const
{
    for (const auto& entry : m_Pipeline->Slots)
    {
        if (strcmp(entry.first.c_str(), name) == 0)
        {
            return &entry.second;
        }
    }

    return nullptr;
}

const PipelineStage::Slot* PipelineStage::FindSlot(const char* name, SlotKind expected) const
{
    const Slot* slot = LookupSlot(name);
    if (!slot)
    {
        const bool isRemoved = std::any_of(m_Interface.begin(), m_Interface.end(),
            [&](const ReflectedResource& resource) { return resource.Name == name; });
        if (isRemoved)
        {
            return nullptr;
        }

        throw std::runtime_error("PipelineStage '" + ToUtf8(m_Name) + "': unknown binding '" + name +
                                 "'. Use TrySet* for resources the shader may not declare.");
    }

    if (slot->Kind != expected)
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(m_Name) + "': wrong Set* call for '" + name + "'.");
    }

    return slot;
}

void PipelineStage::RequireActive(const CommandList& commandList) const
{
    if (commandList.m_ActiveStage != this)
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(m_Name) + "': Bind this stage before setting resources.");
    }
}

void PipelineStage::SetCBImpl(CommandList& commandList, const char* name, size_t sizeInBytes, const void* data) const
{
    RequireActive(commandList);
    const Slot* foundSlot = FindSlot(name, SlotKind::RootCBV);
    if (!foundSlot)
    {
        return;
    }
    const Slot& slot = *foundSlot;

    if (sizeInBytes != slot.ByteSize)
    {
        throw std::runtime_error("PipelineStage: C++/HLSL constant buffer size mismatch for '" + std::string(name) +
                                 "' (C++ " + std::to_string(sizeInBytes) + " bytes, HLSL " + std::to_string(slot.ByteSize) + " bytes).");
    }

    commandList.SetDynamicConstantBuffer(m_IsCompute, slot.RootIndex, sizeInBytes, data);

    commandList.m_StageBindings.at(slot.BindingIndex).Bound = true;
}

void PipelineStage::SetSRV(CommandList& commandList, const char* name, const Resource& resource,
                           const D3D12_SHADER_RESOURCE_VIEW_DESC* srvDesc, uint32_t arrayIndex) const
{
    RequireActive(commandList);
    const Slot* foundSlot = FindSlot(name, SlotKind::TableSRV);
    if (!foundSlot)
    {
        return;
    }
    const Slot& slot = *foundSlot;

    if (arrayIndex >= slot.ArraySize || !resource.IsValid())
    {
        throw std::runtime_error("PipelineStage: invalid SRV resource or array index for '" + std::string(name) + "'.");
    }

    const D3D12_RESOURCE_DESC resourceDesc = resource.GetD3D12ResourceDesc();
    StageViews::ValidateResource(resourceDesc, slot.Dimension);

    const D3D12_SHADER_RESOURCE_VIEW_DESC view = srvDesc ? *srvDesc : StageViews::DefaultSRV(resource, slot.Dimension);
    if ((UINT)view.ViewDimension != (UINT)slot.Dimension)
    {
        throw std::runtime_error("PipelineStage: SRV dimension does not match the shader for '" + std::string(name) + "'.");
    }

    if (view.ViewDimension == D3D12_SRV_DIMENSION_BUFFER && slot.ByteSize != 0 && view.Buffer.StructureByteStride != slot.ByteSize)
    {
        throw std::runtime_error("PipelineStage: structured buffer stride mismatch for '" + std::string(name) + "'.");
    }

    const StageSubresourceRange subresources = StageViews::Subresources(resourceDesc, view);

    // Textures cache one view per desc; buffers only cache their default view.
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    if (dynamic_cast<const Texture*>(&resource))
    {
        descriptor = resource.GetShaderResourceView(&view);
    }
    else if (!srvDesc)
    {
        descriptor = resource.GetShaderResourceView(nullptr);
    }
    else
    {
        descriptor = CreateTransientSRV(commandList, resource.GetD3D12Resource().Get(), view);
    }

    commandList.m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->StageDescriptors(slot.RootIndex, arrayIndex, 1, descriptor);

    D3D12_HEAP_PROPERTIES heapProperties = {};
    ThrowIfFailed(resource.GetD3D12Resource()->GetHeapProperties(&heapProperties, nullptr));

    commandList.RecordStageResource(slot.BindingIndex + arrayIndex, resource.GetD3D12Resource().Get(), subresources,
                                    SRVState(m_IsCompute, slot.Visibility), heapProperties.Type == D3D12_HEAP_TYPE_UPLOAD);
}

bool PipelineStage::TrySetSRV(CommandList& commandList, const char* name, const Resource& resource,
                              const D3D12_SHADER_RESOURCE_VIEW_DESC* srvDesc, uint32_t arrayIndex) const
{
    RequireActive(commandList);
    if (!HasBinding(name))
    {
        return false;
    }

    SetSRV(commandList, name, resource, srvDesc, arrayIndex);
    return true;
}

void PipelineStage::SetUAV(CommandList& commandList, const char* name, const Resource& resource,
                           const D3D12_UNORDERED_ACCESS_VIEW_DESC* uavDesc, uint32_t arrayIndex) const
{
    RequireActive(commandList);
    const Slot* foundSlot = FindSlot(name, SlotKind::TableUAV);
    if (!foundSlot)
    {
        return;
    }
    const Slot& slot = *foundSlot;

    if (arrayIndex >= slot.ArraySize || !resource.IsValid())
    {
        throw std::runtime_error("PipelineStage: invalid UAV resource or array index for '" + std::string(name) + "'.");
    }

    const D3D12_RESOURCE_DESC resourceDesc = resource.GetD3D12ResourceDesc();
    if (!(resourceDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS))
    {
        throw std::runtime_error("PipelineStage: resource bound to '" + std::string(name) + "' does not allow UAV access.");
    }
    StageViews::ValidateResource(resourceDesc, slot.Dimension);

    const D3D12_UNORDERED_ACCESS_VIEW_DESC view = uavDesc ? *uavDesc : StageViews::DefaultUAV(resource, slot.Dimension);
    if (view.ViewDimension != StageViews::UAVDimensionFor(slot.Dimension))
    {
        throw std::runtime_error("PipelineStage: UAV dimension does not match the shader for '" + std::string(name) + "'.");
    }

    if (view.ViewDimension == D3D12_UAV_DIMENSION_BUFFER && slot.ByteSize != 0 && view.Buffer.StructureByteStride != slot.ByteSize)
    {
        throw std::runtime_error("PipelineStage: structured buffer stride mismatch for '" + std::string(name) + "'.");
    }

    const StageSubresourceRange subresources = StageViews::Subresources(resourceDesc, view);

    // Textures cache one view per desc; buffers only cache their default view (incl. the counter for structured buffers).
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    if (dynamic_cast<const Texture*>(&resource))
    {
        descriptor = resource.GetUnorderedAccessView(&view);
    }
    else if (!uavDesc)
    {
        descriptor = resource.GetUnorderedAccessView(nullptr);
    }
    else
    {
        descriptor = CreateTransientUAV(commandList, resource.GetD3D12Resource().Get(), view);
    }

    commandList.m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->StageDescriptors(slot.RootIndex, arrayIndex, 1, descriptor);

    commandList.RecordStageResource(slot.BindingIndex + arrayIndex, resource.GetD3D12Resource().Get(), subresources,
                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

bool PipelineStage::TrySetUAV(CommandList& commandList, const char* name, const Resource& resource,
                              const D3D12_UNORDERED_ACCESS_VIEW_DESC* uavDesc, uint32_t arrayIndex) const
{
    RequireActive(commandList);
    if (!HasBinding(name))
    {
        return false;
    }

    SetUAV(commandList, name, resource, uavDesc, arrayIndex);
    return true;
}

void PipelineStage::SetNullUAV(CommandList& commandList, const char* name, uint32_t arrayIndex) const
{
    RequireActive(commandList);
    const Slot* foundSlot = FindSlot(name, SlotKind::TableUAV);
    if (!foundSlot)
    {
        return;
    }
    const Slot& slot = *foundSlot;

    if (arrayIndex >= slot.ArraySize)
    {
        throw std::runtime_error("PipelineStage: invalid UAV array index for '" + std::string(name) + "'.");
    }

    // A null descriptor still needs a valid typed view; any texture format works since nothing is accessed.
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
    uavDesc.ViewDimension = StageViews::UAVDimensionFor(slot.Dimension);
    uavDesc.Format        = DXGI_FORMAT_R8G8B8A8_UNORM;

    switch (uavDesc.ViewDimension)
    {
    case D3D12_UAV_DIMENSION_TEXTURE1DARRAY: uavDesc.Texture1DArray.ArraySize = 1; break;
    case D3D12_UAV_DIMENSION_TEXTURE2DARRAY: uavDesc.Texture2DArray.ArraySize = 1; break;
    case D3D12_UAV_DIMENSION_TEXTURE3D:      uavDesc.Texture3D.WSize          = 1; break;
    case D3D12_UAV_DIMENSION_BUFFER:
        throw std::runtime_error("PipelineStage: SetNullUAV supports texture UAVs only ('" + std::string(name) + "').");
    default:
        break;
    }

    const D3D12_CPU_DESCRIPTOR_HANDLE descriptor = CreateTransientUAV(commandList, nullptr, uavDesc);
    commandList.m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->StageDescriptors(slot.RootIndex, arrayIndex, 1, descriptor);

    // Bound without a resource, like a CBV: ValidateStage skips its barriers and overlap checks.
    // Reset first - a previous SetUAV on this slot (earlier dispatch) must not linger.
    StageBinding& binding = commandList.m_StageBindings.at(slot.BindingIndex + arrayIndex);
    binding       = StageBinding();
    binding.Bound = true;
    commandList.m_StageDirty = true;
}

void PipelineStage::UploadAndSetSRVImpl(CommandList& commandList, const char* name,
                                        size_t numElements, size_t elementSize, const void* data) const
{
    RequireActive(commandList);
    const Slot* foundSlot = FindSlot(name, SlotKind::TableSRV);
    if (!foundSlot)
    {
        return;
    }
    const Slot& slot = *foundSlot;

    if (slot.Dimension != D3D_SRV_DIMENSION_BUFFER || slot.ByteSize == 0 || slot.ArraySize != 1)
    {
        throw std::runtime_error("PipelineStage: UploadAndSetSRV requires a non-array StructuredBuffer ('" + std::string(name) + "').");
    }

    if (elementSize != slot.ByteSize)
    {
        throw std::runtime_error("PipelineStage: structured buffer stride mismatch for '" + std::string(name) + "'.");
    }

    if (numElements == 0 || numElements > UINT_MAX || data == nullptr)
    {
        throw std::runtime_error("PipelineStage: UploadAndSetSRV requires non-empty data ('" + std::string(name) + "').");
    }

    // A structured buffer view starts at a multiple of the stride, so over-allocate by one element
    // and start at the first stride-aligned element inside the allocation.
    UploadBuffer& uploadBuffer   = *commandList.m_UploadBuffer;
    const size_t  bufferSize     = numElements * elementSize;
    const size_t  allocationSize = bufferSize + elementSize;
    if (Math::AlignUp(allocationSize, 16) > uploadBuffer.GetPageSize())
    {
        throw std::runtime_error("PipelineStage: UploadAndSetSRV data for '" + std::string(name) + "' is " + std::to_string(bufferSize) +
                                 " bytes, the upload page size is " + std::to_string(uploadBuffer.GetPageSize()) + ".");
    }

    const UploadBuffer::Allocation allocation   = uploadBuffer.Allocate(allocationSize, 16);
    const size_t                   firstElement = Math::DivideByMultiple(allocation.Offset, elementSize);
    memcpy(static_cast<uint8_t*>(allocation.CPU) + (firstElement * elementSize - allocation.Offset), data, bufferSize);

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
    srvDesc.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Buffer.FirstElement        = firstElement;
    srvDesc.Buffer.NumElements         = static_cast<UINT>(numElements);
    srvDesc.Buffer.StructureByteStride = static_cast<UINT>(elementSize);

    const D3D12_CPU_DESCRIPTOR_HANDLE descriptor = CreateTransientSRV(commandList, allocation.Resource, srvDesc);
    commandList.m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->StageDescriptors(slot.RootIndex, 0, 1, descriptor);

    // The upload page is owned by the command list and stays alive until it is reset.
    commandList.RecordStageResource(slot.BindingIndex, allocation.Resource, StageSubresourceRange(), D3D12_RESOURCE_STATE_GENERIC_READ, true);
}

D3D12_CPU_DESCRIPTOR_HANDLE PipelineStage::CreateTransientSRV(CommandList& commandList, ID3D12Resource* resource,
                                                              const D3D12_SHADER_RESOURCE_VIEW_DESC& srvDesc) const
{
    Device& device     = Device::Get();
    auto    descriptor = device.AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device.GetD3D12Device()->CreateShaderResourceView(resource, &srvDesc, descriptor.GetDescriptorHandle());

    const D3D12_CPU_DESCRIPTOR_HANDLE handle = descriptor.GetDescriptorHandle();
    commandList.m_StageDescriptors.push_back(std::move(descriptor));
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE PipelineStage::CreateTransientUAV(CommandList& commandList, ID3D12Resource* resource,
                                                              const D3D12_UNORDERED_ACCESS_VIEW_DESC& uavDesc) const
{
    Device& device     = Device::Get();
    auto    descriptor = device.AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device.GetD3D12Device()->CreateUnorderedAccessView(resource, nullptr, &uavDesc, descriptor.GetDescriptorHandle());

    const D3D12_CPU_DESCRIPTOR_HANDLE handle = descriptor.GetDescriptorHandle();
    commandList.m_StageDescriptors.push_back(std::move(descriptor));
    return handle;
}

void PipelineStage::DispatchThreads(CommandList& commandList, uint32_t threadsX, uint32_t threadsY, uint32_t threadsZ) const
{
    RequireActive(commandList);
    ThrowIfFailed(m_IsCompute, "PipelineStage: DispatchThreads requires a compute stage.");

    commandList.Dispatch(Math::DivideByMultiple(threadsX, m_Pipeline->ThreadGroupSize[0]),
                         Math::DivideByMultiple(threadsY, m_Pipeline->ThreadGroupSize[1]),
                         Math::DivideByMultiple(threadsZ, m_Pipeline->ThreadGroupSize[2]));
}

void PipelineStage::DrawFullscreenTriangle(CommandList& commandList) const
{
    RequireActive(commandList);
    if (m_IsCompute || m_Pipeline->HasVertexInputs)
    {
        throw std::runtime_error("PipelineStage '" + ToUtf8(m_Name) +
                                 "': DrawFullscreenTriangle requires a graphics stage whose VS has no vertex inputs (SV_VertexID only).");
    }

    commandList.Draw(3);
}
