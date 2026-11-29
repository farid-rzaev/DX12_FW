#pragma once

#include <Framework/ShaderCompiler/ShaderSources.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Internal to the ShaderCompiler folder.

struct FileContent
{
    std::vector<uint8_t>            Bytes;
    uint64_t                        Size = 0;   // of the file when it was opened
    std::filesystem::file_time_type WriteTime;
};

// Returns a Win32 error code, ERROR_SUCCESS (0) if 'content' is valid.
// waitIfLocked: an editor or virus scanner can hold a file for a moment right after it was saved.
unsigned long ReadFileContent(const std::filesystem::path& path, bool waitIfLocked, FileContent& content);

// False if the file can't be found. For a symbolic link the stamp is that of the link, which at worst
// doesn't match the one of the target.
bool ReadFileStamp(const std::filesystem::path& path, uint64_t& size, std::filesystem::file_time_type& writeTime);

// False for a directory: it can't be what an #include resolves to.
bool FileExists(const std::filesystem::path& path);

ShaderHash Sha256(const void* data, size_t sizeInBytes);

// Hash and stamp of a file that was read.
ShaderSources::File MakeSourceFile(const std::filesystem::path& path, const FileContent& content);

// A file that exists but could not be read. Never equal to a real one, so HaveChanged() stays true.
ShaderSources::File MakeUnreadableSourceFile(const std::filesystem::path& path);

// Converts the bytes of a shader file to UTF-8, the encoding DXC is given. The encoding is taken from
// the byte order mark (UTF-8 or UTF-16 LE), which is removed. Without one: UTF-8 if the bytes are
// valid UTF-8, otherwise Windows-1252.
std::string DecodeToUtf8(const std::vector<uint8_t>& bytes);
