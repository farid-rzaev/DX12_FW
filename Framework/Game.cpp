#include "Game.h"

#include <Framework/Application.h>
#include <Framework/Debugging/FrameCapture.h>
#include <Framework/ShaderCompiler/ShaderCompiler.h>
#include <Framework/Stages/StageHotReload.h>

#include <DirectXMath.h>

// =====================================================================================
//									   Extern 
// =====================================================================================

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// =====================================================================================
//										Init 
// =====================================================================================

Game::Game()
{
}


Game::~Game()
{
}


bool Game::Initialize(const wchar_t* windowTitle, int width, int height, bool vSync)
{
	// Check for DirectX Math library support.
	if (!DirectX::XMVerifyCPUSupport())
	{
		MessageBoxA(NULL, "Failed to verify DirectX Math library support.", "Error", MB_OK | MB_ICONERROR);
		return false;
	}

	// ShaderCompiler::Compile() tries to compile a shader and returns it if that works.
	// If the compile fails, this flag decides what happens:
	//   interactive     - shows the errors in a Retry / Cancel dialog: fix the HLSL, press Retry to again, or Cancel to quit.
	//   non-interactive - throws ShaderCompileError, so the failure ends the run instead of waiting.
	// An automated --capture run is unattended, so nobody could answer the dialog (it would hang):
	// it is non-interactive. Normal runs are interactive.
	ShaderCompiler::Get().SetInteractive(!FrameCapture::Get().IsActive());

	// Only if Window is successfully created - set WndProc and PointerInjection
	if (Application::Get().Initialize(windowTitle, width, height, vSync))
	{
		std::shared_ptr<Window> window = Application::Get().GetWindow();
		if (window)
		{
			// Both of these calls should be called after CreateWindow() call
			window->SetCustomWndProc(Game::WndProc);	// reset the Default WndProc of the window to app's static method
			window->SetUserPtr((void*)this);			// inject (this) pointer to retrive then in WndProc (as WndProc is static and has no access to "this" ptr)
		}
	}

	return true;
}

void Game::BakeIBL(std::shared_ptr<CommandList> commandList, const Texture& inCubemapTexture,
    Texture& outIrradianceTexture, Texture& outSpecularPrefilterTexture, Texture& outBrdfLutTexture)
{
    // Diffuse low-frequency (no sharp detail) ambient - hemisphere convolution 
    {
        // IrradianceCubemap(R16G16B16A16_FLOAT, 32x32, array 6, mips 1, UAV)
        D3D12_RESOURCE_DESC irradianceCubemapDesc{};
        irradianceCubemapDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        irradianceCubemapDesc.Height = 32;
        irradianceCubemapDesc.Width = 32;
        irradianceCubemapDesc.DepthOrArraySize = 6;
        irradianceCubemapDesc.MipLevels = 1;
        irradianceCubemapDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        irradianceCubemapDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        irradianceCubemapDesc.SampleDesc.Count = 1;
        irradianceCubemapDesc.SampleDesc.Quality = 0;
        // --
        outIrradianceTexture = Texture(irradianceCubemapDesc, nullptr, TextureUsage::RenderTarget, L"IBL - Irradiance Cubemap");

        commandList->EnvToIrradianceCubemap(inCubemapTexture, outIrradianceTexture);
    }

    // Specular GGX prefilter across roughness / mips(keeps reflections, blur varies by roughness).
    {
        // m_SpecularPrefilterCubemap(R16G16B16A16_FLOAT, 128x128, array 6, full mips, UAV)
        D3D12_RESOURCE_DESC specCubemapDesc = inCubemapTexture.GetD3D12ResourceDesc();
        specCubemapDesc.Width = 128;
        specCubemapDesc.Height = 128;
        specCubemapDesc.DepthOrArraySize = 6;
        specCubemapDesc.MipLevels = 0;        // FULL mip chain
        specCubemapDesc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        // --
        outSpecularPrefilterTexture = Texture(specCubemapDesc, nullptr, TextureUsage::RenderTarget, L"IBL - Specular Prefilter Cubemap");

        commandList->EnvToSpecularPrefilterCubemap(inCubemapTexture, outSpecularPrefilterTexture);
    }

    // BRDF LUT for split-sum approximation of the specular IBL integral.
    {
        // m_BrdfLut(R16G16_FLOAT, 512x512, array 1, mips 1, UAV)
        D3D12_RESOURCE_DESC brdfLUTDesc = {};
        brdfLUTDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        brdfLUTDesc.Width = 512;
        brdfLUTDesc.Height = 512;
        brdfLUTDesc.DepthOrArraySize = 1;
        brdfLUTDesc.MipLevels = 1;
        brdfLUTDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
        brdfLUTDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        brdfLUTDesc.SampleDesc.Count = 1;
        brdfLUTDesc.SampleDesc.Quality = 0;
        // --
        outBrdfLutTexture = Texture(brdfLUTDesc, nullptr, TextureUsage::RenderTarget, L"IBL - BRDF LUT");

        commandList->BrdfLut(outBrdfLutTexture);
    }
}

