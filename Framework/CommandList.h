#pragma once

#include <Framework/Common/Defines.h>

#include <Framework/DescriptorAllocation.h>
#include <Framework/Material/TextureUsage.h>
#include <Framework/Stages/StageBindingState.h>

#include <d3d12.h>
#include <wrl.h>

#include <map>
#include <vector>
#include <memory> // for std::unique_ptr
#include <mutex>  // for std::mutex
#include <assert.h>

class Buffer;
class ByteAddressBuffer;
class ConstantBuffer;
class Device;
class DynamicDescriptorHeap;
class IndexBuffer;
class PipelineStage;
class RenderTarget;
class Resource;
class ResourceStateTracker;
class StructuredBuffer;
class RootSignature;
class Texture;
class UploadBuffer;
class VertexBuffer;

class DX12_FW_API CommandList
{
public:
    // Created by a CommandQueue, which passes its Device.
    CommandList(Device& device, D3D12_COMMAND_LIST_TYPE type);
    virtual ~CommandList();

    D3D12_COMMAND_LIST_TYPE GetCommandListType() const
    {
        return m_d3d12CommandListType;
    }

    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> GetGraphicsCommandList() const
    {
        return m_d3d12CommandList;
    }

    // Transition a resource to a particular state.
    // --
    // @param resource - The resource to transition.
    // @param stateAfter - The state to transition the resource to. The before state is resolved by the resource state tracker.
    // @param subresource - The subresource to transition. By default, this is D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES which indicates that all subresources are transitioned to the same state.
    // @param flushBarriers - Force flush any barriers. Resource barriers need to be flushed before a command (draw, dispatch, or copy) that expects the resource to be in a particular state can run.
    void TransitionBarrier( const Resource& resource, D3D12_RESOURCE_STATES stateAfter, UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, bool flushBarriers = false );
    void TransitionBarrier(Microsoft::WRL::ComPtr<ID3D12Resource> resource, D3D12_RESOURCE_STATES stateAfter, UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, bool flushBarriers = false);

     // Add a UAV barrier to ensure that any writes to a resource have before reading from the resource.
     // --
     // @param resource - The resource to add a UAV barrier for.
     // @param flushBarriers - Force flush any barriers. Resource barriers need to flushed before a command
     //        (draw, dispatch, or copy) that expects the resource to be in a particular state can run.
    void UAVBarrier( const Resource& resource, bool flushBarriers = false );
    void UAVBarrier(Microsoft::WRL::ComPtr<ID3D12Resource> resource, bool flushBarriers = false);

     // Add an aliasing barrier to indicate a transition between usages of two 
     // different resources that occupy the same space in a heap.
     // --
     // @param beforeResource - The resource that currently occupies the heap.
     // @param afterResource - The resource that will occupy the space in the heap.
    void AliasingBarrier( const Resource& beforeResource, const Resource& afterResource, bool flushBarriers = false );
    void AliasingBarrier(Microsoft::WRL::ComPtr<ID3D12Resource> beforeResource, Microsoft::WRL::ComPtr<ID3D12Resource> afterResource, bool flushBarriers = false);

    // Flush any barriers that have been pushed to the command list.
    void FlushResourceBarriers();

	// Copy resources.
	void CopyResource(Resource& dstRes, const Resource& srcRes);
    void CopyResource(Microsoft::WRL::ComPtr<ID3D12Resource> dstRes, Microsoft::WRL::ComPtr<ID3D12Resource> srcRes);

    // Resolve a multisampled resource into a non-multisampled resource.
    void ResolveSubresource( Resource& dstRes, const Resource& srcRes, uint32_t dstSubresource = 0, uint32_t srcSubresource = 0 );

    // Copy the contents to a vertex buffer in GPU memory.
    void CopyVertexBuffer( VertexBuffer& vertexBuffer, size_t numVertices, size_t vertexStride, const void* vertexBufferData );
    
    template<typename T>
    void CopyVertexBuffer( VertexBuffer& vertexBuffer, const std::vector<T>& vertexBufferData )
    {
        CopyVertexBuffer( vertexBuffer, vertexBufferData.size(), sizeof( T ), vertexBufferData.data() );
    }

    // Copy the contents to an index buffer in GPU memory.
    void CopyIndexBuffer( IndexBuffer& indexBuffer, size_t numIndicies, DXGI_FORMAT indexFormat, const void* indexBufferData );
    
