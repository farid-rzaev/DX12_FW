#pragma once

#include <Framework/Common/Defines.h>

// Framework
#include "Device.h"
#include "Window.h"
#include "SwapChain.h"
#include "GUI.h"
#include "CommandQueue.h"
#include "DescriptorAllocation.h"
#include "DeviceCaps.h"

// D3D12 extension library.
#include <Framework/3RD_Party/D3D/d3dx12.h>
#include <Framework/3RD_Party/Timer/HighResolutionClock.h>
#include <Framework/Events/PixProfiler.h>

// ComPtr
#include <wrl.h>
// shared_ptr
#include <memory>

// DX12 headers.
#include <d3d12.h>
#include <dxgi1_6.h>

// USINGs
using Microsoft::WRL::ComPtr;


// The samples' entry point: owns the Device, the Window, its SwapChain and the GUI, runs the message loop, and frames
// each frame (BeginFrame ... Present). Framework code uses Device::Get() instead, so it does not depend on the Window.
class DX12_FW_API Application
{
// ------------------------------------------------------------------------------------------
//									Function members
// ------------------------------------------------------------------------------------------
public: // STATIC
	static void Create(HINSTANCE hInstance);
	static void Destroy();
	static Application& Get();

public: // MAIN
	// The normal start, used by every sample: Device, window, swap chain and GUI, so every call below works.
	// wndProc and userPtr get the window's messages once it is shown (Window::Show).
	bool Initialize(const wchar_t* windowTitle, int width, int height, bool vSync, WNDPROC wndProc, void* userPtr);
	int  Run();

	// Only the Device and its queues, no window: for GPU tools and automated tests that never show anything (the
	// binding harness). Without a window there is no swap chain and no GUI, so only the DEVICE calls work then
	// (GetDevice, GetCommandQueue, Flush, ...). BeginFrame, Present, Resize and the WINDOW and SWAP CHAIN calls
	// need Initialize().
	void InitializeHeadless(bool useWarp = true);

	// Main thread, once per frame (WM_PAINT): BeginFrame before the sample's update and render, Present at the end
	// of its render. Present copies texture (resolving it if multisampled) into the back buffer, unless it is
	// empty because the sample rendered into GetRenderTarget() itself, draws the GUI, shows the frame and ends it
	// on the Device (which may wait for a free frame slot).
	void BeginFrame();
	void Present(const Texture& texture = Texture());

	// From WM_SIZE (Game::OnResize): resizes the swap chain's back buffers.
	void Resize(UINT32 width, UINT32 height)	{ m_SwapChain->Resize(width, height); }

public: // DEVICE (forwards for the samples)
	void					Flush()														{ m_Device->Flush(); }
	ID3D12Device5*			GetDevice() const											{ return m_Device->GetD3D12Device(); }
	const DeviceCaps&		GetDeviceCaps() const										{ return m_Device->GetCaps(); }
	CommandQueue&			GetCommandQueue(D3D12_COMMAND_LIST_TYPE type = D3D12_COMMAND_LIST_TYPE_DIRECT) const { return m_Device->GetQueue(type); }
	PixProfiler&			GetPixProfiler()											{ return m_Device->GetPixProfiler(); }
	uint64_t				GetFrameNumber() const										{ return m_Device->GetFrameNumber(); }
	DXGI_SAMPLE_DESC		GetMultisampleQualityLevels(DXGI_FORMAT format, UINT numSamples, D3D12_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE) const
																						{ return m_Device->GetMultisampleQualityLevels(format, numSamples, flags); }

public: // WINDOW
	bool IsFullscreen()							{ return m_Window->IsFullscreen(); }
	void ToggleFullscreen()						{ m_Window->ToggleFullscreen(); }
	void SetFullscreen(bool fullscreen)			{ m_Window->SetFullscreen(fullscreen); }

public: // SWAP CHAIN
	bool IsVSync() const						{ return m_SwapChain->IsVSync(); }
	void ToggleVSync()							{ m_SwapChain->ToggleVSync(); }
	void SetVSync(bool vSync)					{ m_SwapChain->SetVSync(vSync); }

	// The back buffers' size: the window's client area, at least 1x1.
	UINT32 GetClientWidth() const				{ return m_SwapChain->GetWidth(); }
	UINT32 GetClientHeight() const				{ return m_SwapChain->GetHeight(); }
	// The current back buffer on Color0. The reference stays valid; its attachment follows Present and Resize.
	const RenderTarget& GetRenderTarget() const	{ return m_SwapChain->GetRenderTarget(); }

private:
	// SINGLETON - private to prevent instantiation
	Application(HINSTANCE hInstance);
	~Application();

	// DELETED - Not supporting copy/assign
	Application(const Application& app)				= delete;
	Application& operator=(const Application& app)	= delete;

// ------------------------------------------------------------------------------------------
//									Data members
// ------------------------------------------------------------------------------------------
private:
	HINSTANCE							 m_hInstance;

	// Destroyed in reverse order, after ~Application flushed the GPU:
	// - the GUI first: ImGui's Win32 backend shuts down while its HWND still exists;
	// - the swap chain before the window: DXGI requires it to be released before its HWND;
	// - the Device last: the GUI's font texture and the back buffers' views were allocated from it.
	std::unique_ptr<Device>				 m_Device;
	std::unique_ptr<Window>				 m_Window;
	std::unique_ptr<SwapChain>			 m_SwapChain;
	std::unique_ptr<GUI>				 m_GUI;
};
