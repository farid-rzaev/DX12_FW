#pragma once

#include <d3dcommon.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// What a compiled shader declares, as plain data. No D3D12 / DXC reflection interface gets past
// this header, so the code that builds pipelines doesn't depend on where the data came from.
struct ShaderReflection
{
    // One input-assembler input of the VS signature (system values excluded). Empty for PS / CS.
    struct VertexInput
    {
        std::string                 SemanticName;
        uint32_t                    SemanticIndex;
        D3D_REGISTER_COMPONENT_TYPE ComponentType;
        uint32_t                    ComponentCount;
    };

    struct Resource
    {
        std::string           Name;
        D3D_SHADER_INPUT_TYPE Type;
        D3D_SRV_DIMENSION     Dimension;
        uint32_t              BindPoint;
        uint32_t              BindCount;          // 0 = unbounded array
        uint32_t              Space;
        uint32_t              ByteSize;           // cbuffer size, or StructuredBuffer stride
        std::string           Layout;             // fingerprint of the declaration (members, types, offsets)
        bool                  IsLayoutComplete;   // false if the compiler stripped the element type (arrays of StructuredBuffers: always)
        bool                  IsComparisonSampler;
    };

    std::vector<VertexInput> VertexInputs;
    std::vector<Resource>    Resources;
    uint32_t                 ThreadGroupSize[3] = { 1, 1, 1 };
};

// Reads the reflection data embedded in DXIL. Throws std::runtime_error for anything else,
// with a specific message for SM 5.x bytecode (built by FXC).
ShaderReflection ReflectShader(const void* dxil, size_t sizeInBytes);
