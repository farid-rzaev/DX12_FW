#pragma once

#include <Framework/Common/Defines.h>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <d3d12.h>

#include <cstdint>
#include <string>

// Deterministic frame capture, driven by the command line:
//
//		sample.exe --capture <output.png> [--capture-frame <N>]
//
// In this mode the sample renders without the GUI, ignores all user input, advances its clocks
// by a fixed 1/60 s per frame, writes the back buffer of the N-th presented frame (default 40)
// as an opaque 8-bit PNG and terminates the process (exit code 0 = saved, 2 = bad command line,
// 3 = capture failed). Meant for unattended runs that compare renders between builds.
class DX12_FW_API FrameCapture
{
public:
	static FrameCapture& Get();

	// True only if --capture was given.
	bool IsActive() const { return m_Active; }

	// Constant time step used by the clocks in capture mode.
	static constexpr double FixedDeltaSeconds() { return 1.0 / 60.0; }

	// Called once per Application::Present() before the GUI is drawn. Counts presented frames and
	// returns true for the one to capture (the GUI must then not be drawn into it).
	bool IsCaptureFrame();

	// Called after the frame's command list was executed, before SwapChain->Present().
	// Waits for the GPU, saves the back buffer and terminates the process. Does not return.
	[[noreturn]] void CaptureAndExit(ID3D12Resource* backBuffer);

private:
	FrameCapture();

	[[noreturn]] static void Terminate(UINT exitCode);

	bool			m_Active = false;
	uint32_t		m_CaptureFrame = 40;
	uint32_t		m_PresentCount = 0;
	std::wstring	m_OutputPath; // absolute: samples change the working directory
};
