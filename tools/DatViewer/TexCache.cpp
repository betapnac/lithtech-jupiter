#include "bdefs.h"
#include "TexCache.h"

#include "SpriteFile.h"
#include "conparse.h"
#include "dtxmgr.h"
#include "load_pcx.h"
#include "pixelformat.h"
#include "s3tc_compress.h"
#include "streamsim.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace
{
	std::string NormalizeTexKey(const char *pName)
	{
		std::string s;
		if (!pName)
			return s;
		s.reserve(strlen(pName));
		for (const unsigned char *p = reinterpret_cast<const unsigned char*>(pName); *p; ++p)
		{
			unsigned char c = *p;
			if (c == '/')
				c = '\\';
			s.push_back(static_cast<char>(toupper(c)));
		}
		return s;
	}

	bool DirExists(const std::string &path)
	{
		if (path.empty())
			return false;
		DWORD attr = GetFileAttributesA(path.c_str());
		return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
	}

	bool FileExists(const std::string &path)
	{
		if (path.empty())
			return false;
		DWORD attr = GetFileAttributesA(path.c_str());
		return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
	}

	bool HasAnyDepFile(const std::string &dir)
	{
		std::string pattern = dir + "\\*.dep";
		WIN32_FIND_DATAA fd;
		HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
		if (h != INVALID_HANDLE_VALUE)
		{
			FindClose(h);
			return true;
		}
		return false;
	}

	uint16_t ParseAlphaRefFromCmd(const char *pszCmd)
	{
		if (!pszCmd || !pszCmd[0])
			return 0;

		char buf[DTX_COMMANDSTRING_LEN + 1];
		strncpy(buf, pszCmd, DTX_COMMANDSTRING_LEN);
		buf[DTX_COMMANDSTRING_LEN] = '\0';

		ConParse cParse;
		cParse.Init(buf);
		if (cParse.ParseFind("AlphaRef", false, 2))
		{
			const int v = atoi(cParse.m_Args[1]);
			if (v <= 0) return 0;
			if (v > 255) return 255;
			return (uint16_t)v;
		}
		return 0;
	}

	bool IsPowerOfTwo(uint32_t v)
	{
		return v != 0 && ((v & (v - 1u)) == 0);
	}

	std::string SanitizeFileComponent(const char *pszIn, const char *pszFallback)
	{
		std::string s = (pszIn && pszIn[0]) ? pszIn : pszFallback;
		while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
			s.erase(s.begin());
		while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '.'))
			s.pop_back();
		for (size_t i = 0; i < s.size(); ++i)
		{
			const char c = s[i];
			if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				s[i] = '_';
		}
		return s.empty() ? std::string(pszFallback) : s;
	}

	bool EnsureDirectoryChain(const std::string &dirPath)
	{
		if (dirPath.empty())
			return false;
		if (DirExists(dirPath))
			return true;

		size_t slash = dirPath.find_last_of("\\/");
		if (slash != std::string::npos && slash > 2)
		{
			if (!EnsureDirectoryChain(dirPath.substr(0, slash)))
				return false;
		}
		if (CreateDirectoryA(dirPath.c_str(), NULL))
			return true;
		return DirExists(dirPath);
	}

	void TouchEmptyFileIfMissing(const std::string &filePath)
	{
		if (FileExists(filePath))
			return;
		FILE *fp = fopen(filePath.c_str(), "wb");
		if (fp)
			fclose(fp);
	}
}

CTexCache::CTexCache()
	: m_pDevice(NULL)
	, m_pWhiteTex(NULL)
	, m_pCheckerTex(NULL)
	, m_nLoadedCount(0)
	, m_nMissingCount(0)
{
}

CTexCache::~CTexCache()
{
	Term();
}

void CTexCache::Init(IDirect3DDevice9 *pDevice, const char *pszProjectDir, const char *pszDatDir)
{
	Term();
	m_pDevice = pDevice;
	m_sProjectDir = pszProjectDir ? pszProjectDir : "";
	m_sDatDir = pszDatDir ? pszDatDir : "";
	CreateFallbackTextures();
}

