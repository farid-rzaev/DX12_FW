#include "SwapChain.h"

#include <Framework/Common/Helpers.h>

#include <Framework/Device.h>
#include <Framework/CommandQueue.h>
#include <Framework/ResourceStateTracker.h>

#include <algorithm> // std::max, written (std::max) because <Windows.h> defines a max macro
#include <cstdio>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;


// The primary purpose of the swap chain is to present the rendered image to the screen.
SwapChain::SwapChain(Device& device, HWND hWnd, UINT32 width, UINT32 height, bool vSync)
	: m_Device(device)
	, m_Width((std::max)(1u, width))
	, m_Height((std::max)(1u, height))
	, m_VSync(vSync)
{
	for (int i = 0; i < SWAP_CHAIN_BUFFER_COUNT; ++i)
	{
		m_BackBuffers[i].SetName(L"Backbuffer[" + std::to_wstring(i) + L"]");
	}

	IDXGIFactory5* factory = m_Device.GetFactory();

	// SwapEffect:
	//
	// To achieve maximum frame rates while rendering with vsync - off[19], the DXGI_SWAP_EFFECT_FLIP_DISCARD
	//		flip model should be used.The discard means that if the previously presented frame is still in
	//		the queue to be presented, then that frame will be discarded and the next frame will be put
	//		directly to the front of the presentation queue.
	//
	// When using the DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
	//		presentation model, the DXGI runtime will place the presented frame at the end of the presentation
	//		queue.Using this presentation model may cause presentation lag when there are no more buffers to
	//		utilize as the next back buffer(the IDXGISwapChain1::Present1 method will likely block the calling
	//		thread until a buffer can be made available).
	DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
	swapChainDesc.Width = m_Width;
	swapChainDesc.Height = m_Height;
	swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	swapChainDesc.Stereo = FALSE;
	// Describes multi-sampling parameters:
	// This member is valid only with bit-block transfer (bitblt) model swap chains.
	// When using flip model swap chain, this member must be specified as {1, 0}.
	swapChainDesc.SampleDesc = { 1, 0 };  // multi-sampling parameters {Count, Quality};
	swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	// The number of buffers in the swap chain. When you create a full-screen swap chain,
	//		you typically include the front buffer in this value.
	// The minimum number of buffers When using the flip presentation model is two.
	swapChainDesc.BufferCount = SWAP_CHAIN_BUFFER_COUNT;
	swapChainDesc.Scaling = DXGI_SCALING_STRETCH;
	swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	swapChainDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
	// It is recommended to always allow tearing if tearing support is available.
	swapChainDesc.Flags = m_Device.GetCaps().TearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

	// DXGI presents through the direct queue: it must be the queue that renders into the back buffers.
	ID3D12CommandQueue* pCommandQueue = m_Device.GetQueue(D3D12_COMMAND_LIST_TYPE_DIRECT).GetD3D12CommandQueue().Get();
	ThrowIfFailed(pCommandQueue, "Can't be NULL or SwapChain won't be created.");

	ComPtr<IDXGISwapChain1> swapChain1;
	ThrowIfFailed(factory->CreateSwapChainForHwnd(
		pCommandQueue,	// cannot be NULL !!!
		hWnd,
		&swapChainDesc,
		nullptr,		// optional param to create a full-screen swap chain. Set it to NULL to create a windowed swap chain.
		nullptr,
		&swapChain1));

	// Disable the Alt+Enter fullscreen toggle feature. Switching to fullscreen will be handled manually (Window::SetFullscreen).
	ThrowIfFailed(factory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER));

	ThrowIfFailed(swapChain1.As(&m_SwapChain));

	UpdateBackBuffers();
	UpdateCurrentBackBuffer();
}


