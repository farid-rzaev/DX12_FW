#pragma once

#include <Framework/3RD_Party/Defines.h>
#include <Framework/RootSignature.h>
#include <Framework/ShaderCompiler/Shader.h>
#include <Framework/ShaderCompiler/ShaderReflection.h>
#include <Framework/ShaderCompiler/ShaderSources.h>
#include <Framework/Stages/StageBindingState.h>
#include <Framework/Stages/StageDesc.h>

#include <wrl.h>

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

class CommandList;
class Resource;

// A graphics or compute pipeline stage built from a stage desc + shader reflection.
//
// The root signature is synthesized from the resources the shaders actually use:
//   - each cbuffer              -> inline root CBV                         (SetCB)
//   - each buffer / texture SRV -> its own stage-visible descriptor table  (SetSRV / UploadAndSetSRV)
//   - each UAV                  -> its own stage-visible descriptor table  (SetUAV)
//   - samplers                  -> static samplers
//
// Mesh passes take their input layout from the desc; reflection validates it against the
// VS input signature (semantic + index present, enough components, matching base type).
//
// Resources are bound BY NAME, as written in HLSL:
//   - Set* throws for names the shader doesn't declare and for the wrong Set* kind.
//   - TrySet* returns false for undeclared names (resources the compiler may strip).
//   - Every declared resource must be bound before Draw/Dispatch - the command list checks it.
//   - While a stage is bound, CommandList's manual root-binding calls (SetShaderResourceView, ...) throw.
//
// Edited HLSL is picked up while the application runs, see StageHotReload.
// Set* calls silently ignore resources removed by shader edits (hot reload).
class DX12_FW_API PipelineStage
{
public:
    PipelineStage() = default;
    ~PipelineStage();

    // Registered by address for hot reload.
    PipelineStage(const PipelineStage&) = delete;
    PipelineStage& operator=(const PipelineStage&) = delete;

    // Compile the shaders, build root signature + PSO. 
    // Call once, e.g. in LoadContent: throws the second time. If it fails, the stage stays empty.
    void Create(const GraphicsStageDesc& desc);
    void Create(const ComputeStageDesc& desc);

    // Set PSO + root signature (+ primitive topology for graphics stages) and start a fresh set of
    // required bindings on the command list.
    // Bindings persist across draws until the next Bind (or a manual PSO/root signature change).
    void Bind(CommandList& commandList) const;

    // Upload a dynamic constant buffer. sizeof(T) is validated against the HLSL cbuffer size.
    template<typename T>
    void SetCB(CommandList& commandList, const char* name, const T& data) const
    {
        SetCBImpl(commandList, name, sizeof(T), &data);
    }

    template<typename T>
    bool TrySetCB(CommandList& commandList, const char* name, const T& data) const
    {
        RequireActive(commandList);
        if (!HasBinding(name))
        {
            return false;
        }

        SetCB(commandList, name, data);
        return true;
    }

    // Bind an SRV. With srvDesc == nullptr a default view matching the shader dimension is
    // created (TextureCube resources get a cube view, StructuredBuffers a structured view).
    // Only the subresources selected by the view are transitioned.
    void SetSRV(CommandList& commandList, const char* name, const Resource& resource,
                const D3D12_SHADER_RESOURCE_VIEW_DESC* srvDesc = nullptr, uint32_t arrayIndex = 0) const;
    bool TrySetSRV(CommandList& commandList, const char* name, const Resource& resource,
                   const D3D12_SHADER_RESOURCE_VIEW_DESC* srvDesc = nullptr, uint32_t arrayIndex = 0) const;

    // Bind a UAV. With uavDesc == nullptr mip 0 of the resource is used.
    void SetUAV(CommandList& commandList, const char* name, const Resource& resource,
                const D3D12_UNORDERED_ACCESS_VIEW_DESC* uavDesc = nullptr, uint32_t arrayIndex = 0) const;
    bool TrySetUAV(CommandList& commandList, const char* name, const Resource& resource,
                   const D3D12_UNORDERED_ACCESS_VIEW_DESC* uavDesc = nullptr, uint32_t arrayIndex = 0) const;

    // Bind a null texture UAV to a declared output the shader won't write this dispatch
    // (e.g. unused mip outputs). Counts as bound; no resource, no barrier.
    void SetNullUAV(CommandList& commandList, const char* name, uint32_t arrayIndex = 0) const;

    // Copy CPU data into a transient upload-heap buffer and bind it as a structured SRV.
    // sizeof(T) is validated against the reflected HLSL stride.
    template<typename T>
    void UploadAndSetSRV(CommandList& commandList, const char* name, const std::vector<T>& data) const
    {
        UploadAndSetSRVImpl(commandList, name, data.size(), sizeof(T), data.data());
    }

    // Compute only: dispatch enough thread groups to cover the given number of
    // threads, using the shader's reflected [numthreads].
    void DispatchThreads(CommandList& commandList, uint32_t threadsX, uint32_t threadsY = 1, uint32_t threadsZ = 1) const;