void CTexCache::Term()
{
	for (auto it = m_Cache.begin(); it != m_Cache.end(); ++it)
	{
		if (it->second.pD3DTex &&
			it->second.pD3DTex != m_pWhiteTex &&
			it->second.pD3DTex != m_pCheckerTex)
		{
			it->second.pD3DTex->Release();
		}
		if (it->second.pD3DCubeTex)
			it->second.pD3DCubeTex->Release();
	}
	m_Cache.clear();

	if (m_pWhiteTex)
	{
		m_pWhiteTex->Release();
		m_pWhiteTex = NULL;
	}
	if (m_pCheckerTex)
	{
		m_pCheckerTex->Release();
		m_pCheckerTex = NULL;
	}

	m_pDevice = NULL;
	m_nLoadedCount = 0;
	m_nMissingCount = 0;
}

void CTexCache::SetProjectDir(const char *pszProjectDir, const char *pszDatDir)
{
	IDirect3DDevice9 *pDev = m_pDevice;
	Init(pDev, pszProjectDir, pszDatDir);
}

std::string CTexCache::DetectProjectRootFromDat(const char *pszDatPath)
{
	if (!pszDatPath || !pszDatPath[0])
		return "";

	std::string cur = pszDatPath;
	size_t slash = cur.find_last_of("\\/");
	if (slash == std::string::npos)
		return "";
	cur = cur.substr(0, slash);

	std::string fallback;
	for (int depth = 0; depth < 6 && !cur.empty(); ++depth)
	{
		if (HasAnyDepFile(cur))
			return cur;

		if (DirExists(cur + "\\Worlds") &&
			(DirExists(cur + "\\MAP") || DirExists(cur + "\\Textures") || DirExists(cur + "\\TEX")))
		{
			return cur;
		}

		if (DirExists(cur + "\\MAP") || DirExists(cur + "\\Textures") || DirExists(cur + "\\Sprites"))
			fallback = cur;

		slash = cur.find_last_of("\\/");
		if (slash == std::string::npos || slash <= 2)
			break;
		cur = cur.substr(0, slash);
	}

	return fallback;
}

void CTexCache::CreateFallbackTextures()
{
	if (!m_pDevice)
		return;

	if (SUCCEEDED(m_pDevice->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &m_pWhiteTex, NULL)) && m_pWhiteTex)
	{
		D3DLOCKED_RECT lr;
		if (SUCCEEDED(m_pWhiteTex->LockRect(0, &lr, NULL, 0)))
		{
			*reinterpret_cast<uint32_t*>(lr.pBits) = 0xFFFFFFFFu;
			m_pWhiteTex->UnlockRect(0);
		}
	}

	if (SUCCEEDED(m_pDevice->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &m_pCheckerTex, NULL)) && m_pCheckerTex)
	{
		D3DLOCKED_RECT lr;
		if (SUCCEEDED(m_pCheckerTex->LockRect(0, &lr, NULL, 0)))
		{
			uint8_t *pRow = reinterpret_cast<uint8_t*>(lr.pBits);
			for (uint32_t y = 0; y < 64; ++y)
			{
				uint32_t *pPx = reinterpret_cast<uint32_t*>(pRow);
				for (uint32_t x = 0; x < 64; ++x)
				{
					const bool dark = (((x >> 3) ^ (y >> 3)) & 1u) != 0;
					pPx[x] = dark ? 0xFF5A5A64u : 0xFF8C8C98u;
				}
				pRow += lr.Pitch;
			}
			m_pCheckerTex->UnlockRect(0);
		}
	}
}

std::string CTexCache::ResolveFullPath(const char *pszRelPath) const
{
	if (!pszRelPath || !pszRelPath[0])
		return "";

	std::string rel = pszRelPath;
	for (size_t i = 0; i < rel.size(); ++i)
	{
		if (rel[i] == '/')
			rel[i] = '\\';
	}
	while (!rel.empty() && rel[0] == '\\')
		rel.erase(rel.begin());

	if (rel.size() >= 2 && rel[1] == ':' && FileExists(rel))
		return rel;

	if (!m_sProjectDir.empty())
	{
		std::string cand = m_sProjectDir + "\\" + rel;
		if (FileExists(cand))
			return cand;
	}

	if (!m_sDatDir.empty())
	{
		std::string cand = m_sDatDir + "\\" + rel;
		if (FileExists(cand))
			return cand;
	}

	return "";
}

