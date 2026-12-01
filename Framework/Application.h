#pragma once

#include <Framework/Common/Defines.h>

// Framework
#include "Device.h"
#include "Window.h"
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


// The samples' entry point: owns the Device and the Window, and runs the message loop.
// Framework code uses Device::Get() instead, so it does not depend on the Window.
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
	// Device/queues without a window, for GPU tools and automated pipeline tests.
	void InitializeHeadless(bool useWarp = true);
	bool Initialize(const wchar_t* windowTitle, int width, int height, bool vSync = false);
	int  Run();

	UINT32 Present(const Texture& texture = Texture()) { return m_Window->Present(texture); }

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

	bool IsVSync() const						{ return m_Window->IsVSync(); }
	void ToggleVSync()							{ m_Window->ToggleVSync(); }
	void SetVSync(bool vSync)					{ m_Window->SetVSync(vSync); }

	std::shared_ptr<Window> GetWindow()			{ return m_Window; }

	UINT32 GetClientWidth() const				{ return m_Window->GetClientWidth(); }
	UINT32 GetClientHeight() const				{ return m_Window->GetClientHeight(); }
	UINT   GetCurrentBackbufferIndex() const	{ return m_Window->GetCurrentBackBufferIndex(); }
	const RenderTarget& GetRenderTarget() const	{ return m_Window->GetRenderTarget(); }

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

	// Destroyed in reverse order: the window (back buffers, GUI) before the Device it allocated them from.
	std::unique_ptr<Device>				 m_Device;
	std::shared_ptr<Window>				 m_Window;
};
