// Compiles every shader of the repo, without a device. For a check after a change of a shared
// include or of the compiler, and for build machines.

#include <Framework/ShaderCompiler/ShaderCompiler.h>

#include <d3d12.h>
#include <Framework/3RD_Party/Helpers.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    struct Options
    {
#ifdef _DEBUG
        bool DebugShaders = true;
#else
        bool DebugShaders = false;
#endif
        bool UseCache     = true;
    };

    std::optional<Options> ParseOptions(int argc, wchar_t** argv)
    {
        Options options;

        for (int i = 1; i < argc; ++i)
        {
            const std::wstring arg = argv[i];

            if      (arg == L"--debug")    options.DebugShaders = true;
            else if (arg == L"--release")  options.DebugShaders = false;
            else if (arg == L"--no-cache") options.UseCache     = false;
            else return std::nullopt;
        }

        return options;
    }

    // The profile is not part of the file, so it has to follow from the name.
    std::optional<ShaderType> TypeFromName(const fs::path& file)
    {
        const std::wstring stem = file.stem().wstring();

        const auto endsWith = [&](const std::wstring& suffix)
            {
                return stem.size() >= suffix.size() && stem.compare(stem.size() - suffix.size(), suffix.size(), suffix) == 0;
            };

        if (endsWith(L"_VS") || stem == L"VertexShader") return ShaderType::Vertex;
        if (endsWith(L"_PS") || stem == L"PixelShader")  return ShaderType::Pixel;
        if (endsWith(L"_CS"))                            return ShaderType::Compute;

        return std::nullopt;
    }

    void AddShaders(const fs::path& directory, std::vector<fs::path>& files)
    {
        if (!fs::is_directory(directory))
        {
            return;
        }

        for (const fs::directory_entry& entry : fs::recursive_directory_iterator(directory))
        {
            if (entry.is_regular_file() && entry.path().extension() == L".hlsl")
            {
                files.push_back(entry.path().lexically_normal());
            }
        }
    }

    std::vector<fs::path> FindShaders(const fs::path& repoRoot)
    {
        std::vector<fs::path> files;

        AddShaders(repoRoot / L"Framework" / L"Shaders", files);
        for (const fs::directory_entry& sample : fs::directory_iterator(repoRoot / L"Samples" / L"Full_Framework"))
        {
            AddShaders(sample.path() / L"Shaders", files);
        }

        std::sort(files.begin(), files.end());
        return files;
    }

    struct CheckResult
    {
        bool        IsOk = false;
        std::string Messages;
    };

    CheckResult Check(ShaderCompiler& compiler, const fs::path& file)
    {
        const std::optional<ShaderType> type = TypeFromName(file);
        if (!type)
        {
            const std::u8string name = file.u8string();
            return { false, std::string(name.begin(), name.end()) + ": error: can't tell the shader type, the name must end with _VS, _PS or _CS\n" };
        }

        const ShaderCompileResult result = compiler.TryCompile({ file.wstring(), *type });
        return { result.Shader.IsValid(), result.Messages };
    }

    // Returns the number of failures.
    int CheckAll(ShaderCompiler& compiler, const std::vector<fs::path>& files)
    {
        const auto startTime = std::chrono::steady_clock::now();

        std::vector<CheckResult> results(files.size());
        std::atomic<size_t>      nextFile = 0;

        const auto work = [&]
            {
                for (size_t i = nextFile++; i < files.size(); i = nextFile++)
                {
                    results[i] = Check(compiler, files[i]);
                }
            };

        std::vector<std::thread> threads;
        for (unsigned int i = 1; i < std::thread::hardware_concurrency(); ++i)
        {
            threads.emplace_back(work);
        }
        work();
        for (std::thread& thread : threads)
        {
            thread.join();
        }

        // Printed here and not while compiling: in the same order every time, whole files together.
        int numFailed = 0;
        for (const CheckResult& result : results)
        {
            numFailed += result.IsOk ? 0 : 1;
            fputs(result.Messages.c_str(), stdout);
        }

        const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime);
        const ShaderCompiler::Statistics statistics = compiler.GetStatistics();

        printf("ShaderCheck: %zu shaders, %d failed, %u compiled, %u from cache, %lld ms\n", files.size(), numFailed,
               statistics.NumCompiled, statistics.NumLoadedFromDisk, (long long)time.count());

        return numFailed;
    }
}

int wmain(int argc, wchar_t** argv)
{
    const std::optional<Options> options = ParseOptions(argc, argv);
    if (!options)
    {
        puts("Usage: ShaderCheck [--debug | --release] [--no-cache]");
        return 1;
    }

    SetConsoleOutputCP(CP_UTF8);

    // The compiler logs to stderr as it goes; the same messages are printed below.
    FILE* ignored = nullptr;
    freopen_s(&ignored, "NUL", "w", stderr);

    const fs::path tempCache = fs::temp_directory_path() / (L"ShaderCheck_" + std::to_wstring(GetCurrentProcessId()));
    int            exitCode  = 1;

    try
    {
        ShaderCompiler::Config config;
        config.RepoRoot       = FindSolutionDir(GetExePath());
        config.CacheDirectory = options->UseCache ? config.RepoRoot / L"_Output" / L"ShaderCache" : tempCache;
        config.DebugShaders   = options->DebugShaders;

        if (config.RepoRoot.empty())
        {
            throw std::runtime_error("no repository root above the .exe");
        }

        const std::vector<fs::path> files = FindShaders(config.RepoRoot);
        if (files.empty())
        {
            throw std::runtime_error("no shaders found");
        }

        ShaderCompiler compiler(config);
        exitCode = CheckAll(compiler, files) == 0 ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        printf("ShaderCheck: error: %s\n", error.what());
    }

    std::error_code ignoredError;
    fs::remove_all(tempCache, ignoredError);
    return exitCode;
}