// =====================================================================================
//										Run
// =====================================================================================


int Game::Run()
{
	LoadContent();

	int retCode = Application::Get().Run();

	UnloadContent();

	return retCode;
}


// =====================================================================================
//										EVENTS
// =====================================================================================


void Game::OnUpdate()
{
    Application::Get().GetWindow()->Update();

    // Capture mode: a fixed step (and no load time in the first frame) makes animation repeatable.
    if (FrameCapture::Get().IsActive())
    {
        m_UpdateClock.Tick(FrameCapture::FixedDeltaSeconds());
    }
    else
    {
        m_UpdateClock.Tick();
    }
}


void Game::OnRender()
{
    if (FrameCapture::Get().IsActive())
    {
        m_RenderClock.Tick(FrameCapture::FixedDeltaSeconds());
    }
    else
    {
        m_RenderClock.Tick();
    }
}


void Game::OnResize(ResizeEventArgs& e)
{
    Application::Get().GetWindow()->Resize(e.Width, e.Height);
}


void Game::OnKeyPressed(KeyEventArgs& e)
{
	// By default, do nothing.
}


void Game::OnKeyReleased(KeyEventArgs& e)
{
	// By default, do nothing.
}


void Game::OnMouseMoved(MouseMotionEventArgs& e)
{
    e.RelX = e.X - m_PreviousMouseX;
    e.RelY = e.Y - m_PreviousMouseY;

    m_PreviousMouseX = e.X;
    m_PreviousMouseY = e.Y;
}


void Game::OnMouseButtonPressed(MouseButtonEventArgs& e)
{
    m_PreviousMouseX = e.X;
    m_PreviousMouseY = e.Y;
}


void Game::OnMouseButtonReleased(MouseButtonEventArgs& e)
{
	// By default, do nothing.
}


void Game::OnMouseWheel(MouseWheelEventArgs& e)
{
	// By default, do nothing.
}


void Game::OnWindowDestroy()
{
	// If the Window which we are registered to is 
	// destroyed, then any resources which are associated 
	// to the window must be released.
	UnloadContent();
}

// =====================================================================================
//									WndProc
// =====================================================================================

// Convert the message ID into a MouseButton ID
MouseButtonEventArgs::MouseButton DecodeMouseButton(UINT messageID)
{
    MouseButtonEventArgs::MouseButton mouseButton = MouseButtonEventArgs::None;
    switch (messageID)
    {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    {
        mouseButton = MouseButtonEventArgs::Left;
    }
    break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    {
        mouseButton = MouseButtonEventArgs::Right;
    }
    break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    {
        mouseButton = MouseButtonEventArgs::Middel;
    }
    break;
    }

    return mouseButton;
}

