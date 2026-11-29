#include "CommandList.h"

#include "Application.h"
#include "CommandQueue.h"

// Resource
#include "ResourceStateTracker.h"

// Buffers / Textures / Bindings
#include <Framework/Material/UploadBuffer.h>
// --
#include <Framework/Material/ConstantBuffer.h>
#include <Framework/Material/StructuredBuffer.h>
#include <Framework/Material/ByteAddressBuffer.h>
// --
#include <Framework/Material/Resource.h>
#include <Framework/Material/VertexBuffer.h>
#include <Framework/Material/IndexBuffer.h>
// --
#include <Framework/Material/Texture.h>
// --
#include <Framework/Material/RenderTarget.h>

// Desc Heap
#include <Framework/DynamicDescriptorHeap.h>

// Root Signature
#include <Framework/RootSignature.h>

// Pipeline stages
#include <Framework/Stages/PipelineStage.h>

// ------------------------------------------------------------------------------------------------------

// Helpers
#include <Framework/3RD_Party/Helpers.h>
#include <DirectXMath.h>
#include <External/DirectXTex/DirectXTex/DirectXTex.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace
{
    // Constant buffers of the framework compute shaders. SetCB checks sizeof() against the HLSL
    // cbuffer size, which is rounded up to 16 bytes - hence alignas(16).
    struct alignas( 16 ) GenerateMipsCB
    {
        uint32_t SrcMipLevel;           // Mip level within the SrcMip view (the view starts at the source mip, so 0)
        uint32_t NumMipLevels;          // Number of OutMips to write: [1-4]
        uint32_t SrcDimension;          // Width and height of the source texture are even or odd.
        uint32_t IsSRGB;                // Must apply gamma correction to sRGB textures.
        DirectX::XMFLOAT2 TexelSize;    // 1.0 / OutMip1.Dimensions
    };

    struct alignas( 16 ) PanoToCubemapCB
    {
        uint32_t CubemapSize;           // Size of the cubemap face in pixels at the current mipmap level.
        uint32_t FirstMip;              // The first mip level to generate.
        uint32_t NumMips;               // The number of mips to generate.
    };

    struct alignas( 16 ) EnvToIrradianceCubemapCB
    {
        uint32_t OutputSize;
    };

    struct alignas( 16 ) EnvToSpecularPrefilterCubemapCB
    {
        uint32_t OutputSize;
        float    Roughness;
    };

    // Lazily build a framework compute stage.
    PipelineStage& GetComputeStage( std::unique_ptr<PipelineStage>& stage, const wchar_t* name, const wchar_t* file )
    {
        if ( !stage )
        {
            ComputeStageDesc desc;
            desc.Name      = name;
            desc.CS        = file;
            desc.HotReload = false;   // one-off work, and each command list owns its stages

            stage = std::make_unique<PipelineStage>();
            stage->Create( desc );
        }
        return *stage;
    }
}

std::map<std::wstring, ID3D12Resource* > CommandList::ms_TextureCache;
std::mutex CommandList::ms_TextureCacheMutex;

CommandList::CommandList(D3D12_COMMAND_LIST_TYPE type)
    : m_Application(Application::Get())
    , m_d3d12CommandListType(type)
{
    auto device = m_Application.GetDevice();

    ThrowIfFailed( device->CreateCommandAllocator( m_d3d12CommandListType, IID_PPV_ARGS( &m_d3d12CommandAllocator ) ) );

    ThrowIfFailed( device->CreateCommandList( 0, m_d3d12CommandListType, m_d3d12CommandAllocator.Get(), nullptr, IID_PPV_ARGS( &m_d3d12CommandList ) ) );

    m_UploadBuffer = std::make_unique<UploadBuffer>();

    m_ResourceStateTracker = std::make_unique<ResourceStateTracker>();

    for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
    {
        m_DynamicDescriptorHeap[i] = std::make_unique<DynamicDescriptorHeap>(static_cast<D3D12_DESCRIPTOR_HEAP_TYPE>( i ) );
        m_DescriptorHeaps[i] = nullptr;
    }
}

CommandList::~CommandList()
{}

void CommandList::TransitionBarrier(Microsoft::WRL::ComPtr<ID3D12Resource> resource, D3D12_RESOURCE_STATES stateAfter, UINT subresource, bool flushBarriers)
{
    if (resource)
    {
        // The "before" state is not important. It will be resolved by the resource state tracker.
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON, stateAfter, subresource);
        m_ResourceStateTracker->ResourceBarrier(barrier);

        InvalidateStageIfBound(resource.Get());
    }

    if (flushBarriers)
    {
        FlushResourceBarriers();
    }
}

void CommandList::TransitionBarrier( const Resource& resource, D3D12_RESOURCE_STATES stateAfter, UINT subresource, bool flushBarriers )
{
    TransitionBarrier(resource.GetD3D12Resource(), stateAfter, subresource, flushBarriers);
}

void CommandList::UAVBarrier(Microsoft::WRL::ComPtr<ID3D12Resource> resource, bool flushBarriers)
{
    auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(resource.Get());

    m_ResourceStateTracker->ResourceBarrier(barrier);

    if (flushBarriers)
    {
        FlushResourceBarriers();
    }
}

void CommandList::UAVBarrier( const Resource& resource, bool /*flushBarriers*/ )
{
    UAVBarrier(resource.GetD3D12Resource());
}

void CommandList::AliasingBarrier(Microsoft::WRL::ComPtr<ID3D12Resource> beforeResource, Microsoft::WRL::ComPtr<ID3D12Resource> afterResource, bool flushBarriers )
{
    auto barrier = CD3DX12_RESOURCE_BARRIER::Aliasing(beforeResource.Get(), afterResource.Get());

    m_ResourceStateTracker->ResourceBarrier(barrier);

    InvalidateStageIfBound(beforeResource.Get());
    InvalidateStageIfBound(afterResource.Get());

    if (flushBarriers)
    {
        FlushResourceBarriers();
    }
}

void CommandList::AliasingBarrier(const Resource& beforeResource, const Resource& afterResource, bool /*flushBarriers*/)
{
    AliasingBarrier(beforeResource.GetD3D12Resource(), afterResource.GetD3D12Resource());
}

void CommandList::FlushResourceBarriers()
{
    m_ResourceStateTracker->FlushResourceBarriers( *this );
}

void CommandList::CopyResource(Microsoft::WRL::ComPtr<ID3D12Resource> dstRes, Microsoft::WRL::ComPtr<ID3D12Resource> srcRes)
{
    TransitionBarrier(dstRes, D3D12_RESOURCE_STATE_COPY_DEST);
    TransitionBarrier(srcRes, D3D12_RESOURCE_STATE_COPY_SOURCE);

    FlushResourceBarriers();

    m_d3d12CommandList->CopyResource(dstRes.Get(), srcRes.Get());

    // To ensure neither the source nor the destination resources go out of scope while the resource is still being referenced
    //      by the command list, the resources are added to a list of tracked objects using the TrackResource.
    // Using the TrackResource method, short lived (temporary) resources can be used on a command list without having to track 
    //      their lifetime outside of the command list. This is useful for generating mipmaps on texture resources when the 
    //      original texture resource doesn't support UAV writes, a temporary resource object is created which supports UAV 
    //      writes. The temporary resource will stay in scope until the command list is reset 
    //      (when it is finished executing on the command queue).
    TrackResource(dstRes);
    TrackResource(srcRes);
}

void CommandList::CopyResource( Resource& dstRes, const Resource& srcRes )
{
    CopyResource(dstRes.GetD3D12Resource(), srcRes.GetD3D12Resource());
}

void CommandList::ResolveSubresource( Resource& dstRes, const Resource& srcRes, uint32_t dstSubresource, uint32_t srcSubresource )
{
    TransitionBarrier( dstRes, D3D12_RESOURCE_STATE_RESOLVE_DEST, dstSubresource );
    TransitionBarrier( srcRes, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, srcSubresource );

    FlushResourceBarriers();

    m_d3d12CommandList->ResolveSubresource( dstRes.GetD3D12Resource().Get(), dstSubresource, srcRes.GetD3D12Resource().Get(), srcSubresource, dstRes.GetD3D12ResourceDesc().Format );

    TrackResource( srcRes );
    TrackResource( dstRes );
}