    template<typename T>
    void CopyIndexBuffer( IndexBuffer& indexBuffer, const std::vector<T>& indexBufferData )
    {
        assert( sizeof( T ) == 2 || sizeof( T ) == 4 );

        DXGI_FORMAT indexFormat = ( sizeof( T ) == 2 ) ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
        CopyIndexBuffer( indexBuffer, indexBufferData.size(), indexFormat, indexBufferData.data() );
    }

    // Copy the contents to a byte address buffer in GPU memory.
    void CopyByteAddressBuffer( ByteAddressBuffer& byteAddressBuffer, size_t bufferSize, const void* bufferData );
    
    template<typename T>
    void CopyByteAddressBuffer( ByteAddressBuffer& byteAddressBuffer, const T& data )
    {
        CopyByteAddressBuffer( byteAddressBuffer, sizeof( T ), &data );
    }

    //Copy the contents to a structured buffer in GPU memory.
    void CopyStructuredBuffer( StructuredBuffer& structuredBuffer, size_t numElements, size_t elementSize, const void* bufferData );
    
    template<typename T>
    void CopyStructuredBuffer( StructuredBuffer& structuredBuffer, const std::vector<T>& bufferData )
    {
        CopyStructuredBuffer( structuredBuffer, bufferData.size(), sizeof( T ), bufferData.data() );
    }

    // Set the current primitive topology for the rendering pipeline.
    void SetPrimitiveTopology( D3D_PRIMITIVE_TOPOLOGY primitiveTopology );

    // Load a texture by a filename.
    void LoadTextureFromFile( Texture& texture, const std::wstring& fileName, TextureUsage textureUsage = TextureUsage::Albedo );

    // Clear a texture.
    void ClearTexture( const Texture& texture, const float clearColor[4] );

    // Clear depth/stencil texture.
    void ClearDepthStencilTexture( const Texture& texture, D3D12_CLEAR_FLAGS clearFlags, float depth = 1.0f, uint8_t stencil = 0 );

     // Generate mips for the texture.
     // The first subresource is used to generate the mip chain.
     // Mips are automatically generated for textures loaded from files.
    void GenerateMips( Texture& texture );

     // Generate a cubemap texture from a panoramic (equirectangular) texture.
    void PanoToCubemap(const Texture& inPanoTexture, Texture& outCubemapTexture);

    void EnvToIrradianceCubemap(const Texture& inCubemapTexture, const Texture& outIrradianceTexture);
    void EnvToSpecularPrefilterCubemap(const Texture& inCubemapTexture, const Texture& outSpecularPrefilterTexture);
    void BrdfLut(const Texture& outBrdfLutTexture);

    // Copy subresource data to a texture.
    void CopyTextureSubresource( Texture& texture, uint32_t firstSubresource, uint32_t numSubresources, D3D12_SUBRESOURCE_DATA* subresourceData );

    // Set a dynamic constant buffer data to an inline descriptor in the root signature.
    void SetGraphicsDynamicConstantBuffer( uint32_t rootParameterIndex, size_t sizeInBytes, const void* bufferData );
    
    template<typename T>
    void SetGraphicsDynamicConstantBuffer( uint32_t rootParameterIndex, const T& data )
    {
        SetGraphicsDynamicConstantBuffer( rootParameterIndex, sizeof( T ), &data );
    }

    // Set a dynamic constant buffer data to an inline descriptor in the compute root signature.
    void SetComputeDynamicConstantBuffer( uint32_t rootParameterIndex, size_t sizeInBytes, const void* bufferData );

    template<typename T>
    void SetComputeDynamicConstantBuffer( uint32_t rootParameterIndex, const T& data )
    {
        SetComputeDynamicConstantBuffer( rootParameterIndex, sizeof( T ), &data );
    }

    // Set a set of 32-bit constants on the graphics pipeline.
    void SetGraphics32BitConstants( uint32_t rootParameterIndex, uint32_t numConstants, const void* constants );

    template<typename T>
    void SetGraphics32BitConstants( uint32_t rootParameterIndex, const T& constants )
    {
        static_assert( sizeof( T ) % sizeof( uint32_t ) == 0, "Size of type must be a multiple of 4 bytes" );
        SetGraphics32BitConstants( rootParameterIndex, sizeof( T ) / sizeof( uint32_t ), &constants );
    }

