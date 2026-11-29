#include "DxcCompile.h"

#include <Framework/ShaderCompiler/ShaderUtils.h>

#include <Framework/3RD_Party/Helpers.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <objidl.h>
#include <dxcapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <new>
#include <optional>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

namespace fs = std::filesystem;

// =====================================================================================
//									   HELPERs 
// =====================================================================================

namespace
{
    void ThrowIfDxcFailed(HRESULT hr, const char* message)
    {
        if (hr == E_OUTOFMEMORY)
        {
            throw std::bad_alloc();
        }

        if (FAILED(hr))
        {
            throw std::runtime_error(message);
        }
    }

    // Reads the sources of ONE compile. Each path is read once, so DXC can't see two versions of a
    // file that is being saved, and what is hashed is what was compiled.
    class SourceReader
    {
    public:
        // Null if the file can't be read.
        const std::string* Read(const fs::path& path)
        {
            auto [entry, isNew] = m_Texts.try_emplace(path.lexically_normal());
            if (isNew)
            {
                entry->second = ReadNew(entry->first);
            }

            return entry->second ? &*entry->second : nullptr;
        }

        const ShaderSources& GetSources() const { return m_Sources; }
        const std::string&   GetErrors()  const { return m_Errors; }

    private:
        std::optional<std::string> ReadNew(const fs::path& path)
        {
            FileContent         content;
            const unsigned long error = ReadFileContent(path, true, content);
            if (error == ERROR_SUCCESS)
            {
                m_Sources.Files.push_back(MakeSourceFile(path, content));
                return DecodeToUtf8(content.Bytes);
            }

            if (FileExists(path))
            {
                // DXC would only say "not found".
                m_Sources.Files.push_back(MakeUnreadableSourceFile(path));
                m_Errors += ToUtf8(path.wstring()) + ": error: can't read the file (Windows error " + std::to_string(error) + ")\n";
            }
            else
            {
                m_Sources.MissingPaths.push_back(path);
            }

            return std::nullopt;
        }

        std::map<fs::path, std::optional<std::string>> m_Texts;   // empty optional = can't be read
        ShaderSources                                  m_Sources;
        std::string                                    m_Errors;
    };

    // For an #include, DXC asks for one full path after the other until one exists: next to the
    // including file, next to each file that led to it (like MSVC; only for "quotes"), then below -I.
    // The paths mix '/' and '\\' and contain "..".
    class IncludeHandler : public IDxcIncludeHandler
    {
    public:
        IncludeHandler(IDxcUtils* utils, SourceReader& reader) : m_Utils(utils), m_Reader(reader) {}

        HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR path, IDxcBlob** blob) override
        {
            *blob = nullptr;

            try
            {
                const std::string* text = m_Reader.Read(path);
                if (!text)
                {
                    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
                }

                ComPtr<IDxcBlobEncoding> textBlob;
                const HRESULT hr = m_Utils->CreateBlob(text->data(), (UINT32)text->size(), DXC_CP_UTF8, &textBlob);
                *blob = textBlob.Detach();
                return hr;
            }
            catch (const std::bad_alloc&)
            {
                return E_OUTOFMEMORY;
            }
            catch (const std::exception&)
            {
                return E_FAIL;
            }
        }

        // Lives on the stack of CompileWithDxc.
        ULONG STDMETHODCALLTYPE AddRef()  override { return 1; }
        ULONG STDMETHODCALLTYPE Release() override { return 1; }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override
        {
            if (iid == __uuidof(IDxcIncludeHandler) || iid == __uuidof(IUnknown))
            {
                *object = this;
                return S_OK;
            }

            *object = nullptr;
            return E_NOINTERFACE;
        }

