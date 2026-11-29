#include "ShaderCompiler.h"

#include <Framework/Debugging/FatalError.h>
#include <Framework/ShaderCompiler/DxcCompile.h>
#include <Framework/ShaderCompiler/ShaderCache.h>
#include <Framework/ShaderCompiler/ShaderData.h>
#include <Framework/ShaderCompiler/ShaderUtils.h>

#include <d3d12.h>
#include <Framework/3RD_Party/Helpers.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <exception>
#include <future>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <vector>

namespace fs = std::filesystem;

// =====================================================================================
//									   HELPERs 
// =====================================================================================

namespace
{
    // A ShaderDesc whose file was found, and how to compile it.
    struct Request
    {
        ShaderDesc                Desc;
        std::vector<fs::path>     LookupMisses;   // other places the file could have been in
        std::vector<std::wstring> Args;
        ShaderHash                CacheKey;       // what is compiled and how
        ShaderHash                MemoryKey;      // CacheKey + how the file was found
    };

    const wchar_t* ProfileFor(ShaderType type)
    {
        switch (type)
        {
        case ShaderType::Vertex:  return L"vs_6_6";
        case ShaderType::Pixel:   return L"ps_6_6";
        case ShaderType::Compute: return L"cs_6_6";
        }

        throw std::runtime_error("ShaderCompiler: unknown shader type " + std::to_string((int)type) + ".");
    }

    ShaderHash HashStrings(const std::vector<std::wstring>& strings)
    {
        std::wstring all;
        for (const std::wstring& string : strings)
        {
            // Length first, so that {"ab", "c"} and {"a", "bc"} differ.
            all += std::to_wstring(string.size()) + L":" + string;
        }

        return Sha256(all.data(), all.size() * sizeof(wchar_t));
    }

    // One spelling per directory, so that a directory registered twice isn't searched twice.
    fs::path CanonicalDirectory(const fs::path& directory)
    {
        const fs::path canonical = fs::weakly_canonical(directory);
        return canonical.has_filename() ? canonical : canonical.parent_path();   // no '\' at the end
    }

    // Order of the defines doesn't matter to the preprocessor, so it must not matter to the cache.
    std::vector<ShaderDefine> SortedDefines(const ShaderDesc& desc)
    {
        std::vector<ShaderDefine> defines = desc.Defines;
        std::sort(defines.begin(), defines.end(),
                  [](const ShaderDefine& a, const ShaderDefine& b) { return a.Name < b.Name; });

        for (size_t i = 0; i < defines.size(); ++i)
        {
            const std::wstring& name = defines[i].Name;

            // "-D A=B=C" would define A as "B=C", and two names could mean the same define.
            const bool isIdentifier = !name.empty() && std::all_of(name.begin(), name.end(),
                [](wchar_t c) { return c < 128 && (std::iswalnum(c) || c == L'_'); });

            if (!isIdentifier || (i > 0 && name == defines[i - 1].Name))
            {
                throw ShaderCompileError(ToUtf8(desc.File) + ": error: define '" + ToUtf8(name) + "' is " +
                                         (isIdentifier ? "set twice" : "not an identifier"));
            }
        }

        return defines;
    }

    bool IsBytecodeName(const fs::path& file)
    {
        return _wcsicmp(file.extension().c_str(), L".cso") == 0;
    }

    std::string Indented(const std::vector<fs::path>& paths)
    {
        std::string lines;
        for (const fs::path& path : paths)
        {
            lines += "    " + ToUtf8(path.wstring()) + "\n";
        }
        return lines;
    }

    // Blocks until the user decides. ShowErrorBox runs the box on a separate thread and joins it, so the
    // calling thread sleeps meanwhile. A box on the main thread would keep rendering the sample, which is
    // usually half-loaded here.
    bool AskForRetry(const std::string& messages)
    {
        const std::wstring text = L"Retry: compile again.\nCancel: quit the application.\n\n" + ToWide(messages);

        return ShowErrorBox(text, L"Shader compile error", MB_RETRYCANCEL) == IDRETRY;
    }
}

// =====================================================================================
//								  ShaderCompiler::Impl 
// =====================================================================================

