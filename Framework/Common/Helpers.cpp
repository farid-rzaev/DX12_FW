#include "Helpers.h"

#include <shellapi.h> // CommandLineToArgvW

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>

std::string ToUtf8(const std::wstring& text)
{
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);

    std::string utf8(length, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), utf8.data(), length, nullptr, nullptr);
    return utf8;
}

std::wstring ToWide(const std::string& utf8)
{
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);

    std::wstring wide(length, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), wide.data(), length);
    return wide;
}

std::string ToLowerAscii(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return text;
}

void LogMessage(const std::string& text)
{
    OutputDebugStringA(text.c_str());
    fputs(text.c_str(), stderr);
}

std::vector<std::wstring> GetCommandLineArguments()
{
    int     argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
    {
        return {};
    }

    // [0] is the path of the exe.
    std::vector<std::wstring> arguments;
    for (int i = 1; i < argc; ++i)
    {
        arguments.push_back(argv[i]);
    }

    LocalFree(argv);
    return arguments;
}

bool HasCommandLineOption(const std::wstring& option)
{
    const std::vector<std::wstring> arguments = GetCommandLineArguments();
    return std::find(arguments.begin(), arguments.end(), option) != arguments.end();
}

std::wstring GetExePath()
{
    WCHAR path[MAX_PATH];
    HMODULE hModule = GetModuleHandleW(NULL);
    if (GetModuleFileNameW(hModule, path, MAX_PATH) > 0)
    {
        std::wstring wstr = std::wstring(path);
        size_t pos = wstr.rfind('\\');
        if (pos != std::string::npos) {
            auto str = wstr.substr(0, pos + 1);
            return str;
        }
    }
    return std::wstring(L"");
}

std::wstring FindSolutionDir(const std::wstring& startDir, const std::wstring& key1, const std::wstring& key2)
{
    std::filesystem::path current = startDir;

    while (!current.empty())
    {
        if (std::filesystem::exists(current / key1) || std::filesystem::exists(current / key2))
        {
            return current.wstring();
        }

        // The root is its own parent.
        const std::filesystem::path parent = current.parent_path();
        if (parent == current)
        {
            break;
        }
        current = parent;
    }

    return {};
}

void SetWorkingDirToSolutionDir(const std::wstring& startDir)
{
    if (!startDir.empty())
    {
        const std::wstring solutionRoot = FindSolutionDir(startDir);
        ThrowIfFailed(!solutionRoot.empty(), "Failed to find a root directory for assets.");

        std::filesystem::current_path(solutionRoot);
    }
}
