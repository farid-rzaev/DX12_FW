#pragma once

#include <Framework/ShaderCompiler/Shader.h>
#include <Framework/ShaderCompiler/ShaderReflection.h>
#include <Framework/ShaderCompiler/ShaderSources.h>

#include <cstdint>
#include <string>
#include <vector>

// What a Shader handle points to. Internal to the ShaderCompiler folder.
struct ShaderData
{
    ShaderDesc           Desc;
    std::vector<uint8_t> Dxil;
    ShaderReflection     Reflection;
    ShaderSources        Sources;
    std::string          Warnings;   // kept so that a cached result reports the same as a fresh one
};
