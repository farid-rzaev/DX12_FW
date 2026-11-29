#pragma once

#include <Framework/ShaderCompiler/ShaderSources.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Internal to the ShaderCompiler folder.

// One successful compile.
struct CachedShader
{
    std::vector<uint8_t> Dxil;
    std::string          Warnings;
    ShaderSources        Sources;
};

// Compiled shaders on disk, one file per key. The key says WHAT was compiled and how; whether the
// result is still up to date is decided from the sources stored in the entry. So an edited shader
// overwrites its entry. Entries nothing would overwrite (the shader was renamed or deleted, or
// another compiler made them) are deleted after the first compile of a process: a start that finds
// everything in the cache doesn't pay for it.
//
// The directory may be deleted at any time, and shared by any number of processes: an entry is
// either complete or treated as absent.
//
// Thread safe.
class ShaderCache
{
public:
    // Increase when the content of an entry changes, or the options shaders are compiled with.
    static const uint32_t kFormatVersion = 2;

    ShaderCache(const std::filesystem::path& directory, const std::wstring& compilerIdentity);

    // Nothing if there is no entry, if it is damaged, or if one of its sources changed.
    std::optional<CachedShader> Load(const ShaderHash& key) const;

    // A cache that can't be written costs time, not correctness, so this only logs (once).
    void Store(const ShaderHash& key, const CachedShader& shader);

private:
    std::filesystem::path EntryPath(const ShaderHash& key) const;
    bool                  IsUsable(const std::filesystem::path& entryPath, const std::vector<uint8_t>& entry) const;
    void                  RemoveOutdated() const;

    const std::filesystem::path m_Directory;
    const std::string           m_CompilerIdentity;
    std::atomic<bool>           m_HasLoggedError     = false;
    std::atomic<bool>           m_HasRemovedOutdated = false;
};
