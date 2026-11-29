#pragma once

#include <Framework/3RD_Party/Defines.h>

// Minimize the num of headers from Windows.h
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h> // For HRESULT
#include <exception> // For std::exception

#include <cmath>   // std::abs
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// From DXSampleHelper.h 
// Source: https://github.com/Microsoft/DirectX-Graphics-Samples
inline void ThrowIfFailed(HRESULT hr, char const* const message = "")
{
	if (FAILED(hr))
	{
		throw std::exception(message);
	}
}

inline void ThrowIfFailed(bool success, char const* const message = "")
{
	if (!success)
	{
		throw std::exception(message);
	}
}

DX12_FW_API std::string  ToUtf8(const std::wstring& text);
DX12_FW_API std::wstring ToWide(const std::string& utf8);   // invalid bytes become U+FFFD

// Only A-Z become a-z: for ASCII names (HLSL semantics, sampler names), not for paths or other UTF-8 text.
DX12_FW_API std::string  ToLowerAscii(std::string text);

// To the Output window and stderr. 'text' ends with a new line.
DX12_FW_API void LogMessage(const std::string& text);

// Without the path of the exe.
DX12_FW_API std::vector<std::wstring> GetCommandLineArguments();
DX12_FW_API bool HasCommandLineOption(const std::wstring& option);   // e.g. L"--stable-clocks"

// Folder of the running exe, with a trailing backslash.
DX12_FW_API std::wstring GetExePath();

// First folder at or above 'startDir' that contains 'key1' or 'key2'. Empty if there is none.
DX12_FW_API std::wstring FindSolutionDir(const std::wstring& startDir, const std::wstring& key1 = L".git", const std::wstring& key2 = L"DX12_FW_SLN.sln");

// Makes the repository root the working directory (assets are loaded relative to it). Throws if there is none.
DX12_FW_API void SetWorkingDirToSolutionDir(const std::wstring& startDir);

namespace Math
{
    constexpr float PI = 3.1415926535897932384626433832795f;
    constexpr float _2PI = 2.0f * PI;
    // Convert radians to degrees.
    constexpr float Degrees(const float radians)
    {
        return radians * (180.0f / PI);
    }

    // Convert degrees to radians.
    constexpr float Radians(const float degrees)
    {
        return degrees * (PI / 180.0f);
    }

    template<typename T>
    inline T Deadzone(T val, T deadzone)
    {
        if (std::abs(val) < deadzone)
        {
            return T(0);
        }

        return val;
    }

    // Normalize a value in the range [min - max]
    template<typename T, typename U>
    inline T NormalizeRange(U x, U min, U max)
    {
        return T(x - min) / T(max - min);
    }

    // Shift and bias a value into another range.
    template<typename T, typename U>
    inline T ShiftBias(U x, U shift, U bias)
    {
        return T(x * bias) + T(shift);
    }

    /***************************************************************************
    * These functions were taken from the MiniEngine.
    * Source code available here:
    * https://github.com/Microsoft/DirectX-Graphics-Samples/blob/master/MiniEngine/Core/Math/Common.h
    * Retrieved: January 13, 2016
    **************************************************************************/
    template <typename T>
    inline T AlignUpWithMask(T value, size_t mask)
    {
        return (T)(((size_t)value + mask) & ~mask);
    }

    template <typename T>
    inline T AlignDownWithMask(T value, size_t mask)
    {
        return (T)((size_t)value & ~mask);
    }

    template <typename T>
    inline T AlignUp(T value, size_t alignment)
    {
        return AlignUpWithMask(value, alignment - 1);
    }

    template <typename T>
    inline T AlignDown(T value, size_t alignment)
    {
        return AlignDownWithMask(value, alignment - 1);
    }

    template <typename T>
    inline bool IsAligned(T value, size_t alignment)
    {
        return 0 == ((size_t)value & (alignment - 1));
    }

    template <typename T>
    inline T DivideByMultiple(T value, size_t alignment)
    {
        return (T)((value + alignment - 1) / alignment);
    }
    /***************************************************************************/

    /**
    * Round up to the next highest power of 2.
    * @source: http://graphics.stanford.edu/~seander/bithacks.html#RoundUpPowerOf2
    * @retrieved: January 16, 2016
    */
    inline uint32_t NextHighestPow2(uint32_t v)
    {
        v--;
        v |= v >> 1;
        v |= v >> 2;
        v |= v >> 4;
        v |= v >> 8;
        v |= v >> 16;
        v++;

        return v;
    }

    /**
    * Round up to the next highest power of 2.
    * @source: http://graphics.stanford.edu/~seander/bithacks.html#RoundUpPowerOf2
    * @retrieved: January 16, 2016
    */
    inline uint64_t NextHighestPow2(uint64_t v)
    {
        v--;
        v |= v >> 1;
        v |= v >> 2;
        v |= v >> 4;
        v |= v >> 8;
        v |= v >> 16;
        v |= v >> 32;
        v++;

        return v;
    }
}

#define STR1(x) #x
#define STR(x) STR1(x)
#define WSTR1(x) L##x
#define WSTR(x) WSTR1(x)
#define NAME_D3D12_OBJECT(x) x->SetName( WSTR(__FILE__ "(" STR(__LINE__) "): " L#x) )