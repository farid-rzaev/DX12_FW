#include "Shader.h"

#include <Framework/ShaderCompiler/ShaderCompiler.h>
#include <Framework/ShaderCompiler/ShaderData.h>

#include <cassert>

D3D12_SHADER_BYTECODE Shader::GetBytecode() const
{
    if (!m_Data)
    {
        return {};
    }

    return { m_Data->Dxil.data(), m_Data->Dxil.size() };
}

const ShaderDesc& Shader::GetDesc() const
{
    assert(IsValid());
    return m_Data->Desc;
}

const ShaderReflection& Shader::GetReflection() const
{
    assert(IsValid());
    return m_Data->Reflection;
}

const ShaderSources& Shader::GetSources() const
{
    assert(IsValid());
    return m_Data->Sources;
}

Shader CompileShader(const std::wstring& file, ShaderType type, const std::vector<ShaderDefine>& defines)
{
    return ShaderCompiler::Get().Compile({ file, type, defines });
}
