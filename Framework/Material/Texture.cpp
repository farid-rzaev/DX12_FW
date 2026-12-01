#include "Texture.h"

#include <Framework/ResourceStateTracker.h>
#include <Framework/Device.h>

#include <Framework/Common/Helpers.h>

// The min/max macros of Windows.h conflict with std::min and std::max.
#if defined(min)
#undef min
#endif
#if defined(max)
#undef max
#endif
#include <algorithm>

// Each Texture caches one view per view description, keyed by this hash.
namespace
{
    // Source: https://stackoverflow.com/questions/2590677/how-do-i-combine-hash-values-in-c0x
    template <typename T>
    void HashCombine(std::size_t& seed, const T& v)
    {
        std::hash<T> hasher;
        seed ^= hasher(v) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
    }

    std::size_t HashViewDesc(const D3D12_SHADER_RESOURCE_VIEW_DESC& srvDesc)
    {
        std::size_t seed = 0;

        HashCombine(seed, srvDesc.Format);
        HashCombine(seed, srvDesc.ViewDimension);
        HashCombine(seed, srvDesc.Shader4ComponentMapping);

        switch (srvDesc.ViewDimension)
        {
        case D3D12_SRV_DIMENSION_BUFFER:
            HashCombine(seed, srvDesc.Buffer.FirstElement);
            HashCombine(seed, srvDesc.Buffer.NumElements);
            HashCombine(seed, srvDesc.Buffer.StructureByteStride);
            HashCombine(seed, srvDesc.Buffer.Flags);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE1D:
            HashCombine(seed, srvDesc.Texture1D.MostDetailedMip);
            HashCombine(seed, srvDesc.Texture1D.MipLevels);
            HashCombine(seed, srvDesc.Texture1D.ResourceMinLODClamp);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE1DARRAY:
            HashCombine(seed, srvDesc.Texture1DArray.MostDetailedMip);
            HashCombine(seed, srvDesc.Texture1DArray.MipLevels);
            HashCombine(seed, srvDesc.Texture1DArray.FirstArraySlice);
            HashCombine(seed, srvDesc.Texture1DArray.ArraySize);
            HashCombine(seed, srvDesc.Texture1DArray.ResourceMinLODClamp);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2D:
            HashCombine(seed, srvDesc.Texture2D.MostDetailedMip);
            HashCombine(seed, srvDesc.Texture2D.MipLevels);
            HashCombine(seed, srvDesc.Texture2D.PlaneSlice);
            HashCombine(seed, srvDesc.Texture2D.ResourceMinLODClamp);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
            HashCombine(seed, srvDesc.Texture2DArray.MostDetailedMip);
            HashCombine(seed, srvDesc.Texture2DArray.MipLevels);
            HashCombine(seed, srvDesc.Texture2DArray.FirstArraySlice);
            HashCombine(seed, srvDesc.Texture2DArray.ArraySize);
            HashCombine(seed, srvDesc.Texture2DArray.PlaneSlice);
            HashCombine(seed, srvDesc.Texture2DArray.ResourceMinLODClamp);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2DMS:
            //                HashCombine(seed, srvDesc.Texture2DMS.UnusedField_NothingToDefine);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY:
            HashCombine(seed, srvDesc.Texture2DMSArray.FirstArraySlice);
            HashCombine(seed, srvDesc.Texture2DMSArray.ArraySize);
            break;
        case D3D12_SRV_DIMENSION_TEXTURE3D:
            HashCombine(seed, srvDesc.Texture3D.MostDetailedMip);
            HashCombine(seed, srvDesc.Texture3D.MipLevels);
            HashCombine(seed, srvDesc.Texture3D.ResourceMinLODClamp);
            break;
        case D3D12_SRV_DIMENSION_TEXTURECUBE:
            HashCombine(seed, srvDesc.TextureCube.MostDetailedMip);
            HashCombine(seed, srvDesc.TextureCube.MipLevels);
            HashCombine(seed, srvDesc.TextureCube.ResourceMinLODClamp);
            break;
        case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY:
            HashCombine(seed, srvDesc.TextureCubeArray.MostDetailedMip);
            HashCombine(seed, srvDesc.TextureCubeArray.MipLevels);
            HashCombine(seed, srvDesc.TextureCubeArray.First2DArrayFace);
            HashCombine(seed, srvDesc.TextureCubeArray.NumCubes);
            HashCombine(seed, srvDesc.TextureCubeArray.ResourceMinLODClamp);
            break;
        }

        return seed;
    }

