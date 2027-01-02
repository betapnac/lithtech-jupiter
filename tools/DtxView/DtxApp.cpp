#include "DtxApp.h"
#include "DtxExporter.h"
#include "DtxUtils.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
	template <typename T>
	class TComPtr
	{
	public:
		TComPtr() : m_ptr(nullptr) {}
		~TComPtr() { Reset(); }
		TComPtr(const TComPtr&) = delete;
		TComPtr& operator=(const TComPtr&) = delete;
		T* Get() const { return m_ptr; }
		T* operator->() const { return m_ptr; }
		T** Put() { Reset(); return &m_ptr; }
		void Reset() { if (m_ptr) { m_ptr->Release(); m_ptr = nullptr; } }
	private:
		T* m_ptr;
	};

	void CopyTextToClipboard(HWND hWnd, const std::string& utf8)
	{
		if (utf8.empty())
			return;
		const std::wstring w = dtxu::Utf8ToWide(utf8);
		if (!::OpenClipboard(hWnd))
			return;
		::EmptyClipboard();
		const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
		HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
		if (hMem)
		{
			void* dst = ::GlobalLock(hMem);
			if (dst)
			{
				std::memcpy(dst, w.c_str(), bytes);
				::GlobalUnlock(hMem);
				::SetClipboardData(CF_UNICODETEXT, hMem);
			}
			else
			{
				::GlobalFree(hMem);
			}
		}
		::CloseClipboard();
	}

	bool ContainsCaseInsensitive(const std::string& haystack, const char* needle)
	{
		if (!needle || !needle[0])
			return true;
		const size_t nlen = std::strlen(needle);
		if (nlen > haystack.size())
			return false;
		for (size_t i = 0; i + nlen <= haystack.size(); ++i)
		{
			bool match = true;
			for (size_t j = 0; j < nlen; ++j)
			{
				if (std::tolower((unsigned char)haystack[i + j]) != std::tolower((unsigned char)needle[j]))
				{
					match = false;
					break;
				}
			}
			if (match)
				return true;
		}
		return false;
	}

	void ScanDtxDirectoryW(
		const std::wstring& rootDir,
		const std::wstring& relPrefix,
		bool recursive,
		std::vector<SBrowserFileEntry>& outEntries)
	{
		const std::wstring pattern = rootDir + L"\\*";
		WIN32_FIND_DATAW fd = {};
		HANDLE hFind = ::FindFirstFileW(pattern.c_str(), &fd);
		if (hFind == INVALID_HANDLE_VALUE)
			return;

		do
		{
			if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
				continue;

			const std::wstring fullW = rootDir + L"\\" + fd.cFileName;
			const std::wstring dispW = relPrefix.empty() ? std::wstring(fd.cFileName) : (relPrefix + L"\\" + fd.cFileName);

			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				if (recursive)
					ScanDtxDirectoryW(fullW, dispW, true, outEntries);
			}
			else
			{
				const std::string nameUtf8 = dtxu::WideToUtf8(fd.cFileName);
				if (dtxu::GetFileExtensionLower(nameUtf8) == ".dtx")
				{
					SBrowserFileEntry entry;
					entry.fullPath = dtxu::WideToUtf8(fullW);
					entry.displayName = dtxu::WideToUtf8(dispW);
					entry.sizeBytes = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
					outEntries.push_back(std::move(entry));
				}
			}
		} while (::FindNextFileW(hFind, &fd));

		::FindClose(hFind);
	}
} // namespace

CDtxApp::CDtxApp()
{
	m_SavedPlacement.length = sizeof(m_SavedPlacement);
}

CDtxApp::~CDtxApp()
{
	Shutdown();
}

bool CDtxApp::Init(HWND hWnd, std::string& outError)
{
	m_hWnd = hWnd;
	m_SettingsDir = dtxu::GetSettingsDirUtf8();
	m_ImGuiIniPath = m_SettingsDir + "\\imgui.ini";

	if (!m_Renderer.Init(hWnd, outError))
		return false;

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
	io.ConfigDpiScaleFonts = true;
	io.IniFilename = m_ImGuiIniPath.c_str();

	SetupStyle();
	LoadFonts();
	LoadSettings();

	if (!ImGui_ImplWin32_Init(hWnd))
	{
		outError = "Failed to initialize ImGui Win32 backend.";
		return false;
	}
	if (!ImGui_ImplDX9_Init(m_Renderer.GetDevice()))
	{
		outError = "Failed to initialize ImGui Direct3D 9 backend.";
		return false;
	}

	m_HistStop = false;
	m_HistThread = std::thread(&CDtxApp::HistogramWorkerLoop, this);
	return true;
}

void CDtxApp::Shutdown()
{
	SaveSettings();

	if (m_HistThread.joinable())
	{
		{
			std::lock_guard<std::mutex> lk(m_HistMutex);
			m_HistStop = true;
			m_HistHasPending = false;
		}
		m_HistCV.notify_all();
		m_HistThread.join();
	}

	if (ImGui::GetCurrentContext())
	{
		ImGui_ImplDX9_Shutdown();
		ImGui_ImplWin32_Shutdown();
		ImGui::DestroyContext();
	}

	m_Image.reset();
	m_Renderer.Term();
	m_hWnd = nullptr;
}

void CDtxApp::SetupStyle()
{
	ImGui::StyleColorsDark();
	ImGuiStyle& st = ImGui::GetStyle();
	st.WindowPadding = ImVec2(8.0f, 8.0f);
	st.FramePadding = ImVec2(7.0f, 4.0f);
	st.ItemSpacing = ImVec2(7.0f, 5.0f);
	st.ScrollbarSize = 12.0f;
	st.WindowRounding = 0.0f;
	st.ChildRounding = 4.0f;
	st.FrameRounding = 4.0f;
	st.PopupRounding = 4.0f;
	st.TabRounding = 4.0f;
	st.GrabRounding = 4.0f;
	st.WindowBorderSize = 1.0f;
	st.FrameBorderSize = 0.0f;
	st.DockingSeparatorSize = 2.0f;

	ImVec4* c = st.Colors;
	c[ImGuiCol_Text]                 = ImVec4(0.92f, 0.93f, 0.95f, 1.00f);
	c[ImGuiCol_TextDisabled]         = ImVec4(0.50f, 0.54f, 0.60f, 1.00f);
	c[ImGuiCol_WindowBg]             = ImVec4(0.11f, 0.12f, 0.15f, 1.00f);
	c[ImGuiCol_ChildBg]              = ImVec4(0.10f, 0.11f, 0.13f, 1.00f);
	c[ImGuiCol_PopupBg]              = ImVec4(0.13f, 0.14f, 0.17f, 0.98f);
	c[ImGuiCol_Border]               = ImVec4(0.22f, 0.24f, 0.29f, 1.00f);
	c[ImGuiCol_FrameBg]              = ImVec4(0.17f, 0.19f, 0.23f, 1.00f);
	c[ImGuiCol_FrameBgHovered]       = ImVec4(0.23f, 0.26f, 0.31f, 1.00f);
	c[ImGuiCol_FrameBgActive]        = ImVec4(0.28f, 0.31f, 0.38f, 1.00f);
	c[ImGuiCol_TitleBg]              = ImVec4(0.09f, 0.10f, 0.12f, 1.00f);
	c[ImGuiCol_TitleBgActive]        = ImVec4(0.13f, 0.15f, 0.19f, 1.00f);
	c[ImGuiCol_MenuBarBg]            = ImVec4(0.12f, 0.13f, 0.16f, 1.00f);
	c[ImGuiCol_Header]               = ImVec4(0.23f, 0.45f, 0.78f, 0.42f);
	c[ImGuiCol_HeaderHovered]        = ImVec4(0.26f, 0.52f, 0.88f, 0.68f);
	c[ImGuiCol_HeaderActive]         = ImVec4(0.28f, 0.56f, 0.92f, 0.85f);
	c[ImGuiCol_Button]               = ImVec4(0.20f, 0.23f, 0.28f, 1.00f);
	c[ImGuiCol_ButtonHovered]        = ImVec4(0.27f, 0.33f, 0.42f, 1.00f);
	c[ImGuiCol_ButtonActive]         = ImVec4(0.25f, 0.49f, 0.82f, 1.00f);
	c[ImGuiCol_CheckMark]            = ImVec4(0.36f, 0.67f, 1.00f, 1.00f);
	c[ImGuiCol_SliderGrab]           = ImVec4(0.33f, 0.61f, 0.96f, 1.00f);
	c[ImGuiCol_SliderGrabActive]     = ImVec4(0.45f, 0.72f, 1.00f, 1.00f);
	c[ImGuiCol_Tab]                  = ImVec4(0.13f, 0.15f, 0.18f, 1.00f);
	c[ImGuiCol_TabHovered]           = ImVec4(0.25f, 0.48f, 0.80f, 0.80f);
	c[ImGuiCol_TabSelected]          = ImVec4(0.20f, 0.39f, 0.66f, 1.00f);
	c[ImGuiCol_DockingPreview]       = ImVec4(0.28f, 0.56f, 0.94f, 0.70f);
}

void CDtxApp::LoadFonts()
{
	ImGuiIO& io = ImGui::GetIO();
	wchar_t winDir[MAX_PATH] = {};
	::GetWindowsDirectoryW(winDir, MAX_PATH);
	const std::string winDirUtf8 = dtxu::WideToUtf8(winDir);
	const std::string segoePath = winDirUtf8 + "\\Fonts\\segoeui.ttf";
	const std::string consolasPath = winDirUtf8 + "\\Fonts\\consola.ttf";

	if (dtxu::FileExistsW(dtxu::Utf8ToWide(segoePath)))
		m_FontUI = io.Fonts->AddFontFromFileTTF(segoePath.c_str(), 16.5f);
	if (!m_FontUI)
		m_FontUI = io.Fonts->AddFontDefaultVector();

	if (dtxu::FileExistsW(dtxu::Utf8ToWide(consolasPath)))
		m_FontMono = io.Fonts->AddFontFromFileTTF(consolasPath.c_str(), 14.5f);
	if (!m_FontMono)
		m_FontMono = m_FontUI;
}