bool CTexCache::TryLoadDtxFromDisk(const char *pszFullPath, SDatTexture &outTex)
{
	if (!m_pDevice || !pszFullPath || !pszFullPath[0])
		return false;

	ILTStream *pStream = streamsim_Open(pszFullPath, "rb");
	if (!pStream)
		return false;

	TextureData *pData = NULL;
	const LTRESULT res = dtx_Create(pStream, &pData, TRUE);
	pStream->Release();
	if (res != LT_OK || !pData)
		return false;

	if (pData->m_Header.m_nMipmaps == 0 ||
		pData->m_Header.m_BaseWidth == 0 || pData->m_Header.m_BaseHeight == 0 ||
		(pData->m_Header.m_IFlags & (DTX_BUMPMAP | DTX_LUMBUMPMAP)))
	{
		dtx_Destroy(pData);
		return false;
	}

	const bool isCubeMap = ((pData->m_Header.m_IFlags & DTX_CUBEMAP) != 0);
	const BPPIdent bpp = pData->m_Header.GetBPPIdent();
	RPaletteColor *pPalette = NULL;
	if (bpp == BPP_32P)
	{
		DtxSection *pPalSection = dtx_FindSection(pData, const_cast<char*>("PALLETE32"));
		if (!pPalSection || pPalSection->m_Header.m_DataLen < (256u * sizeof(RPaletteColor)))
		{
			dtx_Destroy(pData);
			return false;
		}
		pPalette = reinterpret_cast<RPaletteColor*>(pPalSection->m_Data);
	}

	const uint32_t w = pData->m_Mips[0].m_Width;
	const uint32_t h = pData->m_Mips[0].m_Height;
	if (w == 0 || h == 0 || w > 4096 || h > 4096 || (isCubeMap && w != h))
	{
		dtx_Destroy(pData);
		return false;
	}

	uint32_t nMips = pData->m_Header.m_nMipmaps;
	if (!IsPowerOfTwo(w) || !IsPowerOfTwo(h))
		nMips = 1;

	// Limit compressed mip levels to >= 4x4 if source is S3TC
	if (IsBPPCompressed(bpp))
	{
		uint32_t usableMips = 0;
		for (uint32_t m = 0; m < nMips; ++m)
		{
			if (pData->m_Mips[m].m_Width < 4 || pData->m_Mips[m].m_Height < 4 ||
				(pData->m_Mips[m].m_Width & 3u) != 0 || (pData->m_Mips[m].m_Height & 3u) != 0)
			{
				break;
			}
			++usableMips;
		}
		nMips = usableMips;
		if (nMips == 0)
		{
			dtx_Destroy(pData);
			return false;
		}
	}

	FormatMgr fmtMgr;
	if (isCubeMap)
	{
		DtxSection *pCubeSection = dtx_FindSection(pData, const_cast<char*>("CUBEMAPDATA"));
		uint32_t faceChunkBytes = 0;
		uint32_t mw = pData->m_Header.m_BaseWidth;
		uint32_t mh = pData->m_Header.m_BaseHeight;
		for (uint32_t m = 0; m < pData->m_Header.m_nMipmaps; ++m)
		{
			faceChunkBytes += CalcImageSize(bpp, mw, mh);
			mw >>= 1;
			mh >>= 1;
		}
		if (!pCubeSection || faceChunkBytes == 0 || pCubeSection->m_Header.m_DataLen < faceChunkBytes * 5u)
		{
			dtx_Destroy(pData);
			return false;
		}

		IDirect3DCubeTexture9 *pCubeTex = NULL;
		if (FAILED(m_pDevice->CreateCubeTexture(w, nMips, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &pCubeTex, NULL)) || !pCubeTex)
		{
			dtx_Destroy(pData);
			return false;
		}

		bool bAllFacesOk = true;
		const DWORD actualLevels = pCubeTex->GetLevelCount();
		const uint8_t *pCubeBytes = reinterpret_cast<const uint8_t*>(pCubeSection->m_Data);

		for (uint32_t face = 0; face < 6 && bAllFacesOk; ++face)
		{
			uint32_t mipOffset = 0;
			bool bFaceUploadedAny = false;
			for (uint32_t level = 0; level < nMips && level < actualLevels; ++level)
			{
				const TextureMipData &mip = pData->m_Mips[level];
				const uint32_t mipBytes = CalcImageSize(bpp, mip.m_Width, mip.m_Height);
				if (!mip.m_Data || mip.m_Width == 0 || mip.m_Height == 0)
					break;

				uint8_t *pSrcPtr = NULL;
				int32 srcPitch = mip.m_Pitch;
				if (face == 0)
				{
					pSrcPtr = mip.m_Data;
				}
				else
				{
					if (mipOffset + mipBytes > faceChunkBytes)
						break;
					pSrcPtr = const_cast<uint8_t*>(pCubeBytes + (face - 1u) * faceChunkBytes + mipOffset);
					if (bpp == BPP_32)
						srcPitch = static_cast<int32>(mip.m_Width * sizeof(uint32_t));
					else if (bpp == BPP_32P)
						srcPitch = static_cast<int32>(mip.m_Width);
					else
						srcPitch = 0;
				}
				mipOffset += mipBytes;

				D3DLOCKED_RECT lr;
				if (FAILED(pCubeTex->LockRect((D3DCUBEMAP_FACES)face, level, &lr, NULL, 0)))
					break;

				FMConvertRequest req;
				req.m_pSrc = pSrcPtr;
				dtx_SetupDTXFormat(pData, req.m_pSrcFormat);
				req.m_SrcPitch = srcPitch;
				req.m_pSrcPalette = pPalette;
				req.m_pDest = reinterpret_cast<uint8_t*>(lr.pBits);
				req.m_pDestFormat->InitPValueFormat();
				req.m_DestPitch = lr.Pitch;
				req.m_Width = mip.m_Width;
				req.m_Height = mip.m_Height;
				req.m_Flags = 0;

				const LTRESULT conv = fmtMgr.ConvertPixels(&req);
				pCubeTex->UnlockRect((D3DCUBEMAP_FACES)face, level);
				if (conv != LT_OK)
					break;
				bFaceUploadedAny = true;
			}
			if (!bFaceUploadedAny)
				bAllFacesOk = false;
		}

		if (!bAllFacesOk)
		{
			pCubeTex->Release();
			dtx_Destroy(pData);
			return false;
		}

		outTex.pD3DCubeTex = pCubeTex;
		outTex.isCubeMap = true;
	}
	else
	{
		IDirect3DTexture9 *pD3DTex = NULL;
		if (FAILED(m_pDevice->CreateTexture(w, h, nMips, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &pD3DTex, NULL)) || !pD3DTex)
		{
			dtx_Destroy(pData);
			return false;
		}

		bool bUploadedAny = false;
		const DWORD actualLevels = pD3DTex->GetLevelCount();
		for (uint32_t level = 0; level < nMips && level < actualLevels; ++level)
		{
			const TextureMipData &mip = pData->m_Mips[level];
			if (!mip.m_Data || mip.m_Width == 0 || mip.m_Height == 0)
				break;

			D3DLOCKED_RECT lr;
			if (FAILED(pD3DTex->LockRect(level, &lr, NULL, 0)))
				break;

			FMConvertRequest req;
			req.m_pSrc = mip.m_Data;
			dtx_SetupDTXFormat(pData, req.m_pSrcFormat);
			req.m_SrcPitch = mip.m_Pitch;
			req.m_pSrcPalette = pPalette;
			req.m_pDest = reinterpret_cast<uint8_t*>(lr.pBits);
			req.m_pDestFormat->InitPValueFormat();
			req.m_DestPitch = lr.Pitch;
			req.m_Width = mip.m_Width;
			req.m_Height = mip.m_Height;
			req.m_Flags = 0;

			const LTRESULT conv = fmtMgr.ConvertPixels(&req);
			pD3DTex->UnlockRect(level);
			if (conv != LT_OK)
				break;
			bUploadedAny = true;
		}

		if (!bUploadedAny)
		{
			pD3DTex->Release();
			dtx_Destroy(pData);
			return false;
		}

		outTex.pD3DTex = pD3DTex;
		outTex.isCubeMap = false;
	}

	outTex.alphaRef = ParseAlphaRefFromCmd(pData->m_Header.m_CommandString);
	outTex.fullbright = ((pData->m_Header.m_IFlags & DTX_FULLBRITE) != 0);
	outTex.missing = false;
	outTex.width = w;
	outTex.height = h;

	dtx_Destroy(pData);
	return true;
}