    std::size_t HashViewDesc(const D3D12_UNORDERED_ACCESS_VIEW_DESC& uavDesc)
    {
        std::size_t seed = 0;

        HashCombine(seed, uavDesc.Format);
        HashCombine(seed, uavDesc.ViewDimension);

        switch (uavDesc.ViewDimension)
        {
        case D3D12_UAV_DIMENSION_BUFFER:
            HashCombine(seed, uavDesc.Buffer.FirstElement);
            HashCombine(seed, uavDesc.Buffer.NumElements);
            HashCombine(seed, uavDesc.Buffer.StructureByteStride);
            HashCombine(seed, uavDesc.Buffer.CounterOffsetInBytes);
            HashCombine(seed, uavDesc.Buffer.Flags);
            break;
        case D3D12_UAV_DIMENSION_TEXTURE1D:
            HashCombine(seed, uavDesc.Texture1D.MipSlice);
            break;
        case D3D12_UAV_DIMENSION_TEXTURE1DARRAY:
            HashCombine(seed, uavDesc.Texture1DArray.MipSlice);
            HashCombine(seed, uavDesc.Texture1DArray.FirstArraySlice);
            HashCombine(seed, uavDesc.Texture1DArray.ArraySize);
            break;
        case D3D12_UAV_DIMENSION_TEXTURE2D:
            HashCombine(seed, uavDesc.Texture2D.MipSlice);
            HashCombine(seed, uavDesc.Texture2D.PlaneSlice);
            break;
        case D3D12_UAV_DIMENSION_TEXTURE2DARRAY:
            HashCombine(seed, uavDesc.Texture2DArray.MipSlice);
            HashCombine(seed, uavDesc.Texture2DArray.FirstArraySlice);
            HashCombine(seed, uavDesc.Texture2DArray.ArraySize);
            HashCombine(seed, uavDesc.Texture2DArray.PlaneSlice);
            break;
        case D3D12_UAV_DIMENSION_TEXTURE3D:
            HashCombine(seed, uavDesc.Texture3D.MipSlice);
            HashCombine(seed, uavDesc.Texture3D.FirstWSlice);
            HashCombine(seed, uavDesc.Texture3D.WSize);
            break;
        }

        return seed;
    }
}

Texture::Texture(TextureUsage textureUsage, const std::wstring& name )
    : Resource(name)
    , m_TextureUsage(textureUsage)
{
}

Texture::Texture(const D3D12_RESOURCE_DESC& resourceDesc,
                 const D3D12_CLEAR_VALUE* clearValue, 
                 TextureUsage textureUsage,
                 const std::wstring& name)
    : Resource(resourceDesc, clearValue, name )
    , m_TextureUsage(textureUsage)
{
    CreateViews();
}

Texture::Texture(Microsoft::WRL::ComPtr<ID3D12Resource> resource,
                 TextureUsage textureUsage,
                 const std::wstring& name)
    : Resource(resource, name)
    , m_TextureUsage(textureUsage)
{
    CreateViews();
}

Texture::Texture(const Texture& copy)
    : Resource(copy)
	, m_TextureUsage(copy.m_TextureUsage)
{
    CreateViews();
}

Texture::Texture(Texture&& copy)
    : Resource(std::move(copy))
	, m_TextureUsage(copy.m_TextureUsage)
{
    CreateViews();
}

