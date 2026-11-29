#include "ShaderCache.h"

#include <Framework/ShaderCompiler/ShaderUtils.h>

#include <Framework/3RD_Party/Helpers.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <new>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

// =====================================================================================
//									   HELPERs 
// =====================================================================================

namespace
{
    const uint32_t kMagic = 0x53465844;   // "DXFS"

    // File = header + payload. Payload = key, compiler, files, missing paths, warnings, DXIL.
    struct Header
    {
        uint32_t   Magic;
        uint32_t   FormatVersion;
        uint64_t   PayloadSize;
        ShaderHash PayloadHash;
    };

    static_assert(sizeof(Header) == 48, "Written to disk as is, so it must not contain padding.");

    struct Entry
    {
        ShaderHash   Key;
        std::string  CompilerIdentity;
        CachedShader Shader;
    };

    class Writer
    {
    public:
        void Write(const void* data, size_t sizeInBytes)
        {
            const uint8_t* bytes = (const uint8_t*)data;
            m_Bytes.insert(m_Bytes.end(), bytes, bytes + sizeInBytes);
        }

        void WriteCount(size_t count)
        {
            if (count > UINT32_MAX)
            {
                throw std::runtime_error("shader too large for the cache");
            }

            const uint32_t count32 = (uint32_t)count;
            Write(&count32, sizeof(count32));
        }

        void WriteSized(const void* data, size_t sizeInBytes)
        {
            WriteCount(sizeInBytes);
            Write(data, sizeInBytes);
        }

        void WritePath(const fs::path& path)
        {
            const std::string utf8 = ToUtf8(path.wstring());
            WriteSized(utf8.data(), utf8.size());
        }

        const std::vector<uint8_t>& GetBytes() const { return m_Bytes; }

    private:
        std::vector<uint8_t> m_Bytes;
    };

    // Every read is checked against the bytes that are left. Throws on the first one that isn't valid.
    class Reader
    {
    public:
        Reader(const uint8_t* data, size_t sizeInBytes) : m_Data(data), m_Remaining(sizeInBytes) {}

        const uint8_t* Read(size_t sizeInBytes)
        {
            if (sizeInBytes > m_Remaining)
            {
                throw std::runtime_error("truncated");
            }

            const uint8_t* data = m_Data;
            m_Data      += sizeInBytes;
            m_Remaining -= sizeInBytes;
            return data;
        }

        template <typename T>
        T ReadValue()
        {
            T value;
            memcpy(&value, Read(sizeof(T)), sizeof(T));
            return value;
        }

        template <typename Container>
        Container ReadSized()
        {
            const uint32_t size = ReadValue<uint32_t>();
            const uint8_t* data = Read(size);
            return Container(data, data + size);
        }

        fs::path ReadPath() { return ToWide(ReadSized<std::string>()); }
        bool     IsAtEnd() const { return m_Remaining == 0; }

    private:
        const uint8_t* m_Data;
        size_t         m_Remaining;
    };

    std::vector<uint8_t> Serialize(const ShaderHash& key, const std::string& compilerIdentity, const CachedShader& shader)
    {
        Writer payload;
        payload.Write(key.data(), key.size());
        payload.WriteSized(compilerIdentity.data(), compilerIdentity.size());

        payload.WriteCount(shader.Sources.Files.size());
        for (const ShaderSources::File& file : shader.Sources.Files)
        {
            payload.WritePath(file.Path);
            payload.Write(file.Hash.data(), file.Hash.size());
        }

        payload.WriteCount(shader.Sources.MissingPaths.size());
        for (const fs::path& path : shader.Sources.MissingPaths)
        {
            payload.WritePath(path);
        }

        payload.WriteSized(shader.Warnings.data(), shader.Warnings.size());
        payload.WriteSized(shader.Dxil.data(), shader.Dxil.size());

        const std::vector<uint8_t>& payloadBytes = payload.GetBytes();

        const Header header = { kMagic, ShaderCache::kFormatVersion, payloadBytes.size(), Sha256(payloadBytes.data(), payloadBytes.size()) };

        Writer entry;
        entry.Write(&header, sizeof(header));
        entry.Write(payloadBytes.data(), payloadBytes.size());
        return entry.GetBytes();
    }

