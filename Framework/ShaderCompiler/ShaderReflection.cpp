#include "ShaderReflection.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>
#include <d3d12shader.h>
#include <dxcapi.h>
#include <wrl/client.h>

#include <cstring>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

// =====================================================================================
//									   HELPERs 
// =====================================================================================

namespace
{
    void ThrowIfReflectionFailed(HRESULT hr)
    {
        if (FAILED(hr))
        {
            throw std::runtime_error("ShaderReflection: the bytecode has no valid reflection data.");
        }
    }

    // Layout of a DXBC container: header, offsets of the parts, parts (each with its own header).
    struct ContainerHeader
    {
        uint32_t FourCC;
        uint8_t  Digest[16];
        uint32_t Version;
        uint32_t SizeInBytes;
        uint32_t NumParts;
    };

    struct PartHeader
    {
        uint32_t FourCC;
        uint32_t SizeInBytes;
    };

    // DXC trusts the sizes inside the container, so they are checked before it sees them.
    void ValidateContainer(const void* data, size_t sizeInBytes)
    {
        const uint8_t* bytes = (const uint8_t*)data;

        ContainerHeader header = {};
        if (data && sizeInBytes >= sizeof(header))
        {
            memcpy(&header, bytes, sizeof(header));
        }

        const bool isContainer = header.FourCC == DXC_FOURCC('D', 'X', 'B', 'C') &&
                                 header.SizeInBytes == sizeInBytes &&
                                 header.NumParts <= (sizeInBytes - sizeof(header)) / sizeof(uint32_t);
        if (!isContainer)
        {
            throw std::runtime_error("ShaderReflection: not shader bytecode, or truncated.");
        }

        bool hasDxil = false;
        bool hasDxbc = false;

        for (uint32_t i = 0; i < header.NumParts; ++i)
        {
            uint32_t offset = 0;
            memcpy(&offset, bytes + sizeof(header) + i * sizeof(uint32_t), sizeof(offset));

            PartHeader part = {};
            if (offset % sizeof(uint32_t) != 0 || offset > sizeInBytes || sizeInBytes - offset < sizeof(part))
            {
                throw std::runtime_error("ShaderReflection: corrupt shader bytecode.");
            }

            memcpy(&part, bytes + offset, sizeof(part));
            if (part.SizeInBytes > sizeInBytes - offset - sizeof(part))
            {
                throw std::runtime_error("ShaderReflection: corrupt shader bytecode.");
            }

            hasDxil |= part.FourCC == DXC_FOURCC('D', 'X', 'I', 'L');
            hasDxbc |= part.FourCC == DXC_FOURCC('S', 'H', 'E', 'X') || part.FourCC == DXC_FOURCC('S', 'H', 'D', 'R');
        }

        if (hasDxbc && !hasDxil)
        {
            throw std::runtime_error("ShaderReflection: this is SM 5.x bytecode built by FXC. Recompile the shader with DXC.");
        }

        if (!hasDxil)
        {
            throw std::runtime_error("ShaderReflection: the bytecode contains no DXIL.");
        }
    }

    // Recursive fingerprint of a reflected type (class, scalar type, dimensions, offset, members).
    std::string TypeLayout(ID3D12ShaderReflectionType* type)
    {
        D3D12_SHADER_TYPE_DESC typeDesc = {};
        ThrowIfReflectionFailed(type ? type->GetDesc(&typeDesc) : E_FAIL);

        std::string layout = std::to_string(typeDesc.Class)    + "," +
                             std::to_string(typeDesc.Type)     + "," +
                             std::to_string(typeDesc.Rows)     + "," +
                             std::to_string(typeDesc.Columns)  + "," +
                             std::to_string(typeDesc.Elements) + "," +
                             std::to_string(typeDesc.Offset)   + "{";

        for (UINT i = 0; i < typeDesc.Members; ++i)
        {
            const char* memberName = type->GetMemberTypeName(i);
            ThrowIfReflectionFailed(memberName ? S_OK : E_FAIL);

            layout += memberName + TypeLayout(type->GetMemberTypeByIndex(i));
        }

        return layout + "}";
    }