// The window procedure handles any window messages sent to the application. 
LRESULT CALLBACK Game::WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    // Capture mode: no user input may reach ImGui or the sample. WM_SIZE is dropped as well,
    // so the back buffer stays at the requested size whatever the desktop does to the window.
    if (FrameCapture::Get().IsActive())
    {
        switch (message)
        {
        case WM_SYSKEYDOWN:
        case WM_KEYDOWN:
        case WM_SYSKEYUP:
        case WM_KEYUP:
        case WM_CHAR:
        case WM_SYSCHAR:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_SIZE:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }
    // Normal mode: ImGui reads input messages into its own state and returns false, so they go on to the game.
    // It returns true only for WM_SETCURSOR (it set its own cursor); we pass that to Windows so the
    // default handling doesn't reset the cursor.
    else if (ImGui_ImplWin32_WndProcHandler(hwnd, message, wParam, lParam))
    {
        return true;
    }

    // Retrive from window injected Game the injected pointer
    Game* game = (Game*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    if (game)
    {
        switch (message)
        {
        case WM_PAINT:
        {
            uint64_t& frameCnt = Application::Get().GetFrameCount();
            ++frameCnt;

            StageHotReload::Get().Update();

            game->OnUpdate();
            game->OnRender();
        }
        break;
        case WM_SYSKEYDOWN:
        case WM_KEYDOWN:
        {
            MSG charMsg;
            // Get the Unicode character (UTF-16)
            unsigned int c = 0;
            // For printable characters, the next message will be WM_CHAR.
            // This message contains the character code we need to send the KeyPressed event.
            // Inspired by the SDL 1.2 implementation.
            if (PeekMessageW(&charMsg, hwnd, 0, 0, PM_NOREMOVE) && charMsg.message == WM_CHAR)
            {
                GetMessage(&charMsg, hwnd, 0, 0);
                c = static_cast<unsigned int>(charMsg.wParam);

                if (charMsg.wParam > 0 && charMsg.wParam < 0x10000)
                    ImGui::GetIO().AddInputCharacter((unsigned short)charMsg.wParam);
            }
            bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            bool control = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            KeyCode::Key key = (KeyCode::Key)wParam;
            unsigned int scanCode = (lParam & 0x00FF0000) >> 16;
            KeyEventArgs keyEventArgs(key, c, KeyEventArgs::Pressed, shift, control, alt);
            game->OnKeyPressed(keyEventArgs);
        }
        break;
        case WM_SYSKEYUP:
        case WM_KEYUP:
        {
            bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            bool control = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            KeyCode::Key key = (KeyCode::Key)wParam;
            unsigned int c = 0;
            unsigned int scanCode = (lParam & 0x00FF0000) >> 16;

            // Determine which key was released by converting the key code and the scan code
            // to a printable character (if possible).
            // Inspired by the SDL 1.2 implementation.
            unsigned char keyboardState[256];
            GetKeyboardState(keyboardState);
            wchar_t translatedCharacters[4];
            if (int result = ToUnicodeEx(static_cast<UINT>(wParam), scanCode, keyboardState, translatedCharacters, 4, 0, NULL) > 0)
            {
                c = translatedCharacters[0];
            }

            KeyEventArgs keyEventArgs(key, c, KeyEventArgs::Released, shift, control, alt);
            game->OnKeyReleased(keyEventArgs);
        }
        break;
        // The default window procedure will play a system notification sound 
        // when pressing the Alt+Enter keyboard combination if this message is 
        // not handled.
        case WM_SYSCHAR:
            break;
        case WM_MOUSEMOVE:
        {
            bool lButton = (wParam & MK_LBUTTON) != 0;
            bool rButton = (wParam & MK_RBUTTON) != 0;
            bool mButton = (wParam & MK_MBUTTON) != 0;
            bool shift = (wParam & MK_SHIFT) != 0;
            bool control = (wParam & MK_CONTROL) != 0;

            int x = ((int)(short)LOWORD(lParam));
            int y = ((int)(short)HIWORD(lParam));

            MouseMotionEventArgs mouseMotionEventArgs(lButton, mButton, rButton, control, shift, x, y);
            game->OnMouseMoved(mouseMotionEventArgs);
        }
        break;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        {
            bool lButton = (wParam & MK_LBUTTON) != 0;
            bool rButton = (wParam & MK_RBUTTON) != 0;
            bool mButton = (wParam & MK_MBUTTON) != 0;
            bool shift = (wParam & MK_SHIFT) != 0;
            bool control = (wParam & MK_CONTROL) != 0;

            int x = ((int)(short)LOWORD(lParam));
            int y = ((int)(short)HIWORD(lParam));

            MouseButtonEventArgs mouseButtonEventArgs(DecodeMouseButton(message), MouseButtonEventArgs::Pressed, lButton, mButton, rButton, control, shift, x, y);
            game->OnMouseButtonPressed(mouseButtonEventArgs);
        }
        break;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
        {
            bool lButton = (wParam & MK_LBUTTON) != 0;
            bool rButton = (wParam & MK_RBUTTON) != 0;
            bool mButton = (wParam & MK_MBUTTON) != 0;
            bool shift = (wParam & MK_SHIFT) != 0;
            bool control = (wParam & MK_CONTROL) != 0;

            int x = ((int)(short)LOWORD(lParam));
            int y = ((int)(short)HIWORD(lParam));

            MouseButtonEventArgs mouseButtonEventArgs(DecodeMouseButton(message), MouseButtonEventArgs::Released, lButton, mButton, rButton, control, shift, x, y);
            game->OnMouseButtonReleased(mouseButtonEventArgs);
        }
        break;
        case WM_MOUSEWHEEL:
        {
            // The distance the mouse wheel is rotated.
            // A positive value indicates the wheel was rotated to the right.
            // A negative value indicates the wheel was rotated to the left.
            float zDelta = ((int)(short)HIWORD(wParam)) / (float)WHEEL_DELTA;
            short keyStates = (short)LOWORD(wParam);

            bool lButton = (keyStates & MK_LBUTTON) != 0;
            bool rButton = (keyStates & MK_RBUTTON) != 0;
            bool mButton = (keyStates & MK_MBUTTON) != 0;
            bool shift = (keyStates & MK_SHIFT) != 0;
            bool control = (keyStates & MK_CONTROL) != 0;

            int x = ((int)(short)LOWORD(lParam));
            int y = ((int)(short)HIWORD(lParam));

            // Convert the screen coordinates to client coordinates.
            POINT clientToScreenPoint;
            clientToScreenPoint.x = x;
            clientToScreenPoint.y = y;
            ScreenToClient(hwnd, &clientToScreenPoint);

            MouseWheelEventArgs mouseWheelEventArgs(zDelta, lButton, mButton, rButton, control, shift, (int)clientToScreenPoint.x, (int)clientToScreenPoint.y);
            game->OnMouseWheel(mouseWheelEventArgs);
        }
        break;
        case WM_SIZE:
        {
            int width = ((int)(short)LOWORD(lParam));
            int height = ((int)(short)HIWORD(lParam));

            ResizeEventArgs resizeEventArgs(width, height);
            game->OnResize(resizeEventArgs);
        }
        break;
        case WM_DESTROY:
        {
            // Quit the application.
            PostQuitMessage(0);
        }
        break;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }
    else
    {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    return 0;
}