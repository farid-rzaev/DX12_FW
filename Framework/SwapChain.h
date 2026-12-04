#pragma once

#include <Framework/Common/Defines.h>
#include <Framework/Material/Texture.h>
#include <Framework/Material/RenderTarget.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl.h>	// ComPtr

class Device;

// Back buffers in the swap chain. Not the limit on frames the CPU records ahead: that's MAX_FRAMES_IN_FLIGHT (Device.h).
// Three, not two: with vsync on, one buffer is on screen and one waits for the next vblank, so the third lets the GPU
// render the next frame meanwhile. With two, a frame that misses a refresh stalls the GPU, and the rate drops to half.
constexpr UINT8 SWAP_CHAIN_BUFFER_COUNT = 3;

// The DXGI swap chain of one window: its back buffers, Present and Resize. Owned by Application. Main thread only.
// Records no commands: the caller renders or copies into GetBackBuffer() and transitions it to PRESENT before Present().
// SwapChain must be destroyed before its window: DXGI requires a swap chain to be released before its HWND.
class DX12_FW_API SwapChain
{
public:
	SwapChain(Device& device, HWND hWnd, UINT32 width, UINT32 height, bool vSync);

	SwapChain(const SwapChain&)            = delete;
	SwapChain& operator=(const SwapChain&) = delete;

	// Shows the current back buffer (it must be in the PRESENT state and its commands executed), then makes the
	// next one current. Throws with the device-removed reason if the GPU was lost.
	void Present();

	// New back-buffer size, from the window's client area. Waits until the GPU and the queues' worker threads are done
	// with every back buffer first. An unchanged size does nothing; 0 (minimised window) becomes 1.
	void Resize(UINT32 width, UINT32 height);

	bool IsVSync() const		{ return m_VSync; }
	void SetVSync(bool vSync)	{ m_VSync = vSync; }
	void ToggleVSync()			{ m_VSync = !m_VSync; }

	UINT32 GetWidth() const		{ return m_Width; }
	UINT32 GetHeight() const	{ return m_Height; }

	// The current back buffer. It changes with every Present and Resize, so don't keep it across frames.
	Texture&            GetBackBuffer()         { return m_BackBuffers[m_CurrentIndex]; }
	// The current back buffer on Color0. The reference stays valid; its attachment follows Present and Resize.
	const RenderTarget& GetRenderTarget() const { return m_RenderTarget; }

private:
	// After creation and after ResizeBuffers: wraps the swap chain's buffers in Textures and registers their state.
	void UpdateBackBuffers();
	// After creation, Present and Resize: the flip model doesn't promise a sequential order of back buffers, so ask DXGI.
	void UpdateCurrentBackBuffer();

private:
	Device&									m_Device;
	Microsoft::WRL::ComPtr<IDXGISwapChain4>	m_SwapChain;

	Texture									m_BackBuffers[SWAP_CHAIN_BUFFER_COUNT];
	RenderTarget							m_RenderTarget;		// m_BackBuffers[m_CurrentIndex] on Color0
	UINT									m_CurrentIndex = 0;

	UINT32									m_Width;
	UINT32									m_Height;
	bool									m_VSync;
};
