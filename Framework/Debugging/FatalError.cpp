#include "FatalError.h"

#include <Framework/Debugging/FrameCapture.h>

#include <Framework/3RD_Party/Helpers.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <crtdbg.h>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <thread>

namespace
{
    std::string DescribeCurrentException()
    {
        std::string text;
        if (const std::exception_ptr exception = std::current_exception())
        {
            try
            {
                std::rethrow_exception(exception);
            }
            catch (const std::exception& error)
            {
                text = error.what();
            }
            catch (...)
            {
            }
        }

        // ThrowIfFailed(hr) without a message throws an empty text.
        return text.empty() ? "Unhandled error without a description. Run under a debugger to see where." : text;
    }

    // Terminate handler: the C++ runtime calls it when nobody catches an exception.
    // [[noreturn]]: it must not return to the runtime, so it ends the process.
    [[noreturn]] void OnTerminate()
    {
        const bool        isCapture = FrameCapture::Get().IsActive();
        const std::string text      = DescribeCurrentException();
        LogMessage("[Fatal] " + text + "\n");
        fflush(stderr);

        if (!isCapture)
        {
            ShowErrorBox(ToWide(text), L"Fatal error", MB_OK);
        }

        // Not exit(): the application is half-way through something, destructors could fail again.
        TerminateProcess(GetCurrentProcess(), isCapture ? 3 : 1);
        std::abort();   // unreachable
    }
}

void InstallFatalErrorHandler()
{
    if (FrameCapture::Get().IsActive())
    {
        _set_error_mode(_OUT_TO_STDERR);   // abort, assert
        for (int type : { _CRT_WARN, _CRT_ERROR, _CRT_ASSERT })   // debug CRT, e.g. iterator checks
        {
            _CrtSetReportMode(type, _CRTDBG_MODE_DEBUG | _CRTDBG_MODE_FILE);
            _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
        }
    }

    std::set_terminate(OnTerminate);
}

int ShowErrorBox(std::wstring text, const wchar_t* title, unsigned int type)
{
    const size_t kMaxLength = 3000;
    if (text.size() > kMaxLength)
    {
        text.resize(kMaxLength);
        text += L"\n...";
    }

    // Why a separate thread: MessageBoxW doesn't put its thread to sleep. Until the user clicks, it runs a
    // message loop for all the windows of that thread. On the main thread that includes the sample's
    // window: WM_PAINT -> Game::WndProc -> OnUpdate/OnRender, for a sample that is still loading or that
    // just failed. The new thread owns no other window, so its loop only sees the box.
    int answer = 0;
    std::thread box([&]
        {
            answer = MessageBoxW(nullptr, text.c_str(), title, type | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
        });

    // Puts the calling thread to sleep until the box is closed: no messages, no rendering. Also keeps the
    // locals captured by reference alive.
    box.join();

    return answer;
}
