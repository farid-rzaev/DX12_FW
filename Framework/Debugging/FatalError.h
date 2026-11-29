#pragma once

#include <Framework/3RD_Party/Defines.h>

#include <string>

// Call once at startup, on the main thread. After that, an exception that nothing catches reports its
// message before the process ends, instead of vanishing:
//   - in the Visual Studio Output window and on stderr, as "[Fatal] <message>";
//   - in a message box with the same text.
// Without this, a Release build just disappears without a word.
//
// Capture mode (see FrameCapture.h): nobody could close a box, so there is none, and the C runtime's own
// error dialogs (abort(), failed asserts) go to stderr as well.
//
// Exit code: 3 in capture mode, otherwise 1.
//
// Limit: only the thread that called this is covered, because std::set_terminate works per thread in
// MSVC. An uncaught exception on another thread is not reported.
DX12_FW_API void InstallFatalErrorHandler();

// MessageBox for errors. Safe to call from the main thread at any time. Blocks until the user clicks,
// and returns the ID of the button they pressed.
int ShowErrorBox(std::wstring text, const wchar_t* title, unsigned int type);