bool CTexCache::LoadTextureEntry(const char *pszRelName, SDatTexture &outTex)
{
	outTex = SDatTexture();
	std::string targetRel = pszRelName ? pszRelName : "";

	if (CSpriteFile::IsSprite(pszRelName))
	{
		const std::string fullSpr = ResolveFullPath(pszRelName);
		CSpriteFile spr;
		if (!fullSpr.empty() && spr.Load(fullSpr.c_str()) && spr.GetNumFrames() > 0 && spr.GetFrame(0))
			targetRel = spr.GetFrame(0);
		else
			targetRel.clear();
	}

	bool bLoaded = false;
	if (!targetRel.empty())
	{
		const std::string fullDtx = ResolveFullPath(targetRel.c_str());
		if (!fullDtx.empty())
			bLoaded = TryLoadDtxFromDisk(fullDtx.c_str(), outTex);
	}

	if (!bLoaded)
	{
		outTex.pD3DTex = m_pCheckerTex;
		outTex.alphaRef = 0;
		outTex.fullbright = false;
		outTex.missing = true;
	}
	return bLoaded;
}

const SDatTexture *CTexCache::AcquireTexture(const char *pszRelName)
{
	if (!pszRelName || !pszRelName[0])
		return NULL;

	const std::string key = NormalizeTexKey(pszRelName);
	auto it = m_Cache.find(key);
	if (it != m_Cache.end())
		return &it->second;

	SDatTexture tex;
	const bool bLoaded = LoadTextureEntry(pszRelName, tex);
	if (bLoaded)
		++m_nLoadedCount;
	else
		++m_nMissingCount;

	auto inserted = m_Cache.emplace(key, tex);
	return &inserted.first->second;
}

