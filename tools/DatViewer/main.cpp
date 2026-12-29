#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>

#include "bdefs.h"
#include "DatModel.h"
#include "DatRenderer.h"
#include "TexCache.h"
#include "Resource.h"

void* DefStdlithAlloc(uint32 size)
{
	return malloc(size);
}

void DefStdlithFree(void* ptr)
{
	free(ptr);
}

namespace
{
	const char *k_WndClass = "LithTechDatViewerWnd";
	const char *k_RegPath = "Software\\Monolith\\DatViewer";
	const float k_DefaultSpeed = 600.0f;
	const float k_MouseSensitivity = 0.0028f;
	const float k_MinFov = 30.0f;
	const float k_MaxFov = 120.0f;
	const float k_DefaultFov = 75.0f;
	const float k_FovStep = 5.0f;

	struct SViewerApp
	{
		HWND hWnd;
		HMENU hMainMenu;
		CDatRenderer renderer;
		SDatWorld world;
		bool hasWorld;

		std::string datPath;
		std::string projectDir;
		bool explicitProject;
		std::string screenshotPath;
		int exitAfterFrames;
		int renderFramesDone;

		SDatCameraState cam;
		SDatRenderOptions opts;
		float flySpeed;
		size_t viewpointIdx;

		bool rmbHeld;
		bool freeLookToggle;
		bool cursorCaptured;
		POINT restoreCursorPos;
		POINT captureAnchor;

		bool isFullscreen;
		DWORD savedStyle;
		DWORD savedExStyle;
		WINDOWPLACEMENT savedPlacement;

		uint64_t qpcFreq;
		uint64_t qpcLast;
		float fps;
		float fpsAccum;
		int fpsFrames;

		SViewerApp()
			: hWnd(NULL)
			, hMainMenu(NULL)
			, hasWorld(false)
			, explicitProject(false)
			, exitAfterFrames(0)
			, renderFramesDone(0)
			, flySpeed(k_DefaultSpeed)
			, viewpointIdx(0)
			, rmbHeld(false)
			, freeLookToggle(false)
			, cursorCaptured(false)
			, isFullscreen(false)
			, savedStyle(WS_OVERLAPPEDWINDOW)
			, savedExStyle(WS_EX_ACCEPTFILES)
			, qpcFreq(1)
			, qpcLast(0)
			, fps(0.0f)
			, fpsAccum(0.0f)
			, fpsFrames(0)
		{
			restoreCursorPos.x = 0;
			restoreCursorPos.y = 0;
			captureAnchor.x = 0;
			captureAnchor.y = 0;
			memset(&savedPlacement, 0, sizeof(savedPlacement));
			savedPlacement.length = sizeof(savedPlacement);
		}
	};

	SViewerApp g_App;

	std::string DirName(const std::string &path)
	{
		const size_t p = path.find_last_of("\\/");
		return (p == std::string::npos) ? std::string() : path.substr(0, p);
	}

	std::string BaseName(const std::string &path)
	{
		const size_t p = path.find_last_of("\\/");
		return (p == std::string::npos) ? path : path.substr(p + 1);
	}

	bool FileExistsA(const std::string &path)
	{
		if (path.empty()) return false;
		const DWORD attr = GetFileAttributesA(path.c_str());
		return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
	}

	bool DirExistsA(const std::string &path)
	{
		if (path.empty()) return false;
		const DWORD attr = GetFileAttributesA(path.c_str());
		return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
	}