void CDtxApp::LoadSettings()
{
	const std::string prefsPath = m_SettingsDir + "\\dtxview_prefs.ini";
	FILE* fp = _wfopen(dtxu::Utf8ToWide(prefsPath).c_str(), L"rb");
	if (!fp)
		return;

	char line[2048];
	while (std::fgets(line, sizeof(line), fp))
	{
		size_t len = std::strlen(line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
			line[--len] = '\0';

		const char* eq = std::strchr(line, '=');
		if (!eq)
			continue;
		const std::string key(line, eq - line);
		const std::string val(eq + 1);

		if (key == "showBrowser") m_ShowBrowser = (std::atoi(val.c_str()) != 0);
		else if (key == "showInspector") m_ShowInspector = (std::atoi(val.c_str()) != 0);
		else if (key == "showMinimap") m_ShowMinimap = (std::atoi(val.c_str()) != 0);
		else if (key == "fitOnOpen") m_FitOnOpen = (std::atoi(val.c_str()) != 0);
		else if (key == "bgMode") m_Settings.bgMode = (EBackgroundMode)(std::clamp)(std::atoi(val.c_str()), 0, 5);
		else if (key == "filter") m_Settings.filter = (ESampleFilter)(std::clamp)(std::atoi(val.c_str()), 0, 2);
		else if (key == "pixelGrid") m_Settings.showPixelGrid = (std::atoi(val.c_str()) != 0);
		else if (key == "blockGrid") m_Settings.showBlockGrid = (std::atoi(val.c_str()) != 0);
		else if (key == "swap32p") m_Settings.swap32pOrder = (std::atoi(val.c_str()) != 0);
		else if (key == "lastFolder") m_CurrentFolder = val;
		else if (key == "lastExportDir") m_LastExportDir = val;
		else if (key == "recent")
		{
			if (!val.empty() && m_RecentFiles.size() < 10)
				m_RecentFiles.push_back(val);
		}
	}
	std::fclose(fp);
}

void CDtxApp::SaveSettings() const
{
	const std::string prefsPath = m_SettingsDir + "\\dtxview_prefs.ini";
	FILE* fp = _wfopen(dtxu::Utf8ToWide(prefsPath).c_str(), L"wb");
	if (!fp)
		return;

	std::fprintf(fp, "showBrowser=%d\n", m_ShowBrowser ? 1 : 0);
	std::fprintf(fp, "showInspector=%d\n", m_ShowInspector ? 1 : 0);
	std::fprintf(fp, "showMinimap=%d\n", m_ShowMinimap ? 1 : 0);
	std::fprintf(fp, "fitOnOpen=%d\n", m_FitOnOpen ? 1 : 0);
	std::fprintf(fp, "bgMode=%d\n", (int)m_Settings.bgMode);
	std::fprintf(fp, "filter=%d\n", (int)m_Settings.filter);
	std::fprintf(fp, "pixelGrid=%d\n", m_Settings.showPixelGrid ? 1 : 0);
	std::fprintf(fp, "blockGrid=%d\n", m_Settings.showBlockGrid ? 1 : 0);
	std::fprintf(fp, "swap32p=%d\n", m_Settings.swap32pOrder ? 1 : 0);
	std::fprintf(fp, "lastFolder=%s\n", m_CurrentFolder.c_str());
	std::fprintf(fp, "lastExportDir=%s\n", m_LastExportDir.c_str());
	for (size_t i = 0; i < m_RecentFiles.size(); ++i)
		std::fprintf(fp, "recent=%s\n", m_RecentFiles[i].c_str());
	std::fclose(fp);
}

void CDtxApp::AddRecentFile(const std::string& utf8Path)
{
	if (utf8Path.empty())
		return;
	const std::string norm = dtxu::NormalizePathSlash(utf8Path);
	for (auto it = m_RecentFiles.begin(); it != m_RecentFiles.end();)
	{
		if (_stricmp(it->c_str(), norm.c_str()) == 0)
			it = m_RecentFiles.erase(it);
		else
			++it;
	}
	m_RecentFiles.insert(m_RecentFiles.begin(), norm);
	if (m_RecentFiles.size() > 10)
		m_RecentFiles.resize(10);
}

bool CDtxApp::OpenDtxFile(const std::string& utf8Path, bool addToRecent)
{
	const std::string normPath = dtxu::NormalizePathSlash(utf8Path);
	std::shared_ptr<CDtxImage> nextImg = std::make_shared<CDtxImage>();
	std::string err;
	if (!nextImg->LoadFromFile(normPath, err))
	{
		m_LastLoadError = err;
		m_StatusMessage = "Load failed: " + err;
		m_StatusMessageTimer = 5.0;
		return false;
	}

	std::string gpuStatus;
	if (!m_Renderer.UploadImage(*nextImg, m_Settings.swap32pOrder, gpuStatus))
	{
		m_LastLoadError = gpuStatus;
		m_StatusMessage = "GPU upload failed: " + gpuStatus;
		m_StatusMessageTimer = 5.0;
		return false;
	}

	m_Image = nextImg;
	m_LastLoadError.clear();
	m_HasHoveredPixel = false;
	m_Histogram = SDtxHistogram();

	const SDtxInfo& info = m_Image->GetInfo();
	m_Settings.selectedMip = (int)m_Renderer.GetGpuBaseMipOffset();
	if (info.hasAlphaRef)
		m_Settings.alphaRef = (int)info.parsedAlphaRef;
	if (info.isBumpMap || info.isLumBumpMap)
	{
		if (m_Settings.channelMode != EChannelMode::BumpNormal &&
			m_Settings.channelMode != EChannelMode::BumpLuminance)
		{
			m_Settings.channelMode = EChannelMode::BumpNormal;
		}
	}
	else if (m_Settings.channelMode == EChannelMode::BumpNormal ||
		m_Settings.channelMode == EChannelMode::BumpLuminance)
	{
		m_Settings.channelMode = EChannelMode::RGBA;
	}

	if (addToRecent)
		AddRecentFile(normPath);

	const std::string dir = dtxu::ExtractDirectory(normPath);
	if (!dir.empty())
	{
		if (_stricmp(dir.c_str(), m_CurrentFolder.c_str()) != 0 || m_FolderFiles.empty())
		{
			m_CurrentFolder = dir;
			RefreshFolderListing();
		}
		m_ActiveFolderIndex = -1;
		for (size_t i = 0; i < m_FolderFiles.size(); ++i)
		{
			if (_stricmp(m_FolderFiles[i].fullPath.c_str(), normPath.c_str()) == 0)
			{
				m_ActiveFolderIndex = (int)i;
				break;
			}
		}
		m_ScrollBrowserToActive = true;
	}

	if (m_FitOnOpen)
	{
		m_PendingFitOnNextViewport = true;
		FitToViewport();
	}

	// Update window title
	if (m_hWnd)
	{
		char title[512];
		std::snprintf(
			title, sizeof(title),
			"DTX Texture Viewer - %s (%ux%u, %s)",
			dtxu::ExtractFileName(normPath).c_str(),
			info.width, info.height,
			CDtxImage::GetBppName(info.bpp));
		::SetWindowTextW(m_hWnd, dtxu::Utf8ToWide(title).c_str());
	}

	m_StatusMessage = gpuStatus;
	m_StatusMessageTimer = 4.0;
	RequestHistogramUpdate();
	return true;
}

bool CDtxApp::OpenFolder(const std::string& utf8Dir, bool openFirstIfNone)
{
	const std::string norm = dtxu::NormalizePathSlash(utf8Dir);
	if (!dtxu::IsDirectoryW(dtxu::Utf8ToWide(norm)))
		return false;
	m_CurrentFolder = norm;
	RefreshFolderListing();
	if (openFirstIfNone && !m_FolderFiles.empty())
		OpenDtxFile(m_FolderFiles[0].fullPath, true);
	return true;
}

void CDtxApp::ReloadCurrentFile()
{
	if (m_Image && m_Image->IsLoaded())
	{
		const std::string path = m_Image->GetInfo().filePath;
		OpenDtxFile(path, false);
	}
}

void CDtxApp::RefreshFolderListing()
{
	m_FolderFiles.clear();
	m_ActiveFolderIndex = -1;
	if (m_CurrentFolder.empty())
		return;

	ScanDtxDirectoryW(dtxu::Utf8ToWide(m_CurrentFolder), L"", m_BrowserRecursive, m_FolderFiles);

	if (m_BrowserSortMode == 1)
	{
		std::sort(m_FolderFiles.begin(), m_FolderFiles.end(), [](const SBrowserFileEntry& a, const SBrowserFileEntry& b)
		{
			if (a.sizeBytes != b.sizeBytes)
				return a.sizeBytes > b.sizeBytes;
			return dtxu::NaturalLessInsensitive(a.displayName, b.displayName);
		});
	}
	else
	{
		std::sort(m_FolderFiles.begin(), m_FolderFiles.end(), [](const SBrowserFileEntry& a, const SBrowserFileEntry& b)
		{
			return dtxu::NaturalLessInsensitive(a.displayName, b.displayName);
		});
	}

	if (m_Image && m_Image->IsLoaded())
	{
		const std::string& cur = m_Image->GetInfo().filePath;
		for (size_t i = 0; i < m_FolderFiles.size(); ++i)
		{
			if (_stricmp(m_FolderFiles[i].fullPath.c_str(), cur.c_str()) == 0)
			{
				m_ActiveFolderIndex = (int)i;
				break;
			}
		}
	}
}

void CDtxApp::NavigateSibling(int delta)
{
	if (m_FolderFiles.empty())
		return;
	int cur = m_ActiveFolderIndex;
	if (cur < 0)
		cur = 0;
	const int count = (int)m_FolderFiles.size();
	int next = (cur + delta) % count;
	if (next < 0)
		next += count;
	OpenDtxFile(m_FolderFiles[(size_t)next].fullPath, true);
}

void CDtxApp::GetDisplayedContentSize(float& outW, float& outH) const
{
	outW = 0.0f;
	outH = 0.0f;
	if (!m_Image || !m_Image->IsLoaded())
		return;

	const SDtxInfo& info = m_Image->GetInfo();
	if (m_Renderer.IsUploadedCubeMap())
	{
		if (m_Settings.cubeMode == ECubeViewMode::CrossUnfold)
		{
			outW = (float)info.width * 4.0f;
			outH = (float)info.height * 3.0f;
		}
		else
		{
			outW = m_LastCanvasW;
			outH = m_LastCanvasH;
		}
		return;
	}

	if (m_Settings.mipMode == EMipViewMode::MipStrip)
	{
		const uint32_t startMip = m_Renderer.GetGpuBaseMipOffset();
		const uint32_t nMips = m_Image->GetMipCount();
		float maxW = 0.0f;
		float totalH = 0.0f;
		for (uint32_t m = startMip; m < nMips; ++m)
		{
			const SDtxMipLevel* pMip = m_Image->GetMip(0, m);
			if (!pMip) continue;
			maxW = (std::max)(maxW, (float)pMip->width);
			totalH += (float)pMip->height;
		}
		outW = (m_Settings.channelMode == EChannelMode::SplitRgbAlpha) ? (maxW * 2.0f) : maxW;
		outH = totalH;
		return;
	}

	const uint32_t fileMip = (m_Settings.mipMode == EMipViewMode::SingleMip)
		? (uint32_t)(std::clamp)(m_Settings.selectedMip, (int)m_Renderer.GetGpuBaseMipOffset(), (int)m_Image->GetMipCount() - 1)
		: m_Renderer.GetGpuBaseMipOffset();
	const SDtxMipLevel* pMip = m_Image->GetMip(0, fileMip);
	if (!pMip)
		return;

	const float tile = (float)(std::clamp)(m_Settings.tilingCount, 1, 3);
	outW = (float)pMip->width * tile * ((m_Settings.channelMode == EChannelMode::SplitRgbAlpha) ? 2.0f : 1.0f);
	outH = (float)pMip->height * tile;
}

void CDtxApp::FitToViewport()
{
	if (!m_Image || !m_Image->IsLoaded())
		return;

	float cw = 0.0f, ch = 0.0f;
	GetDisplayedContentSize(cw, ch);
	if (cw <= 0.0f || ch <= 0.0f || m_LastCanvasW <= 20.0f || m_LastCanvasH <= 20.0f)
		return;

	const float availW = (std::max)(16.0f, m_LastCanvasW - 32.0f);
	const float availH = (std::max)(16.0f, m_LastCanvasH - 32.0f);
	m_Zoom = (std::clamp)((std::min)(availW / cw, availH / ch), 0.02f, 64.0f);
	m_PanX = 0.0f;
	m_PanY = 0.0f;
}

void CDtxApp::ResetZoom100()
{
	m_Zoom = 1.0f;
	m_PanX = 0.0f;
	m_PanY = 0.0f;
}

void CDtxApp::AdjustZoomAroundPoint(float factor, float pivotScreenX, float pivotScreenY)
{
	const float oldZoom = m_Zoom;
	const float newZoom = (std::clamp)(oldZoom * factor, 0.02f, 64.0f);
	if (std::fabs(newZoom - oldZoom) < 1e-6f)
		return;

	const float centerX = m_LastCanvasX + m_LastCanvasW * 0.5f;
	const float centerY = m_LastCanvasY + m_LastCanvasH * 0.5f;
	const float relX = pivotScreenX - (centerX + m_PanX);
	const float relY = pivotScreenY - (centerY + m_PanY);
	const float ratio = newZoom / oldZoom;

	m_PanX += relX * (1.0f - ratio);
	m_PanY += relY * (1.0f - ratio);
	m_Zoom = newZoom;
	ClampPanToReasonableBounds();
}

void CDtxApp::ClampPanToReasonableBounds()
{
	float cw = 0.0f, ch = 0.0f;
	GetDisplayedContentSize(cw, ch);
	const float halfW = cw * m_Zoom * 0.5f + m_LastCanvasW * 0.4f;
	const float halfH = ch * m_Zoom * 0.5f + m_LastCanvasH * 0.4f;
	m_PanX = (std::clamp)(m_PanX, -halfW, halfW);
	m_PanY = (std::clamp)(m_PanY, -halfH, halfH);
}

void CDtxApp::ToggleFullscreen()
{
	if (!m_hWnd)
		return;
	if (!m_Fullscreen)
	{
		m_SavedStyle = (DWORD)::GetWindowLongW(m_hWnd, GWL_STYLE);
		m_SavedExStyle = (DWORD)::GetWindowLongW(m_hWnd, GWL_EXSTYLE);
		m_SavedPlacement.length = sizeof(m_SavedPlacement);
		::GetWindowPlacement(m_hWnd, &m_SavedPlacement);

		MONITORINFO mi = {};
		mi.cbSize = sizeof(mi);
		::GetMonitorInfoW(::MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), &mi);

		m_Fullscreen = true;
		::SetWindowLongW(m_hWnd, GWL_STYLE, (m_SavedStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU)) | WS_POPUP);
		::SetWindowPos(
			m_hWnd, HWND_TOP,
			mi.rcMonitor.left, mi.rcMonitor.top,
			mi.rcMonitor.right - mi.rcMonitor.left,
			mi.rcMonitor.bottom - mi.rcMonitor.top,
			SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
	}
	else
	{
		m_Fullscreen = false;
		::SetWindowLongW(m_hWnd, GWL_STYLE, m_SavedStyle);
		::SetWindowPlacement(m_hWnd, &m_SavedPlacement);
		::SetWindowPos(m_hWnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
	}
}

void CDtxApp::OnResize(uint32_t width, uint32_t height)
{
	if (width > 0 && height > 0)
		m_Renderer.ResizeBackBuffer(width, height);
}

void CDtxApp::OnDropFiles(HDROP hDrop)
{
	const UINT count = ::DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
	if (count > 0)
	{
		const UINT len = ::DragQueryFileW(hDrop, 0, nullptr, 0);
		if (len > 0)
		{
			std::wstring pathW((size_t)len + 1, L'\0');
			::DragQueryFileW(hDrop, 0, &pathW[0], len + 1);
			pathW.resize(len);
			const std::string utf8 = dtxu::WideToUtf8(pathW);
			if (dtxu::IsDirectoryW(pathW))
				OpenFolder(utf8, true);
			else
				OpenDtxFile(utf8, true);
		}
	}
	::DragFinish(hDrop);
}

void CDtxApp::RequestHistogramUpdate()
{
	if (!m_Image || !m_Image->IsLoaded())
		return;

	const uint64_t nextGen = ++m_HistGen;
	const uint32_t targetMip = (m_Settings.mipMode == EMipViewMode::SingleMip)
		? (uint32_t)(std::clamp)(m_Settings.selectedMip, 0, (int)m_Image->GetMipCount() - 1)
		: 0u;

	{
		std::lock_guard<std::mutex> lk(m_HistMutex);
		m_HistPendingJob.image = m_Image;
		m_HistPendingJob.face = 0;
		m_HistPendingJob.mip = targetMip;
		m_HistPendingJob.swap32p = m_Settings.swap32pOrder;
		m_HistPendingJob.generation = nextGen;
		m_HistHasPending = true;
		m_HistComputing = true;
	}
	m_HistCV.notify_one();
}

void CDtxApp::HistogramWorkerLoop()
{
	for (;;)
	{
		SHistJob job;
		{
			std::unique_lock<std::mutex> lk(m_HistMutex);
			m_HistCV.wait(lk, [&]() { return m_HistStop || m_HistHasPending; });
			if (m_HistStop)
				break;
			job = m_HistPendingJob;
			m_HistHasPending = false;
		}

		if (!job.image || !job.image->IsLoaded())
			continue;

		SDtxHistogram hist;
		if (job.image->ComputeHistogram(job.face, job.mip, job.swap32p, hist))
		{
			std::lock_guard<std::mutex> lk(m_HistMutex);
			if (job.generation == m_HistGen.load())
			{
				m_Histogram = hist;
				m_HistResultGen = job.generation;
				m_HistComputing = false;
			}
		}
		else
		{
			std::lock_guard<std::mutex> lk(m_HistMutex);
			if (job.generation == m_HistGen.load())
				m_HistComputing = false;
		}
	}
}

void CDtxApp::TriggerOpenFileDialog()
{
	wchar_t fileBuf[4096] = {};
	std::wstring initDirW = dtxu::Utf8ToWide(m_CurrentFolder);

	OPENFILENAMEW ofn = {};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = m_hWnd;
	ofn.lpstrFilter = L"LithTech Texture (*.dtx)\0*.dtx\0All Files (*.*)\0*.*\0";
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = (DWORD)(sizeof(fileBuf) / sizeof(fileBuf[0]));
	ofn.lpstrInitialDir = initDirW.empty() ? nullptr : initDirW.c_str();
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	if (::GetOpenFileNameW(&ofn))
		OpenDtxFile(dtxu::WideToUtf8(fileBuf), true);
}

void CDtxApp::TriggerOpenFolderDialog()
{
	TComPtr<IFileOpenDialog> dlg;
	if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.Put()))) && dlg.Get())
	{
		DWORD opts = 0;
		dlg->GetOptions(&opts);
		dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
		dlg->SetTitle(L"Select DTX Texture Folder");
		if (!m_CurrentFolder.empty())
		{
			TComPtr<IShellItem> folderItem;
			if (SUCCEEDED(::SHCreateItemFromParsingName(dtxu::Utf8ToWide(m_CurrentFolder).c_str(), nullptr, IID_PPV_ARGS(folderItem.Put()))) && folderItem.Get())
				dlg->SetFolder(folderItem.Get());
		}
		if (SUCCEEDED(dlg->Show(m_hWnd)))
		{
			TComPtr<IShellItem> res;
			if (SUCCEEDED(dlg->GetResult(res.Put())) && res.Get())
			{
				PWSTR pathW = nullptr;
				if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &pathW)) && pathW)
				{
					OpenFolder(dtxu::WideToUtf8(pathW), true);
					::CoTaskMemFree(pathW);
				}
			}
		}
	}
}