const SDatTexture *CTexCache::ReloadTexture(const char *pszPathOrRel)
{
	if (!pszPathOrRel || !pszPathOrRel[0])
		return NULL;

	const std::string key = NormalizeTexKey(pszPathOrRel);
	auto oldIt = m_Cache.find(key);
	if (oldIt != m_Cache.end())
	{
		// Update the cached entry in-place so existing SDatTexture* references remain valid.
		SDatTexture newTex;
		const bool bLoaded = LoadTextureEntry(pszPathOrRel, newTex);
		IDirect3DTexture9 *pOldTex = oldIt->second.pD3DTex;
		IDirect3DCubeTexture9 *pOldCubeTex = oldIt->second.pD3DCubeTex;
		const bool wasMissing = oldIt->second.missing;
		oldIt->second = newTex;

		if (pOldTex && pOldTex != m_pWhiteTex && pOldTex != m_pCheckerTex)
			pOldTex->Release();
		if (pOldCubeTex)
			pOldCubeTex->Release();
		if (wasMissing != newTex.missing)
		{
			if (wasMissing)
			{
				if (m_nMissingCount > 0) --m_nMissingCount;
				++m_nLoadedCount;
			}
			else
			{
				if (m_nLoadedCount > 0) --m_nLoadedCount;
				++m_nMissingCount;
			}
		}
		return &oldIt->second;
	}

	return AcquireTexture(pszPathOrRel);
}

std::string CTexCache::BuildDefaultWaterEnvRelPath(const char *pszDatPath, const char *pszGridName, int duplicateIdx, bool cubeMap)
{
	std::string mapName = pszDatPath ? pszDatPath : "";
	const size_t slash = mapName.find_last_of("\\/");
	if (slash != std::string::npos)
		mapName = mapName.substr(slash + 1);
	const size_t dot = mapName.find_last_of('.');
	if (dot != std::string::npos)
		mapName = mapName.substr(0, dot);
	mapName = SanitizeFileComponent(mapName.c_str(), "World");

	std::string gridName = SanitizeFileComponent(pszGridName, "PolyGrid");
	if (duplicateIdx >= 0)
	{
		char suffix[32];
		sprintf(suffix, "_%d", duplicateIdx);
		gridName += suffix;
	}

	return "Textures\\WaterEnv\\" + mapName + "\\" + gridName + (cubeMap ? "_cube.dtx" : "_env.dtx");
}

