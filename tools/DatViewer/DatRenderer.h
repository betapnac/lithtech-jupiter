#ifndef __DAT_RENDERER_H__
#define __DAT_RENDERER_H__

#include <d3d9.h>
#include <stdint.h>
#include <string>
#include <vector>

#include "DatModel.h"
#include "TexCache.h"

enum EDatViewMode
{
	eView_TexturedLightmap = 0,
	eView_LightmapOnly = 1,
	eView_TexturedUnlit = 2
};

struct SDatRenderOptions
{
	EDatViewMode viewMode;
	bool wireframe;
	bool showSkybox;
	bool showWorldModels;
	bool showHiddenWorldModels;
	bool showPolyGrids;
	bool enableFog;
	bool enableAlphaTest;
	bool backfaceCull;
	bool frustumCull;
	bool saturate2x;
	bool showHUD;
	bool fullscreen;
	float fovDegrees;

	SDatRenderOptions()
		: viewMode(eView_TexturedLightmap)
		, wireframe(false)
		, showSkybox(true)
		, showWorldModels(true)
		, showHiddenWorldModels(false)
		, showPolyGrids(true)
		, enableFog(true)
		, enableAlphaTest(true)
		, backfaceCull(true)
		, frustumCull(true)
		, saturate2x(false)
		, showHUD(true)
		, fullscreen(false)
		, fovDegrees(75.0f)
	{
	}
};

struct SDatCameraState
{
	LTVector pos;
	float yaw;   // radians around +Y
	float pitch; // radians around local +X

	SDatCameraState()
		: pos(0.0f, 0.0f, 0.0f)
		, yaw(0.0f)
		, pitch(0.0f)
	{
	}

	void GetBasis(LTVector &outRight, LTVector &outUp, LTVector &outForward) const;
};

class CDatRenderer
{
public:
	CDatRenderer();
	~CDatRenderer();

	bool Init(HWND hWnd);
	void Term();
	bool Resize(uint32_t width, uint32_t height);

	bool UploadWorld(const SDatWorld *pWorld, const char *pszProjectDir, const char *pszDatDir);
	void ReloadTextures(const char *pszProjectDir, const char *pszDatDir);
	void ReleaseWorld();
	void Update(float dt);

	void Render(
		const SDatCameraState &cam,
		const SDatRenderOptions &opts,
		float fps,
		float flySpeed,
		const char *pszViewpointLabel);

	IDirect3DDevice9 *GetDevice() const { return m_pDevice; }
	const CTexCache &GetTexCache() const { return m_TexCache; }
	uint32_t GetLastDrawnTris() const { return m_nLastDrawnTris; }
	size_t GetPolyGridCount() const { return m_PolyGrids.size(); }
	bool GetPolyGridInfo(size_t idx, SDatPolyGrid &outDesc) const;
	bool SaveBackBufferBMP(const char *pszBmpPath);
	bool BakeWaterEnvMapDTX(
		const LTVector &captureWorldPos,
		uint32_t outputSize,
		bool cubeMap,
		const SDatRenderOptions &opts,
		const char *pszOutDtxPath,
		int32_t applyGridIndex,
		std::string &outError);

private:
	struct SGpuSection
	{
		uint8_t shader;
		uint32_t startIndex;
		uint32_t triCount;
		uint32_t startVertex;
		uint32_t vertexCount;
		const SDatTexture *tex0;
		const SDatTexture *tex1;
		IDirect3DTexture9 *lmTex;
	};

	struct SGpuBlock
	{
		LTVector boundsMin;
		LTVector boundsMax;
		IDirect3DVertexBuffer9 *pVB;
		IDirect3DIndexBuffer9 *pIB;
		uint32_t vertexCount;
		uint32_t triCount;
		std::vector<SGpuSection> sections;

		SGpuBlock() : boundsMin(0, 0, 0), boundsMax(0, 0, 0), pVB(NULL), pIB(NULL), vertexCount(0), triCount(0) {}
	};

	struct SGpuWorldModel
	{
		std::string name;
		std::vector<SGpuBlock> blocks;
		LTVector boundsMin;
		LTVector boundsMax;
		LTVector center;
		bool visible;
		bool isSky;
		bool translucent;
		bool additive;
		bool fogDisable;

		SGpuWorldModel()
			: boundsMin(0, 0, 0)
			, boundsMax(0, 0, 0)
			, center(0, 0, 0)
			, visible(true)
			, isSky(false)
			, translucent(false)
			, additive(false)
			, fogDisable(false)
		{
		}
	};

	struct SGpuPolyGridModState
	{
		bool active;
		float accelAmount;
		uint32_t numAccelPoints;
		uint32_t xMin;
		uint32_t yMin;
		uint32_t xMax;
		uint32_t yMax;
		float prevImpactAmountLeft;
		uint32_t prevImpactX;
		uint32_t prevImpactY;

		SGpuPolyGridModState()
			: active(false)
			, accelAmount(15.0f)
			, numAccelPoints(10)
			, xMin(0)
			, yMin(0)
			, xMax(0)
			, yMax(0)
			, prevImpactAmountLeft(1.0f)
			, prevImpactX(0)
			, prevImpactY(0)
		{
		}
	};