Texture& Texture::operator=(const Texture& other)
{
    Resource::operator=(other);
    m_TextureUsage = other.m_TextureUsage;

    CreateViews();

    return *this;
}
Texture& Texture::operator=(Texture&& other)
{
    Resource::operator=(std::move(other));
    m_TextureUsage = other.m_TextureUsage;

    CreateViews();

    return *this;
}

Texture::~Texture()
{}

void Texture::Resize(uint32_t width, uint32_t height, uint32_t depthOrArraySize )
{
    // Resource can't be resized if it was never created in the first place.
    if (m_d3d12Resource)
    {
        CD3DX12_RESOURCE_DESC resDesc(m_d3d12Resource->GetDesc());
        if (resDesc.Width == width && resDesc.Height == height && resDesc.DepthOrArraySize == depthOrArraySize)
        {
            CreateViews();
            return;
        }

        ResourceStateTracker::RemoveGlobalResourceState(m_d3d12Resource.Get());

        resDesc.Width = std::max( width, 1u );
        resDesc.Height = std::max( height, 1u );
        resDesc.DepthOrArraySize = depthOrArraySize;

        ID3D12Device5* device = Device::Get().GetD3D12Device();

        const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
        ThrowIfFailed( device->CreateCommittedResource(
            &defaultHeap,
            D3D12_HEAP_FLAG_NONE,
            &resDesc,
            D3D12_RESOURCE_STATE_COMMON,
            m_d3d12ClearValue.get(),
            IID_PPV_ARGS(&m_d3d12Resource)
        ));

        // Retain the name of the resource if one was already specified.
        m_d3d12Resource->SetName( m_ResourceName.c_str() );

        ResourceStateTracker::AddGlobalResourceState(m_d3d12Resource.Get(), D3D12_RESOURCE_STATE_COMMON);

        CreateViews();
    }
}

// Get a UAV description that matches the resource description.
D3D12_UNORDERED_ACCESS_VIEW_DESC GetUAVDesc(const D3D12_RESOURCE_DESC& resDesc, UINT mipSlice, UINT arraySlice = 0, UINT planeSlice = 0)
{
    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
    uavDesc.Format = resDesc.Format;

    switch (resDesc.Dimension)
    {
    case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
        if (resDesc.DepthOrArraySize > 1)
        {
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
            uavDesc.Texture1DArray.ArraySize = resDesc.DepthOrArraySize - arraySlice;
            uavDesc.Texture1DArray.FirstArraySlice = arraySlice;
            uavDesc.Texture1DArray.MipSlice = mipSlice;
        }
        else
        {
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D;
            uavDesc.Texture1D.MipSlice = mipSlice;
        }
        break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
        if (resDesc.DepthOrArraySize > 1)
        {
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            uavDesc.Texture2DArray.ArraySize = resDesc.DepthOrArraySize - arraySlice;
            uavDesc.Texture2DArray.FirstArraySlice = arraySlice;
            uavDesc.Texture2DArray.PlaneSlice = planeSlice;
            uavDesc.Texture2DArray.MipSlice = mipSlice;
        }
        else
        {
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            uavDesc.Texture2D.PlaneSlice = planeSlice;
            uavDesc.Texture2D.MipSlice = mipSlice;
        }
        break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
        uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        uavDesc.Texture3D.WSize = resDesc.DepthOrArraySize - arraySlice;
        uavDesc.Texture3D.FirstWSlice = arraySlice;
        uavDesc.Texture3D.MipSlice = mipSlice;
        break;
    default:
        throw std::exception("Invalid resource dimension.");
    }

    return uavDesc;
}