void CDtxApp::TriggerExportDialog(int defaultFilterIdx)
{
	if (!m_Image || !m_Image->IsLoaded())
		return;

	const SDtxInfo& info = m_Image->GetInfo();
	const std::string stem = dtxu::ExtractFileStem(info.filePath);
	const std::string initDir = !m_LastExportDir.empty() ? m_LastExportDir : dtxu::ExtractDirectory(info.filePath);

	const wchar_t* kExts[4] = { L".png", L".tga", L".bmp", L".dds" };
	const int idx = (std::clamp)(defaultFilterIdx, 1, 4);

	std::wstring initNameW = dtxu::Utf8ToWide(stem) + kExts[idx - 1];
	wchar_t fileBuf[4096] = {};
	wcsncpy_s(fileBuf, initNameW.c_str(), _TRUNCATE);
	std::wstring initDirW = dtxu::Utf8ToWide(initDir);

	OPENFILENAMEW ofn = {};
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = m_hWnd;
	ofn.lpstrFilter =
		L"PNG Image (*.png)\0*.png\0"
		L"TGA Image (*.tga)\0*.tga\0"
		L"BMP Image (*.bmp)\0*.bmp\0"
		L"DirectDraw Surface (*.dds)\0*.dds\0";
	ofn.nFilterIndex = (DWORD)idx;
	ofn.lpstrFile = fileBuf;
	ofn.nMaxFile = (DWORD)(sizeof(fileBuf) / sizeof(fileBuf[0]));
	ofn.lpstrInitialDir = initDirW.empty() ? nullptr : initDirW.c_str();
	ofn.lpstrDefExt = L"png";
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

	if (!::GetSaveFileNameW(&ofn))
		return;

	const std::string outPath = dtxu::WideToUtf8(fileBuf);
	m_LastExportDir = dtxu::ExtractDirectory(outPath);

	const uint32_t targetMip = (m_Settings.mipMode == EMipViewMode::SingleMip)
		? (uint32_t)(std::clamp)(m_Settings.selectedMip, 0, (int)m_Image->GetMipCount() - 1)
		: 0u;

	const std::string ext = dtxu::GetFileExtensionLower(outPath);
	std::string err;
	bool ok = false;
	if (ext == ".tga" || (ext.empty() && ofn.nFilterIndex == 2))
		ok = dtxexp::ExportTGA(*m_Image, 0, targetMip, m_Settings.swap32pOrder, outPath, err);
	else if (ext == ".bmp" || (ext.empty() && ofn.nFilterIndex == 3))
		ok = dtxexp::ExportBMP(*m_Image, 0, targetMip, m_Settings.swap32pOrder, outPath, err);
	else if (ext == ".dds" || (ext.empty() && ofn.nFilterIndex == 4))
		ok = dtxexp::ExportDDS(*m_Image, m_Settings.swap32pOrder, outPath, err);
	else
		ok = dtxexp::ExportPNG(*m_Image, 0, targetMip, m_Settings.swap32pOrder, outPath, err);

	if (ok)
		m_StatusMessage = "Exported: " + dtxu::ExtractFileName(outPath);
	else
		m_StatusMessage = "Export failed: " + err;
	m_StatusMessageTimer = 5.0;
}