	struct SGpuPolyGrid
	{
		SDatPolyGrid desc;
		uint32_t width;
		uint32_t height;
		uint32_t vertCount;
		uint32_t triCount;

		const SDatTexture *baseTex;
		const SDatTexture *envMapTex;

		std::vector<int8_t> data;
		std::vector<uint8_t> validVerts;
		std::vector<uint16_t> indices;
		std::vector<uint8_t> dampenBuffer;
		std::vector<uint8_t> distanceGrid;
		std::vector<float> waveBuf[2];
		uint32_t currWaveBuf;
		float prevFrameTime;

		float curXPan;
		float curYPan;
		float curXScale;
		float curYScale;
		bool scalingXUp;
		bool scalingYUp;
		float plasmaCount;
		float ringCounts[4];

		uint32_t colorTable[256];
		uint32_t fresnelLUT[1024];
		std::vector<SGpuPolyGridModState> modifiers;

		LTVector boundsMin;
		LTVector boundsMax;

		SGpuPolyGrid()
			: width(0)
			, height(0)
			, vertCount(0)
			, triCount(0)
			, baseTex(NULL)
			, envMapTex(NULL)
			, currWaveBuf(0)
			, prevFrameTime(0.1f)
			, curXPan(0.0f)
			, curYPan(0.0f)
			, curXScale(15.0f)
			, curYScale(15.0f)
			, scalingXUp(true)
			, scalingYUp(true)
			, plasmaCount(0.0f)
			, boundsMin(0, 0, 0)
			, boundsMax(0, 0, 0)
		{
			ringCounts[0] = 0.0f;
			ringCounts[1] = 1.0f;
			ringCounts[2] = 4.0f;
			ringCounts[3] = 3.0f;
			memset(colorTable, 0, sizeof(colorTable));
			memset(fresnelLUT, 0, sizeof(fresnelLUT));
		}
	};

	struct SHudGlyph
	{
		float u0, v0, u1, v1;
		float advanceX;
		float cellW;
		float cellH;
	};

	struct SFrustumPlane
	{
		float a, b, c, d;
	};

	bool CreateDevice(HWND hWnd);
	void BuildFontAtlas();
	void ReleaseFontAtlas();
	void ReleaseBlockList(std::vector<SGpuBlock> &blocks);
	bool UploadBlockList(const std::vector<SDatRenderBlock> &srcBlocks, std::vector<SGpuBlock> &outBlocks);
	void UploadPolyGrids(const std::vector<SDatPolyGrid> &srcGrids);
	void StepPolyGrid(SGpuPolyGrid &pg, float dt);
	void DrawPolyGrids(
		const LTVector &camPos,
		const LTVector &camRight,
		const LTVector &camUp,
		const LTVector &camForward,
		const SDatRenderOptions &opts,
		const SFrustumPlane planes[6],
		bool renderEarlyPass);

	void SetCameraMatrices(const LTVector &pos, const LTVector &right, const LTVector &up, const LTVector &forward, float fovDeg, float farZ, float aspectOverride = 0.0f, float nearZ = 4.0f);
	LTVector SelectBestWaterCapturePos(
		const SGpuPolyGrid &pg,
		const LTVector &defaultPos,
		const SDatRenderOptions &bakeOpts);
	void RenderWorldScene(
		const LTVector &camPos,
		const LTVector &right,
		const LTVector &up,
		const LTVector &forward,
		float fovDeg,
		float aspectOverride,
		float nearZ,
		const SDatRenderOptions &opts,
		bool includePolyGrids);
	void ExtractFrustum(const D3DMATRIX &vp, SFrustumPlane outPlanes[6]) const;
	bool IsAABBVisible(const SFrustumPlane planes[6], const LTVector &mn, const LTVector &mx) const;

	void DrawBlocksTexturedLightmap(const std::vector<SGpuBlock*> &blocks, const SDatRenderOptions &opts, bool forceBlend, bool additiveBlend);
	void DrawBlocksLightmapOnly(const std::vector<SGpuBlock*> &blocks, const SDatRenderOptions &opts);
	void DrawBlocksUnlitOrWire(const std::vector<SGpuBlock*> &blocks, const SDatRenderOptions &opts, bool wireframe);

	void DrawHud(const SDatCameraState &cam, const SDatRenderOptions &opts, float fps, float flySpeed, const char *pszViewpointLabel);
	void DrawHudRect(float x, float y, float w, float h, uint32_t color);
	void DrawHudText(float x, float y, uint32_t color, const char *pszText);

	HWND m_hWnd;
	IDirect3D9 *m_pD3D;
	IDirect3DDevice9 *m_pDevice;
	D3DPRESENT_PARAMETERS m_PP;

	CTexCache m_TexCache;
	const SDatWorld *m_pWorld;
	std::vector<SGpuBlock> m_MainBlocks;
	std::vector<SGpuWorldModel> m_WorldModels;
	std::vector<SGpuPolyGrid> m_PolyGrids;

	IDirect3DTexture9 *m_pFontTex;
	SHudGlyph m_Glyphs[96];

	uint32_t m_nLastDrawnTris;
};

#endif // __DAT_RENDERER_H__
