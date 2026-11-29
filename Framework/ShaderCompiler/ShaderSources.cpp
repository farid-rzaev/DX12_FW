#include "ShaderSources.h"

#include <Framework/ShaderCompiler/ShaderUtils.h>

#include <algorithm>

namespace fs = std::filesystem;

namespace
{
    bool HasChanged(const ShaderSources::File& file)
    {
        uint64_t           size = 0;
        fs::file_time_type writeTime;

        if (ReadFileStamp(file.Path, size, writeTime) && size == file.Size && writeTime == file.WriteTime)
        {
            return false;
        }

        // Called while the application runs, so don't wait for a locked file. It counts as changed.
        FileContent content;
        return ReadFileContent(file.Path, false, content) != 0 ||
               Sha256(content.Bytes.data(), content.Bytes.size()) != file.Hash;
    }
}

bool ShaderSources::HaveChanged() const
{
    try
    {
        return std::any_of(Files.begin(), Files.end(), HasChanged) ||
               std::any_of(MissingPaths.begin(), MissingPaths.end(), FileExists);
    }
    catch (const std::exception&)
    {
        return true;   // out of memory while comparing: compiling again is always safe
    }
}

bool ShaderSources::IsAnyLocked() const
{
    return std::any_of(Files.begin(), Files.end(), [](const File& file)
        {
            FileContent content;
            return ReadFileContent(file.Path, false, content) != 0 && FileExists(file.Path);
        });
}