void CommandList::CopyBuffer( Buffer& buffer, size_t numElements, size_t elementSize, const void* bufferData, D3D12_RESOURCE_FLAGS flags )
{
    auto device = m_Application.GetDevice();

    size_t bufferSize = numElements * elementSize;

    ComPtr<ID3D12Resource> d3d12Resource;
    if ( bufferSize == 0 )
    {
        // This will result in a NULL resource (which may be desired to define a default null resource).
    }
    else
    {
        const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
        const CD3DX12_RESOURCE_DESC   bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(bufferSize, flags);
        ThrowIfFailed( device->CreateCommittedResource( 
            &defaultHeap,
            D3D12_HEAP_FLAG_NONE,
            &bufferDesc,
            D3D12_RESOURCE_STATE_COMMON,
            nullptr,
            IID_PPV_ARGS(&d3d12Resource)));

        // Add the resource to the global resource state tracker.
        ResourceStateTracker::AddGlobalResourceState( d3d12Resource.Get(), D3D12_RESOURCE_STATE_COMMON);

        if ( bufferData != nullptr )
        {
            // Create an upload resource to use as an intermediate buffer to copy the buffer resource 
            ComPtr<ID3D12Resource> uploadResource;
            const CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
            const CD3DX12_RESOURCE_DESC   uploadDesc = CD3DX12_RESOURCE_DESC::Buffer(bufferSize);
            ThrowIfFailed( device->CreateCommittedResource( 
                &uploadHeap,
                D3D12_HEAP_FLAG_NONE,
                &uploadDesc,
                D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr,
                IID_PPV_ARGS(&uploadResource)));

            D3D12_SUBRESOURCE_DATA subresourceData = {};
            subresourceData.pData = bufferData;
            subresourceData.RowPitch = bufferSize;
            subresourceData.SlicePitch = subresourceData.RowPitch;

            m_ResourceStateTracker->TransitionResource(d3d12Resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
            InvalidateStageIfBound(d3d12Resource.Get());
            FlushResourceBarriers();

            UpdateSubresources( m_d3d12CommandList.Get(), d3d12Resource.Get(),
                uploadResource.Get(), 0, 0, 1, &subresourceData );

            // Add references to resources so they stay in scope until the command list is reset.
            TrackResource(uploadResource);
        }
        TrackResource(d3d12Resource);
    }

    buffer.SetD3D12Resource( d3d12Resource );
    buffer.CreateViews( numElements, elementSize );
}

void CommandList::CopyVertexBuffer( VertexBuffer& vertexBuffer, size_t numVertices, size_t vertexStride, const void* vertexBufferData )
{
    CopyBuffer( vertexBuffer, numVertices, vertexStride, vertexBufferData );
}

void CommandList::CopyIndexBuffer( IndexBuffer& indexBuffer, size_t numIndicies, DXGI_FORMAT indexFormat, const void* indexBufferData )
{
    size_t indexSizeInBytes = indexFormat == DXGI_FORMAT_R16_UINT ? 2 : 4;
    CopyBuffer( indexBuffer, numIndicies, indexSizeInBytes, indexBufferData );
}

void CommandList::CopyByteAddressBuffer( ByteAddressBuffer& byteAddressBuffer, size_t bufferSize, const void* bufferData )
{
    CopyBuffer( byteAddressBuffer, 1, bufferSize, bufferData, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS );
}

void CommandList::CopyStructuredBuffer( StructuredBuffer& structuredBuffer, size_t numElements, size_t elementSize, const void* bufferData )
{
    CopyBuffer( structuredBuffer, numElements, elementSize, bufferData, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS );
}

void CommandList::SetPrimitiveTopology( D3D_PRIMITIVE_TOPOLOGY primitiveTopology )
{
    m_d3d12CommandList->IASetPrimitiveTopology( primitiveTopology );
}

void CommandList::LoadTextureFromFile( Texture& texture, const std::wstring& fileName, TextureUsage textureUsage )
{
    std::filesystem::path filePath( fileName );
    if ( !std::filesystem::exists( filePath ) )
    {
        throw std::exception( "File not found." );
    }

    std::lock_guard<std::mutex> lock(ms_TextureCacheMutex);
    auto iter = ms_TextureCache.find( fileName );
    if ( iter != ms_TextureCache.end() )
    {
        texture.SetTextureUsage(textureUsage);
        texture.SetD3D12Resource(iter->second);
        texture.CreateViews();
        texture.SetName(fileName);
    }
    else
    {
        DirectX::TexMetadata metadata;
        DirectX::ScratchImage scratchImage;

        if ( filePath.extension() == ".dds" )
        {
            ThrowIfFailed( LoadFromDDSFile( 
                fileName.c_str(),
                DirectX::DDS_FLAGS_NONE,
                &metadata,
                scratchImage));
        }
        else if ( filePath.extension() == ".hdr" )
        {
            ThrowIfFailed( LoadFromHDRFile( 
                fileName.c_str(), 
                &metadata, 
                scratchImage ) );
        }
        else if ( filePath.extension() == ".tga" )
        {
            ThrowIfFailed( LoadFromTGAFile( 
                fileName.c_str(), 
                &metadata, 
                scratchImage ) );
        }
        else
        {
            ThrowIfFailed( LoadFromWICFile( 
                fileName.c_str(), 
                DirectX::WIC_FLAGS_NONE,
                &metadata, 
                scratchImage ) );
        }

        D3D12_RESOURCE_DESC textureDesc = {};
        switch ( metadata.dimension )
        {
            case DirectX::TEX_DIMENSION_TEXTURE1D:
                textureDesc = CD3DX12_RESOURCE_DESC::Tex1D( 
                    metadata.format, 
                    static_cast<UINT64>( metadata.width ), 
                    static_cast<UINT16>( metadata.arraySize) );
                break;
            case DirectX::TEX_DIMENSION_TEXTURE2D:
                textureDesc = CD3DX12_RESOURCE_DESC::Tex2D( 
                    metadata.format, 
                    static_cast<UINT64>( metadata.width ), 
                    static_cast<UINT>( metadata.height ), 
                    static_cast<UINT16>( metadata.arraySize ) );
                break;
            case DirectX::TEX_DIMENSION_TEXTURE3D:
                textureDesc = CD3DX12_RESOURCE_DESC::Tex3D( 
                    metadata.format, 
                    static_cast<UINT64>( metadata.width ), 
                    static_cast<UINT>( metadata.height ), 
                    static_cast<UINT16>( metadata.depth ) );
                break;
            default:
                throw std::exception( "Invalid texture dimension." );
                break;
        }

        auto device = m_Application.GetDevice();
        Microsoft::WRL::ComPtr<ID3D12Resource> textureResource;

        const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
        ThrowIfFailed(device->CreateCommittedResource(
            &defaultHeap,
            D3D12_HEAP_FLAG_NONE,
            &textureDesc,
            D3D12_RESOURCE_STATE_COMMON,
            nullptr,
            IID_PPV_ARGS(&textureResource)));

        texture.SetTextureUsage(textureUsage);
        texture.SetD3D12Resource(textureResource);
        texture.CreateViews();
        texture.SetName(fileName);

        // Update the global state tracker.
        ResourceStateTracker::AddGlobalResourceState( 
            textureResource.Get(), D3D12_RESOURCE_STATE_COMMON );

        std::vector<D3D12_SUBRESOURCE_DATA> subresources( scratchImage.GetImageCount() );
        const DirectX::Image* pImages = scratchImage.GetImages();
        for ( int i = 0; i < scratchImage.GetImageCount(); ++i )
        {
            auto& subresource = subresources[i];
            subresource.RowPitch = pImages[i].rowPitch;
            subresource.SlicePitch = pImages[i].slicePitch;
            subresource.pData = pImages[i].pixels;
        }

        CopyTextureSubresource( 
            texture, 
            0, 
            static_cast<uint32_t>( subresources.size() ), 
            subresources.data() );

        if ( subresources.size() < textureResource->GetDesc().MipLevels )
        {
            GenerateMips( texture );
        }

        // Add the texture resource to the texture cache.
        ms_TextureCache[fileName] = textureResource.Get();
    }
}

void CommandList::GenerateMips( Texture& texture )
{
    if ( m_d3d12CommandListType == D3D12_COMMAND_LIST_TYPE_COPY )
    {
        if ( !m_ComputeCommandList )
        {
            m_ComputeCommandList = m_Application.GetCommandQueue( D3D12_COMMAND_LIST_TYPE_COMPUTE )->GetCommandList();
        }
        m_ComputeCommandList->GenerateMips( texture );
        return;
    }

    PixProfiler& profiler = m_Application.GetPixProfiler();
    PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), L"GenerateMips");
    {
        auto resource = texture.GetD3D12Resource();

        // If the texture doesn't have a valid resource, do nothing.
        if ( !resource ) return;
        auto resourceDesc = resource->GetDesc();

        // If the texture only has a single mip level (level 0)
        // do nothing.
        if (resourceDesc.MipLevels == 1 ) return;
        // Currently, only non-multi-sampled 2D textures are supported.
        if (resourceDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || 
            resourceDesc.DepthOrArraySize != 1 ||
            resourceDesc.SampleDesc.Count > 1 )
        {
            throw std::exception( "GenerateMips is only supported for non-multi-sampled 2D Textures." );
        }

        auto uavFormat = resourceDesc.Format;

        ComPtr<ID3D12Resource> uavResource = resource;
        // Create an alias of the original resource.
        // This is done to perform a GPU copy of resources with different formats.
        // BGR -> RGB texture copies will fail GPU validation unless performed 
        // through an alias of the BRG resource in a placed heap.
        ComPtr<ID3D12Resource> aliasResource;

        // If the passed-in resource does not allow for UAV access
        // then create a staging resource that is used to generate
        // the mipmap chain.
        if ( !texture.CheckUAVSupport() || 
           ( resourceDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS ) == 0 )
        {
            auto device = m_Application.GetDevice();

            // Describe an alias resource that is used to copy the original texture.
            auto aliasDesc = resourceDesc;
            // Placed resources can't be render targets or depth-stencil views.
            aliasDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            aliasDesc.Flags &= ~(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);

            // Describe a UAV compatible resource that is used to perform
            // mipmapping of the original texture.
            auto uavDesc = aliasDesc;   // The flags for the UAV description must match that of the alias description.
            uavDesc.Format = Texture::GetUAVCompatableFormat(resourceDesc.Format);

            D3D12_RESOURCE_DESC resourceDescs[] = {
                aliasDesc,
                uavDesc
            };

            // Create a heap that is large enough to store a copy of the original resource.
            auto allocationInfo = device->GetResourceAllocationInfo(0, _countof(resourceDescs), resourceDescs );

            D3D12_HEAP_DESC heapDesc = {};
            heapDesc.SizeInBytes = allocationInfo.SizeInBytes;
            heapDesc.Alignment = allocationInfo.Alignment;
            heapDesc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
            heapDesc.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
            heapDesc.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
            heapDesc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;

            ComPtr<ID3D12Heap> heap;
            ThrowIfFailed(device->CreateHeap(&heapDesc, IID_PPV_ARGS(&heap)));

            // Make sure the heap does not go out of scope until the command list
            // is finished executing on the command queue.
            TrackResource(heap);

            // Create a placed resource that matches the description of the 
            // original resource. This resource is used to copy the original 
            // texture to the UAV compatible resource.
            ThrowIfFailed(device->CreatePlacedResource(
                heap.Get(),
                0,
                &aliasDesc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                IID_PPV_ARGS(&aliasResource)
            ));

            ResourceStateTracker::AddGlobalResourceState(aliasResource.Get(), D3D12_RESOURCE_STATE_COMMON);
            // Ensure the scope of the alias resource.
            TrackResource(aliasResource);

            // Create a UAV compatible resource in the same heap as the alias
            // resource.
            ThrowIfFailed(device->CreatePlacedResource(
                heap.Get(),
                0,
                &uavDesc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                IID_PPV_ARGS(&uavResource)
            ));

            ResourceStateTracker::AddGlobalResourceState(uavResource.Get(), D3D12_RESOURCE_STATE_COMMON);
            // Ensure the scope of the UAV compatible resource.
            TrackResource(uavResource);

            // Add an aliasing barrier for the alias resource.
            AliasingBarrier(nullptr, aliasResource);

            // Copy the original resource to the alias resource.
            // This ensures GPU validation.
            CopyResource(aliasResource, resource);
        

            // Add an aliasing barrier for the UAV compatible resource.
            AliasingBarrier(aliasResource, uavResource);

            uavFormat = uavDesc.Format;
        }

        // Generate mips with the UAV compatible resource.
        Texture uavTexture(uavResource, texture.GetTextureUsage());
        GenerateMips_UAV(uavTexture, uavFormat);

        if (aliasResource)
        {
            AliasingBarrier(uavResource, aliasResource);
            // Copy the alias resource back to the original resource.
            CopyResource(resource, aliasResource);
        }
    }
}