void Texture::CreateViews()
{
    if (!m_d3d12Resource)
    {
        std::lock_guard<std::mutex> lock(m_ShaderResourceViewsMutex);
        std::lock_guard<std::mutex> guard(m_UnorderedAccessViewsMutex);
        m_ShaderResourceViews.clear();
        m_UnorderedAccessViews.clear();

        return;
    }

    ID3D12Device5* device = Device::Get().GetD3D12Device();

    CD3DX12_RESOURCE_DESC desc(m_d3d12Resource->GetDesc());

    if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0 && CheckRTVSupport())
    {
        m_RenderTargetView = Device::Get().AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        device->CreateRenderTargetView(m_d3d12Resource.Get(), nullptr, m_RenderTargetView.GetDescriptorHandle());
    }

    if ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0)
    {
        m_DepthStencilView = Device::Get().AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

        // R32_TYPELESS cannot be used directly as DRV — resolve it to D32_FLOAT.
        if (desc.Format == DXGI_FORMAT_R32_TYPELESS)
        {
            D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
            dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
            dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
            dsvDesc.Flags = D3D12_DSV_FLAG_NONE;
            dsvDesc.Texture2D.MipSlice = 0;
            device->CreateDepthStencilView(m_d3d12Resource.Get(), &dsvDesc, m_DepthStencilView.GetDescriptorHandle());
        }
        else
        {
            device->CreateDepthStencilView(m_d3d12Resource.Get(), nullptr, m_DepthStencilView.GetDescriptorHandle());
        }
    }

    std::lock_guard<std::mutex> lock(m_ShaderResourceViewsMutex);
    std::lock_guard<std::mutex> guard(m_UnorderedAccessViewsMutex);

    // SRVs and UAVs will be created as needed.
    m_ShaderResourceViews.clear();
    m_UnorderedAccessViews.clear();

    // R32_TYPELESS cannot be used directly as SRV — resolve it to R32_FLOAT.
    // --
    // For typeless depth resources, eagerly create the default SRV (R32_FLOAT) 
    // so GetShaderResourceView(nullptr) works without any special-casing at query time.
    if (desc.Format == DXGI_FORMAT_R32_TYPELESS && (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
        srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srvDesc.Texture2D.MipLevels = desc.MipLevels;

        // hash=0 is the key used by GetShaderResourceView(nullptr)
        m_ShaderResourceViews.insert({ 0, CreateShaderResourceView(&srvDesc) });
    }
}

DescriptorAllocation Texture::CreateShaderResourceView(const D3D12_SHADER_RESOURCE_VIEW_DESC* srvDesc) const
{
    ID3D12Device5* device = Device::Get().GetD3D12Device();

    auto srv = Device::Get().AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    device->CreateShaderResourceView(m_d3d12Resource.Get(), srvDesc, srv.GetDescriptorHandle() );

    return srv;
}

DescriptorAllocation Texture::CreateUnorderedAccessView(const D3D12_UNORDERED_ACCESS_VIEW_DESC* uavDesc) const
{
    ID3D12Device5* device = Device::Get().GetD3D12Device();

    auto uav = Device::Get().AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    device->CreateUnorderedAccessView(m_d3d12Resource.Get(), nullptr, uavDesc, uav.GetDescriptorHandle());

    return uav;
}


D3D12_CPU_DESCRIPTOR_HANDLE Texture::GetShaderResourceView(const D3D12_SHADER_RESOURCE_VIEW_DESC* srvDesc) const
{
    std::size_t hash = 0;
    if (srvDesc)
    {
        hash = HashViewDesc(*srvDesc);
    }

    std::lock_guard<std::mutex> lock(m_ShaderResourceViewsMutex);

    auto iter = m_ShaderResourceViews.find(hash);
    if (iter == m_ShaderResourceViews.end())
    {
        auto srv = CreateShaderResourceView(srvDesc);
        iter = m_ShaderResourceViews.insert({ hash, std::move(srv) }).first;
    }

    return iter->second.GetDescriptorHandle();
}

