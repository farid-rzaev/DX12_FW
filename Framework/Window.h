#pragma once

#include <Framework/Common/Defines.h>

// Minimize the num of
// headers from Windows.h
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

// The min/max macros conflict 
// with like-named member functions.
// Only use std::min and std::max 
// defined in <algorithm>.
#if defined(min)
#undef min
#endif

#if defined(max)
#undef max
#endif

// To define a func called CreateWindow,
// the Windows macro needs to be undefined.
#if defined(CreateWindow)
#undef CreateWindow
#endif

// Window class name. Used for registering / creating the window.
constexpr wchar_t WINDOW_CLASS_NAME[] = L"DX12RenderWindowClass";


// The OS window: Win32 only (class, HWND, borderless fullscreen). No D3D12 or DXGI: the swap chain is SwapChain.
// Owned by Application, which destroys the swap chain first. Main thread only.
class DX12_FW_API Window 
{
public:
	// Creates the window, hidden, with a client area of clientWidth x clientHeight.
	// wndProc gets the window's messages, and userPtr is stored in GWLP_USERDATA for it, from Show() on.
	Window(HINSTANCE hInst, const wchar_t* windowTitle, UINT32 clientWidth, UINT32 clientHeight, WNDPROC wndProc, void* userPtr);
	~Window();

	// Shows the window, then hands its messages to wndProc (see Show in Window.cpp for why in this order).
	void Show();

public:   // SET / GET
	bool IsFullscreen() const			{ return g_Fullscreen; }
	void ToggleFullscreen()				{ SetFullscreen(!g_Fullscreen); }
	void SetFullscreen(bool fullscreen);

	HWND GetWindowHandle() const		{ return g_hWnd; }

protected: // HELPERS
	void RegisterWindowClass(HINSTANCE hInst);
	HWND CreateWindow(HINSTANCE hInst, const wchar_t* windowTitle, UINT32 clientWidth, UINT32 clientHeight);

private:
	// Windows should not be copied.
	Window(const Window& Window)			= delete;
	Window& operator=(const Window& Window) = delete;

private:
	// Window handle
	HWND    g_hWnd = nullptr;

	// Can be toggled with the Alt+Enter or F11 (the samples call ToggleFullscreen; DXGI's own Alt+Enter, which would
	// switch to exclusive fullscreen, is disabled in the SwapChain constructor).
	bool g_Fullscreen = false;
	// Window rectangle (used to toggle fullscreen state).
	RECT g_WindowRect;

	WNDPROC m_WndProc;
	void*   m_UserPtr;
};