static uint32_t CountDXT1MipLevels(uint32_t size, uint32_t maxMipmaps, std::string &outError)
{
	if (!dtx_IsTextureSizeValid(size) || (size & 3u) != 0)
	{
		outError = "DXT1 texture size must be a supported power of 2 (8..1024).";
		return 0u;
	}
	uint32_t nMips = 0;
	uint32_t testSize = size;
	const uint32_t mipCap = (maxMipmaps > 0 && maxMipmaps <= MAX_DTX_MIPMAPS) ? maxMipmaps : 4u;
	while (nMips < mipCap && testSize >= 4u)
	{
		++nMips;
		testSize >>= 1;
	}
	if (nMips == 0)
		outError = "Texture dimensions too small for DXT1 compression.";
	return nMips;
}

static bool PrepareDtxSavePath(const char *pszFullPath, std::string &outError)
{
	std::string outStr = pszFullPath;
	const size_t slash = outStr.find_last_of("\\/");
	if (slash != std::string::npos)
	{
		const std::string parentDir = outStr.substr(0, slash);
		if (!EnsureDirectoryChain(parentDir))
		{
			outError = std::string("Failed to create output directory: ") + parentDir;
			return false;
		}
		std::string upperParent = NormalizeTexKey(parentDir.c_str());
		if (upperParent.find("\\WATERENV") != std::string::npos)
		{
			TouchEmptyFileIfMissing(parentDir + "\\DirTypeTextures");
			const size_t wePos = upperParent.rfind("\\WATERENV\\");
			if (wePos != std::string::npos)
			{
				const std::string waterEnvRoot = parentDir.substr(0, wePos + 9);
				TouchEmptyFileIfMissing(waterEnvRoot + "\\DirTypeTextures");
			}
		}
	}
	return true;
}

