#include "Application.h"

#include <Framework/Common/Helpers.h>
#include <Framework/CommandList.h>
#include <Framework/Debugging/FatalError.h>
#include <Framework/Debugging/FrameCapture.h>
#include <Framework/Stages/StageHotReload.h>

#include <cassert>

// =====================================================================================
//								   DEFINES / GLOBAL
// =====================================================================================

static Application*		gs_pSingleton = nullptr;

namespace
{
	DeviceDesc MakeDeviceDesc(bool useWarp)
	{
		DeviceDesc desc;
		desc.useWarp      = useWarp;
#if defined(_DEBUG)
		desc.debugLayer   = true;
#endif
		desc.stableClocks = HasCommandLineOption(L"--stable-clocks");
		return desc;
	}
}

// =====================================================================================
//										STATIC
// =====================================================================================


void Application::Create(HINSTANCE hInstance)
{
	InstallFatalErrorHandler();

	if (!gs_pSingleton)
	{
		gs_pSingleton = new Application(hInstance);
	}
}


void Application::Destroy()
{
	if (gs_pSingleton)
	{
		delete gs_pSingleton;
		gs_pSingleton = nullptr;
	}
}


Application& Application::Get()
{
	assert(gs_pSingleton);
	return *gs_pSingleton;
}


// =====================================================================================
//								    Init & Run
// =====================================================================================


Application::Application(HINSTANCE hInstance) :
	m_hInstance (hInstance)
{
	// DPI awareness: tells Windows we handle display scaling (Settings > Display > Scale, e.g. 150%) ourselves.
	// - Without it, Windows lies to us: on a 3840x2160 screen at 150% it reports 2560x1440, so the swap chain
	//   gets 2560x1440, and Windows stretches the finished image up to the real pixels. Blurry, not true 4K.
	// - With it, the window's client area (everything inside the title bar and borders, i.e. what we render)
	//   is measured in real screen pixels, so the swap chain matches them 1:1: sharp, full resolution.
	// - Per monitor, V2 (Windows 10 Creators Update): Windows still scales what it draws itself (title bar,
	//   borders, system menus), per monitor, also when the window moves to a monitor with another scale.
	// - What we draw is not scaled for us: ImGui stays at its pixel size, so it looks smaller at 150%.
	// Must run before the window is created: a window keeps the DPI awareness of the thread that creates it.
	SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}


void Application::InitializeHeadless(bool useWarp)
{
	m_Device = std::make_unique<Device>(MakeDeviceDesc(useWarp));
}


bool Application::Initialize(const wchar_t* windowTitle, int width, int height, bool vSync, WNDPROC wndProc, void* userPtr)
{
	m_Device = std::make_unique<Device>(MakeDeviceDesc(false));

	m_Window = std::make_unique<Window>(m_hInstance, windowTitle, width, height, wndProc, userPtr);
	m_SwapChain = std::make_unique<SwapChain>(*m_Device, m_Window->GetWindowHandle(), width, height, vSync);

	// Fail here rather than at the first ImGui::NewFrame, far from the cause.
	m_GUI = std::make_unique<GUI>();
	if (!m_GUI->Initialize(m_Window->GetWindowHandle(), *m_Device))
	{
		throw std::runtime_error("Application::Initialize: ImGui's Win32 backend failed to initialise.");
	}

	m_Window->Show();

	return true;
}


Application::~Application()
{
	// The GPU may still use the back buffers and the GUI's font texture: wait before the members are destroyed.
	if (m_Device)
	{
		m_Device->Flush();
	}
}


// =====================================================================================
//										Frame
// =====================================================================================


void Application::BeginFrame()
{
	// Rebuild the stages whose shader files changed, before this frame records with them.
	StageHotReload::Get().Update();

	m_GUI->NewFrame();
}


void Application::Present(const Texture& texture)
{
	CommandQueue& commandQueue = m_Device->GetQueue(D3D12_COMMAND_LIST_TYPE_DIRECT);
	auto commandList = commandQueue.GetCommandList();

	Texture& backBuffer = m_SwapChain->GetBackBuffer();

	if (texture.IsValid())
	{
		if (texture.GetD3D12ResourceDesc().SampleDesc.Count > 1)
		{
			commandList->ResolveSubresource(backBuffer, texture);
		}
		else
		{
			commandList->CopyResource(backBuffer, texture);
		}
	}

	// The frame saved by --capture must not contain the GUI.
	const bool captureFrame = FrameCapture::Get().IsCaptureFrame();
	if (!captureFrame)
	{
		m_GUI->Render(commandList, m_SwapChain->GetRenderTarget());
	}

	commandList->TransitionBarrier(backBuffer, D3D12_RESOURCE_STATE_PRESENT);
	commandQueue.ExecuteCommandList(commandList);

	if (captureFrame)
	{
		FrameCapture::Get().CaptureAndExit(backBuffer.GetD3D12Resource().Get()); // does not return
	}

	m_SwapChain->Present();

	// Blocks while MAX_FRAMES_IN_FLIGHT frames are queued on the GPU.
	m_Device->EndFrame();
}


// =====================================================================================
//										Run
// =====================================================================================


int Application::Run()
{
	// Messages are dispatched to the window procedure (the WndProc function)
	// until the WM_QUIT message is posted to the message queue using the
	// PostQuitMessage function (this happens in the WndProc function).
	MSG msg = {};
	while (msg.message != WM_QUIT)
	{
		if (::PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
		{
			::TranslateMessage(&msg);
			::DispatchMessage(&msg);
		}
	}

	// Flush any commands in the commands queues before quiting.
	Flush();

	return static_cast<int>(msg.wParam);
}