    // Set a set of 32-bit constants on the compute pipeline.
    void SetCompute32BitConstants( uint32_t rootParameterIndex, uint32_t numConstants, const void* constants );
    template<typename T>
    void SetCompute32BitConstants( uint32_t rootParameterIndex, const T& constants )
    {
        static_assert( sizeof( T ) % sizeof( uint32_t ) == 0, "Size of type must be a multiple of 4 bytes" );
        SetCompute32BitConstants( rootParameterIndex, sizeof( T ) / sizeof( uint32_t ), &constants );
    }

    // Set the vertex buffer to the rendering pipeline.
    void SetVertexBuffer( uint32_t slot, const VertexBuffer& vertexBuffer );

    // Set dynamic vertex buffer data to the rendering pipeline.
    void SetDynamicVertexBuffer( uint32_t slot, size_t numVertices, size_t vertexSize, const void* vertexBufferData );

    template<typename T>
    void SetDynamicVertexBuffer( uint32_t slot, const std::vector<T>& vertexBufferData )
    {
        SetDynamicVertexBuffer( slot, vertexBufferData.size(), sizeof( T ), vertexBufferData.data() );
    }

    // Bind the index buffer to the rendering pipeline.
    void SetIndexBuffer( const IndexBuffer& indexBuffer );

    // Bind dynamic index buffer data to the rendering pipeline.
    void SetDynamicIndexBuffer( size_t numIndicies, DXGI_FORMAT indexFormat, const void* indexBufferData );
    
    template<typename T>
    void SetDynamicIndexBuffer( const std::vector<T>& indexBufferData )
    {
        static_assert( sizeof( T ) == 2 || sizeof( T ) == 4 );

        DXGI_FORMAT indexFormat = ( sizeof( T ) == 2 ) ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
        SetDynamicIndexBuffer( indexBufferData.size(), indexFormat, indexBufferData.data() );
    }

    // Set dynamic structured buffer contents.
    void SetGraphicsDynamicStructuredBuffer( uint32_t slot, size_t numElements, size_t elementSize, const void* bufferData );
    
    template<typename T>
    void SetGraphicsDynamicStructuredBuffer( uint32_t slot, const std::vector<T>& bufferData )
    {
        SetGraphicsDynamicStructuredBuffer( slot, bufferData.size(), sizeof( T ), bufferData.data() );
    }

    // Set dynamic structured buffer contents on the compute pipeline.
    void SetComputeDynamicStructuredBuffer( uint32_t slot, size_t numElements, size_t elementSize, const void* bufferData );

    template<typename T>
    void SetComputeDynamicStructuredBuffer( uint32_t slot, const std::vector<T>& bufferData )
    {
        SetComputeDynamicStructuredBuffer( slot, bufferData.size(), sizeof( T ), bufferData.data() );
    }

    // Set viewports.
    void SetViewport( const D3D12_VIEWPORT& viewport );
    void SetViewports( const std::vector<D3D12_VIEWPORT>& viewports );

    // Set scissor rects.
    void SetScissorRect( const D3D12_RECT& scissorRect );
    void SetScissorRects( const std::vector<D3D12_RECT>& scissorRects );

    // Set the pipeline state object on the command list.
    void SetPipelineState( Microsoft::WRL::ComPtr<ID3D12PipelineState> pipelineState );

    // Set the current root signature on the command list.
    void SetGraphicsRootSignature( const RootSignature& rootSignature );
    void SetComputeRootSignature( const RootSignature& rootSignature );

    // Set the SRV on the graphics pipeline.
    void SetShaderResourceView(
        uint32_t rootParameterIndex,
        uint32_t descriptorOffset,
        const Resource& resource,
        D3D12_RESOURCE_STATES stateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        UINT firstSubresource = 0,
        UINT numSubresources = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        const D3D12_SHADER_RESOURCE_VIEW_DESC* srv = nullptr
    );

    // Set the UAV on the graphics pipeline.
    void SetUnorderedAccessView( 
        uint32_t rootParameterIndex, 
        uint32_t descrptorOffset,
        const Resource& resource, 
        D3D12_RESOURCE_STATES stateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        UINT firstSubresource = 0,
        UINT numSubresources = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
        const D3D12_UNORDERED_ACCESS_VIEW_DESC* uav = nullptr
    );

    // Set the render targets for the graphics rendering pipeline.
    void SetRenderTarget( const RenderTarget& renderTarget );