// Locking: m_Mutex guards the members below it and is only held for map operations, never during
// file access, a compile, a wait, or a call out of this class. A thread waits for another one in a
// single place (TryCompile joining a compile that runs), where it holds no lock and runs no compile
// others could be waiting for. So there is no cycle to deadlock on.
struct ShaderCompiler::Impl
{
    explicit Impl(const Config& config)
        : RepoRoot(CanonicalDirectory(config.RepoRoot))
        , DebugShaders(config.DebugShaders)
        , CompilerIdentity(GetDxcIdentity())
        , Cache(fs::absolute(config.CacheDirectory), CompilerIdentity)
        , IsInteractive(config.IsInteractive)
    {
    }

    std::vector<fs::path>   SourceDirectories() const;
    std::optional<fs::path> FindSource(const ShaderDesc& desc, ShaderCompileResult& result) const;
    Request                 MakeRequest(const ShaderDesc& desc, const fs::path& source, std::vector<fs::path> lookupMisses) const;

    ShaderCompileResult TryCompile(const ShaderDesc& desc);
    ShaderCompileResult GetOrCompile(const Request& request, const std::shared_ptr<const ShaderData>& memoised);

    static ShaderCompileResult MakeResult(std::shared_ptr<const ShaderData> data);
    static ShaderCompileResult MakeResult(const Request& request, CachedShader shader);

    const fs::path     RepoRoot;
    const bool         DebugShaders;
    const std::wstring CompilerIdentity;

    ShaderCache           Cache;
    std::atomic<bool>     IsInteractive;
    std::atomic<uint32_t> NumCompiled       = 0;
    std::atomic<uint32_t> NumLoadedFromDisk = 0;
    std::atomic<uint32_t> NumReused         = 0;

    struct Slot
    {
        std::shared_ptr<const ShaderData>       Data;      // last successful compile
        std::shared_future<ShaderCompileResult> Running;   // valid while some thread works on this key
    };

    mutable std::mutex         m_Mutex;
    std::vector<fs::path>      m_Directories;
    std::map<ShaderHash, Slot> m_Slots;
};

std::vector<fs::path> ShaderCompiler::Impl::SourceDirectories() const
{
    std::vector<fs::path> directories;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        directories = m_Directories;
    }

    const fs::path frameworkDirectory = RepoRoot / L"Framework" / L"Shaders";
    if (std::find(directories.begin(), directories.end(), frameworkDirectory) == directories.end())
    {
        directories.push_back(frameworkDirectory);
    }

    return directories;
}

// Adds what the answer depends on to result.Sources, and the error to result.Messages.
std::optional<fs::path> ShaderCompiler::Impl::FindSource(const ShaderDesc& desc, ShaderCompileResult& result) const
{
    const fs::path file = desc.File;

    if (IsBytecodeName(file))
    {
        result.Messages = ToUtf8(desc.File) + ": error: compiled bytecode (.cso) can't be loaded; "
                          "name the HLSL file, it is compiled at run time\n";
        return std::nullopt;
    }

    const std::vector<fs::path> directories = file.is_absolute() ? std::vector<fs::path>{ L"" } : SourceDirectories();

    std::vector<fs::path> found;
    for (const fs::path& directory : directories)
    {
        const fs::path path = (directory / file).lexically_normal();

        // "../X.hlsl" can lead to the same file from several directories.
        std::vector<fs::path>& paths = FileExists(path) ? found : result.Sources.MissingPaths;
        if (std::find(paths.begin(), paths.end(), path) == paths.end())
        {
            paths.push_back(path);
        }
    }

    if (found.size() == 1)
    {
        return found.front();
    }

    if (found.empty())
    {
        result.Messages = ToUtf8(desc.File) + ": error: shader not found. Searched for:\n" + Indented(result.Sources.MissingPaths);
        return std::nullopt;
    }

    // More than one file is a failure. Still recorded, so that renaming one makes the stage retry.
    for (const fs::path& path : found)
    {
        FileContent content;
        result.Sources.Files.push_back(ReadFileContent(path, true, content) == 0 ? MakeSourceFile(path, content)
                                                                                : MakeUnreadableSourceFile(path));
    }

    result.Messages = ToUtf8(desc.File) + ": error: ambiguous shader name. Rename one of:\n" + Indented(found);
    return std::nullopt;
}

