#include "Window.h"

#include <algorithm> // std::min and std::max.


// =====================================================================================
//										INIT 
// =====================================================================================


Window::Window(HINSTANCE hInst, const wchar_t* windowTitle, UINT32 clientWidth, UINT32 clientHeight, WNDPROC wndProc, void* userPtr)
	: m_WndProc(wndProc)
	, m_UserPtr(userPtr)
{
	RegisterWindowClass(hInst);
	CreateWindow(hInst, windowTitle, clientWidth, clientHeight);
}


Window::~Window() 
{
	if (g_hWnd)
	{
		DestroyWindow(g_hWnd);
		g_hWnd = nullptr;
	}
}


void Window::Show()
{
	::ShowWindow(g_hWnd, SW_SHOW);

	// Only now do the messages go to wndProc. ShowWindow sends WM_SIZE synchronously, and the sample's OnResize must not
	// run before its LoadContent (Game::Run, later). The first WM_PAINT is posted instead, so it is handled by the
	// message loop, after LoadContent.
	SetWindowLongPtr(g_hWnd, GWLP_USERDATA, (LONG_PTR)m_UserPtr);	// WndProc is static: this is how it finds its object
	SetWindowLongPtr(g_hWnd, GWLP_WNDPROC, (LONG_PTR)m_WndProc);
}


// =====================================================================================
//										HELPERS 
// =====================================================================================


// Before creating an instance of an OS window, the window class corresponding to that window must be registered.
// The window class will be automatically unregistered when the application terminates.
void Window::RegisterWindowClass(HINSTANCE hInst)
{
	// Register a window class for creating our render window with.
	WNDCLASSEXW windowClass = {};

	windowClass.cbSize	= sizeof(WNDCLASSEX);
	windowClass.style	= CS_HREDRAW | CS_VREDRAW;
	// Default until Show() installs the caller's WndProc.
	windowClass.lpfnWndProc = DefWindowProc;
	windowClass.cbClsExtra	= 0;
	windowClass.cbWndExtra	= 0;
	// hInstance - A handle to the instance that contains the window procedure for the class.
	// This module instance handle is passed to the WinMain function.
	windowClass.hInstance	= hInst;
	windowClass.hCursor		= ::LoadCursor(nullptr, IDC_ARROW);
	windowClass.hIcon		= ::LoadIcon(hInst, nullptr);
	// This member can be a handle to the brush to be used for painting the background, 
	//		or it can be a color value (COLOR_WINDOW, COLOR_BACKGROUND, ...).
	// A color value must be one of the standard system colors (the value 1 must be added to the chosen color)
	// If a color value is given, you must convert it to (HBRUSH)
	windowClass.hbrBackground	= (HBRUSH)(COLOR_WINDOW + 1);
	windowClass.lpszMenuName	= nullptr;
	windowClass.lpszClassName	= WINDOW_CLASS_NAME;
	windowClass.hIconSm			= ::LoadIcon(hInst, NULL);

	if (!RegisterClassExW(&windowClass))
	{
		MessageBoxA(NULL, "Unable to register the window class.", "Error", MB_OK | MB_ICONERROR);
	}
}


HWND Window::CreateWindow(HINSTANCE hInst, const wchar_t* windowTitle, UINT32 clientWidth, UINT32 clientHeight)
{
	// The GetSystemMetrics() - retrieves specific system metric information. 
	// the SM_CXSCREEN and SM_CYSCREEN system metric are used to retrieve 
	// the width and height in pixels of the primary display monitor.
	int screenWidth = ::GetSystemMetrics(SM_CXSCREEN);
	int screenHeight = ::GetSystemMetrics(SM_CYSCREEN);

	// To calculate the required size of the window rectangle, 
	//		based on the desired client-rectangle size, the AdjustWindowRect function is used.
	// The WS_OVERLAPPEDWINDOW window style describes a window that can be 
	//		minimized, and maximized, and has a thick window frame.
	RECT windowRect = { 0, 0, static_cast<LONG>(clientWidth), static_cast<LONG>(clientHeight) };
	::AdjustWindowRect(&windowRect, WS_OVERLAPPEDWINDOW, FALSE);

	int windowWidth = windowRect.right - windowRect.left;
	int windowHeight = windowRect.bottom - windowRect.top;

	// Center the window within the screen. Clamp to 0, 0 for the top-left corner.
	int windowX = std::max<int>(0, (screenWidth - windowWidth) / 2);
	int windowY = std::max<int>(0, (screenHeight - windowHeight) / 2);

	g_hWnd = ::CreateWindowExW(
		NULL,
		WINDOW_CLASS_NAME,
		windowTitle,
		WS_OVERLAPPEDWINDOW,
		windowX,
		windowY,
		windowWidth,
		windowHeight,
		NULL,
		NULL,
		hInst,
		nullptr
	);

	if (!g_hWnd)
	{
		MessageBoxA(NULL, "Failed to create window.", "Error", MB_OK | MB_ICONERROR);
		return nullptr;
	}

	// Query Window rectangle for toggling the full screen state of the window.
	::GetWindowRect(g_hWnd, &g_WindowRect);

	return g_hWnd;
}


