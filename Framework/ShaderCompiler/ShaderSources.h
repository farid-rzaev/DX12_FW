#pragma once

#include <Framework/3RD_Party/Defines.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

using ShaderHash = std::array<uint8_t, 32>;   // SHA-256

// Everything on disk one compile depended on:
//   - each file it read, with the hash of the exact bytes the compiler saw;
//   - each path it looked for and did NOT find. Creating such a file can change what an #include
//     resolves to, so it invalidates the result just like an edit does.
class DX12_FW_API ShaderSources
{
public:
    struct File
    {
        std::filesystem::path           Path;
        ShaderHash                      Hash;

        // Size and write time when the hash was taken. Equal = assume unchanged (no read needed).
        // Different = compare the hash, because saving a file without edits changes the time only.
        uint64_t                        Size;
        std::filesystem::file_time_type WriteTime;
    };

    // True if compiling again could give a different result.
    bool HaveChanged() const;

    // True if a file exists but can't be opened right now, e.g. because an editor is saving it.
    bool IsAnyLocked() const;

    std::vector<File>                  Files;
    std::vector<std::filesystem::path> MissingPaths;
};
