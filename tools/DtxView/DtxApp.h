#ifndef __DTXVIEW_DTXAPP_H__
#define __DTXVIEW_DTXAPP_H__

#include "DtxImage.h"
#include "DtxRenderer.h"
#include <shellapi.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct SBrowserFileEntry
{
	std::string fullPath;
	std::string displayName;
	uint64_t sizeBytes = 0;
};

class CDtxApp
{
public:
	CDtxApp();
	~CDtxApp();

	bool Init(HWND hWnd, std::string& outError);
	void Shutdown();

	void RenderFrame();
	void OnResize(uint32_t width, uint32_t height);
	void OnDropFiles(HDROP hDrop);

	bool OpenDtxFile(const std::string& utf8Path, bool addToRecent = true);
	bool OpenFolder(const std::string& utf8Dir, bool openFirstIfNone = true);
	void ReloadCurrentFile();
	void NavigateSibling(int delta);

	void FitToViewport();
	void ResetZoom100();
	void AdjustZoomAroundPoint(float factor, float pivotScreenX, float pivotScreenY);

	bool IsFullscreen() const { return m_Fullscreen; }
	void ToggleFullscreen();
	bool WantsQuit() const { return m_WantsQuit; }

private:
	void SetupStyle();
	void LoadFonts();
	void LoadSettings();
	void SaveSettings() const;
	void AddRecentFile(const std::string& utf8Path);

	void RefreshFolderListing();
	void TriggerExportDialog(int defaultFilterIdx);
	void TriggerExportCubemapFaces();
	void TriggerOpenFileDialog();
	void TriggerOpenFolderDialog();

	void RequestHistogramUpdate();
	void HistogramWorkerLoop();

	void DrawMainMenuBar();
	void DrawToolbar();
	void DrawDockSpace();
	void DrawBrowserPanel();
	void DrawViewportPanel();
	void DrawInspectorPanel();
	void DrawStatusBar();
	void DrawShortcutsModal();
	void HandleGlobalShortcuts();

	void GetDisplayedContentSize(float& outW, float& outH) const;
	void ClampPanToReasonableBounds();

	HWND m_hWnd = nullptr;
	CDtxRenderer m_Renderer;
	std::shared_ptr<CDtxImage> m_Image;
	std::string m_LastLoadError;
	std::string m_StatusMessage;
	double m_StatusMessageTimer = 0.0;

	SDtxRenderSettings m_Settings;
	float m_Zoom = 1.0f;
	float m_PanX = 0.0f;
	float m_PanY = 0.0f;
	float m_LastCanvasX = 0.0f;
	float m_LastCanvasY = 0.0f;
	float m_LastCanvasW = 800.0f;
	float m_LastCanvasH = 600.0f;
	bool m_PendingFitOnNextViewport = false;
	bool m_FitOnOpen = true;

	// Hover / Pixel Inspector
	bool m_HasHoveredPixel = false;
	uint32_t m_HoverFace = 0;
	uint32_t m_HoverMip = 0;
	uint32_t m_HoverX = 0;
	uint32_t m_HoverY = 0;
	uint8_t m_HoverR = 0;
	uint8_t m_HoverG = 0;
	uint8_t m_HoverB = 0;
	uint8_t m_HoverA = 0;
	int m_HoverPalIdx = -1;

	// Panels & Layout
	bool m_ShowBrowser = true;
	bool m_ShowInspector = true;
	bool m_ShowMinimap = true;
	bool m_ShowShortcutsModal = false;
	bool m_NeedRebuildDockLayout = false;
	bool m_FirstFrameLayoutDone = false;
	bool m_ScrollBrowserToActive = false;
	bool m_IsDraggingMinimap = false;

	// Folder Browser
	std::string m_CurrentFolder;
	std::vector<SBrowserFileEntry> m_FolderFiles;
	int m_ActiveFolderIndex = -1;
	char m_BrowserFilter[128] = {};
	bool m_BrowserRecursive = false;
	int m_BrowserSortMode = 0; // 0: Name, 1: Size desc

	// Recent Files & Paths
	std::vector<std::string> m_RecentFiles;
	std::string m_SettingsDir;
	std::string m_ImGuiIniPath;
	std::string m_LastExportDir;

	// Fullscreen state
	bool m_Fullscreen = false;
	DWORD m_SavedStyle = WS_OVERLAPPEDWINDOW;
	DWORD m_SavedExStyle = WS_EX_ACCEPTFILES;
	WINDOWPLACEMENT m_SavedPlacement = {};

	// Fonts
	ImFont* m_FontUI = nullptr;
	ImFont* m_FontMono = nullptr;

	// Async Histogram Worker
	struct SHistJob
	{
		std::shared_ptr<const CDtxImage> image;
		uint32_t face = 0;
		uint32_t mip = 0;
		bool swap32p = false;
		uint64_t generation = 0;
	};
	std::thread m_HistThread;
	std::mutex m_HistMutex;
	std::condition_variable m_HistCV;
	bool m_HistStop = false;
	bool m_HistHasPending = false;
	SHistJob m_HistPendingJob;
	std::atomic<uint64_t> m_HistGen { 0 };
	SDtxHistogram m_Histogram;
	bool m_HistComputing = false;
	uint64_t m_HistResultGen = 0;

	bool m_WantsQuit = false;
};

#endif // __DTXVIEW_DTXAPP_H__