void CDtxApp::TriggerExportCubemapFaces()
{
	if (!m_Image || !m_Image->IsLoaded() || m_Image->GetFaceCount() < 6)
		return;

	TComPtr<IFileOpenDialog> dlg;
	if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.Put()))) && dlg.Get())
	{
		DWORD opts = 0;
		dlg->GetOptions(&opts);
		dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
		dlg->SetTitle(L"Select Output Folder for 6 Cubemap PNG Faces");
		if (SUCCEEDED(dlg->Show(m_hWnd)))
		{
			TComPtr<IShellItem> res;
			if (SUCCEEDED(dlg->GetResult(res.Put())) && res.Get())
			{
				PWSTR pathW = nullptr;
				if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &pathW)) && pathW)
				{
					const std::string outDir = dtxu::WideToUtf8(pathW);
					::CoTaskMemFree(pathW);
					const uint32_t mip = (m_Settings.mipMode == EMipViewMode::SingleMip)
						? (uint32_t)(std::clamp)(m_Settings.selectedMip, 0, (int)m_Image->GetMipCount() - 1)
						: 0u;
					std::string err;
					if (dtxexp::ExportAllCubemapFacesPNG(*m_Image, mip, m_Settings.swap32pOrder, outDir, dtxu::ExtractFileStem(m_Image->GetInfo().filePath), err))
						m_StatusMessage = "Exported 6 cubemap faces to " + outDir;
					else
						m_StatusMessage = "Export failed: " + err;
					m_StatusMessageTimer = 5.0;
				}
			}
		}
	}
}

void CDtxApp::RenderFrame()
{
	if (m_StatusMessageTimer > 0.0)
	{
		m_StatusMessageTimer -= ImGui::GetIO().DeltaTime;
		if (m_StatusMessageTimer <= 0.0)
		{
			m_StatusMessageTimer = 0.0;
			m_StatusMessage.clear();
		}
	}

	ImGui_ImplDX9_NewFrame();
	ImGui_ImplWin32_NewFrame();
	ImGui::NewFrame();

	HandleGlobalShortcuts();
	DrawMainMenuBar();
	DrawToolbar();
	DrawDockSpace();

	if (m_ShowBrowser)
		DrawBrowserPanel();
	DrawViewportPanel();
	if (m_ShowInspector)
		DrawInspectorPanel();
	DrawStatusBar();
	if (m_ShowShortcutsModal)
		DrawShortcutsModal();

	ImGui::EndFrame();

	if (m_Renderer.BeginFrame())
	{
		ImGui::Render();
		ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
		bool deviceLost = false;
		m_Renderer.EndFrameAndPresent(deviceLost);
		if (deviceLost)
			m_Renderer.TryRecoverDeviceLost();
	}
}

void CDtxApp::HandleGlobalShortcuts()
{
	ImGuiIO& io = ImGui::GetIO();
	if (io.WantTextInput)
		return;

	if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O))
		TriggerOpenFileDialog();
	else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_O))
		TriggerOpenFolderDialog();
	else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_E))
		TriggerExportDialog(1);
	else if (ImGui::IsKeyPressed(ImGuiKey_F5))
		ReloadCurrentFile();
	else if (ImGui::IsKeyPressed(ImGuiKey_F11))
		ToggleFullscreen();
	else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_PageUp))
		NavigateSibling(-1);
	else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_PageDown))
		NavigateSibling(+1);
	else if (ImGui::IsKeyPressed(ImGuiKey_F) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_0))
		FitToViewport();
	else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_1) || (ImGui::IsKeyPressed(ImGuiKey_1) && !io.KeyCtrl && !io.KeyShift))
		ResetZoom100();
	else if (ImGui::IsKeyPressed(ImGuiKey_Equal) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd))
		AdjustZoomAroundPoint(1.25f, m_LastCanvasX + m_LastCanvasW * 0.5f, m_LastCanvasY + m_LastCanvasH * 0.5f);
	else if (ImGui::IsKeyPressed(ImGuiKey_Minus) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract))
		AdjustZoomAroundPoint(1.0f / 1.25f, m_LastCanvasX + m_LastCanvasW * 0.5f, m_LastCanvasY + m_LastCanvasH * 0.5f);
	else if (ImGui::IsKeyPressed(ImGuiKey_G) && io.KeyShift)
		m_Settings.showBlockGrid = !m_Settings.showBlockGrid;
	else if (ImGui::IsKeyPressed(ImGuiKey_G))
		m_Settings.showPixelGrid = !m_Settings.showPixelGrid;
	else if (ImGui::IsKeyPressed(ImGuiKey_T))
		m_Settings.alphaTestEnabled = !m_Settings.alphaTestEnabled;
	else if (ImGui::IsKeyPressed(ImGuiKey_B))
		m_ShowBrowser = !m_ShowBrowser;
	else if (ImGui::IsKeyPressed(ImGuiKey_I))
		m_ShowInspector = !m_ShowInspector;
	else if (ImGui::IsKeyPressed(ImGuiKey_M))
		m_ShowMinimap = !m_ShowMinimap;
}