    // Leaves the stamps of Sources.Files empty. Throws if the entry is damaged.
    Entry Deserialize(const std::vector<uint8_t>& bytes)
    {
        Reader reader(bytes.data(), bytes.size());

        const Header   header      = reader.ReadValue<Header>();
        const uint8_t* payload     = bytes.data() + sizeof(Header);
        const size_t   payloadSize = bytes.size() - sizeof(Header);

        if (header.Magic != kMagic || header.FormatVersion != ShaderCache::kFormatVersion || header.PayloadSize != payloadSize ||
            header.PayloadHash != Sha256(payload, payloadSize))
        {
            throw std::runtime_error("not a valid entry");
        }

        Entry entry;
        entry.Key              = reader.ReadValue<ShaderHash>();
        entry.CompilerIdentity = reader.ReadSized<std::string>();

        CachedShader& shader = entry.Shader;

        const uint32_t numFiles = reader.ReadValue<uint32_t>();
        for (uint32_t i = 0; i < numFiles; ++i)
        {
            const fs::path   path = reader.ReadPath();
            const ShaderHash hash = reader.ReadValue<ShaderHash>();
            shader.Sources.Files.push_back({ path, hash, 0, {} });
        }

        const uint32_t numMissingPaths = reader.ReadValue<uint32_t>();
        for (uint32_t i = 0; i < numMissingPaths; ++i)
        {
            shader.Sources.MissingPaths.push_back(reader.ReadPath());
        }

        shader.Warnings = reader.ReadSized<std::string>();
        shader.Dxil     = reader.ReadSized<std::vector<uint8_t>>();

        if (!reader.IsAtEnd())
        {
            throw std::runtime_error("trailing bytes");
        }

        return entry;
    }

    // Compares the contents, never the stamps: they say nothing about another run or a git checkout.
    bool AreUpToDate(ShaderSources& sources)
    {
        for (const fs::path& path : sources.MissingPaths)
        {
            if (FileExists(path))
            {
                return false;
            }
        }

        for (ShaderSources::File& file : sources.Files)
        {
            FileContent content;
            if (ReadFileContent(file.Path, true, content) != 0)
            {
                return false;
            }

            const ShaderSources::File current = MakeSourceFile(file.Path, content);
            if (current.Hash != file.Hash)
            {
                return false;
            }

            file = current;
        }

        return true;
    }

    // "<32 hex digits>.bin". Anything else in the directory isn't ours to delete.
    bool IsEntryName(const std::wstring& name)
    {
        return name.size() == 36 && name.compare(32, 4, L".bin") == 0 &&
               std::all_of(name.begin(), name.begin() + 32, [](wchar_t c) { return c < 128 && std::iswxdigit(c); });
    }

    // Left behind by a process that was killed while it wrote an entry, which takes milliseconds.
    bool IsAbandonedTempFile(const fs::directory_entry& file)
    {
        const std::wstring name = file.path().filename().wstring();

        return file.path().extension() == L".tmp" && IsEntryName(name.substr(0, 36)) &&
               fs::file_time_type::clock::now() - file.last_write_time() > std::chrono::minutes(1);
    }

    void WriteNewFile(const fs::path& path, const std::vector<uint8_t>& bytes)
    {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            throw std::runtime_error("can't create a file");
        }

        DWORD      numWritten = 0;
        const bool isWritten  = WriteFile(file, bytes.data(), (DWORD)bytes.size(), &numWritten, nullptr) &&
                                numWritten == bytes.size();
        CloseHandle(file);

        if (!isWritten)
        {
            DeleteFileW(path.c_str());
            throw std::runtime_error("can't write a file");
        }
    }

    // Readers see the old entry or the new one, never a part of it.
    void MoveFileOver(const fs::path& from, const fs::path& to)
    {
        // Fails while somebody else reads or replaces the old entry, which takes about a millisecond.
        for (int i = 0; i < 5; ++i)
        {
            if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                return;
            }
            Sleep(5);
        }

        DeleteFileW(from.c_str());
        throw std::runtime_error("can't replace an entry");
    }
}