void CommandList::GenerateMips_UAV( Texture& texture, DXGI_FORMAT format )
{
    PixProfiler& profiler = m_Application.GetPixProfiler();
    PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), L"GenerateMips_UAV");
    {
        const PipelineStage& stage = GetComputeStage( m_GenerateMipsStage, L"GenerateMips", L"GenerateMips_CS.hlsl" );
        stage.Bind( *this );

        GenerateMipsCB generateMipsCB = {};
        generateMipsCB.IsSRGB = Texture::IsSRGBFormat(format);

        auto resource = texture.GetD3D12Resource();
        auto resourceDesc = resource->GetDesc();

        // SRV in the format of the original texture, viewing ONLY the source mip: the stage tracks
        // bindings per subresource, and the destination mips are bound as UAVs in the same dispatch.
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = format;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;  // Only 2D textures are supported (this was checked in the calling function).
        srvDesc.Texture2D.MipLevels = 1;

        static const char* const outMipNames[4] = { "OutMip1", "OutMip2", "OutMip3", "OutMip4" };

        for ( uint32_t srcMip = 0; srcMip < resourceDesc.MipLevels - 1u; )
        {
            uint64_t srcWidth = resourceDesc.Width >> srcMip;
            uint32_t srcHeight = resourceDesc.Height >> srcMip;
            uint32_t dstWidth = static_cast<uint32_t>( srcWidth >> 1 );
            uint32_t dstHeight = srcHeight >> 1;

            // 0b00(0): Both width and height are even.
            // 0b01(1): Width is odd, height is even.
            // 0b10(2): Width is even, height is odd.
            // 0b11(3): Both width and height are odd.
            generateMipsCB.SrcDimension = ( srcHeight & 1 ) << 1 | ( srcWidth & 1 );

            // How many mipmap levels to compute this pass (max 4 mips per pass)
            DWORD mipCount;

            // The number of times we can half the size of the texture and get
            // exactly a 50% reduction in size.
            // A 1 bit in the width or height indicates an odd dimension.
            // The case where either the width or the height is exactly 1 is handled
            // as a special case (as the dimension does not require reduction).
            _BitScanForward( &mipCount, ( dstWidth == 1 ? dstHeight : dstWidth ) | 
                                        ( dstHeight == 1 ? dstWidth : dstHeight ) );
            // Maximum number of mips to generate is 4.
            mipCount = std::min<DWORD>( 4, mipCount + 1 );
            // Clamp to total number of mips left over.
            mipCount = ( srcMip + mipCount ) >= resourceDesc.MipLevels ? 
                resourceDesc.MipLevels - srcMip - 1 : mipCount;

            // Dimensions should not reduce to 0.
            // This can happen if the width and height are not the same.
            dstWidth = std::max<DWORD>( 1, dstWidth );
            dstHeight = std::max<DWORD>( 1, dstHeight );

            generateMipsCB.SrcMipLevel = 0;     // relative to the single-mip SRV below
            generateMipsCB.NumMipLevels = mipCount;
            generateMipsCB.TexelSize.x = 1.0f / (float)dstWidth;
            generateMipsCB.TexelSize.y = 1.0f / (float)dstHeight;

            stage.SetCB( *this, "GenerateMipsCB", generateMipsCB );

            srvDesc.Texture2D.MostDetailedMip = srcMip;
            stage.SetSRV( *this, "SrcMip", texture, &srvDesc );

            for ( uint32_t mip = 0; mip < 4; ++mip )
            {
                if ( mip < mipCount )
                {
                    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
                    uavDesc.Format = resourceDesc.Format;
                    uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                    uavDesc.Texture2D.MipSlice = srcMip + mip + 1;

                    stage.SetUAV( *this, outMipNames[mip], texture, &uavDesc );
                }
                else
                {
                    // The shader declares 4 outputs but writes only NumMipLevels of them this pass.
                    stage.SetNullUAV( *this, outMipNames[mip] );
                }
            }

            Dispatch( Math::DivideByMultiple(dstWidth, 8), Math::DivideByMultiple(dstHeight, 8) );

            UAVBarrier( texture );

            srcMip += mipCount;
        }
    }
}