void CDtxApp::DrawMainMenuBar()
{
	const bool hasTex = (m_Image && m_Image->IsLoaded());

	if (ImGui::BeginMainMenuBar())
	{
		if (ImGui::BeginMenu("File"))
		{
			if (ImGui::MenuItem("Open .dtx...", "Ctrl+O")) TriggerOpenFileDialog();
			if (ImGui::MenuItem("Open Folder...", "Ctrl+Shift+O")) TriggerOpenFolderDialog();
			if (ImGui::BeginMenu("Recent Files", !m_RecentFiles.empty()))
			{
				for (size_t i = 0; i < m_RecentFiles.size(); ++i)
				{
					if (ImGui::MenuItem(m_RecentFiles[i].c_str()))
						OpenDtxFile(m_RecentFiles[i], true);
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Clear Recent"))
					m_RecentFiles.clear();
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Reload", "F5", false, hasTex)) ReloadCurrentFile();
			ImGui::Separator();
			if (ImGui::MenuItem("Export as PNG...", "Ctrl+E", false, hasTex)) TriggerExportDialog(1);
			if (ImGui::MenuItem("Export as TGA...", nullptr, false, hasTex)) TriggerExportDialog(2);
			if (ImGui::MenuItem("Export as BMP...", nullptr, false, hasTex)) TriggerExportDialog(3);
			if (ImGui::MenuItem("Export as DDS...", nullptr, false, hasTex)) TriggerExportDialog(4);
			if (hasTex && m_Image->GetFaceCount() == 6)
			{
				if (ImGui::MenuItem("Export All 6 Cubemap Faces (PNG)..."))
					TriggerExportCubemapFaces();
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Exit", "Alt+F4")) m_WantsQuit = true;
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("View"))
		{
			if (ImGui::MenuItem("Fit to Window", "F / Ctrl+0", false, hasTex)) FitToViewport();
			if (ImGui::MenuItem("Actual Size (100%)", "1 / Ctrl+1", false, hasTex)) ResetZoom100();
			if (ImGui::MenuItem("Zoom In", "+", false, hasTex))
				AdjustZoomAroundPoint(1.25f, m_LastCanvasX + m_LastCanvasW * 0.5f, m_LastCanvasY + m_LastCanvasH * 0.5f);
			if (ImGui::MenuItem("Zoom Out", "-", false, hasTex))
				AdjustZoomAroundPoint(1.0f / 1.25f, m_LastCanvasX + m_LastCanvasW * 0.5f, m_LastCanvasY + m_LastCanvasH * 0.5f);
			ImGui::MenuItem("Auto-Fit on Open", nullptr, &m_FitOnOpen);
			ImGui::Separator();
			ImGui::MenuItem("Folder Browser", "B", &m_ShowBrowser);
			ImGui::MenuItem("Inspector Panel", "I", &m_ShowInspector);
			ImGui::MenuItem("Minimap Navigator", "M", &m_ShowMinimap);
			if (ImGui::MenuItem("Fullscreen", "F11", m_Fullscreen)) ToggleFullscreen();
			ImGui::Separator();
			if (ImGui::MenuItem("Reset Docking Layout")) m_NeedRebuildDockLayout = true;
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Display"))
		{
			if (ImGui::BeginMenu("Channel Mode"))
			{
				if (ImGui::MenuItem("RGBA Composite", nullptr, m_Settings.channelMode == EChannelMode::RGBA)) m_Settings.channelMode = EChannelMode::RGBA;
				if (ImGui::MenuItem("RGB (Opaque)", nullptr, m_Settings.channelMode == EChannelMode::RGB)) m_Settings.channelMode = EChannelMode::RGB;
				if (ImGui::MenuItem("Red Channel", nullptr, m_Settings.channelMode == EChannelMode::Red)) m_Settings.channelMode = EChannelMode::Red;
				if (ImGui::MenuItem("Green Channel", nullptr, m_Settings.channelMode == EChannelMode::Green)) m_Settings.channelMode = EChannelMode::Green;
				if (ImGui::MenuItem("Blue Channel", nullptr, m_Settings.channelMode == EChannelMode::Blue)) m_Settings.channelMode = EChannelMode::Blue;
				if (ImGui::MenuItem("Alpha Channel", nullptr, m_Settings.channelMode == EChannelMode::Alpha)) m_Settings.channelMode = EChannelMode::Alpha;
				if (ImGui::MenuItem("Split RGB | Alpha", nullptr, m_Settings.channelMode == EChannelMode::SplitRgbAlpha)) m_Settings.channelMode = EChannelMode::SplitRgbAlpha;
				if (hasTex && (m_Image->GetInfo().isBumpMap || m_Image->GetInfo().isLumBumpMap))
				{
					ImGui::Separator();
					if (ImGui::MenuItem("Bump Normal Map", nullptr, m_Settings.channelMode == EChannelMode::BumpNormal)) m_Settings.channelMode = EChannelMode::BumpNormal;
					if (m_Image->GetInfo().isLumBumpMap && ImGui::MenuItem("Bump Luminance", nullptr, m_Settings.channelMode == EChannelMode::BumpLuminance))
						m_Settings.channelMode = EChannelMode::BumpLuminance;
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Background"))
			{
				if (ImGui::MenuItem("Checkerboard (Dark)", nullptr, m_Settings.bgMode == EBackgroundMode::CheckerDark)) m_Settings.bgMode = EBackgroundMode::CheckerDark;
				if (ImGui::MenuItem("Checkerboard (Light)", nullptr, m_Settings.bgMode == EBackgroundMode::CheckerLight)) m_Settings.bgMode = EBackgroundMode::CheckerLight;
				if (ImGui::MenuItem("Solid Black", nullptr, m_Settings.bgMode == EBackgroundMode::SolidBlack)) m_Settings.bgMode = EBackgroundMode::SolidBlack;
				if (ImGui::MenuItem("Solid Mid Gray", nullptr, m_Settings.bgMode == EBackgroundMode::SolidGray)) m_Settings.bgMode = EBackgroundMode::SolidGray;
				if (ImGui::MenuItem("Solid White", nullptr, m_Settings.bgMode == EBackgroundMode::SolidWhite)) m_Settings.bgMode = EBackgroundMode::SolidWhite;
				if (ImGui::MenuItem("Custom Color", nullptr, m_Settings.bgMode == EBackgroundMode::SolidCustom)) m_Settings.bgMode = EBackgroundMode::SolidCustom;
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Sampling Filter"))
			{
				if (ImGui::MenuItem("Auto (Point >= 100%, Linear < 100%)", nullptr, m_Settings.filter == ESampleFilter::Auto)) m_Settings.filter = ESampleFilter::Auto;
				if (ImGui::MenuItem("Point / Nearest", nullptr, m_Settings.filter == ESampleFilter::Point)) m_Settings.filter = ESampleFilter::Point;
				if (ImGui::MenuItem("Linear", nullptr, m_Settings.filter == ESampleFilter::Linear)) m_Settings.filter = ESampleFilter::Linear;
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Seamless Tiling"))
			{
				if (ImGui::MenuItem("1 x 1 (Single)", nullptr, m_Settings.tilingCount == 1)) m_Settings.tilingCount = 1;
				if (ImGui::MenuItem("2 x 2", nullptr, m_Settings.tilingCount == 2)) m_Settings.tilingCount = 2;
				if (ImGui::MenuItem("3 x 3", nullptr, m_Settings.tilingCount == 3)) m_Settings.tilingCount = 3;
				ImGui::EndMenu();
			}
			ImGui::Separator();
			ImGui::MenuItem("1x1 Pixel Grid (when zoomed)", "G", &m_Settings.showPixelGrid);
			ImGui::MenuItem("4x4 DXT Block Grid", "Shift+G", &m_Settings.showBlockGrid);
			ImGui::MenuItem("AlphaTest Preview", "T", &m_Settings.alphaTestEnabled);
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Navigate"))
		{
			if (ImGui::MenuItem("Previous File", "Left / PageUp", false, !m_FolderFiles.empty())) NavigateSibling(-1);
			if (ImGui::MenuItem("Next File", "Right / PageDown", false, !m_FolderFiles.empty())) NavigateSibling(+1);
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Help"))
		{
			if (ImGui::MenuItem("Shortcuts & About")) m_ShowShortcutsModal = true;
			ImGui::EndMenu();
		}
		ImGui::EndMainMenuBar();
	}
}

void CDtxApp::DrawToolbar()
{
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	const float toolbarH = 38.0f;
	ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x, vp->WorkPos.y));
	ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x, toolbarH));
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	if (ImGui::Begin("##MainToolbar", nullptr, flags))
	{
		const bool hasTex = (m_Image && m_Image->IsLoaded());

		if (ImGui::Button("Open")) TriggerOpenFileDialog();
		ImGui::SameLine();
		if (ImGui::Button("<") && !m_FolderFiles.empty()) NavigateSibling(-1);
		ImGui::SameLine();
		if (ImGui::Button(">") && !m_FolderFiles.empty()) NavigateSibling(+1);

		ImGui::SameLine(); ImGui::TextDisabled("|"); ImGui::SameLine();

		if (ImGui::Button("Fit") && hasTex) FitToViewport();
		ImGui::SameLine();
		if (ImGui::Button("1:1") && hasTex) ResetZoom100();
		ImGui::SameLine();
		if (ImGui::Button("-") && hasTex) AdjustZoomAroundPoint(1.0f / 1.25f, m_LastCanvasX + m_LastCanvasW * 0.5f, m_LastCanvasY + m_LastCanvasH * 0.5f);
		ImGui::SameLine();
		ImGui::Text("%3.0f%%", m_Zoom * 100.0f);
		ImGui::SameLine();
		if (ImGui::Button("+") && hasTex) AdjustZoomAroundPoint(1.25f, m_LastCanvasX + m_LastCanvasW * 0.5f, m_LastCanvasY + m_LastCanvasH * 0.5f);

		ImGui::SameLine(); ImGui::TextDisabled("|"); ImGui::SameLine();

		auto chanBtn = [&](const char* label, EChannelMode mode)
		{
			const bool active = (m_Settings.channelMode == mode);
			if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.50f, 0.85f, 1.0f));
			if (ImGui::Button(label)) m_Settings.channelMode = mode;
			if (active) ImGui::PopStyleColor();
			ImGui::SameLine();
		};
		chanBtn("RGBA", EChannelMode::RGBA);
		chanBtn("RGB", EChannelMode::RGB);
		chanBtn("R", EChannelMode::Red);
		chanBtn("G", EChannelMode::Green);
		chanBtn("B", EChannelMode::Blue);
		chanBtn("A", EChannelMode::Alpha);
		chanBtn("Split", EChannelMode::SplitRgbAlpha);

		if (hasTex && m_Image->GetInfo().isCubeMap)
		{
			ImGui::TextDisabled("|"); ImGui::SameLine();
			auto cubeBtn = [&](const char* label, ECubeViewMode m)
			{
				const bool active = (m_Settings.cubeMode == m);
				if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.50f, 0.85f, 1.0f));
				if (ImGui::Button(label)) { m_Settings.cubeMode = m; if (m_FitOnOpen) FitToViewport(); }
				if (active) ImGui::PopStyleColor();
				ImGui::SameLine();
			};
			cubeBtn("Cross", ECubeViewMode::CrossUnfold);
			cubeBtn("Sphere 3D", ECubeViewMode::Sphere3D);
			cubeBtn("360 Sky", ECubeViewMode::Skybox360);
		}
		else if (hasTex && (m_Image->GetInfo().isBumpMap || m_Image->GetInfo().isLumBumpMap))
		{
			chanBtn("Bump", EChannelMode::BumpNormal);
		}

		ImGui::TextDisabled("|"); ImGui::SameLine();
		if (m_Settings.showBlockGrid) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.56f, 0.72f, 1.0f));
		if (ImGui::Button("4x4 Grid")) m_Settings.showBlockGrid = !m_Settings.showBlockGrid;
		if (m_Settings.showBlockGrid) ImGui::PopStyleColor();
		ImGui::SameLine();

		char tileLbl[16];
		std::snprintf(tileLbl, sizeof(tileLbl), "Tile %dx", m_Settings.tilingCount);
		if (ImGui::Button(tileLbl))
			m_Settings.tilingCount = (m_Settings.tilingCount % 3) + 1;
		ImGui::SameLine();

		ImGui::BeginDisabled(!hasTex);
		if (ImGui::Button("Export PNG")) TriggerExportDialog(1);
		ImGui::EndDisabled();
	}
	ImGui::End();
	ImGui::PopStyleVar(2);
}

void CDtxApp::DrawDockSpace()
{
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	const float toolbarH = 38.0f;
	const float statusH = 26.0f;

	ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x, vp->WorkPos.y + toolbarH));
	ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x, (std::max)(64.0f, vp->WorkSize.y - toolbarH - statusH)));
	ImGui::SetNextWindowViewport(vp->ID);

	ImGuiWindowFlags hostFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
		ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::Begin("##DockHost", nullptr, hostFlags);
	ImGui::PopStyleVar(2);

	const ImGuiID dockId = ImGui::GetID("MainDockSpace");
	if (!m_FirstFrameLayoutDone || m_NeedRebuildDockLayout)
	{
		m_FirstFrameLayoutDone = true;
		const bool forceRebuild = m_NeedRebuildDockLayout;
		m_NeedRebuildDockLayout = false;

		if (forceRebuild || !ImGui::DockBuilderGetNode(dockId))
		{
			ImGui::DockBuilderRemoveNode(dockId);
			ImGui::DockBuilderAddNode(dockId, ImGuiDockNodeFlags_DockSpace);
			ImGui::DockBuilderSetNodeSize(dockId, ImGui::GetWindowSize());

			ImGuiID centerId = dockId;
			ImGuiID leftId = ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Left, 0.19f, nullptr, &centerId);
			ImGuiID rightId = ImGui::DockBuilderSplitNode(centerId, ImGuiDir_Right, 0.27f, nullptr, &centerId);

			ImGui::DockBuilderDockWindow("Browser", leftId);
			ImGui::DockBuilderDockWindow("Inspector", rightId);
			ImGui::DockBuilderDockWindow("Viewport", centerId);
			ImGui::DockBuilderFinish(dockId);
		}
	}

	ImGui::DockSpace(dockId, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
	ImGui::End();
}

void CDtxApp::DrawBrowserPanel()
{
	if (!ImGui::Begin("Browser", &m_ShowBrowser))
	{
		ImGui::End();
		return;
	}

	if (ImGui::Button("Folder...")) TriggerOpenFolderDialog();
	ImGui::SameLine();
	if (ImGui::Button("Refresh")) RefreshFolderListing();
	ImGui::SameLine();
	if (ImGui::Checkbox("Sub", &m_BrowserRecursive)) RefreshFolderListing();

	if (!m_CurrentFolder.empty())
		ImGui::TextWrapped("%s", m_CurrentFolder.c_str());
	else
		ImGui::TextDisabled("Drop a .dtx or folder here");

	ImGui::SetNextItemWidth(-1.0f);
	ImGui::InputTextWithHint("##Filter", "Search .dtx...", m_BrowserFilter, sizeof(m_BrowserFilter));

	const char* sortNames[2] = { "Sort: Name", "Sort: Size" };
	if (ImGui::Button(sortNames[m_BrowserSortMode]))
	{
		m_BrowserSortMode = 1 - m_BrowserSortMode;
		RefreshFolderListing();
	}
	ImGui::SameLine();
	ImGui::TextDisabled("(%d files)", (int)m_FolderFiles.size());

	ImGui::Separator();

	if (ImGui::BeginChild("##FileList", ImVec2(0.0f, 0.0f), false))
	{
		for (int i = 0; i < (int)m_FolderFiles.size(); ++i)
		{
			const SBrowserFileEntry& entry = m_FolderFiles[(size_t)i];
			if (!ContainsCaseInsensitive(entry.displayName, m_BrowserFilter))
				continue;

			const bool isSelected = (i == m_ActiveFolderIndex);
			char label[512];
			std::snprintf(label, sizeof(label), "%s  (%s)##f%d",
				entry.displayName.c_str(),
				dtxu::FormatBytes(entry.sizeBytes).c_str(),
				i);

			if (ImGui::Selectable(label, isSelected))
				OpenDtxFile(entry.fullPath, true);
			if (isSelected && m_ScrollBrowserToActive)
			{
				ImGui::SetScrollHereY(0.5f);
				m_ScrollBrowserToActive = false;
			}
		}
	}
	ImGui::EndChild();
	ImGui::End();
}

