#ifndef __DTXVIEW_DTXRENDERER_H__
#define __DTXVIEW_DTXRENDERER_H__

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d9.h>

#include "DtxImage.h"
#include "imgui.h"

#include <cstdint>
#include <string>
#include <vector>

enum class EChannelMode : int
{
	RGBA = 0,
	RGB = 1,
	Red = 2,
	Green = 3,
	Blue = 4,
	Alpha = 5,
	SplitRgbAlpha = 6,
	BumpNormal = 7,
	BumpLuminance = 8
};

enum class EBackgroundMode : int
{
	CheckerDark = 0,
	CheckerLight = 1,
	SolidBlack = 2,
	SolidGray = 3,
	SolidWhite = 4,
	SolidCustom = 5
};

enum class ESampleFilter : int
{
	Auto = 0,
	Point = 1,
	Linear = 2
};

enum class ECubeViewMode : int
{
	CrossUnfold = 0,
	Sphere3D = 1,
	Skybox360 = 2
};

enum class EMipViewMode : int
{
	Auto = 0,
	SingleMip = 1,
	MipStrip = 2
};

struct SDtxRenderSettings
{
	EChannelMode channelMode = EChannelMode::RGBA;
	EBackgroundMode bgMode = EBackgroundMode::CheckerDark;
	float customBgColor[3] = { 0.14f, 0.15f, 0.18f };
	ESampleFilter filter = ESampleFilter::Auto;
	ECubeViewMode cubeMode = ECubeViewMode::CrossUnfold;
	EMipViewMode mipMode = EMipViewMode::Auto;
	int selectedMip = 0;
	int tilingCount = 1; // 1, 2, or 3
	bool showPixelGrid = true;
	bool showBlockGrid = false;
	bool showBorder = true;

	bool alphaTestEnabled = false;
	int alphaRef = 128;
	bool alphaHighlightClipped = true;

	float exposureEV = 0.0f;
	bool srgbPreview = false;
	bool swap32pOrder = false;

	// 3D cubemap camera angles (radians)
	float cubeYaw = 0.45f;
	float cubePitch = 0.2f;
	float cubeFovDeg = 75.0f;
};

struct SCanvasDrawCmdData
{
	class CDtxRenderer* renderer = nullptr;
	SDtxRenderSettings settings;
	float displayPosX = 0.0f;
	float displayPosY = 0.0f;
	float canvasX = 0.0f;
	float canvasY = 0.0f;
	float canvasW = 0.0f;
	float canvasH = 0.0f;
	float zoom = 1.0f;
	float panX = 0.0f; // Screen offset from canvas center to image center
	float panY = 0.0f;
};

class CDtxRenderer
{
public:
	CDtxRenderer();
	~CDtxRenderer();

	bool Init(HWND hWnd, std::string& outError);
	void Term();
	bool ResizeBackBuffer(uint32_t width, uint32_t height);

	bool BeginFrame();
	void EndFrameAndPresent(bool& outDeviceLost);
	bool TryRecoverDeviceLost();

	bool UploadImage(const CDtxImage& image, bool swap32pOrder, std::string& outStatus);
	void ReleaseUploadedTexture();

	void QueueCanvasDraw(ImDrawList* drawList, const SCanvasDrawCmdData& data);

	IDirect3DDevice9* GetDevice() const { return m_pDevice; }
	uint32_t GetMaxTextureWidth() const { return m_Caps.MaxTextureWidth; }
	uint32_t GetMaxTextureHeight() const { return m_Caps.MaxTextureHeight; }
	bool IsUploadedCompressed() const { return m_IsCompressedUpload; }
	bool IsUploadedCubeMap() const { return m_IsCubeMap; }
	uint32_t GetGpuBaseMipOffset() const { return m_GpuBaseMipOffset; }
	uint32_t GetUploadedMipCount() const { return m_UploadedMipCount; }
	ImTextureID GetThumbnailImGuiTexID() const { return (ImTextureID)(intptr_t)m_pThumbnailTex; }
	uint32_t GetThumbWidth() const { return m_ThumbW; }
	uint32_t GetThumbHeight() const { return m_ThumbH; }
	bool HasPixelShader30() const { return m_UsePS30; }
	const std::string& GetGpuUploadNote() const { return m_UploadNote; }

	// Hit-test / screen-to-image mapping helpers matching RenderCanvasInternal
	bool ScreenToTexturePixel(
		const SCanvasDrawCmdData& data,
		float screenX,
		float screenY,
		uint32_t& outFace,
		uint32_t& outMip,
		uint32_t& outX,
		uint32_t& outY) const;

	// Used by ImGui DrawCallback
	static void RenderCanvasCallback(const ImDrawList* parentList, const ImDrawCmd* cmd);

private:
	bool CreateDeviceInternal(HWND hWnd);
	bool CompileShaders();
	void ReleaseShaders();
	void RenderCanvasInternal(const SCanvasDrawCmdData& data, const RECT& clipRect);

	void Draw2DQuad(
		IDirect3DTexture9* tex,
		float x0, float y0, float x1, float y1,
		float uMax, float vMax,
		uint32_t texW, uint32_t texH,
		float zoomScale,
		int channelMode,
		int shaderMipIndex,
		bool useExplicitMip,
		const SDtxRenderSettings& s);

	void DrawCubeCross(const SCanvasDrawCmdData& data);
	void DrawCube3D(const SCanvasDrawCmdData& data);
	void SetupSamplerAndBgConstants(const SDtxRenderSettings& s, float quadX, float quadY, float quadW, float quadH, float zoomScale, bool wrapAddress);

	HWND m_hWnd = nullptr;
	IDirect3D9* m_pD3D = nullptr;
	IDirect3DDevice9* m_pDevice = nullptr;
	D3DPRESENT_PARAMETERS m_PP = {};
	D3DCAPS9 m_Caps = {};

	bool m_SupportsDXT1 = false;
	bool m_SupportsDXT3 = false;
	bool m_SupportsDXT5 = false;
	bool m_SupportsCubeDXT1 = false;
	bool m_SupportsCubeDXT3 = false;
	bool m_SupportsCubeDXT5 = false;
	bool m_UsePS30 = false;

	IDirect3DPixelShader9* m_pPS2D = nullptr;
	IDirect3DPixelShader9* m_pPSCubeCross = nullptr;
	IDirect3DPixelShader9* m_pPSCube3D = nullptr;

	// Uploaded texture state
	IDirect3DTexture9* m_pTex2D = nullptr;
	IDirect3DCubeTexture9* m_pTexCube = nullptr;
	IDirect3DTexture9* m_pThumbnailTex = nullptr; // Used for minimap & overview
	std::vector<IDirect3DTexture9*> m_PerMipTextures; // Used for NPOT or sub-4x4 mips

	uint32_t m_BaseWidth = 0;
	uint32_t m_BaseHeight = 0;
	uint32_t m_TotalFileMips = 0;
	uint32_t m_GpuBaseMipOffset = 0;
	uint32_t m_UploadedMipCount = 0;
	uint32_t m_ThumbW = 0;
	uint32_t m_ThumbH = 0;
	bool m_IsCubeMap = false;
	bool m_IsBumpMap = false;
	bool m_IsLumBumpMap = false;
	bool m_IsCompressedUpload = false;
	std::vector<uint32_t> m_MipWidths;
	std::vector<uint32_t> m_MipHeights;
	std::string m_UploadNote;
};

#endif // __DTXVIEW_DTXRENDERER_H__