    // Fills what needs the declaration of a cbuffer / structured buffer: ByteSize and Layout.
    // The fingerprint is used to check that a resource declared by both VS and PS under the same
    // name really is the same declaration.
    void ReflectDeclaration(ID3D12ShaderReflection* reflection, const D3D12_SHADER_INPUT_BIND_DESC& bind,
                            ShaderReflection::Resource& resource)
    {
        resource.Layout = std::to_string(bind.ReturnType) + ":" + std::to_string(bind.uFlags) + ":";

        if (bind.Type == D3D_SIT_CBUFFER)
        {
            ID3D12ShaderReflectionConstantBuffer* constantBuffer = reflection->GetConstantBufferByName(bind.Name);

            D3D12_SHADER_BUFFER_DESC bufferDesc = {};
            ThrowIfReflectionFailed(constantBuffer->GetDesc(&bufferDesc));

            resource.ByteSize = bufferDesc.Size;

            for (UINT i = 0; i < bufferDesc.Variables; ++i)
            {
                ID3D12ShaderReflectionVariable* variable = constantBuffer->GetVariableByIndex(i);

                D3D12_SHADER_VARIABLE_DESC variableDesc = {};
                ThrowIfReflectionFailed(variable->GetDesc(&variableDesc));
                ThrowIfReflectionFailed(variableDesc.Name ? S_OK : E_FAIL);

                resource.Layout += std::string(variableDesc.Name)            + ":" +
                                   std::to_string(variableDesc.StartOffset) + ":" +
                                   std::to_string(variableDesc.Size)        + ":" +
                                   TypeLayout(variable->GetType());
            }
        }
        else if (bind.Type == D3D_SIT_STRUCTURED || bind.Type == D3D_SIT_UAV_RWSTRUCTURED)
        {
            resource.ByteSize = bind.NumSamples;   // holds the stride for structured buffers

            // Structured buffers are exposed as a constant buffer of the same name holding the element type.
            ID3D12ShaderReflectionConstantBuffer* elementInfo = reflection->GetConstantBufferByName(bind.Name);

            D3D12_SHADER_BUFFER_DESC bufferDesc = {};
            if (SUCCEEDED(elementInfo->GetDesc(&bufferDesc)))
            {
                for (UINT i = 0; i < bufferDesc.Variables; ++i)
                {
                    resource.Layout += TypeLayout(elementInfo->GetVariableByIndex(i)->GetType());
                }
            }
            else
            {
                resource.IsLayoutComplete = false;
            }
        }
    }
}

// =====================================================================================
//									 ReflectShader 
// =====================================================================================

ShaderReflection ReflectShader(const void* dxil, size_t sizeInBytes)
{
    ValidateContainer(dxil, sizeInBytes);

    ComPtr<IDxcUtils> utils;
    ThrowIfReflectionFailed(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&utils)));

    const DxcBuffer buffer = { dxil, sizeInBytes, DXC_CP_ACP };

    ComPtr<ID3D12ShaderReflection> reflection;
    ThrowIfReflectionFailed(utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection)));

    D3D12_SHADER_DESC shaderDesc = {};
    ThrowIfReflectionFailed(reflection->GetDesc(&shaderDesc));

    const UINT shaderType = D3D12_SHVER_GET_TYPE(shaderDesc.Version);

    ShaderReflection info;

    // Only the inputs of a vertex shader come from the input assembler.
    const UINT numInputs = shaderType == D3D12_SHVER_VERTEX_SHADER ? shaderDesc.InputParameters : 0;

    for (UINT i = 0; i < numInputs; ++i)
    {
        D3D12_SIGNATURE_PARAMETER_DESC signatureDesc = {};
        ThrowIfReflectionFailed(reflection->GetInputParameterDesc(i, &signatureDesc));

        // System values (SV_VertexID, ...) don't come from the input assembler either.
        if (signatureDesc.SystemValueType == D3D_NAME_UNDEFINED)
        {
            // Mask covers the declared components (xyz for a float3), always starting at x.
            uint32_t componentCount = 0;
            for (BYTE mask = signatureDesc.Mask; mask; mask >>= 1)
            {
                ++componentCount;
            }

            info.VertexInputs.push_back({ signatureDesc.SemanticName, signatureDesc.SemanticIndex,
                                          signatureDesc.ComponentType, componentCount });
        }
    }

    // DXC reports 0 x 0 x 0 for everything but compute shaders.
    if (shaderType == D3D12_SHVER_COMPUTE_SHADER)
    {
        reflection->GetThreadGroupSize(&info.ThreadGroupSize[0], &info.ThreadGroupSize[1], &info.ThreadGroupSize[2]);
    }

    for (UINT i = 0; i < shaderDesc.BoundResources; ++i)
    {
        D3D12_SHADER_INPUT_BIND_DESC bind = {};
        ThrowIfReflectionFailed(reflection->GetResourceBindingDesc(i, &bind));

        ShaderReflection::Resource resource = { bind.Name, bind.Type, bind.Dimension,
                                                bind.BindPoint, bind.BindCount, bind.Space,
                                                0, "", true,
                                                bind.Type == D3D_SIT_SAMPLER && (bind.uFlags & D3D_SIF_COMPARISON_SAMPLER) != 0 };
        ReflectDeclaration(reflection.Get(), bind, resource);

        info.Resources.push_back(std::move(resource));
    }

    return info;
}