// =====================================================================================
//									  ShaderCache 
// =====================================================================================

ShaderCache::ShaderCache(const fs::path& directory, const std::wstring& compilerIdentity)
    : m_Directory(directory)
    , m_CompilerIdentity(ToUtf8(compilerIdentity))
{
}

std::optional<CachedShader> ShaderCache::Load(const ShaderHash& key) const
{
    try
    {
        FileContent file;
        if (ReadFileContent(EntryPath(key), true, file) != 0)
        {
            return std::nullopt;
        }

        Entry entry = Deserialize(file.Bytes);
        if (entry.Key != key || !AreUpToDate(entry.Shader.Sources))
        {
            return std::nullopt;
        }

        return std::move(entry.Shader);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception&)
    {
        return std::nullopt;   // damaged: the caller compiles and overwrites it
    }
}

void ShaderCache::Store(const ShaderHash& key, const CachedShader& shader)
{
    static std::atomic<uint32_t> s_TempFileCounter = 0;

    try
    {
        const std::vector<uint8_t> entry = Serialize(key, m_CompilerIdentity, shader);
        const fs::path             path  = EntryPath(key);

        fs::path tempPath = path;
        tempPath += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
                    L"." + std::to_wstring(s_TempFileCounter++) + L".tmp";

        fs::create_directories(m_Directory);
        WriteNewFile(tempPath, entry);
        MoveFileOver(tempPath, path);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& error)
    {
        if (!m_HasLoggedError.exchange(true))
        {
            LogMessage("[Shader] can't write to the cache " + ToUtf8(m_Directory.wstring()) + ": " + error.what() + "\n");
        }
    }

    if (!m_HasRemovedOutdated.exchange(true))
    {
        RemoveOutdated();
    }
}

// Same rules as Load, plus the compiler: an entry of another one has another key, so nobody asks for it.
bool ShaderCache::IsUsable(const fs::path& entryPath, const std::vector<uint8_t>& bytes) const
{
    try
    {
        Entry entry = Deserialize(bytes);
        return entry.CompilerIdentity == m_CompilerIdentity && EntryPath(entry.Key) == entryPath &&
               AreUpToDate(entry.Shader.Sources);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception&)
    {
        return false;   // damaged, or an older format
    }
}

// Deleting too much only costs a compile, e.g. when another process replaces an entry at the same time.
void ShaderCache::RemoveOutdated() const
{
    uint32_t numRemoved = 0;

    try
    {
        for (const fs::directory_entry& file : fs::directory_iterator(m_Directory))
        {
            bool isOutdated = false;

            if (IsEntryName(file.path().filename().wstring()))
            {
                // Can't be read: somebody uses it.
                FileContent content;
                isOutdated = ReadFileContent(file.path(), false, content) == 0 && !IsUsable(file.path(), content.Bytes);
            }
            else
            {
                isOutdated = IsAbandonedTempFile(file);
            }

            if (isOutdated && DeleteFileW(file.path().c_str()))
            {
                ++numRemoved;
            }
        }
    }
    catch (const std::system_error&)
    {
        // Files that stay cost disk space only. The next process tries again.
    }

    if (numRemoved > 0)
    {
        LogMessage("[Shader] removed " + std::to_string(numRemoved) + " outdated cache entries\n");
    }
}

fs::path ShaderCache::EntryPath(const ShaderHash& key) const
{
    static const wchar_t kHexDigits[] = L"0123456789abcdef";

    // 128 bits are enough for a unique name; the entry contains the whole key.
    std::wstring name;
    for (size_t i = 0; i < 16; ++i)
    {
        name += kHexDigits[key[i] >> 4];
        name += kHexDigits[key[i] & 0xF];
    }

    return m_Directory / (name + L".bin");
}
