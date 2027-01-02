#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include "DtxApp.h"
#include "DtxUtils.h"
#include "resource.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace
{
	CDtxApp* g_pApp = nullptr;
	bool g_IsResizing = false;
	UINT g_PendingResizeW = 0;
	UINT g_PendingResizeH = 0;

	LRESULT CALLBACK MainWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
			return TRUE;

		switch (msg)
		{
		case WM_SIZE:
			if (wParam != SIZE_MINIMIZED)
			{
				g_PendingResizeW = LOWORD(lParam);
				g_PendingResizeH = HIWORD(lParam);
				if (!g_IsResizing && g_pApp)
				{
					g_pApp->OnResize(g_PendingResizeW, g_PendingResizeH);
					g_PendingResizeW = 0;
					g_PendingResizeH = 0;
				}
			}
			return 0;

		case WM_ENTERSIZEMOVE:
			g_IsResizing = true;
			return 0;

		case WM_EXITSIZEMOVE:
			g_IsResizing = false;
			if (g_pApp && g_PendingResizeW > 0 && g_PendingResizeH > 0)
			{
				g_pApp->OnResize(g_PendingResizeW, g_PendingResizeH);
				g_PendingResizeW = 0;
				g_PendingResizeH = 0;
			}
			return 0;

		case WM_DROPFILES:
			if (g_pApp)
				g_pApp->OnDropFiles(reinterpret_cast<HDROP>(wParam));
			return 0;

		case WM_SYSCOMMAND:
			if ((wParam & 0xfff0) == SC_KEYMENU) // Disable Alt menu beep/focus hijack
				return 0;
			break;

		case WM_DESTROY:
			::PostQuitMessage(0);
			return 0;
		}
		return ::DefWindowProcW(hWnd, msg, wParam, lParam);
	}
} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow)
{
	::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	ImGui_ImplWin32_EnableDpiAwareness();

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
	wc.lpfnWndProc = MainWndProc;
	wc.hInstance = hInstance;
	wc.hIcon = ::LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_DTXVIEW));
	wc.hIconSm = ::LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_DTXVIEW));
	wc.hCursor = ::LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
	wc.lpszClassName = L"LithTechDtxViewWndClass";
	if (!::RegisterClassExW(&wc))
	{
		::CoUninitialize();
		return 1;
	}

	const int winW = 1440;
	const int winH = 900;
	const int scrW = ::GetSystemMetrics(SM_CXSCREEN);
	const int scrH = ::GetSystemMetrics(SM_CYSCREEN);
	const int posX = (scrW > winW) ? ((scrW - winW) / 2) : 40;
	const int posY = (scrH > winH) ? ((scrH - winH) / 2) : 40;

	HWND hWnd = ::CreateWindowExW(
		WS_EX_ACCEPTFILES,
		wc.lpszClassName,
		L"DTX Texture Viewer",
		WS_OVERLAPPEDWINDOW,
		posX, posY, winW, winH,
		nullptr, nullptr, hInstance, nullptr);
	if (!hWnd)
	{
		::UnregisterClassW(wc.lpszClassName, hInstance);
		::CoUninitialize();
		return 1;
	}

	::DragAcceptFiles(hWnd, TRUE);

	CDtxApp app;
	g_pApp = &app;

	std::string initErr;
	if (!app.Init(hWnd, initErr))
	{
		::MessageBoxW(hWnd, dtxu::Utf8ToWide(initErr).c_str(), L"DtxView Error", MB_OK | MB_ICONERROR);
		g_pApp = nullptr;
		::DestroyWindow(hWnd);
		::UnregisterClassW(wc.lpszClassName, hInstance);
		::CoUninitialize();
		return 1;
	}

	// Parse Unicode command line argument (file or folder)
	int argc = 0;
	LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	if (argv)
	{
		if (argc > 1 && argv[1] && argv[1][0] != L'\0')
		{
			const std::wstring argW(argv[1]);
			const std::string argUtf8 = dtxu::WideToUtf8(argW);
			if (dtxu::IsDirectoryW(argW))
				app.OpenFolder(argUtf8, true);
			else
				app.OpenDtxFile(argUtf8, true);
		}
		::LocalFree(argv);
	}

	::ShowWindow(hWnd, nCmdShow);
	::UpdateWindow(hWnd);

	MSG msg = {};
	while (msg.message != WM_QUIT)
	{
		if (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE))
		{
			::TranslateMessage(&msg);
			::DispatchMessageW(&msg);
			continue;
		}

		if (app.WantsQuit())
		{
			::DestroyWindow(hWnd);
			continue;
		}

		if (::IsIconic(hWnd))
		{
			::Sleep(25);
			continue;
		}

		app.RenderFrame();
	}

	app.Shutdown();
	g_pApp = nullptr;
	::UnregisterClassW(wc.lpszClassName, hInstance);
	::CoUninitialize();
	return 0;
}
