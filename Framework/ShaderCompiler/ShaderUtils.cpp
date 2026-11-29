#include "ShaderUtils.h"

#include <Framework/3RD_Party/Helpers.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <bcrypt.h>

#include <chrono>
#include <stdexcept>

namespace fs = std::filesystem;

namespace
{
    // Far above any shader or cache entry. Keeps a wrong file from being loaded into memory.
    const uint64_t kMaxFileSize = 64 * 1024 * 1024;

    // A second save within one tick of the file system clock changes neither size nor write time.
    // A file written this recently gets a stamp that never matches, so it is always compared by hash.
    const auto kMinStampAge = std::chrono::milliseconds(100);

    class FileHandle
    {
    public:
        explicit FileHandle(HANDLE handle) : m_Handle(handle) {}
        ~FileHandle()
        {
            if (IsValid())
            {
                CloseHandle(m_Handle);
            }
        }

        FileHandle(const FileHandle&)            = delete;
        FileHandle& operator=(const FileHandle&) = delete;

        bool   IsValid() const { return m_Handle != INVALID_HANDLE_VALUE; }
        HANDLE Get()     const { return m_Handle; }

    private:
        HANDLE m_Handle;
    };

    uint64_t ToUint64(DWORD high, DWORD low)
    {
        return (uint64_t(high) << 32) | low;
    }

    fs::file_time_type ToFileTime(const FILETIME& time)
    {
        return fs::file_time_type(fs::file_time_type::duration(ToUint64(time.dwHighDateTime, time.dwLowDateTime)));
    }

    DWORD ReadOnce(const fs::path& path, FileContent& content)
    {
        // Share everything: reading must never be the reason an editor can't save.
        FileHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file.IsValid())
        {
            return GetLastError();
        }

        // Stamp first, bytes second: a write in between makes the stamp look old, which only costs
        // a hash comparison. The other order could hide an edit.
        BY_HANDLE_FILE_INFORMATION info = {};
        if (!GetFileInformationByHandle(file.Get(), &info))
        {
            return GetLastError();
        }

        content.Size      = ToUint64(info.nFileSizeHigh, info.nFileSizeLow);
        content.WriteTime = ToFileTime(info.ftLastWriteTime);

        if (content.Size > kMaxFileSize)
        {
            return ERROR_FILE_TOO_LARGE;
        }

        content.Bytes.resize((size_t)content.Size);

        DWORD numRead = 0;
        if (!ReadFile(file.Get(), content.Bytes.data(), (DWORD)content.Bytes.size(), &numRead, nullptr))
        {
            return GetLastError();
        }

        content.Bytes.resize(numRead);
        return ERROR_SUCCESS;
    }

    std::wstring ToWide(UINT codePage, DWORD flags, const char* text, size_t length)
    {
        const int wideLength = MultiByteToWideChar(codePage, flags, text, (int)length, nullptr, 0);

        std::wstring wide(wideLength, L'\0');
        MultiByteToWideChar(codePage, flags, text, (int)length, wide.data(), wideLength);
        return wide;
    }
}

unsigned long ReadFileContent(const fs::path& path, bool waitIfLocked, FileContent& content)
{
    const int numTries = waitIfLocked ? 6 : 1;

    DWORD error = ERROR_SUCCESS;
    for (int i = 0; i < numTries; ++i)
    {
        if (i > 0)
        {
            Sleep(20);
        }

        error = ReadOnce(path, content);
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION)
        {
            break;
        }
    }

    return error;
}

// Not std::filesystem, which needs two system calls for this. Hot reload does it for every source.
bool ReadFileStamp(const fs::path& path, uint64_t& size, fs::file_time_type& writeTime)
{
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
    {
        return false;
    }

    size      = ToUint64(data.nFileSizeHigh, data.nFileSizeLow);
    writeTime = ToFileTime(data.ftLastWriteTime);
    return true;
}

bool FileExists(const fs::path& path)
{
    std::error_code error;
    const fs::file_status status = fs::status(path, error);
    return fs::exists(status) && !fs::is_directory(status);
}

ShaderHash Sha256(const void* data, size_t sizeInBytes)
{
    ShaderHash hash = {};

    if (sizeInBytes > ULONG_MAX ||
        !BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)data, (ULONG)sizeInBytes,
                                   hash.data(), (ULONG)hash.size())))
    {
        throw std::runtime_error("ShaderCompiler: SHA-256 failed.");
    }

    return hash;
}

ShaderSources::File MakeSourceFile(const fs::path& path, const FileContent& content)
{
    const bool isStampReliable = fs::file_time_type::clock::now() - content.WriteTime > kMinStampAge;

    return { path, Sha256(content.Bytes.data(), content.Bytes.size()), content.Size,
             isStampReliable ? content.WriteTime : (fs::file_time_type::min)() };
}

ShaderSources::File MakeUnreadableSourceFile(const fs::path& path)
{
    return { path, ShaderHash{}, 0, (fs::file_time_type::min)() };
}

std::string DecodeToUtf8(const std::vector<uint8_t>& bytes)
{
    const char*  text   = (const char*)bytes.data();
    const size_t length = bytes.size();

    if (length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
    {
        return std::string(text + 3, length - 3);
    }

    if (length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE)
    {
        return ToUtf8(std::wstring((const wchar_t*)(text + 2), (length - 2) / sizeof(wchar_t)));
    }

    const bool isUtf8 = length == 0 ||
                        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, (int)length, nullptr, 0) > 0;
    if (isUtf8)
    {
        return std::string(text, length);
    }

    // Windows-1252, the only other encoding in this repo. It maps every byte to something.
    return ToUtf8(ToWide(1252, 0, text, length));
}