    // Draw(3) for full-screen passes: the VS turns SV_VertexID 0..2 into one triangle that
    // covers the whole viewport, so no vertex buffer is bound and the vertex count is part of
    // the VS contract, not of the call site. Throws for compute stages and for stages whose VS
    // takes vertex inputs (known from reflection - mesh passes draw through Mesh::Draw).
    void DrawFullscreenTriangle(CommandList& commandList) const;

    bool                IsCompute() const { return m_IsCompute; }
    const std::wstring& GetName()   const { return m_Name; }

    const RootSignature& GetRootSignature() const;   // throws before Create
    Microsoft::WRL::ComPtr<ID3D12PipelineState> GetPipelineState() const { return m_Pipeline ? m_Pipeline->State : nullptr; }

    // A resource of the stage: declared by one shader, or by several with the same name.
    struct ReflectedResource : ShaderReflection::Resource
    {
        D3D12_SHADER_VISIBILITY Visibility;
    };

private:
    friend class StageHotReload;

    enum class SlotKind { RootCBV, TableSRV, TableUAV };

    struct Slot
    {
        SlotKind                Kind;
        uint32_t                RootIndex;
        uint32_t                ArraySize;
        uint32_t                ByteSize;
        D3D_SRV_DIMENSION       Dimension;
        D3D12_SHADER_VISIBILITY Visibility;
        uint32_t                BindingIndex;   // first entry in m_BindingDescs
    };

    // Everything derived from the shaders. Always built completely before it replaces the previous one.
    struct Pipeline
    {
        RootSignature                               Signature;
        Microsoft::WRL::ComPtr<ID3D12PipelineState> State;
        uint32_t                                    ThreadGroupSize[3] = { 1, 1, 1 };   // compute only
        bool                                        HasVertexInputs    = false;         // graphics only
        std::vector<ReflectedResource>              Resources;
        // Looked up by name on every Set* call. A stage has a handful of slots, so a linear scan
        // with strcmp beats hashing and - unlike a std::string-keyed map - never allocates.
        std::vector<std::pair<std::string, Slot>>   Slots;
        std::vector<StageBindingDesc>               BindingDescs;   // one per resource array element
    };

    template<typename Desc>
    void CreateFrom(const Desc& desc);

    // True if a reload could give a different result than the last attempt. Not while a file is locked:
    // it is still being saved, and waiting for it would stall the frame.
    bool NeedsReload() const { return m_Sources.HaveChanged() && !m_Sources.IsAnyLocked(); }

    // Compiles the shaders again and swaps the pipeline. Returns why it didn't (the stage is then
    // unchanged), empty on success. Nothing may be recording with this stage.
    std::string Reload();

    template<typename Desc>
    std::string ReloadFrom(const Desc& desc);

    // Why the C++ code that uses this stage can't work with the new resources, empty if it can.
    std::string FindInterfaceChange(const std::vector<ReflectedResource>& newResources) const;

    static std::unique_ptr<Pipeline> BuildPipeline(const GraphicsStageDesc& desc, const std::vector<Shader>& shaders);
    static std::unique_ptr<Pipeline> BuildPipeline(const ComputeStageDesc& desc, const std::vector<Shader>& shaders);

    // Fills Signature, Slots and BindingDescs from Resources.
    static void BuildRootSignature(const std::wstring& name, const std::vector<D3D12_STATIC_SAMPLER_DESC>& explicitSamplers,
                                   D3D12_ROOT_SIGNATURE_FLAGS flags, Pipeline& pipeline);

    bool HasBinding(const char* name) const;

    // Null for names the shaders don't declare.
    const Slot* LookupSlot(const char* name) const;

    // Throws for unknown names and for the wrong binding kind. Null if a hot reload removed the resource.
    const Slot* FindSlot(const char* name, SlotKind expected) const;

    // Throws if this stage isn't the one currently bound on the command list.
    void RequireActive(const CommandList& commandList) const;

    void SetCBImpl(CommandList& commandList, const char* name, size_t sizeInBytes, const void* data) const;
    void UploadAndSetSRVImpl(CommandList& commandList, const char* name,
                             size_t numElements, size_t elementSize, const void* data) const;

    // Descriptor for a view no resource cache provides. Lives until the command list is reset.
    D3D12_CPU_DESCRIPTOR_HANDLE CreateTransientSRV(CommandList& commandList, ID3D12Resource* resource,
                                                   const D3D12_SHADER_RESOURCE_VIEW_DESC& srvDesc) const;
    D3D12_CPU_DESCRIPTOR_HANDLE CreateTransientUAV(CommandList& commandList, ID3D12Resource* resource,
                                                   const D3D12_UNORDERED_ACCESS_VIEW_DESC& uavDesc) const;

    std::wstring              m_Name;
    bool                      m_IsCompute = false;
    D3D_PRIMITIVE_TOPOLOGY    m_Topology  = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;   // graphics only
    std::unique_ptr<Pipeline> m_Pipeline;

    // For hot reload. m_Interface = the resources at Create, which is what the C++ code was written for.
    std::variant<std::monostate, GraphicsStageDesc, ComputeStageDesc> m_Desc;
    std::vector<ReflectedResource>                                    m_Interface;
    ShaderSources                                                     m_Sources;
};