void CommandList::PanoToCubemap(const Texture& inPanoTexture, Texture& outCubemapTexture)
{
    if (m_d3d12CommandListType == D3D12_COMMAND_LIST_TYPE_COPY)
    {
        if (!m_ComputeCommandList)
        {
            m_ComputeCommandList = m_Application.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE)->GetCommandList();
        }
        m_ComputeCommandList->PanoToCubemap(inPanoTexture, outCubemapTexture);
        return;
    }

    PixProfiler& profiler = m_Application.GetPixProfiler();
    PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), L"PanoToCubemap");
    {
        auto device = m_Application.GetDevice();

        auto cubemapResource = outCubemapTexture.GetD3D12Resource();
        if (!cubemapResource) return;

        CD3DX12_RESOURCE_DESC cubemapDesc(cubemapResource->GetDesc());

        auto stagingResource = cubemapResource;
        Texture stagingTexture(stagingResource);

        // If the passed-in resource does not allow for UAV access then create
        // a staging resource that is used to generate the cubemap.
        if ((cubemapDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0)
        {
            auto stagingDesc = cubemapDesc;
            stagingDesc.Format = Texture::GetUAVCompatableFormat(cubemapDesc.Format);
            stagingDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

            const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
            ThrowIfFailed(device->CreateCommittedResource(
                &defaultHeap,
                D3D12_HEAP_FLAG_NONE,
                &stagingDesc,
                D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr,
                IID_PPV_ARGS(&stagingResource)

            ));

            ResourceStateTracker::AddGlobalResourceState(stagingResource.Get(), D3D12_RESOURCE_STATE_COPY_DEST);

            stagingTexture.SetD3D12Resource(stagingResource);
            stagingTexture.CreateViews();
            stagingTexture.SetName(L"Pano to Cubemap Staging Texture");

            CopyResource(stagingTexture, outCubemapTexture);
        }

        const PipelineStage& stage = GetComputeStage( m_PanoToCubemapStage, L"PanoToCubemap", L"PanoToCubemap_CS.hlsl" );
        stage.Bind( *this );

        static const char* const dstMipNames[5] = { "DstMip1", "DstMip2", "DstMip3", "DstMip4", "DstMip5" };

        PanoToCubemapCB panoToCubemapCB {};

        D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
        uavDesc.Format                          = Texture::GetUAVCompatableFormat(cubemapDesc.Format);
        uavDesc.ViewDimension                   = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        uavDesc.Texture2DArray.FirstArraySlice  = 0;
        uavDesc.Texture2DArray.ArraySize        = 6;

        for (uint32_t mipSlice = 0; mipSlice < cubemapDesc.MipLevels; )
        {
            // Maximum number of mips to generate per pass is 5.
            uint32_t numMips = std::min<uint32_t>(5, cubemapDesc.MipLevels - mipSlice);

            panoToCubemapCB.FirstMip = mipSlice;
            panoToCubemapCB.CubemapSize = std::max<uint32_t>( static_cast<uint32_t>( cubemapDesc.Width ), cubemapDesc.Height) >> mipSlice;
            panoToCubemapCB.NumMips = numMips;

            stage.SetCB(*this, "PanoToCubemapCB", panoToCubemapCB);

            stage.SetSRV(*this, "SrcTexture", inPanoTexture);

            for ( uint32_t mip = 0; mip < 5; ++mip )
            {
                if ( mip < numMips )
                {
                    uavDesc.Texture2DArray.MipSlice = mipSlice + mip;
                    stage.SetUAV(*this, dstMipNames[mip], stagingTexture, &uavDesc);
                }
                else
                {
                    // The shader declares 5 outputs but writes only NumMips of them this pass.
                    stage.SetNullUAV(*this, dstMipNames[mip]);
                }
            }

            Dispatch(Math::DivideByMultiple(panoToCubemapCB.CubemapSize, 16), Math::DivideByMultiple(panoToCubemapCB.CubemapSize, 16), 6 );

            mipSlice += numMips;
        }

        if (stagingResource != cubemapResource)
        {
            CopyResource(outCubemapTexture, stagingTexture);
        }
    }
}

void CommandList::EnvToIrradianceCubemap(const Texture& inCubemapTexture, const Texture& outIrradianceTexture)
{
    if (m_d3d12CommandListType == D3D12_COMMAND_LIST_TYPE_COPY)
    {
        if (!m_ComputeCommandList)
        {
            m_ComputeCommandList = m_Application.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE)->GetCommandList();
        }
        m_ComputeCommandList->EnvToIrradianceCubemap(inCubemapTexture, outIrradianceTexture);
        return;
    }

    PixProfiler& profiler = m_Application.GetPixProfiler();
    PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), L"EnvToIrradianceCubemap");
    {
        const PipelineStage& stage = GetComputeStage( m_EnvToIrradianceCubemapStage, L"EnvToIrradianceCubemap", L"IBL/IBL_IrradianceConv_CS.hlsl" );
        stage.Bind( *this );

        EnvToIrradianceCubemapCB envToIrradianceCubemapCB {};
        envToIrradianceCubemapCB.OutputSize = 32;

        stage.SetCB(*this, "IblIrradianceCB", envToIrradianceCubemapCB);

        // Default view: a cube view over all mips, in the resource format.
        stage.SetSRV(*this, "SourceCubemap", inCubemapTexture);

        D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
        uavDesc.Format = Texture::GetUAVCompatableFormat(outIrradianceTexture.GetD3D12ResourceDesc().Format);
        uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        uavDesc.Texture2DArray.FirstArraySlice = 0;
        uavDesc.Texture2DArray.ArraySize = 6;
        uavDesc.Texture2DArray.MipSlice = 0;

        // pDesc = nullptr => D3D will guess defaults from resource: format and dimension (if NOT TYPELESS).
        // If the resource is Buffer:  UAV will cover the entire buffer. It will be treated as a typed buffer (not raw/structured unless explicitly defined). ["Use the whole buffer, interpreted using its format."]
        // If the resource is Texture: It will use - Mip level 0 (the highest resolution). If it’s an Array Texture: will use All array slices. ["Bind the top-level mip of the texture, across all slices."]
        stage.SetUAV(*this, "OutputIrradiance", outIrradianceTexture, &uavDesc);

		// Output size = 32. Thread group size = 8. Dispatch(4, 4, 6) will generate a 32x32 cubemap face (with 6 faces) in a single dispatch.
        Dispatch(4, 4, 6);
    }
}