	std::string LoadRegString(const char *valName)
	{
		HKEY hKey = NULL;
		if (RegOpenKeyExA(HKEY_CURRENT_USER, k_RegPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
			return "";
		char buf[MAX_PATH] = { 0 };
		DWORD cb = sizeof(buf);
		DWORD type = 0;
		std::string out;
		if (RegQueryValueExA(hKey, valName, NULL, &type, reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS && type == REG_SZ)
			out = buf;
		RegCloseKey(hKey);
		return out;
	}

	void SaveRegString(const char *valName, const std::string &val)
	{
		HKEY hKey = NULL;
		if (RegCreateKeyExA(HKEY_CURRENT_USER, k_RegPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS)
		{
			RegSetValueExA(hKey, valName, 0, REG_SZ, reinterpret_cast<const BYTE*>(val.c_str()), (DWORD)(val.size() + 1));
			RegCloseKey(hKey);
		}
	}

	void UpdateWindowTitle()
	{
		if (!g_App.hWnd) return;
		if (!g_App.hasWorld)
		{
			SetWindowTextA(g_App.hWnd, "LithTech .DAT Viewer (v85)");
			return;
		}
		char title[512];
		snprintf(title, sizeof(title), "LithTech .DAT Viewer - %s  [%u tris | Project: %s]",
			BaseName(g_App.datPath).c_str(),
			g_App.world.totalTriangles,
			g_App.projectDir.empty() ? "(auto)" : g_App.projectDir.c_str());
		SetWindowTextA(g_App.hWnd, title);
	}

	void UpdateMenuChecks()
	{
		if (!g_App.hWnd) return;
		HMENU hMenu = g_App.hMainMenu ? g_App.hMainMenu : GetMenu(g_App.hWnd);
		if (!hMenu) return;

		CheckMenuRadioItem(hMenu, ID_VIEW_TEXTURED_LM, ID_VIEW_UNLIT,
			ID_VIEW_TEXTURED_LM + (int)g_App.opts.viewMode, MF_BYCOMMAND);

		CheckMenuItem(hMenu, ID_VIEW_WIREFRAME, MF_BYCOMMAND | (g_App.opts.wireframe ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_SKYBOX, MF_BYCOMMAND | (g_App.opts.showSkybox ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_WORLDMODELS, MF_BYCOMMAND | (g_App.opts.showWorldModels ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_HIDDEN_WM, MF_BYCOMMAND | (g_App.opts.showHiddenWorldModels ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_POLYGRIDS, MF_BYCOMMAND | (g_App.opts.showPolyGrids ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_FOG, MF_BYCOMMAND | (g_App.opts.enableFog ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_ALPHATEST, MF_BYCOMMAND | (g_App.opts.enableAlphaTest ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_CULL, MF_BYCOMMAND | (g_App.opts.backfaceCull ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_SATURATE2X, MF_BYCOMMAND | (g_App.opts.saturate2x ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_HUD, MF_BYCOMMAND | (g_App.opts.showHUD ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_VIEW_FULLSCREEN, MF_BYCOMMAND | (g_App.isFullscreen ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_CAM_TOGGLE_MOUSELOOK, MF_BYCOMMAND | (g_App.freeLookToggle ? MF_CHECKED : MF_UNCHECKED));

		const float fov = g_App.opts.fovDegrees;
		CheckMenuItem(hMenu, ID_FOV_60, MF_BYCOMMAND | (fabsf(fov - 60.0f) < 0.1f ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_FOV_75, MF_BYCOMMAND | (fabsf(fov - 75.0f) < 0.1f ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_FOV_90, MF_BYCOMMAND | (fabsf(fov - 90.0f) < 0.1f ? MF_CHECKED : MF_UNCHECKED));
		CheckMenuItem(hMenu, ID_FOV_105, MF_BYCOMMAND | (fabsf(fov - 105.0f) < 0.1f ? MF_CHECKED : MF_UNCHECKED));
	}

	float ClampFov(float deg)
	{
		return (std::max)(k_MinFov, (std::min)(k_MaxFov, deg));
	}

	void ApplyViewpoint(size_t idx)
	{
		if (!g_App.hasWorld || g_App.world.viewpoints.empty())
			return;
		idx %= g_App.world.viewpoints.size();
		g_App.viewpointIdx = idx;
		const SDatViewpoint &vp = g_App.world.viewpoints[idx];
		g_App.cam.pos = vp.pos;
		g_App.cam.yaw = vp.yaw;
		g_App.cam.pitch = vp.pitch;
	}

	const char *CurrentViewpointLabel()
	{
		if (!g_App.hasWorld || g_App.world.viewpoints.empty())
			return "-";
		return g_App.world.viewpoints[g_App.viewpointIdx % g_App.world.viewpoints.size()].name.c_str();
	}

	void RenderCurrentFrame()
	{
		g_App.renderer.Render(g_App.cam, g_App.opts, g_App.fps, g_App.flySpeed, CurrentViewpointLabel());
	}

	void RecenterCursorAnchor()
	{
		if (!g_App.hWnd)
			return;
		RECT rc;
		GetClientRect(g_App.hWnd, &rc);
		POINT center = { (rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2 };
		ClientToScreen(g_App.hWnd, &center);
		SetCursorPos(center.x, center.y);
		if (!GetCursorPos(&g_App.captureAnchor))
			g_App.captureAnchor = center;
	}

	void UpdateMouseCapture()
	{
		const bool wantCapture = (GetForegroundWindow() == g_App.hWnd) && (g_App.rmbHeld || g_App.freeLookToggle);
		if (wantCapture && !g_App.cursorCaptured)
		{
			GetCursorPos(&g_App.restoreCursorPos);
			ShowCursor(FALSE);
			SetCapture(g_App.hWnd);
			RecenterCursorAnchor();
			g_App.cursorCaptured = true;
		}
		else if (!wantCapture && g_App.cursorCaptured)
		{
			ReleaseCapture();
			SetCursorPos(g_App.restoreCursorPos.x, g_App.restoreCursorPos.y);
			ShowCursor(TRUE);
			g_App.cursorCaptured = false;
		}
	}

	void SetFullscreen(bool enable)
	{
		if (!g_App.hWnd || enable == g_App.isFullscreen)
			return;

		if (enable)
		{
			g_App.savedStyle = (DWORD)GetWindowLongA(g_App.hWnd, GWL_STYLE);
			g_App.savedExStyle = (DWORD)GetWindowLongA(g_App.hWnd, GWL_EXSTYLE);
			g_App.savedPlacement.length = sizeof(g_App.savedPlacement);
			GetWindowPlacement(g_App.hWnd, &g_App.savedPlacement);

			MONITORINFO mi;
			memset(&mi, 0, sizeof(mi));
			mi.cbSize = sizeof(mi);
			GetMonitorInfoA(MonitorFromWindow(g_App.hWnd, MONITOR_DEFAULTTONEAREST), &mi);

			g_App.isFullscreen = true;
			g_App.opts.fullscreen = true;
			SetMenu(g_App.hWnd, NULL);
			SetWindowLongA(
				g_App.hWnd,
				GWL_STYLE,
				(g_App.savedStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU)) | WS_POPUP);
			SetWindowPos(
				g_App.hWnd,
				HWND_TOP,
				mi.rcMonitor.left,
				mi.rcMonitor.top,
				mi.rcMonitor.right - mi.rcMonitor.left,
				mi.rcMonitor.bottom - mi.rcMonitor.top,
				SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
		}
		else
		{
			g_App.isFullscreen = false;
			g_App.opts.fullscreen = false;
			SetWindowLongA(g_App.hWnd, GWL_STYLE, g_App.savedStyle);
			SetMenu(g_App.hWnd, g_App.hMainMenu);
			SetWindowPlacement(g_App.hWnd, &g_App.savedPlacement);
			SetWindowPos(
				g_App.hWnd,
				NULL,
				0, 0, 0, 0,
				SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		}

		RECT rc;
		GetClientRect(g_App.hWnd, &rc);
		if (rc.right > rc.left && rc.bottom > rc.top)
			g_App.renderer.Resize((uint32_t)(rc.right - rc.left), (uint32_t)(rc.bottom - rc.top));

		if (g_App.cursorCaptured)
			RecenterCursorAnchor();

		UpdateMenuChecks();
	}

	INT_PTR CALLBACK FovDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		static float s_initialFov = 75.0f;
		static bool s_syncing = false;

		switch (msg)
		{
		case WM_INITDIALOG:
		{
			s_initialFov = g_App.opts.fovDegrees;
			s_syncing = true;
			HWND hSlider = GetDlgItem(hDlg, IDC_FOV_SLIDER);
			SendMessageA(hSlider, TBM_SETRANGE, TRUE, MAKELPARAM((int)k_MinFov, (int)k_MaxFov));
			SendMessageA(hSlider, TBM_SETTICFREQ, 10, 0);
			SendMessageA(hSlider, TBM_SETPOS, TRUE, (LPARAM)(int)floorf(s_initialFov + 0.5f));
			char buf[32];
			sprintf(buf, "%.1f", s_initialFov);
			SetDlgItemTextA(hDlg, IDC_FOV_EDIT, buf);
			s_syncing = false;
			return TRUE;
		}

		case WM_HSCROLL:
		{
			if (!s_syncing && reinterpret_cast<HWND>(lParam) == GetDlgItem(hDlg, IDC_FOV_SLIDER))
			{
				const int pos = (int)SendMessageA(GetDlgItem(hDlg, IDC_FOV_SLIDER), TBM_GETPOS, 0, 0);
				const float fov = ClampFov((float)pos);
				g_App.opts.fovDegrees = fov;
				s_syncing = true;
				char buf[32];
				sprintf(buf, "%.0f", fov);
				SetDlgItemTextA(hDlg, IDC_FOV_EDIT, buf);
				s_syncing = false;
				RenderCurrentFrame();
			}
			return TRUE;
		}

		case WM_COMMAND:
			if (!s_syncing && LOWORD(wParam) == IDC_FOV_EDIT && HIWORD(wParam) == EN_CHANGE)
			{
				char buf[64] = { 0 };
				GetDlgItemTextA(hDlg, IDC_FOV_EDIT, buf, sizeof(buf));
				char *endPtr = NULL;
				const float v = (float)strtod(buf, &endPtr);
				if (endPtr != buf)
				{
					const float fov = ClampFov(v);
					g_App.opts.fovDegrees = fov;
					s_syncing = true;
					SendMessageA(GetDlgItem(hDlg, IDC_FOV_SLIDER), TBM_SETPOS, TRUE, (LPARAM)(int)floorf(fov + 0.5f));
					s_syncing = false;
					RenderCurrentFrame();
				}
				return TRUE;
			}
			if (LOWORD(wParam) == IDOK)
			{
				char buf[64] = { 0 };
				GetDlgItemTextA(hDlg, IDC_FOV_EDIT, buf, sizeof(buf));
				char *endPtr = NULL;
				const float v = (float)strtod(buf, &endPtr);
				if (endPtr != buf)
					g_App.opts.fovDegrees = ClampFov(v);
				EndDialog(hDlg, IDOK);
				return TRUE;
			}
			if (LOWORD(wParam) == IDCANCEL)
			{
				g_App.opts.fovDegrees = s_initialFov;
				RenderCurrentFrame();
				EndDialog(hDlg, IDCANCEL);
				return TRUE;
			}
			break;
		}
		return FALSE;
	}

	void PromptCustomFov()
	{
		g_App.rmbHeld = false;
		g_App.freeLookToggle = false;
		UpdateMouseCapture();
		DialogBoxA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(IDD_FOV_DIALOG), g_App.hWnd, FovDlgProc);
		UpdateMenuChecks();
	}

	void CopyTextToClipboard(HWND hWnd, const std::string &text)
	{
		if (text.empty())
			return;
		if (!OpenClipboard(hWnd))
			return;
		EmptyClipboard();
		HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
		if (hMem)
		{
			void *pDst = GlobalLock(hMem);
			if (pDst)
			{
				memcpy(pDst, text.c_str(), text.size() + 1);
				GlobalUnlock(hMem);
				SetClipboardData(CF_TEXT, hMem);
			}
			else
			{
				GlobalFree(hMem);
			}
		}
		CloseClipboard();
	}

	std::string GetEffectiveProjectRoot()
	{
		if (!g_App.projectDir.empty() && DirExistsA(g_App.projectDir))
			return g_App.projectDir;
		return DirName(g_App.datPath);
	}

	std::string ComputeRelPathFromRoot(const std::string &fullPath)
	{
		std::string root = GetEffectiveProjectRoot();
		while (!root.empty() && (root.back() == '\\' || root.back() == '/'))
			root.pop_back();
		if (!root.empty() && fullPath.size() > root.size() + 1)
		{
			if (_strnicmp(fullPath.c_str(), root.c_str(), root.size()) == 0 &&
				(fullPath[root.size()] == '\\' || fullPath[root.size()] == '/'))
			{
				return fullPath.substr(root.size() + 1);
			}
		}
		return fullPath;
	}

	void ComputeGridBakePaths(
		int gridIdx,
		const std::string &rootOverride,
		bool cubeMap,
		std::string &outRelPath,
		std::string &outFullPath)
	{
		std::string gridName = "CameraPos";
		int dupIdx = -1;
		const size_t nGrids = g_App.renderer.GetPolyGridCount();
		if (gridIdx >= 0 && (size_t)gridIdx < nGrids)
		{
			SDatPolyGrid info;
			if (g_App.renderer.GetPolyGridInfo((size_t)gridIdx, info))
			{
				gridName = info.name.empty() ? "PolyGrid" : info.name;
				int sameCount = 0;
				for (size_t j = 0; j < nGrids; ++j)
				{
					SDatPolyGrid other;
					if (g_App.renderer.GetPolyGridInfo(j, other))
					{
						const std::string on = other.name.empty() ? "PolyGrid" : other.name;
						if (_stricmp(on.c_str(), gridName.c_str()) == 0)
							++sameCount;
					}
				}
				if (sameCount > 1)
					dupIdx = gridIdx;
			}
		}

		outRelPath = CTexCache::BuildDefaultWaterEnvRelPath(g_App.datPath.c_str(), gridName.c_str(), dupIdx, cubeMap);
		std::string baseRoot = (!rootOverride.empty()) ? rootOverride : GetEffectiveProjectRoot();
		while (!baseRoot.empty() && (baseRoot.back() == '\\' || baseRoot.back() == '/'))
			baseRoot.pop_back();

		outFullPath = baseRoot.empty() ? outRelPath : (baseRoot + "\\" + outRelPath);
	}

	int FindNearestPolyGridIndex()
	{
		const size_t n = g_App.renderer.GetPolyGridCount();
		if (n == 0)
			return -1;
		int best = 0;
		float bestD2 = FLT_MAX;
		for (size_t i = 0; i < n; ++i)
		{
			SDatPolyGrid info;
			if (g_App.renderer.GetPolyGridInfo(i, info))
			{
				const float d2 = (info.pos - g_App.cam.pos).MagSqr();
				if (d2 < bestD2)
				{
					bestD2 = d2;
					best = (int)i;
				}
			}
		}
		return best;
	}

	bool BakeSourceToDtx(int gridIdx, uint32_t outSize, bool cubeMap, const char *pszFullPath, bool applyLive, std::string &outErr)
	{
		LTVector capPos = g_App.cam.pos;
		int32_t applyIdx = -1;
		if (gridIdx >= 0 && (size_t)gridIdx < g_App.renderer.GetPolyGridCount())
		{
			SDatPolyGrid info;
			if (g_App.renderer.GetPolyGridInfo((size_t)gridIdx, info))
			{
				capPos = info.pos;
				capPos.y += 2.5f;
				applyIdx = applyLive ? (int32_t)gridIdx : -1;
			}
		}
		return g_App.renderer.BakeWaterEnvMapDTX(capPos, outSize, cubeMap, g_App.opts, pszFullPath, applyIdx, outErr);
	}

	INT_PTR CALLBACK BakeEnvMapDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		static const uint32_t kSizes[4] = { 128u, 256u, 512u, 1024u };
		static bool s_syncing = false;

		auto isCubeSelected = [&]() -> bool
		{
			const int fSel = (int)SendMessageA(GetDlgItem(hDlg, IDC_BAKE_FORMAT_COMBO), CB_GETCURSEL, 0, 0);
			return (fSel == 1);
		};

		auto updatePathsForSelection = [&]()
		{
			HWND hGrid = GetDlgItem(hDlg, IDC_BAKE_GRID_COMBO);
			const int sel = (int)SendMessageA(hGrid, CB_GETCURSEL, 0, 0);
			const int gridIdx = (sel != CB_ERR) ? (int)SendMessageA(hGrid, CB_GETITEMDATA, (WPARAM)sel, 0) : -1;

			std::string relPath, fullPath;
			ComputeGridBakePaths(gridIdx, "", isCubeSelected(), relPath, fullPath);

			s_syncing = true;
			SetDlgItemTextA(hDlg, IDC_BAKE_OUT_EDIT, fullPath.c_str());
			SetDlgItemTextA(hDlg, IDC_BAKE_REL_EDIT, relPath.c_str());
			s_syncing = false;
			EnableWindow(GetDlgItem(hDlg, IDC_BAKE_PATCH_DAT_CHK), (gridIdx >= 0) ? TRUE : FALSE);

			if (gridIdx >= 0)
			{
				SDatPolyGrid info;
				if (g_App.renderer.GetPolyGridInfo((size_t)gridIdx, info))
				{
					char status[512];
					snprintf(status, sizeof(status), "Pos: (%.0f, %.0f, %.0f) | Current EnvMap: %s",
						info.pos.x, info.pos.y, info.pos.z,
						info.envMapName.empty() ? "(none)" : info.envMapName.c_str());
					SetDlgItemTextA(hDlg, IDC_BAKE_STATUS, status);
				}
			}
			else
			{
				char status[256];
				snprintf(status, sizeof(status), "Capture from current camera: (%.0f, %.0f, %.0f)",
					g_App.cam.pos.x, g_App.cam.pos.y, g_App.cam.pos.z);
				SetDlgItemTextA(hDlg, IDC_BAKE_STATUS, status);
			}
		};

		switch (msg)
		{
		case WM_INITDIALOG:
		{
			HWND hGrid = GetDlgItem(hDlg, IDC_BAKE_GRID_COMBO);
			const size_t nGrids = g_App.renderer.GetPolyGridCount();
			for (size_t i = 0; i < nGrids; ++i)
			{
				SDatPolyGrid info;
				if (!g_App.renderer.GetPolyGridInfo(i, info))
					continue;
				char label[256];
				snprintf(label, sizeof(label), "[%u] %s  (%.0f, %.0f, %.0f)",
					(unsigned)i,
					info.name.empty() ? "PolyGrid" : info.name.c_str(),
					info.pos.x, info.pos.y, info.pos.z);
				const int idx = (int)SendMessageA(hGrid, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
				SendMessageA(hGrid, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)i);
			}
			{
				char camLabel[128];
				snprintf(camLabel, sizeof(camLabel), "Current Camera Position (%.0f, %.0f, %.0f)",
					g_App.cam.pos.x, g_App.cam.pos.y, g_App.cam.pos.z);
				const int idx = (int)SendMessageA(hGrid, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(camLabel));
				SendMessageA(hGrid, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)-1);
			}

			const int nearest = FindNearestPolyGridIndex();
			SendMessageA(hGrid, CB_SETCURSEL, (WPARAM)((nearest >= 0) ? nearest : 0), 0);

			HWND hFmt = GetDlgItem(hDlg, IDC_BAKE_FORMAT_COMBO);
			SendMessageA(hFmt, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("2D Hemisphere (_env.dtx) [Recommended]"));
			SendMessageA(hFmt, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("6-Face CubeMap (DTX_CUBEMAP _cube.dtx)"));
			SendMessageA(hFmt, CB_SETCURSEL, 0, 0);

			HWND hSize = GetDlgItem(hDlg, IDC_BAKE_SIZE_COMBO);
			SendMessageA(hSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("128 x 128"));
			SendMessageA(hSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("256 x 256"));
			SendMessageA(hSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("512 x 512"));
			SendMessageA(hSize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("1024 x 1024 (Recommended)"));
			SendMessageA(hSize, CB_SETCURSEL, 3, 0);

			CheckDlgButton(hDlg, IDC_BAKE_PREVIEW_CHK, BST_CHECKED);
			CheckDlgButton(hDlg, IDC_BAKE_CLIPBOARD_CHK, BST_CHECKED);
			CheckDlgButton(hDlg, IDC_BAKE_PATCH_DAT_CHK, BST_CHECKED);
			updatePathsForSelection();
			return TRUE;
		}

		case WM_COMMAND:
			if ((LOWORD(wParam) == IDC_BAKE_GRID_COMBO || LOWORD(wParam) == IDC_BAKE_FORMAT_COMBO) &&
				HIWORD(wParam) == CBN_SELCHANGE)
			{
				updatePathsForSelection();
				return TRUE;
			}
			if (!s_syncing && LOWORD(wParam) == IDC_BAKE_OUT_EDIT && HIWORD(wParam) == EN_CHANGE)
			{
				char outBuf[MAX_PATH] = { 0 };
				GetDlgItemTextA(hDlg, IDC_BAKE_OUT_EDIT, outBuf, sizeof(outBuf));
				const std::string rel = ComputeRelPathFromRoot(outBuf);
				s_syncing = true;
				SetDlgItemTextA(hDlg, IDC_BAKE_REL_EDIT, rel.c_str());
				s_syncing = false;
				return TRUE;
			}
			if (LOWORD(wParam) == IDC_BAKE_COPY_REL)
			{
				char relBuf[MAX_PATH] = { 0 };
				GetDlgItemTextA(hDlg, IDC_BAKE_REL_EDIT, relBuf, sizeof(relBuf));
				CopyTextToClipboard(hDlg, relBuf);
				SetDlgItemTextA(hDlg, IDC_BAKE_STATUS, (std::string("Copied EnvMapName: ") + relBuf).c_str());
				return TRUE;
			}
			if (LOWORD(wParam) == IDC_BAKE_BROWSE)
			{
				char szFile[MAX_PATH] = { 0 };
				GetDlgItemTextA(hDlg, IDC_BAKE_OUT_EDIT, szFile, sizeof(szFile));
				OPENFILENAMEA ofn;
				memset(&ofn, 0, sizeof(ofn));
				ofn.lStructSize = sizeof(ofn);
				ofn.hwndOwner = hDlg;
				ofn.lpstrFilter = "LithTech Texture (*.dtx)\0*.dtx\0All Files (*.*)\0*.*\0";
				ofn.lpstrFile = szFile;
				ofn.nMaxFile = sizeof(szFile);
				ofn.lpstrDefExt = "dtx";
				ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT;
				std::string initDir = DirName(szFile);
				if (!initDir.empty())
					ofn.lpstrInitialDir = initDir.c_str();
				if (GetSaveFileNameA(&ofn))
					SetDlgItemTextA(hDlg, IDC_BAKE_OUT_EDIT, szFile);
				return TRUE;
			}
			if (LOWORD(wParam) == IDOK)
			{
				HWND hGrid = GetDlgItem(hDlg, IDC_BAKE_GRID_COMBO);
				const int gSel = (int)SendMessageA(hGrid, CB_GETCURSEL, 0, 0);
				const int gridIdx = (gSel != CB_ERR) ? (int)SendMessageA(hGrid, CB_GETITEMDATA, (WPARAM)gSel, 0) : -1;

				int sSel = (int)SendMessageA(GetDlgItem(hDlg, IDC_BAKE_SIZE_COMBO), CB_GETCURSEL, 0, 0);
				if (sSel < 0 || sSel >= 4) sSel = 3;
				const uint32_t outSize = kSizes[sSel];

				char outBuf[MAX_PATH] = { 0 };
				GetDlgItemTextA(hDlg, IDC_BAKE_OUT_EDIT, outBuf, sizeof(outBuf));
				if (!outBuf[0])
					return TRUE;

				const bool cubeMap = isCubeSelected();
				const bool applyLive = (IsDlgButtonChecked(hDlg, IDC_BAKE_PREVIEW_CHK) == BST_CHECKED);
				const bool copyClip = (IsDlgButtonChecked(hDlg, IDC_BAKE_CLIPBOARD_CHK) == BST_CHECKED);
				const bool patchDat = (gridIdx >= 0) && (IsDlgButtonChecked(hDlg, IDC_BAKE_PATCH_DAT_CHK) == BST_CHECKED);

				HCURSOR hOldCursor = SetCursor(LoadCursor(NULL, IDC_WAIT));
				std::string err;
				const bool ok = BakeSourceToDtx(gridIdx, outSize, cubeMap, outBuf, applyLive, err);
				SetCursor(hOldCursor);

				if (!ok)
				{
					MessageBoxA(hDlg, err.c_str(), "Bake Water EnvMap Error", MB_OK | MB_ICONERROR);
					return TRUE;
				}

				const std::string rel = ComputeRelPathFromRoot(outBuf);
				if (copyClip)
					CopyTextToClipboard(hDlg, rel);

				std::string patchNote;
				if (patchDat)
				{
					std::vector<SDatPolyGridEnvPatch> patches;
					patches.push_back(SDatPolyGridEnvPatch(gridIdx, rel));
					std::string patchErr;
					if (PatchDatPolyGridEnvMaps(g_App.datPath.c_str(), patches, true, patchErr))
					{
						if ((size_t)gridIdx < g_App.world.polyGrids.size())
							g_App.world.polyGrids[(size_t)gridIdx].envMapName = rel;
						patchNote = " | Patched into .dat (auto .bak)";
					}
					else
					{
						MessageBoxA(hDlg,
							(std::string("Baked .dtx successfully, but patching .dat failed:\r\n") + patchErr).c_str(),
							"Patch .dat Error", MB_OK | MB_ICONWARNING);
					}
				}

				WIN32_FILE_ATTRIBUTE_DATA fad;
				DWORD fileBytes = 0;
				if (GetFileAttributesExA(outBuf, GetFileExInfoStandard, &fad))
					fileBytes = fad.nFileSizeLow;

				char msgBuf[896];
				snprintf(msgBuf, sizeof(msgBuf), "Baked %ux%u %s DXT1 (%u bytes)%s%s\r\nEnvMapName: %s",
					outSize, outSize, cubeMap ? "CubeMap" : "2D EnvMap", (unsigned)fileBytes,
					copyClip ? " [Copied]" : "",
					patchNote.c_str(),
					rel.c_str());
				SetDlgItemTextA(hDlg, IDC_BAKE_STATUS, msgBuf);
				RenderCurrentFrame();
				return TRUE;
			}
			if (LOWORD(wParam) == IDCANCEL)
			{
				EndDialog(hDlg, IDCANCEL);
				return TRUE;
			}
			break;
		}
		return FALSE;
	}

	void PromptBakeWaterEnvMap()
	{
		if (!g_App.hasWorld)
		{
			MessageBoxA(g_App.hWnd, "Please open a compiled .dat map first.", "Bake Water EnvMap", MB_OK | MB_ICONINFORMATION);
			return;
		}
		g_App.rmbHeld = false;
		g_App.freeLookToggle = false;
		UpdateMouseCapture();
		DialogBoxA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(IDD_BAKE_ENVMAP_DIALOG), g_App.hWnd, BakeEnvMapDlgProc);
		UpdateMenuChecks();
	}

	void PromptBakeAllWaterEnvMaps(bool cubeMap, bool patchDat)
	{
		if (!g_App.hasWorld)
		{
			MessageBoxA(g_App.hWnd, "Please open a compiled .dat map first.", "Bake All Water EnvMaps", MB_OK | MB_ICONINFORMATION);
			return;
		}
		const size_t nGrids = g_App.renderer.GetPolyGridCount();
		if (nGrids == 0)
		{
			MessageBoxA(g_App.hWnd, "This .dat map has no PolyGrid objects.\r\nUse Tools -> Bake Water EnvMap to capture from current camera position.", "Bake All Water EnvMaps", MB_OK | MB_ICONINFORMATION);
			return;
		}

		g_App.rmbHeld = false;
		g_App.freeLookToggle = false;
		UpdateMouseCapture();

		HCURSOR hOldCursor = SetCursor(LoadCursor(NULL, IDC_WAIT));
		std::string summary;
		int successCount = 0;
		const size_t kMaxDisplayLines = 24u;
		size_t displayedLines = 0u;
		std::vector<SDatPolyGridEnvPatch> patches;
		patches.reserve(nGrids);

		for (size_t i = 0; i < nGrids; ++i)
		{
			std::string relPath, fullPath, err;
			ComputeGridBakePaths((int)i, "", cubeMap, relPath, fullPath);
			if (BakeSourceToDtx((int)i, 1024u, cubeMap, fullPath.c_str(), true, err))
			{
				++successCount;
				if (patchDat)
					patches.push_back(SDatPolyGridEnvPatch((int32_t)i, relPath));
				if (displayedLines < kMaxDisplayLines)
				{
					summary += "  - " + relPath + "\r\n";
					++displayedLines;
				}
			}
			else if (displayedLines < kMaxDisplayLines)
			{
				summary += "  - FAILED: " + err + "\r\n";
				++displayedLines;
			}
		}
		if (nGrids > kMaxDisplayLines)
		{
			char moreBuf[64];
			snprintf(moreBuf, sizeof(moreBuf), "  ... and %u more\r\n", (unsigned)(nGrids - kMaxDisplayLines));
			summary += moreBuf;
		}

		std::string patchMsg;
		if (patchDat && !patches.empty())
		{
			std::string patchErr;
			if (PatchDatPolyGridEnvMaps(g_App.datPath.c_str(), patches, true, patchErr))
			{
				for (size_t pi = 0; pi < patches.size(); ++pi)
				{
					const size_t gi = (size_t)patches[pi].polyGridIndex;
					if (gi < g_App.world.polyGrids.size())
						g_App.world.polyGrids[gi].envMapName = patches[pi].envMapName;
				}
				char pBuf[512];
				snprintf(pBuf, sizeof(pBuf), "\r\nPatched %u PolyGrid EnvMapName(s) directly into:\r\n  %s\r\n(Original backed up as .dat.bak if not already present)",
					(unsigned)patches.size(), g_App.datPath.c_str());
				patchMsg = pBuf;
			}
			else
			{
				patchMsg = std::string("\r\nWARNING: .dtx files saved, but .dat patch failed:\r\n  ") + patchErr;
			}
		}

		SetCursor(hOldCursor);
		RenderCurrentFrame();

		char headerPrefix[160];
		snprintf(headerPrefix, sizeof(headerPrefix), "Baked %d / %u PolyGrid EnvMap(s) (1024x1024 %s DXT1):\r\n\r\n",
			successCount, (unsigned)nGrids, cubeMap ? "CubeMap" : "2D");
		const std::string fullMsg = std::string(headerPrefix) + summary + patchMsg;
		MessageBoxA(g_App.hWnd, fullMsg.c_str(), patchDat ? "Bake All & Patch .dat" : "Bake All Water EnvMaps", MB_OK | MB_ICONINFORMATION);
	}

	bool OpenDatFile(const std::string &path, bool preserveCamera = false)
	{
		if (path.empty())
			return false;

		const SDatCameraState savedCam = g_App.cam;
		const size_t savedVp = g_App.viewpointIdx;

		SDatWorld newWorld;
		std::string err;
		if (!LoadDatWorld(path.c_str(), newWorld, err))
		{
			if (g_App.exitAfterFrames > 0)
				fprintf(stderr, "DatViewer load error: %s\n", err.c_str());
			else
				MessageBoxA(g_App.hWnd, err.c_str(), "DatViewer - Load Error", MB_OK | MB_ICONERROR);
			return false;
		}

		// Respect explicit project folder (-proj / Set Project Folder); otherwise auto-detect from .dat path
		if (!g_App.explicitProject || !DirExistsA(g_App.projectDir))
		{
			std::string detected = CTexCache::DetectProjectRootFromDat(path.c_str());
			if (!detected.empty())
			{
				g_App.projectDir = detected;
			}
			else if (g_App.projectDir.empty() || !DirExistsA(g_App.projectDir))
			{
				std::string regProj = LoadRegString("LastProjectDir");
				if (!regProj.empty() && DirExistsA(regProj))
					g_App.projectDir = regProj;
				else
					g_App.projectDir = DirName(path);
			}
		}

		g_App.world = std::move(newWorld);
		g_App.hasWorld = true;
		g_App.datPath = path;
		if (!g_App.projectDir.empty())
			SaveRegString("LastProjectDir", g_App.projectDir);

		const std::string datDir = DirName(path);
		g_App.renderer.UploadWorld(&g_App.world, g_App.projectDir.c_str(), datDir.c_str());

		if (preserveCamera)
		{
			g_App.cam = savedCam;
			if (!g_App.world.viewpoints.empty())
				g_App.viewpointIdx = savedVp % g_App.world.viewpoints.size();
		}
		else
		{
			ApplyViewpoint(0);
		}

		UpdateWindowTitle();
		UpdateMenuChecks();
		return true;
	}

	void PromptOpenDat()
	{
		const bool wasCaptured = g_App.cursorCaptured;
		g_App.rmbHeld = false;
		g_App.freeLookToggle = false;
		if (wasCaptured) UpdateMouseCapture();

		char szFile[MAX_PATH] = { 0 };
		OPENFILENAMEA ofn;
		memset(&ofn, 0, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = g_App.hWnd;
		ofn.lpstrFilter = "LithTech World (*.dat)\0*.dat\0All Files (*.*)\0*.*\0";
		ofn.lpstrFile = szFile;
		ofn.nMaxFile = sizeof(szFile);
		ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
		std::string initDir = DirName(g_App.datPath);
		if (!initDir.empty())
			ofn.lpstrInitialDir = initDir.c_str();

		if (GetOpenFileNameA(&ofn))
		{
			OpenDatFile(szFile, false);
		}
	}

	int CALLBACK BrowseCallbackProc(HWND hwnd, UINT uMsg, LPARAM lParam, LPARAM lpData)
	{
		if (uMsg == BFFM_INITIALIZED && lpData)
		{
			SendMessageA(hwnd, BFFM_SETSELECTIONA, TRUE, lpData);
		}
		return 0;
	}

	void PromptSetProjectFolder()
	{
		g_App.rmbHeld = false;
		g_App.freeLookToggle = false;
		UpdateMouseCapture();

		BROWSEINFOA bi;
		memset(&bi, 0, sizeof(bi));
		bi.hwndOwner = g_App.hWnd;
		bi.lpszTitle = "Select Project Root Folder (e.g. Game folder containing MAP/Textures):";
		bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
		bi.lpfn = BrowseCallbackProc;
		bi.lParam = reinterpret_cast<LPARAM>(g_App.projectDir.empty() ? NULL : g_App.projectDir.c_str());

		PIDLIST_ABSOLUTE pidl = SHBrowseForFolderA(&bi);
		if (pidl)
		{
			char szDir[MAX_PATH] = { 0 };
			if (SHGetPathFromIDListA(pidl, szDir) && szDir[0])
			{
				g_App.projectDir = szDir;
				g_App.explicitProject = true;
				SaveRegString("LastProjectDir", g_App.projectDir);
				if (g_App.hasWorld)
				{
					g_App.renderer.ReloadTextures(g_App.projectDir.c_str(), DirName(g_App.datPath).c_str());
				}
				UpdateWindowTitle();
			}
			CoTaskMemFree(pidl);
		}
	}

	void ShowControlsDialog()
	{
		MessageBoxA(g_App.hWnd,
			"Camera Controls:\r\n"
			"  - Hold Right Mouse Button (or Space to toggle): Look around\r\n"
			"  - W / A / S / D (or Arrow keys): Fly / Strafe\r\n"
			"  - E / Q (or PageUp / PageDown): Move Up / Down\r\n"
			"  - Shift: 3x Speed boost   |   Ctrl: 0.25x Precision\r\n"
			"  - Mouse Wheel (or + / -): Adjust fly speed\r\n"
			"  - , / . : Decrease / Increase FOV (-/+5 deg)   |   0: Reset FOV (75 deg)\r\n"
			"  - Tab / [: Jump to Next / Previous Camera or Spawn Point\r\n\r\n"
			"View & Debug Modes:\r\n"
			"  - 1: Textured + Lightmap (in-game look)\r\n"
			"  - 2: Lightmap Only (inspect shadows & lightmap seams)\r\n"
			"  - 3: Textured Unlit\r\n"
			"  - F1: Toggle HUD overlay\r\n"
			"  - F2: Toggle Skybox (DemoSkyWorldModel)\r\n"
			"  - F3: Toggle Wireframe\r\n"
			"  - F4: Toggle WorldModels\r\n"
			"  - F6: Toggle Fog\r\n"
			"  - F7: Toggle AlphaTest (AlphaRef cutout)\r\n"
			"  - F8: Toggle Backface Culling\r\n"
			"  - F9: Toggle Hidden WorldModels\r\n"
			"  - P: Toggle PolyGrids (Water / Waves)\r\n"
			"  - B: Bake Water EnvMap (DXT1 .dtx)\r\n"
			"  - F10: Toggle Lightmap Saturate 2x\r\n"
			"  - F11 / Alt+Enter: Toggle Fullscreen (Esc exits)\r\n"
			"  - R / F5: Reload current .dat from disk\r\n\r\n"
			"Drag & drop any compiled v85 .dat file onto the window to preview.",
			"DatViewer Controls",
			MB_OK | MB_ICONINFORMATION);
	}

	void StepSimulationAndRender()
	{
		uint64_t now = 0;
		QueryPerformanceCounter(reinterpret_cast<LARGE_INTEGER*>(&now));
		float dt = (g_App.qpcLast > 0)
			? (float)((double)(now - g_App.qpcLast) / (double)g_App.qpcFreq)
			: 0.016f;
		g_App.qpcLast = now;
		if (dt > 0.1f) dt = 0.1f;
		if (dt < 0.0001f) dt = 0.0001f;

		g_App.fpsAccum += dt;
		++g_App.fpsFrames;
		if (g_App.fpsAccum >= 0.25f)
		{
			g_App.fps = (float)g_App.fpsFrames / g_App.fpsAccum;
			g_App.fpsAccum = 0.0f;
			g_App.fpsFrames = 0;
		}

		const bool isActive = (GetForegroundWindow() == g_App.hWnd);
		if (isActive && g_App.cursorCaptured)
		{
			POINT cur = g_App.captureAnchor;
			GetCursorPos(&cur);
			const int dx = cur.x - g_App.captureAnchor.x;
			const int dy = cur.y - g_App.captureAnchor.y;
			if (dx != 0 || dy != 0)
			{
				g_App.cam.yaw += (float)dx * k_MouseSensitivity;
				g_App.cam.pitch -= (float)dy * k_MouseSensitivity;
				const float kMaxPitch = 1.55f;
				if (g_App.cam.pitch > kMaxPitch) g_App.cam.pitch = kMaxPitch;
				if (g_App.cam.pitch < -kMaxPitch) g_App.cam.pitch = -kMaxPitch;
				RecenterCursorAnchor();
			}
		}

		if (isActive && g_App.hasWorld && !(GetKeyState(VK_CONTROL) & 0x8000 && (GetKeyState('O') & 0x8000)))
		{
			LTVector right, up, forward;
			g_App.cam.GetBasis(right, up, forward);

			float moveFwd = 0.0f, moveRight = 0.0f, moveUp = 0.0f;
			if (GetAsyncKeyState('W') & 0x8000 || GetAsyncKeyState(VK_UP) & 0x8000) moveFwd += 1.0f;
			if (GetAsyncKeyState('S') & 0x8000 || GetAsyncKeyState(VK_DOWN) & 0x8000) moveFwd -= 1.0f;
			if (GetAsyncKeyState('D') & 0x8000 || GetAsyncKeyState(VK_RIGHT) & 0x8000) moveRight += 1.0f;
			if (GetAsyncKeyState('A') & 0x8000 || GetAsyncKeyState(VK_LEFT) & 0x8000) moveRight -= 1.0f;
			if (GetAsyncKeyState('E') & 0x8000 || GetAsyncKeyState(VK_PRIOR) & 0x8000) moveUp += 1.0f;
			if (GetAsyncKeyState('Q') & 0x8000 || GetAsyncKeyState(VK_NEXT) & 0x8000) moveUp -= 1.0f;

			if (moveFwd != 0.0f || moveRight != 0.0f || moveUp != 0.0f)
			{
				LTVector dir = forward * moveFwd + right * moveRight + LTVector(0.0f, 1.0f, 0.0f) * moveUp;
				if (dir.MagSqr() > 1e-6f)
					dir.Norm();

				float spd = g_App.flySpeed;
				if (GetAsyncKeyState(VK_SHIFT) & 0x8000) spd *= 3.0f;
				if (GetAsyncKeyState(VK_CONTROL) & 0x8000) spd *= 0.25f;

				g_App.cam.pos += dir * (spd * dt);
			}
		}

		if (g_App.hasWorld && g_App.opts.showPolyGrids)
			g_App.renderer.Update(dt);

		RenderCurrentFrame();
	}

	void HandleCommand(WORD cmdId)
	{
		switch (cmdId)
		{
		case ID_FILE_OPEN_DAT:
			PromptOpenDat();
			break;
		case ID_FILE_SET_PROJECT:
			PromptSetProjectFolder();
			break;
		case ID_FILE_RELOAD:
			if (!g_App.datPath.empty())
				OpenDatFile(g_App.datPath, true);
			break;
		case ID_FILE_EXIT:
			PostMessageA(g_App.hWnd, WM_CLOSE, 0, 0);
			break;
		case ID_VIEW_TEXTURED_LM:
			g_App.opts.viewMode = eView_TexturedLightmap;
			break;
		case ID_VIEW_LIGHTMAP_ONLY:
			g_App.opts.viewMode = eView_LightmapOnly;
			break;
		case ID_VIEW_UNLIT:
			g_App.opts.viewMode = eView_TexturedUnlit;
			break;
		case ID_VIEW_WIREFRAME:
			g_App.opts.wireframe = !g_App.opts.wireframe;
			break;
		case ID_VIEW_SKYBOX:
			g_App.opts.showSkybox = !g_App.opts.showSkybox;
			break;
		case ID_VIEW_WORLDMODELS:
			g_App.opts.showWorldModels = !g_App.opts.showWorldModels;
			break;
		case ID_VIEW_HIDDEN_WM:
			g_App.opts.showHiddenWorldModels = !g_App.opts.showHiddenWorldModels;
			break;
		case ID_VIEW_POLYGRIDS:
			g_App.opts.showPolyGrids = !g_App.opts.showPolyGrids;
			break;
		case ID_VIEW_FOG:
			g_App.opts.enableFog = !g_App.opts.enableFog;
			break;
		case ID_VIEW_ALPHATEST:
			g_App.opts.enableAlphaTest = !g_App.opts.enableAlphaTest;
			break;
		case ID_VIEW_CULL:
			g_App.opts.backfaceCull = !g_App.opts.backfaceCull;
			break;
		case ID_VIEW_SATURATE2X:
			g_App.opts.saturate2x = !g_App.opts.saturate2x;
			break;
		case ID_VIEW_HUD:
			g_App.opts.showHUD = !g_App.opts.showHUD;
			break;
		case ID_VIEW_FULLSCREEN:
			SetFullscreen(!g_App.isFullscreen);
			break;
		case ID_CAM_NEXT_VIEW:
			if (g_App.hasWorld && !g_App.world.viewpoints.empty())
				ApplyViewpoint((g_App.viewpointIdx + 1) % g_App.world.viewpoints.size());
			break;
		case ID_CAM_PREV_VIEW:
			if (g_App.hasWorld && !g_App.world.viewpoints.empty())
			{
				const size_t n = g_App.world.viewpoints.size();
				ApplyViewpoint((g_App.viewpointIdx + n - 1) % n);
			}
			break;
		case ID_CAM_TOGGLE_MOUSELOOK:
			g_App.freeLookToggle = !g_App.freeLookToggle;
			UpdateMouseCapture();
			break;
		case ID_CAM_RESET_SPEED:
			g_App.flySpeed = k_DefaultSpeed;
			break;
		case ID_FOV_60:
			g_App.opts.fovDegrees = 60.0f;
			break;
		case ID_FOV_75:
			g_App.opts.fovDegrees = 75.0f;
			break;
		case ID_FOV_90:
			g_App.opts.fovDegrees = 90.0f;
			break;
		case ID_FOV_105:
			g_App.opts.fovDegrees = 105.0f;
			break;
		case ID_FOV_DEC:
			g_App.opts.fovDegrees = ClampFov(g_App.opts.fovDegrees - k_FovStep);
			break;
		case ID_FOV_INC:
			g_App.opts.fovDegrees = ClampFov(g_App.opts.fovDegrees + k_FovStep);
			break;
		case ID_FOV_RESET:
			g_App.opts.fovDegrees = k_DefaultFov;
			break;
		case ID_FOV_CUSTOM:
			PromptCustomFov();
			break;
		case ID_TOOLS_BAKE_ENVMAP:
			PromptBakeWaterEnvMap();
			break;
		case ID_TOOLS_BAKE_ALL_ENVMAPS:
			PromptBakeAllWaterEnvMaps(false, false);
			break;
		case ID_TOOLS_BAKE_ALL_CUBEMAPS:
			PromptBakeAllWaterEnvMaps(true, false);
			break;
		case ID_TOOLS_BAKE_PATCH_ALL_2D:
			PromptBakeAllWaterEnvMaps(false, true);
			break;
		case ID_TOOLS_BAKE_PATCH_ALL_CUBE:
			PromptBakeAllWaterEnvMaps(true, true);
			break;
		case ID_HELP_CONTROLS:
			ShowControlsDialog();
			break;
		default:
			break;
		}
		UpdateMenuChecks();
	}

	LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
	{
		switch (msg)
		{
		case WM_SIZE:
			if (wParam != SIZE_MINIMIZED)
			{
				const uint32_t w = LOWORD(lParam);
				const uint32_t h = HIWORD(lParam);
				g_App.renderer.Resize(w, h);
			}
			return 0;

		case WM_RBUTTONDOWN:
			SetFocus(hWnd);
			g_App.rmbHeld = true;
			UpdateMouseCapture();
			return 0;

		case WM_RBUTTONUP:
			g_App.rmbHeld = false;
			UpdateMouseCapture();
			return 0;

		case WM_KILLFOCUS:
		case WM_ACTIVATE:
			if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE))
			{
				g_App.rmbHeld = false;
				g_App.freeLookToggle = false;
				UpdateMouseCapture();
			}
			return 0;

		case WM_MOUSEWHEEL:
		{
			const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
			if (delta > 0)
				g_App.flySpeed = (std::min)(20000.0f, g_App.flySpeed * 1.25f);
			else if (delta < 0)
				g_App.flySpeed = (std::max)(20.0f, g_App.flySpeed / 1.25f);
			return 0;
		}

		case WM_DROPFILES:
		{
			HDROP hDrop = reinterpret_cast<HDROP>(wParam);
			char szFile[MAX_PATH] = { 0 };
			if (DragQueryFileA(hDrop, 0, szFile, sizeof(szFile)))
			{
				OpenDatFile(szFile, false);
			}
			DragFinish(hDrop);
			return 0;
		}

		case WM_COMMAND:
			HandleCommand(LOWORD(wParam));
			return 0;

		case WM_KEYDOWN:
		{
			const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
			if (ctrl && wParam == 'O') { HandleCommand(ID_FILE_OPEN_DAT); return 0; }
			switch (wParam)
			{
			case '1': HandleCommand(ID_VIEW_TEXTURED_LM); return 0;
			case '2': HandleCommand(ID_VIEW_LIGHTMAP_ONLY); return 0;
			case '3': HandleCommand(ID_VIEW_UNLIT); return 0;
			case 'B': HandleCommand(ID_TOOLS_BAKE_ENVMAP); return 0;
			case 'P': HandleCommand(ID_VIEW_POLYGRIDS); return 0;
			case 'R':
			case VK_F5: HandleCommand(ID_FILE_RELOAD); return 0;
			case VK_F1: HandleCommand(ID_VIEW_HUD); return 0;
			case VK_F2: HandleCommand(ID_VIEW_SKYBOX); return 0;
			case VK_F3: HandleCommand(ID_VIEW_WIREFRAME); return 0;
			case VK_F4: HandleCommand(ID_VIEW_WORLDMODELS); return 0;
			case VK_F6: HandleCommand(ID_VIEW_FOG); return 0;
			case VK_F7: HandleCommand(ID_VIEW_ALPHATEST); return 0;
			case VK_F8: HandleCommand(ID_VIEW_CULL); return 0;
			case VK_F9: HandleCommand(ID_VIEW_HIDDEN_WM); return 0;
			case VK_F10:
				if ((lParam & (1 << 30)) == 0)
					HandleCommand(ID_VIEW_SATURATE2X);
				return 0;
			case VK_F11: HandleCommand(ID_VIEW_FULLSCREEN); return 0;
			case VK_TAB: HandleCommand(ID_CAM_NEXT_VIEW); return 0;
			case VK_OEM_4: HandleCommand(ID_CAM_PREV_VIEW); return 0; // '['
			case VK_OEM_6: HandleCommand(ID_CAM_NEXT_VIEW); return 0; // ']'
			case VK_OEM_COMMA: HandleCommand(ID_FOV_DEC); return 0;
			case VK_OEM_PERIOD: HandleCommand(ID_FOV_INC); return 0;
			case '0':
			case VK_NUMPAD0: HandleCommand(ID_FOV_RESET); return 0;
			case VK_SPACE: HandleCommand(ID_CAM_TOGGLE_MOUSELOOK); return 0;
			case VK_OEM_PLUS:
			case VK_ADD:
				g_App.flySpeed = (std::min)(20000.0f, g_App.flySpeed * 1.25f);
				return 0;
			case VK_OEM_MINUS:
			case VK_SUBTRACT:
				g_App.flySpeed = (std::max)(20.0f, g_App.flySpeed / 1.25f);
				return 0;
			case VK_ESCAPE:
				if (g_App.freeLookToggle || g_App.rmbHeld)
				{
					g_App.freeLookToggle = false;
					g_App.rmbHeld = false;
					UpdateMouseCapture();
					UpdateMenuChecks();
				}
				else if (g_App.isFullscreen)
				{
					SetFullscreen(false);
				}
				return 0;
			default:
				break;
			}
			break;
		}

		case WM_SYSKEYDOWN:
			if (wParam == VK_F10)
			{
				if ((lParam & (1 << 30)) == 0)
					HandleCommand(ID_VIEW_SATURATE2X);
				return 0;
			}
			if (wParam == VK_RETURN && (lParam & (1 << 29)) != 0 && (lParam & (1 << 30)) == 0)
			{
				HandleCommand(ID_VIEW_FULLSCREEN);
				return 0;
			}
			break;

		case WM_SYSKEYUP:
			if (wParam == VK_F10)
				return 0;
			break;

		case WM_MENUCHAR:
			if (LOWORD(wParam) == VK_RETURN)
				return MAKELRESULT(0, MNC_CLOSE);
			break;

		case WM_DESTROY:
			g_App.rmbHeld = false;
			g_App.freeLookToggle = false;
			UpdateMouseCapture();
			PostQuitMessage(0);
			return 0;
		}

		return DefWindowProcA(hWnd, msg, wParam, lParam);
	}

	void ParseCliArgs(int argc, LPSTR *argv, std::string &outDatPath, std::string &outProjDir, std::string &outScreenshot, int &outMode, int &outViewpoint, float &outFov, bool &outFullscreen, bool &hasCustomPos, LTVector &customPos, bool &hasCustomLook, float &customYawDeg, float &customPitchDeg, bool &outBakeEnvMap, bool &outBakeCubeMap, bool &outPatchDat, uint32_t &outBakeSize, std::string &outBakeGrid, std::string &outBakeOut)
	{
		std::string runWorldArg;
		std::vector<std::string> rezPaths;

		for (int i = 1; i < argc; ++i)
		{
			const char *arg = argv[i];
			if (!arg || !arg[0]) continue;

			if ((_stricmp(arg, "-proj") == 0 || _stricmp(arg, "-project") == 0) && (i + 1 < argc))
			{
				outProjDir = argv[++i];
			}
			else if (_stricmp(arg, "--screenshot") == 0 && (i + 1 < argc))
			{
				outScreenshot = argv[++i];
			}
			else if (_stricmp(arg, "--bake-envmap") == 0)
			{
				outBakeEnvMap = true;
			}
			else if (_stricmp(arg, "--bake-cubemap") == 0)
			{
				outBakeEnvMap = true;
				outBakeCubeMap = true;
			}
			else if (_stricmp(arg, "--bake-format") == 0 && (i + 1 < argc))
			{
				const char *fmt = argv[++i];
				if (_stricmp(fmt, "cube") == 0 || _stricmp(fmt, "cubemap") == 0)
					outBakeCubeMap = true;
				else if (_stricmp(fmt, "2d") == 0)
					outBakeCubeMap = false;
			}
			else if (_stricmp(arg, "--bake-size") == 0 && (i + 1 < argc))
			{
				outBakeSize = (uint32_t)atoi(argv[++i]);
			}
			else if (_stricmp(arg, "--bake-grid") == 0 && (i + 1 < argc))
			{
				outBakeGrid = argv[++i];
			}
			else if (_stricmp(arg, "--bake-out") == 0 && (i + 1 < argc))
			{
				outBakeOut = argv[++i];
			}
			else if (_stricmp(arg, "--patch-dat") == 0)
			{
				outPatchDat = true;
			}
			else if (_stricmp(arg, "--mode") == 0 && (i + 1 < argc))
			{
				outMode = atoi(argv[++i]);
			}
			else if (_stricmp(arg, "--viewpoint") == 0 && (i + 1 < argc))
			{
				outViewpoint = atoi(argv[++i]);
			}
			else if (_stricmp(arg, "--fov") == 0 && (i + 1 < argc))
			{
				outFov = (float)atof(argv[++i]);
			}
			else if (_stricmp(arg, "--pos") == 0 && (i + 3 < argc))
			{
				hasCustomPos = true;
				customPos.x = (float)atof(argv[++i]);
				customPos.y = (float)atof(argv[++i]);
				customPos.z = (float)atof(argv[++i]);
			}
			else if (_stricmp(arg, "--look") == 0 && (i + 2 < argc))
			{
				hasCustomLook = true;
				customYawDeg = (float)atof(argv[++i]);
				customPitchDeg = (float)atof(argv[++i]);
			}
			else if (_stricmp(arg, "--fullscreen") == 0)
			{
				outFullscreen = true;
			}
			else if (_stricmp(arg, "--nopolygrids") == 0)
			{
				g_App.opts.showPolyGrids = false;
			}
			else if (_stricmp(arg, "--nocull") == 0)
			{
				g_App.opts.backfaceCull = false;
			}
			else if (_stricmp(arg, "--nofrustum") == 0)
			{
				g_App.opts.frustumCull = false;
			}
			else if (_stricmp(arg, "--wire") == 0)
			{
				g_App.opts.wireframe = true;
			}
			else if (_stricmp(arg, "-rez") == 0 && (i + 1 < argc))
			{
				rezPaths.push_back(argv[++i]);
			}
			else if (_stricmp(arg, "+runworld") == 0 && (i + 1 < argc))
			{
				runWorldArg = argv[++i];
			}
			else if (arg[0] != '-' && arg[0] != '+')
			{
				if (outDatPath.empty())
					outDatPath = arg;
			}
		}

		if (outDatPath.empty() && !runWorldArg.empty())
		{
			std::string rel = runWorldArg;
			if (rel.size() < 4 || _stricmp(rel.c_str() + rel.size() - 4, ".dat") != 0)
				rel += ".dat";

			if (FileExistsA(rel))
			{
				outDatPath = rel;
			}
			else
			{
				for (size_t ri = 0; ri < rezPaths.size(); ++ri)
				{
					if (!DirExistsA(rezPaths[ri])) continue;
					std::string cand = rezPaths[ri] + "\\" + rel;
					if (FileExistsA(cand))
					{
						outDatPath = cand;
						if (outProjDir.empty())
							outProjDir = rezPaths[ri];
						break;
					}
				}
			}
		}
	}
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow)
{
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	INITCOMMONCONTROLSEX icex;
	memset(&icex, 0, sizeof(icex));
	icex.dwSize = sizeof(icex);
	icex.dwICC = ICC_BAR_CLASSES;
	InitCommonControlsEx(&icex);

	WNDCLASSEXA wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
	wc.lpszMenuName = MAKEINTRESOURCEA(IDR_MAIN_MENU);
	wc.lpszClassName = k_WndClass;
	if (!RegisterClassExA(&wc))
	{
		CoUninitialize();
		return 1;
	}

	const int winW = 1280;
	const int winH = 720;
	const int scrW = GetSystemMetrics(SM_CXSCREEN);
	const int scrH = GetSystemMetrics(SM_CYSCREEN);
	const int winX = (scrW > winW) ? ((scrW - winW) / 2) : 0;
	const int winY = (scrH > winH) ? ((scrH - winH) / 2) : 0;

	g_App.hWnd = CreateWindowExA(
		WS_EX_ACCEPTFILES,
		k_WndClass,
		"LithTech .DAT Viewer (v85)",
		WS_OVERLAPPEDWINDOW | WS_VISIBLE,
		winX, winY, winW, winH,
		NULL, NULL, hInstance, NULL);

	if (!g_App.hWnd)
	{
		CoUninitialize();
		return 1;
	}
	g_App.hMainMenu = GetMenu(g_App.hWnd);

	if (!g_App.renderer.Init(g_App.hWnd))
	{
		MessageBoxA(g_App.hWnd, "Failed to initialize Direct3D 9 device.", "DatViewer Error", MB_OK | MB_ICONERROR);
		DestroyWindow(g_App.hWnd);
		CoUninitialize();
		return 1;
	}

	QueryPerformanceFrequency(reinterpret_cast<LARGE_INTEGER*>(&g_App.qpcFreq));
	QueryPerformanceCounter(reinterpret_cast<LARGE_INTEGER*>(&g_App.qpcLast));

	std::string cliDat, cliProj, cliScreenshot;
	int cliMode = -1;
	int cliViewpoint = -1;
	float cliFov = -1.0f;
	bool cliFullscreen = false;
	bool hasCustomPos = false;
	LTVector customPos(0.0f, 0.0f, 0.0f);
	bool hasCustomLook = false;
	float customYawDeg = 0.0f, customPitchDeg = 0.0f;
	bool cliBakeEnvMap = false;
	bool cliBakeCubeMap = false;
	bool cliPatchDat = false;
	uint32_t cliBakeSize = 1024u;
	std::string cliBakeGrid = "all";
	std::string cliBakeOut;
	int argc = 0;
	LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (wargv)
	{
		std::vector<std::string> argStrs(argc);
		std::vector<LPSTR> argv(argc);
		for (int i = 0; i < argc; ++i)
		{
			const int len = WideCharToMultiByte(CP_ACP, 0, wargv[i], -1, NULL, 0, NULL, NULL);
			if (len > 0)
			{
				argStrs[i].resize(len);
				WideCharToMultiByte(CP_ACP, 0, wargv[i], -1, &argStrs[i][0], len, NULL, NULL);
			}
			argv[i] = const_cast<LPSTR>(argStrs[i].c_str());
		}
		ParseCliArgs(argc, argv.data(), cliDat, cliProj, cliScreenshot, cliMode, cliViewpoint, cliFov, cliFullscreen, hasCustomPos, customPos, hasCustomLook, customYawDeg, customPitchDeg, cliBakeEnvMap, cliBakeCubeMap, cliPatchDat, cliBakeSize, cliBakeGrid, cliBakeOut);
		LocalFree(wargv);
	}

	if (cliBakeSize != 128u && cliBakeSize != 256u && cliBakeSize != 512u && cliBakeSize != 1024u)
		cliBakeSize = 1024u;

	if (cliMode >= 0 && cliMode <= 2)
		g_App.opts.viewMode = static_cast<EDatViewMode>(cliMode);
	if (cliFov > 0.0f)
		g_App.opts.fovDegrees = ClampFov(cliFov);
	if (!cliScreenshot.empty() || cliBakeEnvMap || cliPatchDat)
	{
		g_App.screenshotPath = cliScreenshot;
		g_App.exitAfterFrames = cliScreenshot.empty() ? 0 : 3;
	}

	if (!cliProj.empty() && DirExistsA(cliProj))
	{
		g_App.projectDir = cliProj;
		g_App.explicitProject = true;
	}

	if (!cliDat.empty())
	{
		if (!OpenDatFile(cliDat, false) && (g_App.exitAfterFrames > 0 || cliBakeEnvMap || cliPatchDat))
		{
			DestroyWindow(g_App.hWnd);
			g_App.renderer.Term();
			CoUninitialize();
			return 2;
		}
		if (cliViewpoint >= 0)
			ApplyViewpoint((size_t)cliViewpoint);
		if (hasCustomPos)
			g_App.cam.pos = customPos;
		if (hasCustomLook)
		{
			const float kD2R = 3.14159265358979323846f / 180.0f;
			g_App.cam.yaw = customYawDeg * kD2R;
			g_App.cam.pitch = LTCLAMP(customPitchDeg * kD2R, -1.55f, 1.55f);
		}
	}
	else
		UpdateMenuChecks();

	ShowWindow(g_App.hWnd, nCmdShow);
	UpdateWindow(g_App.hWnd);
	if (cliFullscreen)
		SetFullscreen(true);

	if ((cliBakeEnvMap || cliPatchDat) && g_App.hasWorld)
	{
		const size_t nGrids = g_App.renderer.GetPolyGridCount();
		std::vector<int> targets;
		if (_stricmp(cliBakeGrid.c_str(), "cam") == 0 || (nGrids == 0 && _stricmp(cliBakeGrid.c_str(), "all") == 0))
		{
			targets.push_back(-1);
		}
		else if (_stricmp(cliBakeGrid.c_str(), "all") == 0)
		{
			for (size_t i = 0; i < nGrids; ++i)
				targets.push_back((int)i);
		}
		else
		{
			int found = -1;
			for (size_t i = 0; i < nGrids; ++i)
			{
				SDatPolyGrid info;
				if (g_App.renderer.GetPolyGridInfo(i, info) && _stricmp(info.name.c_str(), cliBakeGrid.c_str()) == 0)
				{
					found = (int)i;
					break;
				}
			}
			if (found < 0 && isdigit(static_cast<unsigned char>(cliBakeGrid[0])))
			{
				const int idx = atoi(cliBakeGrid.c_str());
				if (idx >= 0 && (size_t)idx < nGrids)
					found = idx;
			}
			if (found >= 0)
				targets.push_back(found);
		}

		bool allOk = !targets.empty();
		std::vector<SDatPolyGridEnvPatch> cliPatches;
		for (size_t ti = 0; ti < targets.size(); ++ti)
		{
			std::string relPath, fullPath, err;
			const bool isSingleFileOut = (targets.size() == 1 && !cliBakeOut.empty() &&
				cliBakeOut.size() >= 4 && _stricmp(cliBakeOut.c_str() + cliBakeOut.size() - 4, ".dtx") == 0);
			if (isSingleFileOut)
			{
				fullPath = cliBakeOut;
				relPath = ComputeRelPathFromRoot(fullPath);
			}
			else
			{
				ComputeGridBakePaths(targets[ti], cliBakeOut, cliBakeCubeMap, relPath, fullPath);
			}

			if (cliBakeEnvMap)
			{
				if (!BakeSourceToDtx(targets[ti], cliBakeSize, cliBakeCubeMap, fullPath.c_str(), true, err))
				{
					fprintf(stderr, "BakeWaterEnvMap failed: %s\n", err.c_str());
					allOk = false;
					continue;
				}
			}
			else if (!FileExistsA(fullPath))
			{
				fprintf(stderr, "Patch .dat missing texture file: %s\n", fullPath.c_str());
				allOk = false;
				continue;
			}

			if (cliPatchDat && targets[ti] >= 0)
				cliPatches.push_back(SDatPolyGridEnvPatch(targets[ti], relPath));
		}

		if (cliPatchDat && allOk && !cliPatches.empty())
		{
			std::string patchErr;
			if (!PatchDatPolyGridEnvMaps(g_App.datPath.c_str(), cliPatches, true, patchErr))
			{
				fprintf(stderr, "PatchDatPolyGridEnvMaps failed: %s\n", patchErr.c_str());
				allOk = false;
			}
		}

		if (cliScreenshot.empty())
		{
			DestroyWindow(g_App.hWnd);
			g_App.renderer.Term();
			CoUninitialize();
			return allOk ? 0 : 3;
		}
		if (!allOk)
		{
			DestroyWindow(g_App.hWnd);
			g_App.renderer.Term();
			CoUninitialize();
			return 3;
		}
	}

	MSG msg;
	memset(&msg, 0, sizeof(msg));
	while (msg.message != WM_QUIT)
	{
		while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
		{
			if (msg.message == WM_QUIT)
				break;
			TranslateMessage(&msg);
			DispatchMessageA(&msg);
		}
		if (msg.message == WM_QUIT)
			break;

		if (!IsIconic(g_App.hWnd))
		{
			StepSimulationAndRender();
			if (g_App.exitAfterFrames > 0)
			{
				++g_App.renderFramesDone;
				if (g_App.renderFramesDone >= g_App.exitAfterFrames)
				{
					if (!g_App.screenshotPath.empty())
						g_App.renderer.SaveBackBufferBMP(g_App.screenshotPath.c_str());
					DestroyWindow(g_App.hWnd);
					break;
				}
			}
		}
		else
			Sleep(20);
	}

	g_App.renderer.Term();
	CoUninitialize();
	return (msg.message == WM_QUIT) ? (int)msg.wParam : 0;
}
