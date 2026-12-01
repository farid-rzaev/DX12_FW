#include "FrameCapture.h"

#include <Framework/Device.h>
#include <Framework/CommandQueue.h>

#include <Framework/Common/Helpers.h>

#include <External/DirectXTex/DirectXTex/DirectXTex.h>

#include <objbase.h>
#include <wincodec.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <vector>

namespace
{
	// Both streams: a GUI-subsystem exe has no console, but the capture script redirects them.
	void Report(FILE* stream, const std::wstring& text)
	{
		fwprintf(stream, L"%ls\n", text.c_str());
		fflush(stream);
		OutputDebugStringW((text + L"\n").c_str());
	}

	std::wstring HrText(HRESULT hr)
	{
		wchar_t buf[16];
		swprintf_s(buf, L"0x%08X", static_cast<unsigned>(hr));
		return buf;
	}
}


// TerminateProcess instead of exit(): no static destructors, atexit handlers (ReportLiveObjects)
// or D3D teardown run, so the exit code cannot be changed by a failing shutdown.
void FrameCapture::Terminate(UINT exitCode)
{
	fflush(stdout);
	fflush(stderr);
	TerminateProcess(GetCurrentProcess(), exitCode);
	std::abort(); // unreachable
}


FrameCapture& FrameCapture::Get()
{
	static FrameCapture instance;
	return instance;
}


FrameCapture::FrameCapture()
{
	const std::vector<std::wstring> arguments = GetCommandLineArguments();

	std::wstring error;
	std::wstring output;
	bool hasCapture = false;

	for (size_t i = 0; i < arguments.size() && error.empty(); ++i)
	{
		const std::wstring& arg = arguments[i];
		if (arg == L"--capture")
		{
			if (i + 1 >= arguments.size() || arguments[i + 1].rfind(L"--", 0) == 0)
			{
				error = L"--capture needs an output file: --capture <output.png>";
				break;
			}
			output = arguments[++i];
			hasCapture = true;
		}
		else if (arg == L"--capture-frame")
		{
			if (i + 1 >= arguments.size())
			{
				error = L"--capture-frame needs a frame number: --capture-frame <N>";
				break;
			}
			const wchar_t* text = arguments[++i].c_str();
			wchar_t* end = nullptr;
			const unsigned long value = wcstoul(text, &end, 10);
			// wcstoul accepts a leading '-' (wraps around): reject anything but digits.
			if (text[0] < L'0' || text[0] > L'9' || *end != L'\0' || value < 1 || value > 1000000)
			{
				error = std::wstring(L"--capture-frame must be a whole number >= 1, got '") + text + L"'";
				break;
			}
			m_CaptureFrame = static_cast<uint32_t>(value);
		}
	}

	if (error.empty() && hasCapture && output.empty())
	{
		error = L"--capture output path is empty";
	}
	if (error.empty() && !hasCapture)
	{
		// --capture-frame alone is harmless: capture stays off.
		return;
	}
	if (!error.empty())
	{
		Report(stderr, L"[FrameCapture] Bad command line: " + error +
			L"\nUsage: <sample>.exe --capture <output.png> [--capture-frame <N>]");
		Terminate(2);
	}

	std::error_code ec;
	std::filesystem::path absolute = std::filesystem::absolute(output, ec);
	m_OutputPath = ec ? output : absolute.lexically_normal().wstring();
	m_Active = true;
}


bool FrameCapture::IsCaptureFrame()
{
	if (!m_Active)
	{
		return false;
	}
	return ++m_PresentCount == m_CaptureFrame;
}


void FrameCapture::CaptureAndExit(ID3D12Resource* backBuffer)
{
	HRESULT hr = S_OK;
	const wchar_t* step = L"";

	do
	{
		// CaptureTexture reads the resource on the direct queue, so everything the frame submitted must be finished first.
		Device::Get().Flush();

		// WIC needs COM. A sample may already have initialised it in another mode.
		step = L"CoInitializeEx";
		hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		if (hr == RPC_E_CHANGED_MODE)
		{
			hr = S_OK;
		}
		if (FAILED(hr)) break;

		// The frame's command list already transitioned the back buffer to PRESENT.
		step = L"CaptureTexture";
		DirectX::ScratchImage image;
		hr = DirectX::CaptureTexture(
			Device::Get().GetQueue(D3D12_COMMAND_LIST_TYPE_DIRECT).GetD3D12CommandQueue().Get(),
			backBuffer, false, image,
			D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT);
		if (FAILED(hr)) break;

		const DirectX::Image* img = image.GetImage(0, 0, 0);
		if (!img || img->format != DXGI_FORMAT_R8G8B8A8_UNORM)
		{
			hr = E_UNEXPECTED;
			step = L"unexpected back buffer format";
			break;
		}

		// Opaque output: the swap chain's alpha is not meaningful (AlphaMode UNSPECIFIED) and
		// comparisons must only see RGB. Forced here, and the PNG is also written as 24 bpp.
		for (size_t y = 0; y < img->height; ++y)
		{
			uint8_t* row = img->pixels + y * img->rowPitch;
			for (size_t x = 0; x < img->width; ++x)
			{
				row[x * 4 + 3] = 255;
			}
		}

		step = L"create output directory";
		std::error_code ec;
		const std::filesystem::path parent = std::filesystem::path(m_OutputPath).parent_path();
		if (!parent.empty())
		{
			std::filesystem::create_directories(parent, ec);
			if (ec)
			{
				hr = HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value()));
				break;
			}
		}

		step = L"SaveToWICFile";
		hr = DirectX::SaveToWICFile(*img, DirectX::WIC_FLAGS_NONE,
			DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG), m_OutputPath.c_str(),
			&GUID_WICPixelFormat24bppBGR);
		if (FAILED(hr)) break;

		Report(stdout, L"[FrameCapture] Saved frame " + std::to_wstring(m_CaptureFrame) + L" (" +
			std::to_wstring(img->width) + L"x" + std::to_wstring(img->height) + L") to " + m_OutputPath);
		Terminate(0);
	}
	while (false);

	Report(stderr, L"[FrameCapture] FAILED at " + std::wstring(step) + L", HRESULT " + HrText(hr) +
		L", output " + m_OutputPath);
	Terminate(3);
}
