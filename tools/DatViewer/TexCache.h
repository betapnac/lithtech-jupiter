#ifndef __TEX_CACHE_H__
#define __TEX_CACHE_H__

#include <d3d9.h>
#include <stdint.h>
#include <string>
#include <unordered_map>
#include <vector>

struct SDatTexture
{
	IDirect3DTexture9 *pD3DTex;
	IDirect3DCubeTexture9 *pD3DCubeTex;
	uint16_t alphaRef; // 0 = no alphatest, else 1..255
	bool fullbright;
	bool missing;
	bool isCubeMap;
	uint32_t width;
	uint32_t height;

	SDatTexture()
		: pD3DTex(NULL)
		, pD3DCubeTex(NULL)
		, alphaRef(0)
		, fullbright(false)
		, missing(false)
		, isCubeMap(false)
		, width(0)
		, height(0)
	{
	}
};

class CTexCache
{
public:
	CTexCache();
	~CTexCache();

	void Init(IDirect3DDevice9 *pDevice, const char *pszProjectDir, const char *pszDatDir);
	void Term();

	void SetProjectDir(const char *pszProjectDir, const char *pszDatDir);
	const std::string &GetProjectDir() const { return m_sProjectDir; }

	const SDatTexture *AcquireTexture(const char *pszRelName);
	const SDatTexture *ReloadTexture(const char *pszPathOrRel);
	IDirect3DTexture9 *GetWhiteTexture() const { return m_pWhiteTex; }
	IDirect3DTexture9 *GetCheckerTexture() const { return m_pCheckerTex; }

	IDirect3DTexture9 *CreateLightmapTexture(uint32_t w, uint32_t h, const uint8_t *pRGB);
	bool LoadBitmapHeightmap(const char *pszRelName, std::vector<uint8_t> &outGray, uint32_t &outW, uint32_t &outH);

	static std::string DetectProjectRootFromDat(const char *pszDatPath);
	static std::string BuildDefaultWaterEnvRelPath(const char *pszDatPath, const char *pszGridName, int duplicateIdx = -1, bool cubeMap = false);
	static bool SavePixelsAsDXT1Dtx(const char *pszFullPath, uint32_t size, const uint32_t *pArgbPixels, uint32_t maxMipmaps, std::string &outError);
	static bool SaveCubeFacesAsDXT1Dtx(const char *pszFullPath, uint32_t size, const uint32_t *const pFacesArgb[6], uint32_t maxMipmaps, std::string &outError);

	uint32_t GetLoadedCount() const { return m_nLoadedCount; }
	uint32_t GetMissingCount() const { return m_nMissingCount; }

private:
	void CreateFallbackTextures();
	bool LoadTextureEntry(const char *pszRelName, SDatTexture &outTex);
	bool TryLoadDtxFromDisk(const char *pszFullPath, SDatTexture &outTex);
	std::string ResolveFullPath(const char *pszRelPath) const;

	IDirect3DDevice9 *m_pDevice;
	std::string m_sProjectDir;
	std::string m_sDatDir;
	std::unordered_map<std::string, SDatTexture> m_Cache;
	IDirect3DTexture9 *m_pWhiteTex;
	IDirect3DTexture9 *m_pCheckerTex;
	uint32_t m_nLoadedCount;
	uint32_t m_nMissingCount;
};

#endif // __TEX_CACHE_H__