D3D12_CPU_DESCRIPTOR_HANDLE Texture::GetUnorderedAccessView(const D3D12_UNORDERED_ACCESS_VIEW_DESC* uavDesc) const
{
    std::size_t hash = 0;
    if (uavDesc)
    {
        hash = HashViewDesc(*uavDesc);
    }

    std::lock_guard<std::mutex> guard(m_UnorderedAccessViewsMutex);

    auto iter = m_UnorderedAccessViews.find(hash);
    if (iter == m_UnorderedAccessViews.end())
    {
        auto uav = CreateUnorderedAccessView(uavDesc);
        iter = m_UnorderedAccessViews.insert( { hash, std::move(uav) }).first;
    }

    return iter->second.GetDescriptorHandle();
}

D3D12_CPU_DESCRIPTOR_HANDLE Texture::GetRenderTargetView() const
{
    return m_RenderTargetView.GetDescriptorHandle();
}

D3D12_CPU_DESCRIPTOR_HANDLE Texture::GetDepthStencilView() const
{
    return m_DepthStencilView.GetDescriptorHandle();
}

DXGI_FORMAT Texture::GetDSVFormat() const
{
    auto fmt = GetD3D12ResourceDesc().Format;
    if (fmt == DXGI_FORMAT_R32_TYPELESS)
    {
        return DXGI_FORMAT_D32_FLOAT;
    }

    return fmt;
}

bool Texture::IsUAVCompatibleFormat(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT:
        return true;
    default:
        return false;
    }
}

bool Texture::IsSRGBFormat(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return true;
    default:
        return false;
    }
}

bool Texture::IsBGRFormat(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return true;
    default:
        return false;
    }

}

bool Texture::IsDepthFormat(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_D16_UNORM:
        return true;
    default:
        return false;
    }
}

DXGI_FORMAT Texture::GetTypelessFormat(DXGI_FORMAT format)
{
    DXGI_FORMAT typelessFormat = format;

    switch (format)
    {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        typelessFormat = DXGI_FORMAT_R32G32B32A32_TYPELESS;
        break;
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
        typelessFormat = DXGI_FORMAT_R32G32B32_TYPELESS;
        break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SINT:
        typelessFormat = DXGI_FORMAT_R16G16B16A16_TYPELESS;
        break;
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
        typelessFormat = DXGI_FORMAT_R32G32_TYPELESS;
        break;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        typelessFormat = DXGI_FORMAT_R32G8X24_TYPELESS;
        break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
        typelessFormat = DXGI_FORMAT_R10G10B10A2_TYPELESS;
        break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_SINT:
        typelessFormat = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        break;
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_SINT:
        typelessFormat = DXGI_FORMAT_R16G16_TYPELESS;
        break;
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
        typelessFormat = DXGI_FORMAT_R32_TYPELESS;
        break;
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8_SINT:
        typelessFormat = DXGI_FORMAT_R8G8_TYPELESS;
        break;
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_SINT:
        typelessFormat = DXGI_FORMAT_R16_TYPELESS;
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
        typelessFormat = DXGI_FORMAT_R8_TYPELESS;
        break;
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
        typelessFormat = DXGI_FORMAT_BC1_TYPELESS;
        break;
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
        typelessFormat = DXGI_FORMAT_BC2_TYPELESS;
        break;
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
        typelessFormat = DXGI_FORMAT_BC3_TYPELESS;
        break;
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        typelessFormat = DXGI_FORMAT_BC4_TYPELESS;
        break;
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
        typelessFormat = DXGI_FORMAT_BC5_TYPELESS;
        break;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        typelessFormat = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        break;
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        typelessFormat = DXGI_FORMAT_B8G8R8X8_TYPELESS;
        break;
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
        typelessFormat = DXGI_FORMAT_BC6H_TYPELESS;
        break;
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        typelessFormat = DXGI_FORMAT_BC7_TYPELESS;
        break;
    }

    return typelessFormat;
}

DXGI_FORMAT Texture::GetUAVCompatableFormat(DXGI_FORMAT format)
{
    DXGI_FORMAT uavFormat = format;
    
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        uavFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        break;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
        uavFormat = DXGI_FORMAT_R32_FLOAT;
        break;
    }

    return uavFormat;
}