void CommandList::EnvToSpecularPrefilterCubemap(const Texture& inCubemapTexture, const Texture& outSpecularPrefilterTexture)
{
    if (m_d3d12CommandListType == D3D12_COMMAND_LIST_TYPE_COPY)
    {
        if (!m_ComputeCommandList)
        {
            m_ComputeCommandList = m_Application.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE)->GetCommandList();
        }
        m_ComputeCommandList->EnvToSpecularPrefilterCubemap(inCubemapTexture, outSpecularPrefilterTexture);
        return;
    }

    PixProfiler& profiler = m_Application.GetPixProfiler();
    PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), L"EnvToSpecularPrefilterCubemap");
    {
        auto pCubemapResource = outSpecularPrefilterTexture.GetD3D12Resource();
        if (!pCubemapResource) return;

        CD3DX12_RESOURCE_DESC cubemapDesc(pCubemapResource->GetDesc());

        const PipelineStage& stage = GetComputeStage( m_EnvToSpecularPrefilterCubemapStage, L"EnvToSpecularPrefilterCubemap", L"IBL/IBL_SpecularPrefilter_CS.hlsl" );
        stage.Bind( *this );

		uint16_t numMips = cubemapDesc.MipLevels;
        uint32_t outCubemapWidth = (uint32_t) cubemapDesc.Width;

        D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
        uavDesc.Format                          = Texture::GetUAVCompatableFormat(cubemapDesc.Format);
        uavDesc.ViewDimension                   = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        uavDesc.Texture2DArray.FirstArraySlice  = 0;
        uavDesc.Texture2DArray.ArraySize        = 6;

        for (uint32_t mipSlice = 0; mipSlice < numMips; ++mipSlice)
        {
			std::wstring mipMarkerName = L"Mip_" + std::to_wstring(mipSlice);
            PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), mipMarkerName.c_str());

            uint32_t faceSize = std::max<uint32_t>(1u, (uint32_t)outCubemapWidth >> mipSlice);
            float roughness = (numMips > 1) ? (float)mipSlice / (float)(numMips - 1) : 0.f;

            EnvToSpecularPrefilterCubemapCB envToSpecularPrefilterCubemapCB {};
            envToSpecularPrefilterCubemapCB.OutputSize  = faceSize;
            envToSpecularPrefilterCubemapCB.Roughness   = roughness;

            stage.SetCB(*this, "IblSpecularCB", envToSpecularPrefilterCubemapCB);

            // Default view: a cube view over all mips, in the resource format.
            stage.SetSRV(*this, "SourceCubemap", inCubemapTexture);

			uavDesc.Texture2DArray.MipSlice = mipSlice;
            stage.SetUAV(*this, "OutputMip", outSpecularPrefilterTexture, &uavDesc);
            
            // DivideByMultiple is an analog of ceiling()
			uint32_t dispatchSize = std::max<uint32_t>(1u, Math::DivideByMultiple(faceSize, 8));
            Dispatch(dispatchSize, dispatchSize, 6);

            // Not always strictly required on sequential dispatches, but adding for clarity / GPU overlap edge cases.
            UAVBarrier(outSpecularPrefilterTexture);
        }
    }
}

void CommandList::BrdfLut(const Texture& outBrdfLutTexture)
{
    if (m_d3d12CommandListType == D3D12_COMMAND_LIST_TYPE_COPY)
    {
        if (!m_ComputeCommandList)
        {
            m_ComputeCommandList = m_Application.GetCommandQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE)->GetCommandList();
        }
        m_ComputeCommandList->BrdfLut(outBrdfLutTexture);
        return;
    }

    PixProfiler& profiler = m_Application.GetPixProfiler();
    PIX_SCOPE_MARKER(profiler, m_d3d12CommandList.Get(), L"BRDF LUT");
    {
        const PipelineStage& stage = GetComputeStage( m_BrdfLutStage, L"BrdfLut", L"IBL/IBL_BRDF_LUT_CS.hlsl" );
        stage.Bind( *this );

        // Default view: mip 0 of the texture, in the resource format.
        stage.SetUAV(*this, "OutBRDFLUT", outBrdfLutTexture);

        // Thread group size = 8, outBrdfLutTexture=512x512x1 => Dispatch(64, 64, 1) in a single dispatch.
        auto outTexureDesc = outBrdfLutTexture.GetD3D12ResourceDesc();
        uint32_t dispatchSize = std::max<uint32_t>(1u, Math::DivideByMultiple(outTexureDesc.Width, 8));
        Dispatch(dispatchSize, dispatchSize, 1);
    }
}

