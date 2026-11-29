#pragma once

#include <Framework/3RD_Party/Defines.h>
#include <Framework/ShaderCompiler/Shader.h>
#include <Framework/ShaderCompiler/ShaderSources.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

class ShaderCompileError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

struct ShaderCompileResult
{
    Shader        Shader;     // invalid if the compile failed
    std::string   Messages;   // errors, or warnings of a successful compile. "file(line,col): error ..."
    ShaderSources Sources;    // also filled on failure, so a caller knows when trying again makes sense
};

// Compiles HLSL on first use with DXC (SM 6.6, HLSL 2021) and caches the result on disk.
// The only place that knows the compiler, its options, the bytecode format and the cache.
//
// File lookup: each directory registered with AddSourceDirectory, then <repo>/Framework/Shaders.
// A name found in more than one of them is an error - a silent override would be hard to notice.
// #include looks next to the including file, then next to the files that include that one, then in
// <repo>.
//
// Thread safe.
class DX12_FW_API ShaderCompiler
{
public:
    struct Config
    {
        std::filesystem::path RepoRoot;
        std::filesystem::path CacheDirectory;
        bool                  DebugShaders  = false;   // no optimization + embedded debug info (HLSL source in PIX)
        bool                  IsInteractive = false;   // Compile() offers Retry / Quit instead of throwing
    };

    struct Statistics
    {
        uint32_t NumCompiled       = 0;   // ran DXC
        uint32_t NumLoadedFromDisk = 0;   // valid disk cache entry
        uint32_t NumReused         = 0;   // already in memory
    };

    // The application's compiler: repo root found from the .exe path, cache in <repo>/_Output/ShaderCache,
    // debug shaders in Debug builds, not interactive until Application turns it on.
    static ShaderCompiler& Get();

    explicit ShaderCompiler(const Config& config);
    ~ShaderCompiler();

    ShaderCompiler(const ShaderCompiler&)            = delete;
    ShaderCompiler& operator=(const ShaderCompiler&) = delete;

    // Absolute, or relative to the repo root. Throws if it doesn't exist.
    void AddSourceDirectory(const std::filesystem::path& directory);

    void SetInteractive(bool isInteractive);

    // Returns the shader or doesn't return: on failure it shows Retry / Quit (interactive) or
    // throws ShaderCompileError.
    Shader Compile(const ShaderDesc& desc);

    // Never throws for a shader that doesn't compile and never shows anything (hot reload, tools).
    ShaderCompileResult TryCompile(const ShaderDesc& desc);

    Statistics GetStatistics() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};