Request ShaderCompiler::Impl::MakeRequest(const ShaderDesc& desc, const fs::path& source, std::vector<fs::path> lookupMisses) const
{
    Request request;
    request.Desc         = desc;
    request.LookupMisses = std::move(lookupMisses);

    request.Args =
    {
        source.wstring(),
        L"-T",  ProfileFor(desc.Type),
        L"-E",  L"main",
        L"-HV", L"2021",
        L"-I",  RepoRoot.wstring(),
    };

    if (DebugShaders)
    {
        request.Args.insert(request.Args.end(), { L"-Od", L"-Zi", L"-Qembed_debug" });
    }

    for (const ShaderDefine& define : SortedDefines(desc))
    {
        request.Args.insert(request.Args.end(), { L"-D", define.Name + L"=" + define.Value });
    }

    std::vector<std::wstring> keyParts = request.Args;
    keyParts.push_back(CompilerIdentity);
    keyParts.push_back(std::to_wstring(ShaderCache::kFormatVersion));
    request.CacheKey = HashStrings(keyParts);

    // A shader remembers its desc and the places its file was NOT found in. Both can differ for the
    // same compile, e.g. after another AddSourceDirectory, and neither belongs in the disk cache.
    keyParts.push_back(desc.File);
    for (const fs::path& path : request.LookupMisses)
    {
        keyParts.push_back(path.wstring());
    }
    request.MemoryKey = HashStrings(keyParts);

    return request;
}

ShaderCompileResult ShaderCompiler::Impl::MakeResult(std::shared_ptr<const ShaderData> data)
{
    ShaderCompileResult result;
    result.Messages = data->Warnings;
    result.Sources  = data->Sources;
    result.Shader   = Shader(std::move(data));
    return result;
}

// Throws if the DXIL can't be reflected.
ShaderCompileResult ShaderCompiler::Impl::MakeResult(const Request& request, CachedShader shader)
{
    auto data = std::make_shared<ShaderData>();
    data->Desc       = request.Desc;
    data->Reflection = ReflectShader(shader.Dxil.data(), shader.Dxil.size());
    data->Dxil       = std::move(shader.Dxil);
    data->Warnings   = std::move(shader.Warnings);
    data->Sources    = std::move(shader.Sources);
    data->Sources.MissingPaths.insert(data->Sources.MissingPaths.end(), request.LookupMisses.begin(), request.LookupMisses.end());

    return MakeResult(std::move(data));
}

ShaderCompileResult ShaderCompiler::Impl::TryCompile(const ShaderDesc& desc)
{
    ShaderCompileResult lookup;

    const std::optional<fs::path> source = FindSource(desc, lookup);
    if (!source)
    {
        LogMessage(lookup.Messages);
        return lookup;
    }

    const Request request = MakeRequest(desc, *source, lookup.Sources.MissingPaths);

    for (;;)
    {
        std::promise<ShaderCompileResult>       promise;
        std::shared_future<ShaderCompileResult> running;
        std::shared_ptr<const ShaderData>       memoised;
        bool                                    isMine = false;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);

            Slot& slot = m_Slots[request.MemoryKey];
            if (!slot.Running.valid())
            {
                slot.Running = promise.get_future().share();
                memoised     = slot.Data;
                isMine       = true;
            }
            running = slot.Running;
        }

        if (!isMine)
        {
            const ShaderCompileResult& result = running.get();

            // It may have read its files before they were edited, and this call came after.
            if (result.Sources.HaveChanged())
            {
                continue;
            }

            if (result.Shader.IsValid())
            {
                ++NumReused;
            }
            return result;
        }

        ShaderCompileResult result;
        std::exception_ptr  error;
        try
        {
            result = GetOrCompile(request, memoised);
        }
        catch (...)
        {
            error = std::current_exception();   // the waiting threads need it too
        }

        {
            std::lock_guard<std::mutex> lock(m_Mutex);

            Slot& slot = m_Slots[request.MemoryKey];
            slot.Running = {};
            if (result.Shader.IsValid())
            {
                slot.Data = result.Shader.m_Data;
            }
        }

        if (error)
        {
            promise.set_exception(error);
        }
        else
        {
            promise.set_value(std::move(result));
        }

        return running.get();
    }
}