    private:
        IDxcUtils*    m_Utils;
        SourceReader& m_Reader;
    };

    // Removes ":<number>" from the end of 'text'.
    bool TakeNumber(std::string& text, std::string& number)
    {
        const size_t colon = text.rfind(':');
        if (colon == std::string::npos || colon + 1 == text.size())
        {
            return false;
        }

        number = text.substr(colon + 1);
        if (!std::all_of(number.begin(), number.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        {
            return false;
        }

        text.resize(colon);
        return true;
    }

    std::string NormalizedPath(const std::string& utf8Path)
    {
        return ToUtf8(fs::path(ToWide(utf8Path)).lexically_normal().wstring());
    }

    // "C:\x.hlsl:12:5: error: text" -> "C:\x.hlsl(12,5): error: text", which Visual Studio can open.
    // Messages of the validator have no location; they get the name of the shader.
    std::string ToClickableLine(const std::string& line, const std::string& shaderPath)
    {
        static const std::string kIncludedFrom = "In file included from ";
        static const char* const kCategories[] = { "fatal error: ", "error: ", "warning: ", "note: ", "remark: " };

        std::string lineNumber;
        std::string column;

        if (line.compare(0, kIncludedFrom.size(), kIncludedFrom) == 0 && line.back() == ':')
        {
            std::string location = line.substr(kIncludedFrom.size(), line.size() - kIncludedFrom.size() - 1);
            if (TakeNumber(location, lineNumber))
            {
                return NormalizedPath(location) + "(" + lineNumber + "): note: included from here";
            }
        }

        for (const std::string category : kCategories)
        {
            if (line.compare(0, category.size(), category) == 0)
            {
                return shaderPath + ": " + line;
            }

            const size_t locationEnd = line.find(": " + category);
            if (locationEnd != std::string::npos)
            {
                std::string location = line.substr(0, locationEnd);
                if (TakeNumber(location, column) && TakeNumber(location, lineNumber))
                {
                    return NormalizedPath(location) + "(" + lineNumber + "," + column + ")" + line.substr(locationEnd);
                }
            }
        }

        return line;   // source line or caret line
    }

    std::string ToClickable(const std::string& messages, const std::string& shaderPath)
    {
        std::string result;

        for (size_t begin = 0; begin < messages.size();)
        {
            const size_t end  = (std::min)(messages.find('\n', begin), messages.size());
            std::string  line = messages.substr(begin, end - begin);
            begin = end + 1;

            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }

            if (!line.empty())
            {
                result += ToClickableLine(line, shaderPath) + "\n";
            }
        }

        return result;
    }

    // Empty if there is no dxil.dll. Looks where DXC looks.
    std::wstring FindDxilDll()
    {
        std::wstring path;

        if (HMODULE module = LoadLibraryW(L"dxil.dll"))
        {
            wchar_t buffer[MAX_PATH] = {};
            GetModuleFileNameW(module, buffer, MAX_PATH);
            path = buffer;
            FreeLibrary(module);
        }

        return path;
    }

    // dxil.dll signs by writing the container's digest. D3D12 rejects a shader without one.
    bool IsSigned(const std::vector<uint8_t>& dxil)
    {
        const size_t kDigestOffset = 4;
        const size_t kDigestSize   = 16;

        return dxil.size() >= kDigestOffset + kDigestSize &&
               std::any_of(dxil.begin() + kDigestOffset, dxil.begin() + kDigestOffset + kDigestSize,
                           [](uint8_t byte) { return byte != 0; });
    }

    std::string UnsignedMessage()
    {
        const std::wstring dxilDll = FindDxilDll();

        return "error: DXC produced unsigned bytecode, which D3D12 rejects. " +
               (dxilDll.empty() ? std::string("dxil.dll was not found; it must be next to the .exe, with the dxcompiler.dll of the same version.")
                                : "'" + ToUtf8(dxilDll) + "' was loaded but didn't sign it; use the dxil.dll that came with dxcompiler.dll.") + "\n";
    }
}

// =====================================================================================
//									CompileWithDxc 
// =====================================================================================