    // Draw geometry.
    void Draw( uint32_t vertexCount, uint32_t instanceCount = 1, uint32_t startVertex = 0, uint32_t startInstance = 0 );
    void DrawIndexed( uint32_t indexCount, uint32_t instanceCount = 1, uint32_t startIndex = 0, int32_t baseVertex = 0, uint32_t startInstance = 0 );

	// Dispatch a compute shader.
	void Dispatch(uint32_t numGroupsX, uint32_t numGroupsY = 1, uint32_t numGroupsZ = 1);

    /***************************************************************************
     * Methods defined below are only intended to be used by internal classes. *
     ***************************************************************************/

    // Close the command list.Used by the command queue.
    // --
    // @param pendingCommandList The command list that is used to execute pending resource barriers (if any) for this command list.
    // @return true if there are any pending resource barriers that need to be processed.
    bool Close( CommandList& pendingCommandList );
    // Just close the command list. This is useful for pending command lists.
    void Close();

    // Reset the command list. This should only be called by the CommandQueue
    // before the command list is returned from CommandQueue::GetCommandList.
    void Reset();

    // Release tracked objects. Useful if the swap chain needs to be resized.
    void ReleaseTrackedObjects();

    // Set the currently bound descriptor heap.
    // Should only be called by the DynamicDescriptorHeap class.
    void SetDescriptorHeap( D3D12_DESCRIPTOR_HEAP_TYPE heapType, ID3D12DescriptorHeap* heap );

    std::shared_ptr<CommandList> GetGenerateMipsCommandList() const
    {
        return m_ComputeCommandList;
    }

protected:

private:
    // PipelineStage drives binding validation through the Stage methods and members below.
    friend class PipelineStage;

    // The manual root-binding calls (Set*DynamicConstantBuffer, Set*32BitConstants, Set*DynamicStructuredBuffer,
    // SetShaderResourceView, SetUnorderedAccessView) are for manual pipelines only. While a PipelineStage is
    // bound they would replace one of its bindings behind its validation, so they throw.
    void ThrowIfStageActive( const char* function ) const;

    // Upload data and bind it as a root CBV. Set*DynamicConstantBuffer without the check above; PipelineStage::SetCB uses it.
    void SetDynamicConstantBuffer( bool isCompute, uint32_t rootParameterIndex, size_t sizeInBytes, const void* bufferData );

    void TrackResource(Microsoft::WRL::ComPtr<ID3D12Object> object);
    void TrackResource(const Resource& res);

    // Generate mips for UAV compatible textures.
    void GenerateMips_UAV( Texture& texture, DXGI_FORMAT format );

    // Copy the contents of a CPU buffer to a GPU buffer (possibly replacing the previous buffer contents).
    void CopyBuffer( Buffer& buffer, size_t numElements, size_t elementSize, const void* bufferData, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE );

    // Binds the current descriptor heaps to the command list.
    void BindDescriptorHeaps();

    // Make the stage active with all of its required bindings unbound. Called by PipelineStage::Bind.
    // bindingDescs must outlive the recording (it is owned by the stage).
    void StartStage( const PipelineStage* stage, bool isCompute, const std::vector<StageBindingDesc>& bindingDescs );

    // Forget the active stage. Manual PSO/root signature changes and Reset do this.
    void ClearActiveStage();

    // Record the resource and the subresources/state a PipelineStage binding needs.
    void RecordStageResource( uint32_t bindingIndex, ID3D12Resource* resource, const StageSubresourceRange& subresources,
                              D3D12_RESOURCE_STATES state, bool isUploadHeap = false );

    // Called by Draw/Dispatch: throw if a binding of the active stage is missing or two views of it
    // conflict, then queue its transitions and UAV barriers. No-op for manually configured pipelines.
    // Skipped while nothing it depends on changed since the last successful run (m_StageDirty).
    void ValidateStage( bool isCompute );

    // A barrier issued outside ValidateStage: if it touches a resource bound to the active stage,
    // the next Draw/Dispatch must validate (and re-transition) again.
    void InvalidateStageIfBound( ID3D12Resource* resource );

    // Merge one subresource access into m_StageAccesses; throws if it overlaps a writable access.
    void AddStageAccess( uint32_t bindingIndex, ID3D12Resource* resource, UINT subresource, UINT numSubresources, D3D12_RESOURCE_STATES state );