static bool CompressFaceMipChainDXT1(
	const uint32_t *pSrcArgb,
	uint32_t size,
	uint32_t nMips,
	uint8_t *pDstFaceBuffer,
	std::string &outError)
{
	std::vector<uint32_t> curPixels((size_t)size * size);
	for (size_t i = 0; i < curPixels.size(); ++i)
		curPixels[i] = 0xFF000000u | (pSrcArgb[i] & 0x00FFFFFFu);

	uint32_t curW = size;
	uint32_t curH = size;
	uint32_t offset = 0;
	for (uint32_t m = 0; m < nMips; ++m)
	{
		S3TC_Compressor comp;
		comp.m_Format = BPP_S3TC_DXT1;
		comp.m_pData = curPixels.data();
		comp.m_Width = curW;
		comp.m_Height = curH;
		comp.m_Pitch = static_cast<long>(curW * sizeof(uint32_t));
		comp.m_DataFormat.InitPValueFormat();

		if (comp.CompressUsingLibrary() != LT_OK || !comp.m_pOutData)
		{
			outError = "S3TC DXT1 compression failed.";
			return false;
		}

		const uint32_t expectedBytes = CalcImageSize(BPP_S3TC_DXT1, curW, curH);
		const uint32_t copyBytes = (std::min)(expectedBytes, (uint32_t)comp.m_OutDataSize);
		memcpy(pDstFaceBuffer + offset, comp.m_pOutData, copyBytes);
		delete [] static_cast<uint8_t*>(comp.m_pOutData);
		offset += expectedBytes;

		if (m + 1u < nMips)
		{
			const uint32_t nextW = curW >> 1;
			const uint32_t nextH = curH >> 1;
			std::vector<uint32_t> nextPixels((size_t)nextW * nextH);
			for (uint32_t y = 0; y < nextH; ++y)
			{
				for (uint32_t x = 0; x < nextW; ++x)
				{
					const uint32_t p00 = curPixels[(size_t)(y * 2u) * curW + (x * 2u)];
					const uint32_t p10 = curPixels[(size_t)(y * 2u) * curW + (x * 2u + 1u)];
					const uint32_t p01 = curPixels[(size_t)(y * 2u + 1u) * curW + (x * 2u)];
					const uint32_t p11 = curPixels[(size_t)(y * 2u + 1u) * curW + (x * 2u + 1u)];

					const uint32_t r = (((p00 >> 16) & 0xFFu) + ((p10 >> 16) & 0xFFu) + ((p01 >> 16) & 0xFFu) + ((p11 >> 16) & 0xFFu) + 2u) >> 2;
					const uint32_t g = (((p00 >> 8) & 0xFFu) + ((p10 >> 8) & 0xFFu) + ((p01 >> 8) & 0xFFu) + ((p11 >> 8) & 0xFFu) + 2u) >> 2;
					const uint32_t b = ((p00 & 0xFFu) + (p10 & 0xFFu) + (p01 & 0xFFu) + (p11 & 0xFFu) + 2u) >> 2;
					nextPixels[(size_t)y * nextW + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
				}
			}
			curPixels.swap(nextPixels);
			curW = nextW;
			curH = nextH;
		}
	}
	return true;
}

bool CTexCache::SavePixelsAsDXT1Dtx(
	const char *pszFullPath,
	uint32_t size,
	const uint32_t *pArgbPixels,
	uint32_t maxMipmaps,
	std::string &outError)
{
	outError.clear();
	if (!pszFullPath || !pszFullPath[0] || !pArgbPixels)
	{
		outError = "Invalid output path or pixel buffer.";
		return false;
	}
	const uint32_t nMips = CountDXT1MipLevels(size, maxMipmaps, outError);
	if (nMips == 0 || !PrepareDtxSavePath(pszFullPath, outError))
		return false;

	TextureData *pTex = dtx_Alloc(BPP_S3TC_DXT1, size, size, nMips, NULL, NULL);
	if (!pTex)
	{
		outError = "Out of memory allocating TextureData.";
		return false;
	}

	pTex->m_Header.m_Extra[0] = 0;
	pTex->m_Header.m_Extra[1] = static_cast<uint8_t>(nMips);
	pTex->m_Header.SetNonS3TCMipmapOffset(0);

	if (!CompressFaceMipChainDXT1(pArgbPixels, size, nMips, pTex->m_pDataBuffer, outError))
	{
		dtx_Destroy(pTex);
		return false;
	}

	ILTStream *pStream = streamsim_Open(pszFullPath, "wb");
	if (!pStream)
	{
		dtx_Destroy(pTex);
		outError = std::string("Cannot open file for writing: ") + pszFullPath;
		return false;
	}

	const LTRESULT saveRes = dtx_Save(pTex, pStream);
	pStream->Release();
	dtx_Destroy(pTex);

	if (saveRes != LT_OK)
	{
		outError = std::string("dtx_Save failed for: ") + pszFullPath;
		return false;
	}
	return true;
}

bool CTexCache::SaveCubeFacesAsDXT1Dtx(
	const char *pszFullPath,
	uint32_t size,
	const uint32_t *const pFacesArgb[6],
	uint32_t maxMipmaps,
	std::string &outError)
{
	outError.clear();
	if (!pszFullPath || !pszFullPath[0] || !pFacesArgb)
	{
		outError = "Invalid output path or cubemap face buffers.";
		return false;
	}
	for (int f = 0; f < 6; ++f)
	{
		if (!pFacesArgb[f])
		{
			outError = "Missing cubemap face buffer.";
			return false;
		}
	}
	const uint32_t nMips = CountDXT1MipLevels(size, maxMipmaps, outError);
	if (nMips == 0 || !PrepareDtxSavePath(pszFullPath, outError))
		return false;

	uint32_t faceDataSize = 0;
	TextureData *pTex = dtx_Alloc(BPP_S3TC_DXT1, size, size, nMips, NULL, &faceDataSize);
	if (!pTex || faceDataSize == 0)
	{
		dtx_Destroy(pTex);
		outError = "Out of memory allocating CubeMap TextureData.";
		return false;
	}

	pTex->m_Header.m_IFlags |= DTX_CUBEMAP;
	pTex->m_Header.m_Extra[0] = 0;
	pTex->m_Header.m_Extra[1] = static_cast<uint8_t>(nMips);
	pTex->m_Header.SetNonS3TCMipmapOffset(0);

	// Face 0 (+X) stored in primary TextureData buffer
	if (!CompressFaceMipChainDXT1(pFacesArgb[0], size, nMips, pTex->m_pDataBuffer, outError))
	{
		dtx_Destroy(pTex);
		return false;
	}

	// Faces 1..5 (-X, +Y, -Y, +Z, -Z) stored sequentially in CUBEMAPDATA section
	DtxSection *pCubeSection = static_cast<DtxSection*>(dalloc((unsigned long)((sizeof(DtxSection) - 1u) + faceDataSize * 5u)));
	if (!pCubeSection)
	{
		dtx_Destroy(pTex);
		outError = "Out of memory allocating CUBEMAPDATA section.";
		return false;
	}
	memset(&pCubeSection->m_Header, 0, sizeof(pCubeSection->m_Header));
	pCubeSection->m_Header.m_DataLen = faceDataSize * 5u;
	strcpy(pCubeSection->m_Header.m_Type, "CUBEMAPDATA");
	strcpy(pCubeSection->m_Header.m_Name, "");
	pCubeSection->m_pNext = pTex->m_pSections;
	pTex->m_pSections = pCubeSection;
	pTex->m_Header.m_nSections++;

	for (uint32_t f = 1; f < 6; ++f)
	{
		uint8_t *pDstFace = reinterpret_cast<uint8_t*>(pCubeSection->m_Data) + (size_t)(f - 1u) * faceDataSize;
		if (!CompressFaceMipChainDXT1(pFacesArgb[f], size, nMips, pDstFace, outError))
		{
			dtx_Destroy(pTex);
			return false;
		}
	}

	ILTStream *pStream = streamsim_Open(pszFullPath, "wb");
	if (!pStream)
	{
		dtx_Destroy(pTex);
		outError = std::string("Cannot open file for writing: ") + pszFullPath;
		return false;
	}

	const LTRESULT saveRes = dtx_Save(pTex, pStream);
	pStream->Release();
	dtx_Destroy(pTex);

	if (saveRes != LT_OK)
	{
		outError = std::string("dtx_Save failed for: ") + pszFullPath;
		return false;
	}
	return true;
}

IDirect3DTexture9 *CTexCache::CreateLightmapTexture(uint32_t w, uint32_t h, const uint8_t *pRGB)
{
	if (!m_pDevice || !pRGB || w == 0 || h == 0)
		return NULL;

	IDirect3DTexture9 *pTex = NULL;
	if (FAILED(m_pDevice->CreateTexture(w, h, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &pTex, NULL)) || !pTex)
		return NULL;

	D3DLOCKED_RECT lr;
	if (FAILED(pTex->LockRect(0, &lr, NULL, 0)))
	{
		pTex->Release();
		return NULL;
	}

	uint8_t *pDstRow = reinterpret_cast<uint8_t*>(lr.pBits);
	const uint32_t srcStride = w * 3u;
	for (uint32_t y = 0; y < h; ++y)
	{
		const uint8_t *pSrc = pRGB + (size_t)y * srcStride;
		uint32_t *pDst = reinterpret_cast<uint32_t*>(pDstRow);
		for (uint32_t x = 0; x < w; ++x)
		{
			const uint32_t r = pSrc[x * 3u + 0u];
			const uint32_t g = pSrc[x * 3u + 1u];
			const uint32_t b = pSrc[x * 3u + 2u];
			pDst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
		}
		pDstRow += lr.Pitch;
	}

	pTex->UnlockRect(0);
	return pTex;
}

bool CTexCache::LoadBitmapHeightmap(const char *pszRelName, std::vector<uint8_t> &outGray, uint32_t &outW, uint32_t &outH)
{
	outGray.clear();
	outW = 0;
	outH = 0;
	if (!pszRelName || !pszRelName[0])
		return false;

	const std::string full = ResolveFullPath(pszRelName);
	if (full.empty())
		return false;

	ILTStream *pStream = streamsim_Open(full.c_str(), "rb");
	if (!pStream)
		return false;

	LoadedBitmap bmp;
	const LTBOOL ok = pcx_Create2(pStream, &bmp);
	pStream->Release();
	if (!ok || bmp.m_Width == 0 || bmp.m_Height == 0)
		return false;

	uint8_t lut[256];
	for (uint32_t i = 0; i < 256; ++i)
	{
		lut[i] = static_cast<uint8_t>(
			((uint32_t)bmp.m_Palette[i].rgb.r +
			 (uint32_t)bmp.m_Palette[i].rgb.g +
			 (uint32_t)bmp.m_Palette[i].rgb.b) / 3u);
	}

	outW = (uint32_t)bmp.m_Width;
	outH = (uint32_t)bmp.m_Height;
	outGray.resize((size_t)outW * (size_t)outH);
	for (uint32_t y = 0; y < outH; ++y)
	{
		for (uint32_t x = 0; x < outW; ++x)
			outGray[(size_t)y * outW + x] = lut[bmp.Pixel(x, y)];
	}
	return true;
}