void CommandList::ClearTexture( const Texture& texture, const float clearColor[4])
{
    TransitionBarrier(texture, D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_d3d12CommandList->ClearRenderTargetView(texture.GetRenderTargetView(), clearColor, 0, nullptr );

    TrackResource(texture);
}

void CommandList::ClearDepthStencilTexture( const Texture& texture, D3D12_CLEAR_FLAGS clearFlags, float depth, uint8_t stencil)
{
    TransitionBarrier(texture, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    m_d3d12CommandList->ClearDepthStencilView(texture.GetDepthStencilView(), clearFlags, depth, stencil, 0, nullptr);

    TrackResource(texture);
}

void CommandList::CopyTextureSubresource( Texture& texture, uint32_t firstSubresource, uint32_t numSubresources, D3D12_SUBRESOURCE_DATA* subresourceData )
{
    auto device = m_Application.GetDevice();
    auto destinationResource = texture.GetD3D12Resource();

    if ( destinationResource )
    {
        // Only transition NON COPY command list. COPY command lists rely on implicit promotion from COMMON to COPY_DEST
        if (m_d3d12CommandListType != D3D12_COMMAND_LIST_TYPE_COPY)
        {
            // Even though the sate of the destinationResource has to be set to D3D12_RESOURCE_STATE_COPY_DEST, we can't do it for COPY command lists: 
	        //		1. COPY command lists do NOT support the full resource state/barrier model;
	        //		2. COPY command lists can only work with resources in D3D12_RESOURCE_STATE_COMMON (which maps to D3D12_BARRIER_LAYOUT_COMMON);
	        //		3. When you call ResourceBarrier() on a COPY command list to transition to COPY_DEST, D3D12 creates a "legacy" barrier layout 
	        //				(D3D12_BARRIER_LAYOUT_LEGACY_COPY_DEST) which is incompatible with COPY command lists.
	        // --
	        // The right solution is to create the resource in D3D12_RESOURCE_STATE_COMMON state.
	        // Resources in D3D12_RESOURCE_STATE_COMMON are implicitly promoted from COMMON to COPY_DEST or COPY_SOURCE during copy operations on COPY queues. So:
	        //		1. After CreateCommittedResource(...D3D12_RESOURCE_STATE_COMMON...) => UpdateSubresources will work correctly. The resource will implicitly be promoted to COPY_DEST during the copy;
	        //		2. After the copy, resource returns to COMMON state automatically.
	        // --
            // This Only Works on COPY Queues! On DIRECT or COMPUTE queues, you must use explicit barriers

            // Resource must be in the copy-destination state.
            TransitionBarrier(texture, D3D12_RESOURCE_STATE_COPY_DEST);
            FlushResourceBarriers();
        }

        UINT64 requiredSize = GetRequiredIntermediateSize( destinationResource.Get(), firstSubresource, numSubresources );

        // Create a temporary (intermediate) resource for uploading the subresources
        ComPtr<ID3D12Resource> intermediateResource;
        const CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
        const CD3DX12_RESOURCE_DESC   uploadDesc = CD3DX12_RESOURCE_DESC::Buffer(requiredSize);
        ThrowIfFailed( device->CreateCommittedResource(
            &uploadHeap,
            D3D12_HEAP_FLAG_NONE,
            &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            IID_PPV_ARGS( &intermediateResource )
        ) );

        UpdateSubresources( m_d3d12CommandList.Get(), destinationResource.Get(), intermediateResource.Get(), 0, firstSubresource, numSubresources, subresourceData );

        // Cache resources to make sure that they are not released until the command list has finished executing on the command queue.
        // Intermediate resource should not be flashed until the pixel data is finished copying to destination resource.
        // Thanks to ComPtr as it keeps the ref count for the resource >0, while it's not being referenced anywere except the m_TrackedObjects cache,
        // preventing it from being destoyed while the command list has not finished executing. After CL execution the m_TrackedObjects is reset
        // which will be destroyed if it is not being reference elsewere except of the m_TrackedObjects.
        TrackResource(intermediateResource);
        TrackResource(destinationResource);
    }
}

void CommandList::SetGraphicsDynamicConstantBuffer( uint32_t rootParameterIndex, size_t sizeInBytes, const void* bufferData )
{
    ThrowIfStageActive( __func__ );
    SetDynamicConstantBuffer( false, rootParameterIndex, sizeInBytes, bufferData );
}

void CommandList::SetComputeDynamicConstantBuffer( uint32_t rootParameterIndex, size_t sizeInBytes, const void* bufferData )
{
    ThrowIfStageActive( __func__ );
    SetDynamicConstantBuffer( true, rootParameterIndex, sizeInBytes, bufferData );
}

void CommandList::SetDynamicConstantBuffer( bool isCompute, uint32_t rootParameterIndex, size_t sizeInBytes, const void* bufferData )
{
    // Constant buffers must be 256-byte aligned.
    auto heapAllocation = m_UploadBuffer->Allocate( sizeInBytes, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT );
    memcpy( heapAllocation.CPU, bufferData, sizeInBytes );

    if ( isCompute )
    {
        m_d3d12CommandList->SetComputeRootConstantBufferView( rootParameterIndex, heapAllocation.GPU );
    }
    else
    {
        m_d3d12CommandList->SetGraphicsRootConstantBufferView( rootParameterIndex, heapAllocation.GPU );
    }
}

void CommandList::SetGraphics32BitConstants( uint32_t rootParameterIndex, uint32_t numConstants, const void* constants )
{
    ThrowIfStageActive( __func__ );
    m_d3d12CommandList->SetGraphicsRoot32BitConstants( rootParameterIndex, numConstants, constants, 0 );
}

void CommandList::SetCompute32BitConstants( uint32_t rootParameterIndex, uint32_t numConstants, const void* constants )
{
    ThrowIfStageActive( __func__ );
    m_d3d12CommandList->SetComputeRoot32BitConstants( rootParameterIndex, numConstants, constants, 0 );
}

void CommandList::SetVertexBuffer( uint32_t slot, const VertexBuffer& vertexBuffer )
{
    TransitionBarrier( vertexBuffer, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER );

    auto vertexBufferView = vertexBuffer.GetVertexBufferView();

    m_d3d12CommandList->IASetVertexBuffers( slot, 1, &vertexBufferView );

    TrackResource(vertexBuffer);
}

void CommandList::SetDynamicVertexBuffer( uint32_t slot, size_t numVertices, size_t vertexSize, const void* vertexBufferData )
{
    size_t bufferSize = numVertices * vertexSize;

    auto heapAllocation = m_UploadBuffer->Allocate( bufferSize, vertexSize );
    memcpy( heapAllocation.CPU, vertexBufferData, bufferSize );

    D3D12_VERTEX_BUFFER_VIEW vertexBufferView = {};
    vertexBufferView.BufferLocation = heapAllocation.GPU;
    vertexBufferView.SizeInBytes = static_cast<UINT>( bufferSize );
    vertexBufferView.StrideInBytes = static_cast<UINT>( vertexSize );

    m_d3d12CommandList->IASetVertexBuffers( slot, 1, &vertexBufferView );
}

void CommandList::SetIndexBuffer( const IndexBuffer& indexBuffer )
{
    TransitionBarrier( indexBuffer, D3D12_RESOURCE_STATE_INDEX_BUFFER );

    auto indexBufferView = indexBuffer.GetIndexBufferView();

    m_d3d12CommandList->IASetIndexBuffer( &indexBufferView );

    TrackResource(indexBuffer);
}

void CommandList::SetDynamicIndexBuffer( size_t numIndicies, DXGI_FORMAT indexFormat, const void* indexBufferData )
{
    size_t indexSizeInBytes = indexFormat == DXGI_FORMAT_R16_UINT ? 2 : 4;
    size_t bufferSize = numIndicies * indexSizeInBytes;

    auto heapAllocation = m_UploadBuffer->Allocate( bufferSize, indexSizeInBytes );
    memcpy( heapAllocation.CPU, indexBufferData, bufferSize );

    D3D12_INDEX_BUFFER_VIEW indexBufferView = {};
    indexBufferView.BufferLocation = heapAllocation.GPU;
    indexBufferView.SizeInBytes = static_cast<UINT>( bufferSize );
    indexBufferView.Format = indexFormat;

    m_d3d12CommandList->IASetIndexBuffer( &indexBufferView );
}

void CommandList::SetGraphicsDynamicStructuredBuffer( uint32_t slot, size_t numElements, size_t elementSize, const void* bufferData )
{
    ThrowIfStageActive( __func__ );

    size_t bufferSize = numElements * elementSize;

    auto heapAllocation = m_UploadBuffer->Allocate( bufferSize, elementSize );

    memcpy( heapAllocation.CPU, bufferData, bufferSize );

    m_d3d12CommandList->SetGraphicsRootShaderResourceView( slot, heapAllocation.GPU );
}

void CommandList::SetComputeDynamicStructuredBuffer( uint32_t slot, size_t numElements, size_t elementSize, const void* bufferData )
{
    ThrowIfStageActive( __func__ );

    size_t bufferSize = numElements * elementSize;

    auto heapAllocation = m_UploadBuffer->Allocate( bufferSize, elementSize );

    memcpy( heapAllocation.CPU, bufferData, bufferSize );

    m_d3d12CommandList->SetComputeRootShaderResourceView( slot, heapAllocation.GPU );
}

void CommandList::SetViewport(const D3D12_VIEWPORT& viewport)
{
    SetViewports( {viewport} );
}

void CommandList::SetViewports(const std::vector<D3D12_VIEWPORT>& viewports)
{
    assert(viewports.size() < D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    m_d3d12CommandList->RSSetViewports( static_cast<UINT>( viewports.size() ), 
        viewports.data() );
}

void CommandList::SetScissorRect(const D3D12_RECT& scissorRect)
{
    SetScissorRects({scissorRect});
}

void CommandList::SetScissorRects(const std::vector<D3D12_RECT>& scissorRects)
{
    assert( scissorRects.size() < D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    m_d3d12CommandList->RSSetScissorRects( static_cast<UINT>( scissorRects.size() ), 
        scissorRects.data());
}

void CommandList::SetPipelineState(Microsoft::WRL::ComPtr<ID3D12PipelineState> pipelineState)
{
    ClearActiveStage();

    m_d3d12CommandList->SetPipelineState(pipelineState.Get());

    TrackResource(pipelineState);
}

void CommandList::SetGraphicsRootSignature( const RootSignature& rootSignature )
{
    ClearActiveStage();

    auto d3d12RootSignature = rootSignature.GetRootSignature().Get();
    if ( m_RootSignature != d3d12RootSignature || m_RootSignatureIsCompute )
    {
        m_RootSignature = d3d12RootSignature;

        for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
        {
            m_DynamicDescriptorHeap[i]->ParseRootSignature( rootSignature );
        }

        m_RootSignatureIsCompute = false;
        m_d3d12CommandList->SetGraphicsRootSignature(m_RootSignature);

        TrackResource(m_RootSignature);
    }
}

void CommandList::SetComputeRootSignature( const RootSignature& rootSignature )
{
    ClearActiveStage();

    auto d3d12RootSignature = rootSignature.GetRootSignature().Get();
    if ( m_RootSignature != d3d12RootSignature || !m_RootSignatureIsCompute )
    {
        m_RootSignature = d3d12RootSignature;
        m_RootSignatureIsCompute = true;

        for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
        {
            m_DynamicDescriptorHeap[i]->ParseRootSignature( rootSignature );
        }

        m_d3d12CommandList->SetComputeRootSignature(m_RootSignature);

        TrackResource(m_RootSignature);
    }
}

void CommandList::SetShaderResourceView( uint32_t rootParameterIndex,
                                         uint32_t descriptorOffset,
                                         const Resource& resource,
                                         D3D12_RESOURCE_STATES stateAfter,
                                         UINT firstSubresource,
                                         UINT numSubresources,
                                         const D3D12_SHADER_RESOURCE_VIEW_DESC* srv)
{
    ThrowIfStageActive( __func__ );

    if (numSubresources < D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
    {
        for (uint32_t i = 0; i < numSubresources; ++i)
        {
            TransitionBarrier(resource, stateAfter, firstSubresource + i);
        }
    }
    else
    {
        TransitionBarrier(resource, stateAfter);
    }

    m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->StageDescriptors(rootParameterIndex, descriptorOffset, 1, resource.GetShaderResourceView(srv) );

    TrackResource(resource);
}

void CommandList::SetUnorderedAccessView( uint32_t rootParameterIndex, 
                                          uint32_t descrptorOffset,
                                          const Resource& resource,
                                          D3D12_RESOURCE_STATES stateAfter,
                                          UINT firstSubresource,
                                          UINT numSubresources,
                                          const D3D12_UNORDERED_ACCESS_VIEW_DESC* uav)
{
    ThrowIfStageActive( __func__ );

    if ( numSubresources < D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES )
    {
        for ( uint32_t i = 0; i < numSubresources; ++i )
        {
            TransitionBarrier( resource, stateAfter, firstSubresource + i );
        }
    }
    else
    {
        TransitionBarrier( resource, stateAfter );
    }

    m_DynamicDescriptorHeap[D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV]->StageDescriptors( rootParameterIndex, descrptorOffset, 1, resource.GetUnorderedAccessView( uav ) );

    TrackResource(resource);
}


void CommandList::SetRenderTarget(const RenderTarget& renderTarget )
{
    std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> renderTargetDescriptors;
    renderTargetDescriptors.reserve(AttachmentPoint::NumAttachmentPoints);

    const auto& textures = renderTarget.GetTextures();
    
    // Bind color targets (max of 8 render targets can be bound to the rendering pipeline.
    for ( int i = 0; i < 8; ++i )
    {
        std::shared_ptr<Texture> pTexture = textures[i];

        if (pTexture && pTexture->IsValid() )
        {
            TransitionBarrier( *pTexture, D3D12_RESOURCE_STATE_RENDER_TARGET );
            renderTargetDescriptors.push_back(pTexture->GetRenderTargetView() );

            TrackResource( *pTexture );
        }
    }

    const Texture* pDepthTexture = renderTarget.TryGetTexture( AttachmentPoint::DepthStencil );

    CD3DX12_CPU_DESCRIPTOR_HANDLE depthStencilDescriptor(D3D12_DEFAULT);
    if (pDepthTexture && pDepthTexture->GetD3D12Resource())
    {
        TransitionBarrier(*pDepthTexture, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        depthStencilDescriptor = pDepthTexture->GetDepthStencilView();

        TrackResource(*pDepthTexture);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE* pDSV = depthStencilDescriptor.ptr != 0 ? &depthStencilDescriptor : nullptr;

    m_d3d12CommandList->OMSetRenderTargets( static_cast<UINT>( renderTargetDescriptors.size() ),
        renderTargetDescriptors.data(), FALSE, pDSV );
}

void CommandList::Draw( uint32_t vertexCount, uint32_t instanceCount, uint32_t startVertex, uint32_t startInstance )
{
    ValidateStage(false);
    FlushResourceBarriers();

    for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
    {
        m_DynamicDescriptorHeap[i]->CommitStagedDescriptorsForDraw( *this );
    }

    m_d3d12CommandList->DrawInstanced( vertexCount, instanceCount, startVertex, startInstance );
}

void CommandList::DrawIndexed( uint32_t indexCount, uint32_t instanceCount, uint32_t startIndex, int32_t baseVertex, uint32_t startInstance )
{
    ValidateStage(false);
    FlushResourceBarriers();

    for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
    {
        m_DynamicDescriptorHeap[i]->CommitStagedDescriptorsForDraw( *this );
    }

    m_d3d12CommandList->DrawIndexedInstanced( indexCount, instanceCount, startIndex, baseVertex, startInstance );
}

void CommandList::Dispatch( uint32_t numGroupsX, uint32_t numGroupsY, uint32_t numGroupsZ )
{
    ValidateStage(true);
    FlushResourceBarriers();

    for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
    {
        m_DynamicDescriptorHeap[i]->CommitStagedDescriptorsForDispatch( *this );
    }

    m_d3d12CommandList->Dispatch( numGroupsX, numGroupsY, numGroupsZ );
}

bool CommandList::Close( CommandList& pendingCommandList )
{
    // Flush any remaining barriers.
    FlushResourceBarriers();

    m_d3d12CommandList->Close();

    // Flush pending resource barriers.
    uint32_t numPendingBarriers = m_ResourceStateTracker->FlushPendingResourceBarriers( pendingCommandList );
    // Commit the final resource state to the global state.
    m_ResourceStateTracker->CommitFinalResourceStates();

    return numPendingBarriers > 0;
}

void CommandList::Close()
{
    FlushResourceBarriers();
    m_d3d12CommandList->Close();
}


void CommandList::Reset()
{
    ClearActiveStage();
    m_StageDescriptors.clear();

    ThrowIfFailed( m_d3d12CommandAllocator->Reset() );
    ThrowIfFailed( m_d3d12CommandList->Reset( m_d3d12CommandAllocator.Get(), nullptr ) );

    m_ResourceStateTracker->Reset();
    m_UploadBuffer->Reset();

    ReleaseTrackedObjects();

    for ( int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
    {
        m_DynamicDescriptorHeap[i]->Reset();
        m_DescriptorHeaps[i] = nullptr;
    }

    m_RootSignature = nullptr;
    m_ComputeCommandList = nullptr;
}

void CommandList::TrackResource(Microsoft::WRL::ComPtr<ID3D12Object> object)
{
    m_TrackedObjects.push_back(object);
}

void CommandList::TrackResource(const Resource& res)
{
    TrackResource(res.GetD3D12Resource());
}

void CommandList::ReleaseTrackedObjects()
{
    m_TrackedObjects.clear();
}

void CommandList::SetDescriptorHeap( D3D12_DESCRIPTOR_HEAP_TYPE heapType, ID3D12DescriptorHeap* heap )
{
    if ( m_DescriptorHeaps[heapType] != heap )
    {
        m_DescriptorHeaps[heapType] = heap;
        BindDescriptorHeaps();
    }
}

void CommandList::BindDescriptorHeaps()
{
    UINT numDescriptorHeaps = 0;
    ID3D12DescriptorHeap* descriptorHeaps[D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES] = {};

    for ( uint32_t i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i )
    {
        ID3D12DescriptorHeap* descriptorHeap = m_DescriptorHeaps[i];
        if ( descriptorHeap )
        {
            descriptorHeaps[numDescriptorHeaps++] = descriptorHeap;
        }
    }

    m_d3d12CommandList->SetDescriptorHeaps( numDescriptorHeaps, descriptorHeaps );
}

// ------------------------------------------------------------------------------------------------------
//                                   PipelineStage binding validation
// ------------------------------------------------------------------------------------------------------

void CommandList::StartStage( const PipelineStage* stage, bool isCompute, const std::vector<StageBindingDesc>& bindingDescs )
{
    m_ActiveStage       = stage;
    m_StageBindingDescs = &bindingDescs;
    m_StageIsCompute    = isCompute;

    // Every Bind (even of the same stage) starts with nothing bound.
    m_StageBindings.assign( bindingDescs.size(), StageBinding() );
    m_StageDirty = true;
}

void CommandList::ClearActiveStage()
{
    m_ActiveStage       = nullptr;
    m_StageBindingDescs = nullptr;
    m_StageBindings.clear();
}

void CommandList::ThrowIfStageActive( const char* function ) const
{
    if ( m_ActiveStage )
    {
        throw std::runtime_error( std::string( "CommandList::" ) + function + ": PipelineStage '" + ToUtf8( m_ActiveStage->GetName() ) +
                                  "' is bound. Use its Set* calls, or SetPipelineState / Set*RootSignature for a manual pipeline." );
    }
}

void CommandList::RecordStageResource( uint32_t bindingIndex, ID3D12Resource* resource, const StageSubresourceRange& subresources,
                                       D3D12_RESOURCE_STATES state, bool isUploadHeap )
{
    StageBinding& binding = m_StageBindings.at( bindingIndex );

    // Rebinding what is already bound (e.g. the same texture for the next mesh part) changes nothing
    // ValidateStage looks at: the resource is already tracked and, unless an outside barrier touched
    // it since (InvalidateStageIfBound), already in the right state.
    const StageSubresourceRange& bound = binding.Subresources;
    if ( binding.Bound && binding.Resource == resource && binding.State == state && binding.FixedUploadState == isUploadHeap &&
         bound.FirstMip   == subresources.FirstMip   && bound.MipCount   == subresources.MipCount   &&
         bound.FirstSlice == subresources.FirstSlice && bound.SliceCount == subresources.SliceCount &&
         bound.MipLevels  == subresources.MipLevels  && bound.ArraySize  == subresources.ArraySize )
    {
        return;
    }

    binding.Bound            = true;
    binding.Resource         = resource;
    binding.Subresources     = subresources;
    binding.State            = state;
    binding.FixedUploadState = isUploadHeap;
    m_StageDirty             = true;

    TrackResource( Microsoft::WRL::ComPtr<ID3D12Object>( resource ) );
}

void CommandList::InvalidateStageIfBound( ID3D12Resource* resource )
{
    if ( !m_ActiveStage || m_StageDirty )
    {
        return;
    }

    for ( const StageBinding& binding : m_StageBindings )
    {
        if ( binding.Resource == resource )
        {
            m_StageDirty = true;
            return;
        }
    }
}

void CommandList::AddStageAccess( uint32_t bindingIndex, ID3D12Resource* resource, UINT subresource, UINT numSubresources, D3D12_RESOURCE_STATES state )
{
    for ( StageSubresourceAccess& access : m_StageAccesses )
    {
        if ( access.Resource == resource && access.Subresource == subresource )
        {
            // Read states of several views combine; a UAV can't overlap any other view of the same subresource.
            if ( ( access.State | state ) & D3D12_RESOURCE_STATE_UNORDERED_ACCESS )
            {
                throw std::runtime_error( "PipelineStage: overlapping writable views at '" + ( *m_StageBindingDescs )[bindingIndex].Name + "'." );
            }

            access.State = access.State | state;
            return;
        }
    }

    m_StageAccesses.push_back( { resource, subresource, numSubresources, state } );
}

void CommandList::ValidateStage( bool isCompute )
{
    // Manually configured pipeline - nothing to validate.
    if ( !m_ActiveStage )
    {
        return;
    }

    if ( m_StageIsCompute != isCompute )
    {
        throw std::runtime_error( "PipelineStage: Draw/Dispatch does not match the active pipeline type." );
    }

    // Nothing changed since the last successful validation: every binding is still bound, and the
    // bound resources are still in the states queued back then.
    if ( !m_StageDirty )
    {
        return;
    }

    // Validate everything before queuing any barrier.
    m_StageAccesses.clear();
    m_StageWholeAccesses.clear();
    m_StageUAVResources.clear();

    const StageBinding* const bindings    = m_StageBindings.data();
    const uint32_t            numBindings = (uint32_t)m_StageBindings.size();

    for ( uint32_t bindingIndex = 0; bindingIndex < numBindings; ++bindingIndex )
    {
        const StageBinding& binding = bindings[bindingIndex];

        if ( !binding.Bound )
        {
            const StageBindingDesc& bindingDesc = ( *m_StageBindingDescs )[bindingIndex];
            throw std::runtime_error( "PipelineStage: missing required binding '" + bindingDesc.Name +
                                      "[" + std::to_string( bindingDesc.ArrayIndex ) + "]'." );
        }

        // CBVs have no resource; upload-heap resources stay in GENERIC_READ.
        if ( !binding.Resource || binding.FixedUploadState )
        {
            continue;
        }

        // Is any view of this resource partial (single mips / slices, e.g. GenerateMips)?
        bool hasPartialView = false;
        for ( uint32_t i = 0; i < numBindings && !hasPartialView; ++i )
        {
            hasPartialView = bindings[i].Resource == binding.Resource && !bindings[i].FixedUploadState &&
                             !bindings[i].Subresources.CoversWholeResource();
        }

        if ( !hasPartialView )
        {
            // Fast path, the common case: every view of the resource covers all of it, so one entry per resource is enough.
            // Same rules as AddStageAccess, without expanding mips x slices.
            bool merged = false;
            for ( StageSubresourceAccess& access : m_StageWholeAccesses )
            {
                if ( access.Resource == binding.Resource )
                {
                    if ( ( access.State | binding.State ) & D3D12_RESOURCE_STATE_UNORDERED_ACCESS )
                    {
                        throw std::runtime_error( "PipelineStage: overlapping writable views at '" + ( *m_StageBindingDescs )[bindingIndex].Name + "'." );
                    }

                    access.State = access.State | binding.State;
                    merged       = true;
                    break;
                }
            }

            if ( !merged )
            {
                m_StageWholeAccesses.push_back( { binding.Resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, 0, binding.State } );
            }
        }
        else
        {
            const StageSubresourceRange& range           = binding.Subresources;
            const UINT                   numSubresources = range.MipLevels * range.ArraySize;

            for ( UINT slice = range.FirstSlice; slice < range.FirstSlice + range.SliceCount; ++slice )
            {
                for ( UINT mip = range.FirstMip; mip < range.FirstMip + range.MipCount; ++mip )
                {
                    const UINT subresource = D3D12CalcSubresource( mip, slice, 0, range.MipLevels, range.ArraySize );
                    AddStageAccess( bindingIndex, binding.Resource, subresource, numSubresources, binding.State );
                }
            }
        }

        if ( binding.State == D3D12_RESOURCE_STATE_UNORDERED_ACCESS &&
             std::find( m_StageUAVResources.begin(), m_StageUAVResources.end(), binding.Resource ) == m_StageUAVResources.end() )
        {
            m_StageUAVResources.push_back( binding.Resource );
        }
    }

    // Conservative: a UAV barrier on every UAV use orders it after any previous write on this queue
    // (including manual pipelines). Cross-queue dependencies still need fences.
    for ( ID3D12Resource* resource : m_StageUAVResources )
    {
        m_ResourceStateTracker->ResourceBarrier( CD3DX12_RESOURCE_BARRIER::UAV( resource ) );
    }

    // Resources whose views all cover the whole resource: one ALL_SUBRESOURCES transition each
    // (same as the manual SetShaderResourceView path).
    for ( const StageSubresourceAccess& access : m_StageWholeAccesses )
    {
        m_ResourceStateTracker->TransitionResource( access.Resource, access.State );
    }

    // Resources with partial views: a single ALL_SUBRESOURCES transition when every subresource
    // ends up used in one state, otherwise one transition per subresource.
    for ( size_t i = 0; i < m_StageAccesses.size(); ++i )
    {
        const StageSubresourceAccess& first = m_StageAccesses[i];

        bool isFirstOfResource = true;
        for ( size_t j = 0; j < i && isFirstOfResource; ++j )
        {
            isFirstOfResource = m_StageAccesses[j].Resource != first.Resource;
        }

        if ( !isFirstOfResource )
        {
            continue;
        }

        UINT numAccessed = 0;
        bool isSameState = true;
        for ( size_t j = i; j < m_StageAccesses.size(); ++j )
        {
            if ( m_StageAccesses[j].Resource == first.Resource )
            {
                ++numAccessed;
                isSameState = isSameState && m_StageAccesses[j].State == first.State;
            }
        }

        if ( numAccessed == first.NumSubresources && isSameState )
        {
            m_ResourceStateTracker->TransitionResource( first.Resource, first.State );
            continue;
        }

        for ( size_t j = i; j < m_StageAccesses.size(); ++j )
        {
            if ( m_StageAccesses[j].Resource == first.Resource )
            {
                m_ResourceStateTracker->TransitionResource( first.Resource, m_StageAccesses[j].State, m_StageAccesses[j].Subresource );
            }
        }
    }

    // Stages that write UAVs validate on every Draw/Dispatch, so each use gets its UAV barrier.
    m_StageDirty = !m_StageUAVResources.empty();
}