void CDtxApp::DrawViewportPanel()
{
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGuiWindowFlags vpFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	if (!ImGui::Begin("Viewport", nullptr, vpFlags))
	{
		ImGui::End();
		ImGui::PopStyleVar();
		return;
	}
	ImGui::PopStyleVar();

	const ImVec2 winPos = ImGui::GetCursorScreenPos();
	const ImVec2 avail = ImGui::GetContentRegionAvail();
	m_LastCanvasX = winPos.x;
	m_LastCanvasY = winPos.y;
	m_LastCanvasW = (std::max)(1.0f, avail.x);
	m_LastCanvasH = (std::max)(1.0f, avail.y);

	if (m_PendingFitOnNextViewport && m_LastCanvasW > 32.0f && m_LastCanvasH > 32.0f)
	{
		m_PendingFitOnNextViewport = false;
		FitToViewport();
	}

	const bool hasTex = (m_Image && m_Image->IsLoaded());
	ImGuiIO& io = ImGui::GetIO();

	// Precompute minimap state & rect so minimap clicks/drags never conflict with canvas pan
	float cw = 0.0f, ch = 0.0f;
	GetDisplayedContentSize(cw, ch);
	const float scaledW = cw * m_Zoom;
	const float scaledH = ch * m_Zoom;
	const bool showNav = hasTex && m_ShowMinimap && !m_Renderer.IsUploadedCubeMap() &&
		m_Settings.mipMode != EMipViewMode::MipStrip &&
		m_Settings.channelMode != EChannelMode::SplitRgbAlpha &&
		m_Settings.tilingCount == 1 &&
		m_Renderer.GetThumbnailImGuiTexID() != ImTextureID_Invalid &&
		(scaledW > m_LastCanvasW + 8.0f || scaledH > m_LastCanvasH + 8.0f);

	float mx0 = 0.0f, my0 = 0.0f, mx1 = 0.0f, my1 = 0.0f, mw = 0.0f, mh = 0.0f;
	bool overMinimap = false;
	if (showNav)
	{
		const float maxThumb = 148.0f;
		const float tw = (float)(std::max)(1u, m_Renderer.GetThumbWidth());
		const float th = (float)(std::max)(1u, m_Renderer.GetThumbHeight());
		const float scale = (std::min)(maxThumb / tw, maxThumb / th);
		mw = (std::max)(36.0f, tw * scale);
		mh = (std::max)(36.0f, th * scale);
		mx1 = winPos.x + m_LastCanvasW - 12.0f;
		my1 = winPos.y + m_LastCanvasH - 12.0f;
		mx0 = mx1 - mw;
		my0 = my1 - mh;
		overMinimap = (io.MousePos.x >= mx0 - 4.0f && io.MousePos.x <= mx1 + 4.0f &&
			io.MousePos.y >= my0 - 4.0f && io.MousePos.y <= my1 + 4.0f);
	}

	if (showNav && overMinimap && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		m_IsDraggingMinimap = true;
	if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
		m_IsDraggingMinimap = false;

	// Invisible interactive canvas button to capture drag/wheel reliably inside Viewport
	ImGui::InvisibleButton("##ViewportCanvas", ImVec2(m_LastCanvasW, m_LastCanvasH),
		ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
	const bool hovered = ImGui::IsItemHovered();
	const bool active = ImGui::IsItemActive();

	if (m_IsDraggingMinimap && showNav)
	{
		const float nu = (std::clamp)((io.MousePos.x - mx0) / mw, 0.0f, 1.0f);
		const float nv = (std::clamp)((io.MousePos.y - my0) / mh, 0.0f, 1.0f);
		m_PanX = (0.5f - nu) * scaledW;
		m_PanY = (0.5f - nv) * scaledH;
		ClampPanToReasonableBounds();
	}

	// Handle zoom / pan / 3D cubemap orbit
	if (hasTex && hovered && !overMinimap && !m_IsDraggingMinimap && std::fabs(io.MouseWheel) > 0.001f)
	{
		if (m_Renderer.IsUploadedCubeMap() && m_Settings.cubeMode == ECubeViewMode::Skybox360)
		{
			m_Settings.cubeFovDeg = (std::clamp)(m_Settings.cubeFovDeg - io.MouseWheel * 4.0f, 30.0f, 120.0f);
		}
		else
		{
			const float factor = std::pow(1.15f, io.MouseWheel);
			AdjustZoomAroundPoint(factor, io.MousePos.x, io.MousePos.y);
		}
	}

	if (hasTex && active && !m_IsDraggingMinimap &&
		(ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 1.0f)))
	{
		const ImVec2 delta = io.MouseDelta;
		if (m_Renderer.IsUploadedCubeMap() && m_Settings.cubeMode != ECubeViewMode::CrossUnfold)
		{
			m_Settings.cubeYaw += delta.x * 0.006f;
			m_Settings.cubePitch = (std::clamp)(m_Settings.cubePitch + delta.y * 0.006f, -1.52f, 1.52f);
		}
		else
		{
			m_PanX += delta.x;
			m_PanY += delta.y;
			ClampPanToReasonableBounds();
		}
	}

	if (hasTex && hovered && !overMinimap && !m_IsDraggingMinimap && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
	{
		if (!m_Renderer.IsUploadedCubeMap() || m_Settings.cubeMode == ECubeViewMode::CrossUnfold)
		{
			if (std::fabs(m_Zoom - 1.0f) < 0.01f)
				FitToViewport();
			else
				ResetZoom100();
		}
	}

	// Render GPU DTX canvas via ImGui DrawCallback
	ImDrawList* drawList = ImGui::GetWindowDrawList();
	drawList->AddRectFilled(winPos, ImVec2(winPos.x + m_LastCanvasW, winPos.y + m_LastCanvasH), IM_COL32(20, 22, 26, 255));

	SCanvasDrawCmdData drawData;
	drawData.renderer = &m_Renderer;
	drawData.settings = m_Settings;
	drawData.displayPosX = ImGui::GetMainViewport()->Pos.x;
	drawData.displayPosY = ImGui::GetMainViewport()->Pos.y;
	drawData.canvasX = m_LastCanvasX;
	drawData.canvasY = m_LastCanvasY;
	drawData.canvasW = m_LastCanvasW;
	drawData.canvasH = m_LastCanvasH;
	drawData.zoom = m_Zoom;
	drawData.panX = m_PanX;
	drawData.panY = m_PanY;

	if (hasTex)
	{
		m_Renderer.QueueCanvasDraw(drawList, drawData);

		// Live pixel hover readback (O(1) single-pixel / single-4x4-block)
		if (hovered && !overMinimap && !m_IsDraggingMinimap)
		{
			uint32_t face = 0, mip = 0, px = 0, py = 0;
			if (m_Renderer.ScreenToTexturePixel(drawData, io.MousePos.x, io.MousePos.y, face, mip, px, py))
			{
				uint8_t r = 0, g = 0, b = 0, a = 0;
				int palIdx = -1;
				if (m_Image->SamplePixelBGRA(face, mip, px, py, m_Settings.swap32pOrder, r, g, b, a, palIdx))
				{
					m_HasHoveredPixel = true;
					m_HoverFace = face;
					m_HoverMip = mip;
					m_HoverX = px;
					m_HoverY = py;
					m_HoverR = r;
					m_HoverG = g;
					m_HoverB = b;
					m_HoverA = a;
					m_HoverPalIdx = palIdx;
				}
			}
			else
			{
				m_HasHoveredPixel = false;
			}
		}

		// Top-left Viewport Info Pill
		const SDtxInfo& info = m_Image->GetInfo();
		const uint32_t activeMip = (m_Settings.mipMode == EMipViewMode::SingleMip)
			? (uint32_t)(std::clamp)(m_Settings.selectedMip, (int)m_Renderer.GetGpuBaseMipOffset(), (int)m_Image->GetMipCount() - 1)
			: m_Renderer.GetGpuBaseMipOffset();
		const SDtxMipLevel* pActiveMip = m_Image->GetMip(0, activeMip);
		char hudTop[256];
		if (pActiveMip)
		{
			std::snprintf(hudTop, sizeof(hudTop), "Mip %u (%ux%u)  |  %.0f%%  |  %s",
				activeMip, pActiveMip->width, pActiveMip->height,
				m_Zoom * 100.0f,
				CDtxImage::GetBppName(info.bpp));
		}
		else
		{
			std::snprintf(hudTop, sizeof(hudTop), "%.0f%%", m_Zoom * 100.0f);
		}
		const ImVec2 pillSize = ImGui::CalcTextSize(hudTop);
		drawList->AddRectFilled(
			ImVec2(winPos.x + 10.0f, winPos.y + 10.0f),
			ImVec2(winPos.x + 26.0f + pillSize.x, winPos.y + 18.0f + pillSize.y),
			IM_COL32(14, 16, 20, 200), 5.0f);
		drawList->AddText(ImVec2(winPos.x + 18.0f, winPos.y + 14.0f), IM_COL32(230, 235, 245, 255), hudTop);

		// Bottom-left Live Pixel Pill
		if (m_HasHoveredPixel && pActiveMip)
		{
			char pixTxt[256];
			const float u = ((float)m_HoverX + 0.5f) / (float)(std::max)(1u, pActiveMip->width);
			const float v = ((float)m_HoverY + 0.5f) / (float)(std::max)(1u, pActiveMip->height);
			if (m_HoverPalIdx >= 0)
			{
				std::snprintf(pixTxt, sizeof(pixTxt),
					"(%u, %u)  UV (%.3f, %.3f)  RGBA (%u, %u, %u, %u)  #%02X%02X%02X%02X  Pal[%d]",
					m_HoverX, m_HoverY, u, v, m_HoverR, m_HoverG, m_HoverB, m_HoverA,
					m_HoverA, m_HoverR, m_HoverG, m_HoverB, m_HoverPalIdx);
			}
			else
			{
				std::snprintf(pixTxt, sizeof(pixTxt),
					"(%u, %u)  UV (%.3f, %.3f)  RGBA (%u, %u, %u, %u)  #%02X%02X%02X%02X",
					m_HoverX, m_HoverY, u, v, m_HoverR, m_HoverG, m_HoverB, m_HoverA,
					m_HoverA, m_HoverR, m_HoverG, m_HoverB);
			}
			const ImVec2 ptSz = ImGui::CalcTextSize(pixTxt);
			const float boxY1 = winPos.y + m_LastCanvasH - 10.0f;
			const float boxY0 = boxY1 - ptSz.y - 10.0f;
			drawList->AddRectFilled(ImVec2(winPos.x + 10.0f, boxY0), ImVec2(winPos.x + 44.0f + ptSz.x, boxY1), IM_COL32(14, 16, 20, 215), 5.0f);
			drawList->AddRectFilled(ImVec2(winPos.x + 16.0f, boxY0 + 5.0f), ImVec2(winPos.x + 30.0f, boxY1 - 5.0f), IM_COL32(m_HoverR, m_HoverG, m_HoverB, 255), 2.0f);
			drawList->AddRect(ImVec2(winPos.x + 16.0f, boxY0 + 5.0f), ImVec2(winPos.x + 30.0f, boxY1 - 5.0f), IM_COL32(255, 255, 255, 160), 2.0f);
			drawList->AddText(ImVec2(winPos.x + 36.0f, boxY0 + 5.0f), IM_COL32(235, 240, 245, 255), pixTxt);
		}

		// Bottom-right Minimap Navigator when zoomed content exceeds viewport
		if (showNav)
		{
			drawList->AddRectFilled(ImVec2(mx0 - 4.0f, my0 - 4.0f), ImVec2(mx1 + 4.0f, my1 + 4.0f), IM_COL32(14, 16, 20, 220), 4.0f);
			drawList->AddImage(m_Renderer.GetThumbnailImGuiTexID(), ImVec2(mx0, my0), ImVec2(mx1, my1));

			// Compute visible rectangle in normalized [0..1] image coords
			const float imgCenterX = winPos.x + m_LastCanvasW * 0.5f + m_PanX;
			const float imgCenterY = winPos.y + m_LastCanvasH * 0.5f + m_PanY;
			const float imgX0 = imgCenterX - scaledW * 0.5f;
			const float imgY0 = imgCenterY - scaledH * 0.5f;

			const float u0 = (std::clamp)((winPos.x - imgX0) / scaledW, 0.0f, 1.0f);
			const float v0 = (std::clamp)((winPos.y - imgY0) / scaledH, 0.0f, 1.0f);
			const float u1 = (std::clamp)((winPos.x + m_LastCanvasW - imgX0) / scaledW, 0.0f, 1.0f);
			const float v1 = (std::clamp)((winPos.y + m_LastCanvasH - imgY0) / scaledH, 0.0f, 1.0f);

			drawList->AddRect(
				ImVec2(mx0 + u0 * mw, my0 + v0 * mh),
				ImVec2(mx0 + u1 * mw, my0 + v1 * mh),
				IM_COL32(80, 185, 255, 255), 0.0f, 0, 2.0f);
		}
	}
	else
	{
		const char* hint = m_LastLoadError.empty()
			? "Drag & Drop a .dtx file or folder here, or press Ctrl+O to Open"
			: m_LastLoadError.c_str();
		const ImVec2 hsz = ImGui::CalcTextSize(hint);
		drawList->AddText(
			ImVec2(winPos.x + (m_LastCanvasW - hsz.x) * 0.5f, winPos.y + (m_LastCanvasH - hsz.y) * 0.5f),
			m_LastLoadError.empty() ? IM_COL32(150, 158, 172, 255) : IM_COL32(235, 110, 110, 255),
			hint);
	}

	ImGui::End();
}

void CDtxApp::DrawInspectorPanel()
{
	if (!ImGui::Begin("Inspector", &m_ShowInspector))
	{
		ImGui::End();
		return;
	}

	if (!m_Image || !m_Image->IsLoaded())
	{
		ImGui::TextDisabled("No texture loaded.");
		ImGui::End();
		return;
	}

	const SDtxInfo& info = m_Image->GetInfo();

	if (ImGui::CollapsingHeader("Overview", ImGuiTreeNodeFlags_DefaultOpen))
	{
		ImGui::Text("Dimensions: %u x %u px", info.width, info.height);
		ImGui::Text("Format:     %s", CDtxImage::GetBppName(info.bpp));
		ImGui::Text("Mipmaps:    %u in file (runtime: %u, extra1=%u)", info.nMipmapsFile, info.nMipmapsRuntime, (unsigned)info.rawExtra1);
		ImGui::Text("File Size:  %s", dtxu::FormatBytes(info.fileSizeBytes).c_str());
		ImGui::Text("VRAM Est.:  %s", dtxu::FormatBytes(info.estimatedVramBytes).c_str());
		ImGui::TextWrapped("GPU Mode:   %s", m_Renderer.GetGpuUploadNote().c_str());
		if (!info.isPowerOfTwo)
			ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "Non-Power-Of-Two texture");
		if (info.hasSub4x4DxtMips)
			ImGui::TextDisabled("Sub-4x4 DXT mips: %s", info.usingLegacySub4x4Packing ? "Legacy packing" : "Block-aligned");
	}

	if (ImGui::CollapsingHeader("Display & Shader Controls", ImGuiTreeNodeFlags_DefaultOpen))
	{
		const char* chanNames[] = { "RGBA", "RGB (Opaque)", "Red", "Green", "Blue", "Alpha", "Split RGB|A", "Bump Normal", "Bump Lum" };
		int cm = (int)m_Settings.channelMode;
		const int maxChan = info.isLumBumpMap ? 9 : (info.isBumpMap ? 8 : 7);
		if (ImGui::Combo("Channel", &cm, chanNames, maxChan))
			m_Settings.channelMode = (EChannelMode)cm;

		const char* bgNames[] = { "Checker Dark", "Checker Light", "Black", "Mid Gray", "White", "Custom" };
		int bm = (int)m_Settings.bgMode;
		if (ImGui::Combo("Background", &bm, bgNames, 6))
			m_Settings.bgMode = (EBackgroundMode)bm;
		if (m_Settings.bgMode == EBackgroundMode::SolidCustom)
			ImGui::ColorEdit3("Custom Bg", m_Settings.customBgColor);

		const char* filtNames[] = { "Auto (Smart)", "Point / Nearest", "Linear" };
		int fm = (int)m_Settings.filter;
		if (ImGui::Combo("Filter", &fm, filtNames, 3))
			m_Settings.filter = (ESampleFilter)fm;

		if (info.isCubeMap)
		{
			const char* cubeNames[] = { "Cross Unfold (2D)", "3D Sphere Orbit", "360 Skybox View" };
			int cvm = (int)m_Settings.cubeMode;
			if (ImGui::Combo("Cubemap View", &cvm, cubeNames, 3))
			{
				m_Settings.cubeMode = (ECubeViewMode)cvm;
				if (m_FitOnOpen) FitToViewport();
			}
			if (m_Settings.cubeMode == ECubeViewMode::Skybox360)
				ImGui::SliderFloat("FOV", &m_Settings.cubeFovDeg, 30.0f, 120.0f, "%.0f deg");
		}

		// Mipmap selector
		const char* mipModes[] = { "Auto", "Single Mip", "Mip Strip" };
		int mm = (int)m_Settings.mipMode;
		if (ImGui::Combo("Mip Mode", &mm, mipModes, info.isCubeMap ? 2 : 3))
		{
			m_Settings.mipMode = (EMipViewMode)mm;
			RequestHistogramUpdate();
		}
		if (m_Settings.mipMode == EMipViewMode::SingleMip && info.nMipmapsFile > 1)
		{
			const int minM = (int)m_Renderer.GetGpuBaseMipOffset();
			const int maxM = (int)info.nMipmapsFile - 1;
			if (ImGui::SliderInt("Mip Level", &m_Settings.selectedMip, minM, maxM))
				RequestHistogramUpdate();
			const SDtxMipLevel* pM = m_Image->GetMip(0, (uint32_t)m_Settings.selectedMip);
			if (pM)
				ImGui::TextDisabled("  Mip %d: %ux%u (%s)", m_Settings.selectedMip, pM->width, pM->height, dtxu::FormatBytes(pM->rawBytes.size()).c_str());
		}

		ImGui::SliderInt("Tiling", &m_Settings.tilingCount, 1, 3, "%dx");
		ImGui::Checkbox("1x1 Pixel Grid", &m_Settings.showPixelGrid);
		ImGui::SameLine();
		ImGui::Checkbox("4x4 DXT Grid", &m_Settings.showBlockGrid);

		ImGui::Checkbox("AlphaTest Preview", &m_Settings.alphaTestEnabled);
		if (m_Settings.alphaTestEnabled)
		{
			ImGui::SliderInt("AlphaRef", &m_Settings.alphaRef, 0, 255);
			ImGui::Checkbox("Highlight Clipped Pixels", &m_Settings.alphaHighlightClipped);
		}

		ImGui::SliderFloat("Exposure (EV)", &m_Settings.exposureEV, -4.0f, 4.0f, "%+.2f");
		ImGui::Checkbox("sRGB Gamma Preview", &m_Settings.srgbPreview);
	}

	if (ImGui::CollapsingHeader("Live Pixel Inspector", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (m_HasHoveredPixel)
		{
			const ImVec4 swatch((float)m_HoverR / 255.0f, (float)m_HoverG / 255.0f, (float)m_HoverB / 255.0f, 1.0f);
			ImGui::ColorButton("##PixSwatch", swatch, ImGuiColorEditFlags_NoTooltip, ImVec2(32.0f, 32.0f));
			ImGui::SameLine();
			ImGui::BeginGroup();
			if (m_Image->GetFaceCount() > 1)
				ImGui::Text("Face %s | Mip %u | (%u, %u)", CDtxImage::GetCubeFaceLabel(m_HoverFace), m_HoverMip, m_HoverX, m_HoverY);
			else
				ImGui::Text("Mip %u | Pos (%u, %u)", m_HoverMip, m_HoverX, m_HoverY);
			ImGui::Text("RGBA: (%u, %u, %u, %u)", m_HoverR, m_HoverG, m_HoverB, m_HoverA);
			ImGui::EndGroup();

			if (m_FontMono) ImGui::PushFont(m_FontMono);
			ImGui::Text("Float: (%.3f, %.3f, %.3f, %.3f)",
				m_HoverR / 255.0f, m_HoverG / 255.0f, m_HoverB / 255.0f, m_HoverA / 255.0f);
			char hexStr[32];
			std::snprintf(hexStr, sizeof(hexStr), "#%02X%02X%02X%02X", m_HoverA, m_HoverR, m_HoverG, m_HoverB);
			ImGui::Text("Hex: %s", hexStr);
			if (m_FontMono) ImGui::PopFont();
			ImGui::SameLine();
			if (ImGui::SmallButton("Copy Hex"))
				CopyTextToClipboard(m_hWnd, hexStr);
			if (m_HoverPalIdx >= 0)
				ImGui::Text("Palette Index: %d", m_HoverPalIdx);
		}
		else
		{
			ImGui::TextDisabled("Hover over texture in Viewport");
		}
	}

	if (ImGui::CollapsingHeader("DTX Header & Flags", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (m_FontMono) ImGui::PushFont(m_FontMono);
		ImGui::Text("Version:        %d", info.version);
		ImGui::Text("TextureGroup:   %u", info.textureGroup);
		ImGui::Text("Priority:       %u", info.texturePriority);
		ImGui::Text("NonS3TC Offset: %u", info.nonS3tcMipOffset);
		ImGui::Text("UI Mip Offset:  %u", info.uiMipOffset);
		ImGui::Text("Detail Scale:   %.3f", info.detailScale);
		ImGui::Text("Detail Angle:   %d deg", (int)info.detailAngle);
		ImGui::Text("IFlags:         0x%08X", (unsigned)info.iFlags);
		ImGui::Text("UserFlags:      0x%08X (%d)", (unsigned)info.userFlags, info.userFlags);
		if (m_FontMono) ImGui::PopFont();

		// Decoded IFlags chips
		auto flagRow = [&](const char* name, int32_t bit)
		{
			if (info.iFlags & bit)
				ImGui::BulletText("%s", name);
		};
		if (info.iFlags != 0)
		{
			ImGui::TextDisabled("Active IFlags:");
			flagRow("DTX_FULLBRITE", DtxFlagBits::FullBrite);
			flagRow("DTX_PREFER16BIT", DtxFlagBits::Prefer16Bit);
			flagRow("DTX_PREFER4444", DtxFlagBits::Prefer4444);
			flagRow("DTX_PREFER5551", DtxFlagBits::Prefer5551);
			flagRow("DTX_32BITSYSCOPY", DtxFlagBits::SysCopy32Bit);
			flagRow("DTX_NOSYSCACHE", DtxFlagBits::NoSysCache);
			flagRow("DTX_CUBEMAP", DtxFlagBits::CubeMap);
			flagRow("DTX_BUMPMAP", DtxFlagBits::BumpMap);
			flagRow("DTX_LUMBUMPMAP", DtxFlagBits::LumBumpMap);
			flagRow("DTX_SECTIONSFIXED", DtxFlagBits::SectionsFixed);
		}

		ImGui::Separator();
		ImGui::TextDisabled("CommandString:");
		if (info.commandString.empty())
		{
			ImGui::TextDisabled("  (empty)");
		}
		else
		{
			if (m_FontMono) ImGui::PushFont(m_FontMono);
			ImGui::TextWrapped("%s", info.commandString.c_str());
			if (m_FontMono) ImGui::PopFont();
			if (ImGui::SmallButton("Copy CommandString"))
				CopyTextToClipboard(m_hWnd, info.commandString);
		}
		if (info.hasAlphaRef)
			ImGui::Text("Parsed AlphaRef: %u", info.parsedAlphaRef);
		if (info.hasMipMapBias)
			ImGui::Text("Parsed MipMapBias: %.2f", info.parsedMipMapBias);
	}

	const std::vector<SDtxSectionInfo>& secs = m_Image->GetSections();
	if (ImGui::CollapsingHeader("Sections & Palette"))
	{
		if (secs.empty())
		{
			ImGui::TextDisabled("No DtxSections.");
		}
		else
		{
			for (size_t i = 0; i < secs.size(); ++i)
			{
				ImGui::BulletText("[%zu] Type: '%s' | Name: '%s' (%s)",
					i, secs[i].type.c_str(), secs[i].name.c_str(),
					dtxu::FormatBytes(secs[i].dataLen).c_str());
			}
		}

		if (m_Image->HasPalette())
		{
			ImGui::Separator();
			if (ImGui::Checkbox("Swap Palette Order (Tools RGBA <-> ARGB)", &m_Settings.swap32pOrder))
			{
				std::string st;
				m_Renderer.UploadImage(*m_Image, m_Settings.swap32pOrder, st);
				RequestHistogramUpdate();
			}

			uint32_t pal[256] = {};
			m_Image->GetPaletteBGRA(pal, m_Settings.swap32pOrder);
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const ImVec2 p0 = ImGui::GetCursorScreenPos();
			const float cell = 13.0f;
			const float total = cell * 16.0f;
			ImGui::InvisibleButton("##PaletteGrid", ImVec2(total, total));
			const bool palHover = ImGui::IsItemHovered();
			int hoveredIdx = -1;
			const ImVec2 mp = ImGui::GetIO().MousePos;
			for (int row = 0; row < 16; ++row)
			{
				for (int col = 0; col < 16; ++col)
				{
					const int idx = row * 16 + col;
					const uint32_t bgra = pal[idx];
					const uint8_t b = (uint8_t)(bgra & 0xFFu);
					const uint8_t g = (uint8_t)((bgra >> 8) & 0xFFu);
					const uint8_t r = (uint8_t)((bgra >> 16) & 0xFFu);
					const float x0 = p0.x + col * cell;
					const float y0 = p0.y + row * cell;
					dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + cell - 1.0f, y0 + cell - 1.0f), IM_COL32(r, g, b, 255));
					if (palHover && mp.x >= x0 && mp.x < x0 + cell && mp.y >= y0 && mp.y < y0 + cell)
						hoveredIdx = idx;
				}
			}
			if (hoveredIdx >= 0)
			{
				const uint32_t bgra = pal[hoveredIdx];
				ImGui::Text("Idx %3d: RGBA(%u, %u, %u, %u)", hoveredIdx,
					(unsigned)((bgra >> 16) & 0xFFu), (unsigned)((bgra >> 8) & 0xFFu),
					(unsigned)(bgra & 0xFFu), (unsigned)((bgra >> 24) & 0xFFu));
			}
		}
	}

	if (ImGui::CollapsingHeader("Channel Histogram & Alpha Stats"))
	{
		SDtxHistogram histCopy;
		bool computing = false;
		{
			std::lock_guard<std::mutex> lk(m_HistMutex);
			histCopy = m_Histogram;
			computing = m_HistComputing;
		}

		if (computing && !histCopy.valid)
		{
			ImGui::TextDisabled("Computing histogram in background...");
		}
		else if (histCopy.valid)
		{
			ImGui::Text("Alpha: min=%u  max=%u  avg=%.1f", (unsigned)histCopy.minAlpha, (unsigned)histCopy.maxAlpha, histCopy.avgAlpha);
			const double denom = (histCopy.totalPixels > 0) ? (100.0 / (double)histCopy.totalPixels) : 0.0;
			ImGui::Text("Opaque: %.1f%% | Cutout(0): %.1f%% | Blend: %.1f%%",
				histCopy.opaquePixels * denom,
				histCopy.transparentPixels * denom,
				histCopy.translucentPixels * denom);

			const ImVec2 plotSize(ImGui::GetContentRegionAvail().x, 90.0f);
			if (plotSize.x > 40.0f)
			{
				const ImVec2 p0 = ImGui::GetCursorScreenPos();
				ImGui::InvisibleButton("##HistPlot", plotSize);
				ImDrawList* dl = ImGui::GetWindowDrawList();
				dl->AddRectFilled(p0, ImVec2(p0.x + plotSize.x, p0.y + plotSize.y), IM_COL32(18, 20, 24, 255), 3.0f);
				const uint32_t maxV = (std::max)(1u, (std::max)(histCopy.maxRgbCount, histCopy.maxAlphaCount));
				const float barW = plotSize.x / 256.0f;
				auto drawCurve = [&](const uint32_t bins[256], ImU32 col)
				{
					for (int i = 0; i < 255; ++i)
					{
						const float h0 = std::sqrt((float)bins[i] / (float)maxV) * (plotSize.y - 6.0f);
						const float h1 = std::sqrt((float)bins[i + 1] / (float)maxV) * (plotSize.y - 6.0f);
						dl->AddLine(
							ImVec2(p0.x + i * barW, p0.y + plotSize.y - 3.0f - h0),
							ImVec2(p0.x + (i + 1) * barW, p0.y + plotSize.y - 3.0f - h1),
							col, 1.25f);
					}
				};
				drawCurve(histCopy.histR, IM_COL32(235, 80, 80, 210));
				drawCurve(histCopy.histG, IM_COL32(80, 225, 100, 210));
				drawCurve(histCopy.histB, IM_COL32(85, 155, 255, 210));
				drawCurve(histCopy.histA, IM_COL32(220, 220, 220, 180));
				dl->AddRect(p0, ImVec2(p0.x + plotSize.x, p0.y + plotSize.y), IM_COL32(55, 60, 70, 255), 3.0f);
			}
		}
	}

	ImGui::End();
}

void CDtxApp::DrawStatusBar()
{
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	const float statusH = 26.0f;
	ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x, vp->WorkPos.y + vp->WorkSize.y - statusH));
	ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x, statusH));

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 4.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	if (ImGui::Begin("##StatusBar", nullptr, flags))
	{
		if (!m_StatusMessage.empty())
		{
			ImGui::TextUnformatted(m_StatusMessage.c_str());
		}
		else if (m_Image && m_Image->IsLoaded())
		{
			const SDtxInfo& info = m_Image->GetInfo();
			ImGui::Text("%s  |  %ux%u  |  %s  |  %u mips  |  %s  |  Zoom %.0f%%",
				info.filePath.c_str(),
				info.width, info.height,
				CDtxImage::GetBppName(info.bpp),
				info.nMipmapsFile,
				dtxu::FormatBytes(info.fileSizeBytes).c_str(),
				m_Zoom * 100.0f);
		}
		else
		{
			ImGui::TextDisabled("Ready - Max GPU Texture: %ux%u", m_Renderer.GetMaxTextureWidth(), m_Renderer.GetMaxTextureHeight());
		}
	}
	ImGui::End();
	ImGui::PopStyleVar(2);
}