DxcCompileResult CompileWithDxc(const std::vector<std::wstring>& args)
{
    const std::string shaderPath = ToUtf8(args[0]);

    DxcCompileResult result;
    SourceReader     reader;

    const std::string* source = reader.Read(args[0]);
    if (!source)
    {
        result.Sources  = reader.GetSources();
        result.Messages = !reader.GetErrors().empty() ? reader.GetErrors() : shaderPath + ": error: the file no longer exists\n";
        return result;
    }

    // DXC objects aren't thread safe. Creating them takes microseconds, so there is no pool.
    ComPtr<IDxcUtils> utils;
    ThrowIfDxcFailed(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&utils)), "ShaderCompiler: can't create IDxcUtils.");

    IncludeHandler includeHandler(utils.Get(), reader);   // destroyed after everything that may hold it

    ComPtr<IDxcCompiler3> compiler;
    ThrowIfDxcFailed(DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)), "ShaderCompiler: can't create IDxcCompiler3.");

    std::vector<LPCWSTR> argPointers;
    for (const std::wstring& arg : args)
    {
        argPointers.push_back(arg.c_str());
    }

    const DxcBuffer sourceBuffer = { source->data(), source->size(), DXC_CP_UTF8 };

    ComPtr<IDxcResult> output;
    ThrowIfDxcFailed(compiler->Compile(&sourceBuffer, argPointers.data(), (UINT32)argPointers.size(), &includeHandler,
                                       IID_PPV_ARGS(&output)), "ShaderCompiler: IDxcCompiler3::Compile failed.");

    ComPtr<IDxcBlobUtf8> messages;
    output->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&messages), nullptr);
    if (messages)
    {
        result.Messages = ToClickable(std::string(messages->GetStringPointer(), messages->GetStringLength()), shaderPath);
    }

    result.Messages += reader.GetErrors();
    result.Sources   = reader.GetSources();

    HRESULT status = E_FAIL;
    ThrowIfDxcFailed(output->GetStatus(&status), "ShaderCompiler: IDxcResult::GetStatus failed.");
    if (status == E_OUTOFMEMORY)
    {
        throw std::bad_alloc();
    }

    // An unreadable include is an error even if DXC found a file of that name further down the search.
    ComPtr<IDxcBlob> dxil;
    if (SUCCEEDED(status) && reader.GetErrors().empty())
    {
        output->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&dxil), nullptr);
    }

    if (dxil && dxil->GetBufferSize() > 0)
    {
        const uint8_t* bytes = (const uint8_t*)dxil->GetBufferPointer();
        result.Dxil.assign(bytes, bytes + dxil->GetBufferSize());

        if (!IsSigned(result.Dxil))
        {
            result.Dxil.clear();
            result.Messages += shaderPath + ": " + UnsignedMessage();
        }
    }
    else if (result.Messages.empty())
    {
        result.Messages = shaderPath + ": error: DXC failed without a message\n";
    }

    return result;
}

std::wstring GetDxcIdentity()
{
    ComPtr<IDxcVersionInfo> version;
    ThrowIfDxcFailed(DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&version)), "ShaderCompiler: can't create IDxcCompiler3.");

    UINT32 major = 0;
    UINT32 minor = 0;
    ThrowIfDxcFailed(version->GetVersion(&major, &minor), "ShaderCompiler: can't get the DXC version.");

    std::wstring identity = L"DXC " + std::to_wstring(major) + L"." + std::to_wstring(minor);

    ComPtr<IDxcVersionInfo2> versionInfo2;
    if (SUCCEEDED(version.As(&versionInfo2)))
    {
        UINT32 numCommits = 0;
        char*  commitHash = nullptr;
        if (SUCCEEDED(versionInfo2->GetCommitInfo(&numCommits, &commitHash)))
        {
            identity += L" " + std::to_wstring(numCommits) + L" " + ToWide(commitHash);
            CoTaskMemFree(commitHash);
        }
    }

    // The validator in dxil.dll decides whether the result is accepted and signed.
    const fs::path dxilDll = FindDxilDll();
    identity += L", dxil.dll ";

    if (!dxilDll.empty())
    {
        std::error_code error;
        identity += std::to_wstring(fs::file_size(dxilDll, error)) + L" " +
                    std::to_wstring(fs::last_write_time(dxilDll, error).time_since_epoch().count());
    }

    return identity;
}