// =====================================================================================
//								 SET / GET
// =====================================================================================


// Since the swap chain's swap effect is using a flip effect, it is NOT necessary 
//		for the window to obtain exclusive ownership of the screen in order to achieve 
//		maximum frame rates.
// Switching the back buffer to a full screen exclusive mode using the  
//		IDXGISwapChain::SetFullscreenState method can be cumbersome and has the following 
//		drawbacks:
//			- A DXGI_SWAP_CHAIN_FULLSCREEN_DESC structure is required when creating 
//			  the swap chain to switch to a full screen state.
//			- The resolution and refresh rate must match one of the supported modes 
//			  of the monitor.Providing incorrect resolution or refresh rate settings 
//			  may cause the screen to go black for the end user.
//			- Switching to full screen exclusive mode might cause any other monitors 
//			  in a multi - monitor setup to turn black.
//			- The mouse cursor is locked to the full screen display.
//			- Switching to a full screen state will fail if the GPU that is rendering 
//			  is is not directly connected to the display device.This is common  
//			  in multi - GPU configurations(for example laptops with an integrated 
//			  Intel graphics chip and a dedicated GPU).
// To address these issues with full screen exclusive mode, the window will be maximized
//		using a full screen borderless window (FSBW) 
// When using a full screen borderless window the window style is changed so that the window 
//		has no decorations (caption, minimize, maximize, close buttons, and frame). The window 
//		is then resized to the full screen dimensions of the nearest display. When using a 
//		multi-monitor setup, it is possible that the end user wants the game window to be on 
//		a different display other than the primary display. To facilitate this functionality, 
//		the window should be made full screen on the display that the application window is 
//		overlapping with the most. The nearest monitor relative to the application window can 
//		be queried using the MonitorFromWindow() function. This function returns a handle to 
//		a monitor which can be used to query the monitor info using the GetMonitorInfo() function.
// The SetFullscreen function is used to switch the window to a full screen borderless window.
void Window::SetFullscreen(bool fullscreen)
{
	if (g_Fullscreen != fullscreen)
	{
		g_Fullscreen = fullscreen;

		if (g_Fullscreen) // Switching to fullscreen.
		{
			// Store the current window dimensions so they can be restored 
			// when switching out of fullscreen state.
			::GetWindowRect(g_hWnd, &g_WindowRect);

			// Set the window style to a borderless window so the client area fills
			// the entire screen.
			UINT windowStyle = WS_OVERLAPPEDWINDOW & ~(WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);

			::SetWindowLongW(g_hWnd, GWL_STYLE, windowStyle);

			// Query the name of the nearest display device for the window.
			// This is required to set the fullscreen dimensions of the window
			// when using a multi-monitor setup.
			HMONITOR hMonitor = ::MonitorFromWindow(g_hWnd, MONITOR_DEFAULTTONEAREST);
			MONITORINFOEX monitorInfo = {};
			monitorInfo.cbSize = sizeof(MONITORINFOEX);
			::GetMonitorInfo(hMonitor, &monitorInfo);

			// The structure returned from the GetMonitorInfo() function contains a rectangle 
			//		structure that describes the full screen rectangle for the monitor.
			// The SetWindowPos function is used to change the position, size and 
			//		z-order (make sure it is above all other visible windows) of the window. 
			// HWND_TOP - Places the window at the top of the Z order.
			::SetWindowPos(g_hWnd, HWND_TOP,
				monitorInfo.rcMonitor.left,
				monitorInfo.rcMonitor.top,
				monitorInfo.rcMonitor.right - monitorInfo.rcMonitor.left,
				monitorInfo.rcMonitor.bottom - monitorInfo.rcMonitor.top,
				SWP_FRAMECHANGED | SWP_NOACTIVATE);
			// SWP_FRAMECHANGED: Applies new frame styles set using the SetWindowLong function. 
			//		Sends a WM_NCCALCSIZE message to the window, even if the window's size is 
			//		not being changed. If this flag is not specified,  WM_NCCALCSIZE is sent 
			//		only when the window's size is being changed.
			// SWP_NOACTIVATE: Does not activate the window.If this flag is not set, the window 
			//		is activated and moved to the top of either the topmost or non - topmost group
			//		(depending on the setting of the hWndInsertAfter parameter).

			// Show the window in a maximized state.
			::ShowWindow(g_hWnd, SW_MAXIMIZE);
		}
		else
		{
			// Restore all the window decorators.
			::SetWindowLong(g_hWnd, GWL_STYLE, WS_OVERLAPPEDWINDOW);

			// HWND_NOTOPMOST - Places the window above all non-topmost windows 
			// (that is, behind all topmost windows). This flag has no effect 
			// if the window is already a non-topmost window.
			::SetWindowPos(g_hWnd, HWND_NOTOPMOST,
				g_WindowRect.left,
				g_WindowRect.top,
				g_WindowRect.right - g_WindowRect.left,
				g_WindowRect.bottom - g_WindowRect.top,
				SWP_FRAMECHANGED | SWP_NOACTIVATE);

			// Show the window in a normal state.
			::ShowWindow(g_hWnd, SW_NORMAL);
		}
	}
}