void CDtxApp::DrawShortcutsModal()
{
	ImGui::OpenPopup("DtxView Help & Shortcuts");
	if (ImGui::BeginPopupModal("DtxView Help & Shortcuts", &m_ShowShortcutsModal, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("LithTech DTX Texture Viewer v2.0 (Direct3D 9 + Dear ImGui)");
		ImGui::TextDisabled("Hardware Max Texture: %ux%u  |  Shader: %s",
			m_Renderer.GetMaxTextureWidth(), m_Renderer.GetMaxTextureHeight(),
			m_Renderer.HasPixelShader30() ? "ps_3_0" : "ps_2_0");
		ImGui::Separator();
		ImGui::BulletText("Mouse Wheel: Zoom around cursor (5%% - 6400%%)");
		ImGui::BulletText("Left / Middle Drag: Pan image (or Orbit 3D Cubemap)");
		ImGui::BulletText("Double-Click Viewport: Toggle Fit <-> 100%% (1:1)");
		ImGui::BulletText("F / Ctrl+0: Fit to Window   |   1 / Ctrl+1: 100%%");
		ImGui::BulletText("G / Shift+G: Toggle 1x1 Pixel Grid / 4x4 DXT Block Grid");
		ImGui::BulletText("T: Toggle AlphaTest (AlphaRef) Preview");
		ImGui::BulletText("Left / Right or PageUp / PageDown: Prev / Next .dtx");
		ImGui::BulletText("Ctrl+O: Open File   |   Ctrl+Shift+O: Open Folder");
		ImGui::BulletText("Ctrl+E: Export PNG / TGA / BMP / DDS");
		ImGui::BulletText("B / I / M: Toggle Browser / Inspector / Minimap");
		ImGui::BulletText("F5: Reload   |   F11: Fullscreen");
		ImGui::Separator();
		if (ImGui::Button("Close", ImVec2(120.0f, 0.0f)))
			m_ShowShortcutsModal = false;
		ImGui::EndPopup();
	}
}