void SwapChain::Present()
{
	// Sync interval 1 waits for the next vblank (vsync on); 0 doesn't. Tearing, and why it needs a flag:
	// QueryTearingSupport (Device.cpp). The requirements for DXGI_PRESENT_ALLOW_TEARING:
	//		- The swap chain must be created with the DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING flag.
	//		- The sync interval passed into Present(or Present1) must be 0.
	//		- The DXGI_PRESENT_ALLOW_TEARING flag cannot be used in an application that is
	//			currently in full screen exclusive mode (set by calling SetFullscreenState(TRUE)).
	//			It can only be used in windowed mode.To use this flag in
	//			full screen Win32 apps, the application should present
	//			to a fullscreen borderless window and disable automatic Alt + Enter
	//			fullscreen switching using  IDXGIFactory::MakeWindowAssociation.
	//		  This framework does both: Window::SetFullscreen is borderless, and the constructor disables Alt+Enter.
	const UINT syncInterval = m_VSync ? 1 : 0;
	const UINT presentFlags = m_Device.GetCaps().TearingSupported && !m_VSync ? DXGI_PRESENT_ALLOW_TEARING : 0;
	const HRESULT hr = m_SwapChain->Present(syncInterval, presentFlags);

	// A lost GPU (driver crash, TDR, unplugged eGPU) shows up here first. Present's own code says only "removed";
	// the device knows why.
	if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
	{
		const HRESULT reason = m_Device.GetD3D12Device()->GetDeviceRemovedReason();
		char message[128];
		sprintf_s(message, "SwapChain::Present: the GPU device was removed (Present 0x%08X, GetDeviceRemovedReason 0x%08X).",
				  static_cast<unsigned>(hr), static_cast<unsigned>(reason));
		throw std::runtime_error(message);
	}
	ThrowIfFailed(hr);

	UpdateCurrentBackBuffer();
}


// A resize happens when the window is created, when it switches to or from fullscreen, and when the user drags its
// border. The swap chain's buffers then get the size of the new client area.
void SwapChain::Resize(UINT32 width, UINT32 height)
{
	// Don't allow 0 size swap chain back buffers. A minimised window reports 0x0; the samples size their own render
	// targets with the same max(1, ...), and Present copies those into the back buffer, so the sizes must agree.
	width = (std::max)(1u, width);
	height = (std::max)(1u, height);
	if (m_Width == width && m_Height == height)
	{
		return;
	}

	// ResizeBuffers fails while anything still references a back buffer. Device::Flush waits for the GPU and for the
	// queues' worker threads, which release the command lists (and the back buffers they track) that drew into them.
	m_Device.Flush();

	// Release our own references to the back buffers.
	m_RenderTarget.AttachTexture(AttachmentPoint::Color0, Texture());
	for (int i = 0; i < SWAP_CHAIN_BUFFER_COUNT; ++i)
	{
		ResourceStateTracker::RemoveGlobalResourceState(m_BackBuffers[i].GetD3D12Resource().Get());
		m_BackBuffers[i].Reset();
	}

	m_Width = width;
	m_Height = height;

	DXGI_SWAP_CHAIN_DESC swapChainDesc = {};
	ThrowIfFailed(m_SwapChain->GetDesc(&swapChainDesc));
	ThrowIfFailed(m_SwapChain->ResizeBuffers(swapChainDesc.BufferCount, m_Width, m_Height, swapChainDesc.BufferDesc.Format, swapChainDesc.Flags));

	UpdateBackBuffers();
	UpdateCurrentBackBuffer();
}


void SwapChain::UpdateBackBuffers()
{
	// The swap chain owns the buffers; each Texture holds a reference and creates the render target view (RTV) needed to render into it.
	for (int i = 0; i < SWAP_CHAIN_BUFFER_COUNT; ++i)
	{
		ComPtr<ID3D12Resource> backBuffer;
		ThrowIfFailed(m_SwapChain->GetBuffer(i, IID_PPV_ARGS(&backBuffer)));

		ResourceStateTracker::AddGlobalResourceState(backBuffer.Get(), D3D12_RESOURCE_STATE_COMMON);

		m_BackBuffers[i].SetD3D12Resource(backBuffer);
		m_BackBuffers[i].CreateViews();
	}
}


void SwapChain::UpdateCurrentBackBuffer()
{
	m_CurrentIndex = m_SwapChain->GetCurrentBackBufferIndex();
	m_RenderTarget.AttachTexture(AttachmentPoint::Color0, m_BackBuffers[m_CurrentIndex]);
}