// Never runs twice at the same time for one request.
ShaderCompileResult ShaderCompiler::Impl::GetOrCompile(const Request& request, const std::shared_ptr<const ShaderData>& memoised)
{
    if (memoised && !memoised->Sources.HaveChanged())
    {
        ++NumReused;
        return MakeResult(memoised);
    }

    if (std::optional<CachedShader> cached = Cache.Load(request.CacheKey))
    {
        try
        {
            ShaderCompileResult result = MakeResult(request, std::move(*cached));
            ++NumLoadedFromDisk;
            return result;
        }
        catch (const std::runtime_error&)
        {
            // Not reflectable after all: same as a damaged entry, compile it again.
        }
    }

    const auto startTime = std::chrono::steady_clock::now();

    DxcCompileResult output = CompileWithDxc(request.Args);
    ++NumCompiled;

    if (!output.Dxil.empty())
    {
        try
        {
            CachedShader shader;
            shader.Dxil     = std::move(output.Dxil);
            shader.Warnings = output.Messages;
            shader.Sources  = output.Sources;

            ShaderCompileResult result = MakeResult(request, shader);
            Cache.Store(request.CacheKey, shader);

            const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime);
            LogMessage("[Shader] compiled " + ToUtf8(request.Desc.File) + " (" + std::to_string(time.count()) + " ms)\n" + result.Messages);
            return result;
        }
        catch (const std::runtime_error& error)
        {
            output.Messages += ToUtf8(request.Args[0]) + ": error: " + error.what() + "\n";
        }
    }

    LogMessage(output.Messages);

    ShaderCompileResult result;
    result.Messages = std::move(output.Messages);
    result.Sources  = std::move(output.Sources);
    result.Sources.MissingPaths.insert(result.Sources.MissingPaths.end(), request.LookupMisses.begin(), request.LookupMisses.end());
    return result;
}

// =====================================================================================
//									 ShaderCompiler 
// =====================================================================================

ShaderCompiler& ShaderCompiler::Get()
{
    static ShaderCompiler s_Compiler([]
        {
            const std::wstring exePath  = GetExePath();
            const fs::path     repoRoot = FindSolutionDir(exePath);
            if (repoRoot.empty())
            {
                throw std::runtime_error("ShaderCompiler: no repository root above '" + ToUtf8(exePath) +
                                         "', so there are no shader sources to compile.");
            }

            Config config;
            config.RepoRoot       = repoRoot;
            config.CacheDirectory = repoRoot / L"_Output" / L"ShaderCache";
#ifdef _DEBUG
            config.DebugShaders   = true;
#endif
            return config;
        }());

    return s_Compiler;
}

ShaderCompiler::ShaderCompiler(const Config& config)
    : m_Impl(std::make_unique<Impl>(config))
{
}

ShaderCompiler::~ShaderCompiler() = default;

void ShaderCompiler::AddSourceDirectory(const fs::path& directory)
{
    const fs::path absolute = CanonicalDirectory(m_Impl->RepoRoot / directory);
    if (!fs::is_directory(absolute))
    {
        throw std::runtime_error("ShaderCompiler: shader directory '" + ToUtf8(absolute.wstring()) + "' doesn't exist.");
    }

    std::lock_guard<std::mutex> lock(m_Impl->m_Mutex);

    std::vector<fs::path>& directories = m_Impl->m_Directories;
    if (std::find(directories.begin(), directories.end(), absolute) == directories.end())
    {
        directories.push_back(absolute);
    }
}

void ShaderCompiler::SetInteractive(bool isInteractive)
{
    m_Impl->IsInteractive = isInteractive;
}

Shader ShaderCompiler::Compile(const ShaderDesc& desc)
{
    for (;;)
    {
        const ShaderCompileResult result = TryCompile(desc);
        if (result.Shader.IsValid())
        {
            return result.Shader;
        }

        if (!m_Impl->IsInteractive)
        {
            throw ShaderCompileError(result.Messages);
        }

        if (!AskForRetry(result.Messages))
        {
            // Not an exception: the half-loaded sample would be unwound (and could show more errors)
            // for a user who already decided to leave.
            TerminateProcess(GetCurrentProcess(), 1);
        }
    }
}

ShaderCompileResult ShaderCompiler::TryCompile(const ShaderDesc& desc)
{
    try
    {
        return m_Impl->TryCompile(desc);
    }
    catch (const std::bad_alloc&)
    {
        throw;
    }
    catch (const std::exception& error)
    {
        // Not found in the HLSL, e.g. DXC can't be created or a define is set twice.
        ShaderCompileResult result;
        result.Messages = std::string(error.what()) + "\n";
        LogMessage(result.Messages);
        return result;
    }
}

ShaderCompiler::Statistics ShaderCompiler::GetStatistics() const
{
    Statistics statistics;
    statistics.NumCompiled       = m_Impl->NumCompiled;
    statistics.NumLoadedFromDisk = m_Impl->NumLoadedFromDisk;
    statistics.NumReused         = m_Impl->NumReused;
    return statistics;
}