    using TrackedObjects = std::vector < Microsoft::WRL::ComPtr<ID3D12Object> >;

    D3D12_COMMAND_LIST_TYPE m_d3d12CommandListType;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2>  m_d3d12CommandList;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>      m_d3d12CommandAllocator;

    // For copy queues, it may be necessary to generate mips while loading textures.
    // Mips can't be generated on copy queues but must be generated on compute or
    // direct queues. In this case, a Compute command list is generated and executed 
    // after the copy queue is finished uploading the first sub resource.
    std::shared_ptr<CommandList>                        m_ComputeCommandList;

    // Keep track of the currently bound root signatures to minimize root
    // signature changes.
    ID3D12RootSignature*                                m_RootSignature;
    // The same root signature may be bound as graphics and as compute - both need their own Set call.
    bool                                                m_RootSignatureIsCompute = false;

    // Resource created in an upload heap. Useful for drawing of dynamic geometry
    // or for uploading constant buffer data that changes every draw call.
    std::unique_ptr<UploadBuffer>                       m_UploadBuffer;

    // Resource state tracker is used by the command list to track (per command list)
    // the current state of a resource. The resource state tracker also tracks the 
    // global state of a resource in order to minimize resource state transitions.
    std::unique_ptr<ResourceStateTracker>               m_ResourceStateTracker;

    // The dynamic descriptor heap allows for descriptors to be staged before
    // being committed to the command list. Dynamic descriptors need to be
    // committed before a Draw or Dispatch.
    std::unique_ptr<DynamicDescriptorHeap>              m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES];

    // Keep track of the currently bound descriptor heaps. Only change descriptor 
    // heaps if they are different than the currently bound descriptor heaps.
    ID3D12DescriptorHeap*                               m_DescriptorHeaps[D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES];

    // Framework compute stages (built from bytecode headers + reflection on first use).
    std::unique_ptr<PipelineStage>                      m_GenerateMipsStage;                  // Mip map generation.
    std::unique_ptr<PipelineStage>                      m_PanoToCubemapStage;                 // Panorama (equirectangular) -> cubemap.
    std::unique_ptr<PipelineStage>                      m_EnvToIrradianceCubemapStage;        // Environment cubemap -> irradiance cubemap.
    std::unique_ptr<PipelineStage>                      m_EnvToSpecularPrefilterCubemapStage; // Environment cubemap -> specular prefilter cubemap.
    std::unique_ptr<PipelineStage>                      m_BrdfLutStage;                       // Split-sum BRDF LUT.

    // Objects that are being tracked by a command list that is "in-flight" on 
    // the command-queue and cannot be deleted. To ensure objects are not deleted 
    // until the command list is finished executing, a reference to the object
    // is stored. The referenced objects are released when the command list is 
    // reset.
    TrackedObjects                                      m_TrackedObjects;

    // Currently bound PipelineStage (null for manually configured pipelines) and the state of its bindings.
    const PipelineStage*                                m_ActiveStage       = nullptr;
    const std::vector<StageBindingDesc>* m_StageBindingDescs = nullptr;                     // static list of what the shader expects from reflection and PipelineStage header.
    bool                                                m_StageIsCompute    = false;
    std::vector<StageBinding>                           m_StageBindings;                    // live record of what you actually bound that frame, plus which subresources and states they need
    // True when the next Draw/Dispatch has to run ValidateStage: after Bind, after a resource binding
    // changed, after an outside barrier on a bound resource, and always while a UAV is bound
    // (every UAV use gets a UAV barrier).
    bool                                                m_StageDirty        = true;
    // Scratch storage for ValidateStage (kept to avoid allocations per draw).
    std::vector<StageSubresourceAccess>                 m_StageAccesses;        // resources with partial views, per subresource
    std::vector<StageSubresourceAccess>                 m_StageWholeAccesses;   // resources bound whole, one entry each
    std::vector<ID3D12Resource*>                        m_StageUAVResources;
    // Descriptors no resource view cache provides (custom buffer views, upload buffers).
    // Released on Reset, once the GPU is done with them.
    std::vector<DescriptorAllocation>                   m_StageDescriptors;

    // Keep track of loaded textures to avoid loading the same texture multiple times.
    static std::map<std::wstring, ID3D12Resource*>      ms_TextureCache;
    static std::mutex                                   ms_TextureCacheMutex;

    Device&                                             m_Device;
};