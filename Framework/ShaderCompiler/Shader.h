#pragma once

#include <Framework/3RD_Party/Defines.h>

#include <d3d12.h>

#include <memory>
#include <string>
#include <vector>

struct ShaderData;
struct ShaderReflection;
class  ShaderSources;

enum class ShaderType
{
    Vertex,
    Pixel,
    Compute,
};

// Same as "#define Name Value" at the top of the file.
struct ShaderDefine
{
    std::wstring Name;
    std::wstring Value = L"1";
};

// What to compile. The entry point is always "main".
struct ShaderDesc
{
    // HLSL file, e.g. L"SSAO_PS.hlsl" or L"IBL/IBL_BRDF_LUT_CS.hlsl". Looked up in the directories
    // registered with ShaderCompiler::AddSourceDirectory, then in Framework/Shaders.
    std::wstring              File;
    ShaderType                Type = ShaderType::Vertex;
    std::vector<ShaderDefine> Defines;
};

// A compiled shader. Immutable and cheap to copy; copies share the bytecode.
// How it was compiled, in which format and where it is cached is the ShaderCompiler's business.
class DX12_FW_API Shader
{
public:
    Shader() = default;

    bool IsValid() const { return m_Data != nullptr; }

    // For hand-written pipeline states. Points into this shader, so the shader must outlive the
    // call that creates the pipeline state. Empty for an invalid shader.
    D3D12_SHADER_BYTECODE GetBytecode() const;

    // Valid shaders only.
    const ShaderDesc&       GetDesc() const;
    const ShaderReflection& GetReflection() const;
    const ShaderSources&    GetSources() const;

private:
    friend class ShaderCompiler;
    explicit Shader(std::shared_ptr<const ShaderData> data) : m_Data(std::move(data)) {}

    std::shared_ptr<const ShaderData> m_Data;
};

// Shorthand for ShaderCompiler::Get().Compile(...).
DX12_FW_API Shader CompileShader(const std::wstring& file, ShaderType type, const std::vector<ShaderDefine>& defines = {});
