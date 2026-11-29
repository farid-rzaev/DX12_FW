#pragma once

#include <Framework/ShaderCompiler/ShaderSources.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Internal to the ShaderCompiler folder.

struct DxcCompileResult
{
    std::vector<uint8_t> Dxil;       // signed; empty if the compile failed
    std::string          Messages;   // "file(line,col): error: ...", UTF-8
    ShaderSources        Sources;    // also filled on failure
};

// args[0] is the absolute path of the HLSL file. Messages, PIX and __FILE__ show it, and DXC derives
// from it where an #include starts looking.
// Throws std::runtime_error if DXC itself doesn't work.
DxcCompileResult CompileWithDxc(const std::vector<std::wstring>& args);

// Text that changes whenever the same source could compile to something else.
std::wstring GetDxcIdentity();
