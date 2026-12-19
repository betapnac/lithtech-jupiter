#include "bdefs.h"
#include "TextureAlphaMask.h"

#include "prepoly.h"
#include "presurface.h"
#include "gettextureinfo.h"
#include "dtxmgr.h"
#include "pixelformat.h"
#include "streamsim.h"
#include "de_world.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace
{
	void TransformAffineUVAxis(const LTMatrix &mInv, LTVector &ioAxis, float &ioOffset)
	{
		const LTVector vOrig = ioAxis;
		ioAxis.x = vOrig.x * mInv.m[0][0] + vOrig.y * mInv.m[1][0] + vOrig.z * mInv.m[2][0];
		ioAxis.y = vOrig.x * mInv.m[0][1] + vOrig.y * mInv.m[1][1] + vOrig.z * mInv.m[2][1];
		ioAxis.z = vOrig.x * mInv.m[0][2] + vOrig.y * mInv.m[1][2] + vOrig.z * mInv.m[2][2];
		ioOffset += vOrig.x * mInv.m[0][3] + vOrig.y * mInv.m[1][3] + vOrig.z * mInv.m[2][3];
	}

	bool DecodeDtxMip0Alpha(TextureData *pData, std::vector<uint8_t> &outAlpha, uint32_t &outW, uint32_t &outH)
	{
		if (!pData || pData->m_Header.m_nMipmaps == 0)
			return false;

		// Skip special non-diffuse formats (cubemaps, bumpmaps, luminance bumpmaps).
		if (pData->m_Header.m_IFlags & (DTX_BUMPMAP | DTX_LUMBUMPMAP | DTX_CUBEMAP))
			return false;

		const TextureMipData &mip0 = pData->m_Mips[0];
		if (!mip0.m_Data || mip0.m_Width == 0 || mip0.m_Height == 0 ||
			mip0.m_Width > 4096 || mip0.m_Height > 4096)
		{
			return false;
		}

		const BPPIdent bpp = pData->m_Header.GetBPPIdent();
		if (bpp != BPP_32 &&
			bpp != BPP_S3TC_DXT1 &&
			bpp != BPP_S3TC_DXT3 &&
			bpp != BPP_S3TC_DXT5 &&
			bpp != BPP_32P)
		{
			return false;
		}

		const uint32_t w = mip0.m_Width;
		const uint32_t h = mip0.m_Height;
		if (IsBPPCompressed(bpp) && (w < 4u || h < 4u || (w & 3u) != 0u || (h & 3u) != 0u))
			return false;

		RPaletteColor *pPalette = NULL;
		if (bpp == BPP_32P)
		{
			DtxSection *pPalSection = dtx_FindSection(pData, const_cast<char*>("PALLETE32"));
			if (!pPalSection || pPalSection->m_Header.m_DataLen < (256u * sizeof(RPaletteColor)))
				return false;
			pPalette = reinterpret_cast<RPaletteColor*>(pPalSection->m_Data);
		}

		const size_t pixelCount = (size_t)w * (size_t)h;
		std::vector<uint32_t> decoded(pixelCount, 0u);

		FormatMgr formatMgr;
		FMConvertRequest req;
		req.m_pSrc = mip0.m_Data;
		dtx_SetupDTXFormat(pData, req.m_pSrcFormat);
		req.m_SrcPitch = mip0.m_Pitch;
		req.m_pSrcPalette = pPalette;
		req.m_pDest = reinterpret_cast<uint8_t*>(decoded.data());
		req.m_pDestFormat->InitPValueFormat();
		req.m_DestPitch = (long)(w * sizeof(uint32_t));
		req.m_Width = w;
		req.m_Height = h;
		req.m_Flags = 0;

		if (formatMgr.ConvertPixels(&req) != LT_OK)
			return false;

		outAlpha.resize(pixelCount);
		for (size_t i = 0; i < pixelCount; ++i)
		{
			outAlpha[i] = static_cast<uint8_t>(PValue_GetA(decoded[i]));
		}

		outW = w;
		outH = h;
		return true;
	}
}

void CTextureAlphaLibrary::Clear()
{
	std::vector<SAlphaTextureMask>().swap(m_Textures);
	m_NameToIndex.clear();
}

std::string CTextureAlphaLibrary::NormalizeKey(const char *pName)
{
	std::string sKey;
	if (!pName)
		return sKey;

	sKey.reserve(strlen(pName));
	for (const unsigned char *p = reinterpret_cast<const unsigned char*>(pName); *p; ++p)
	{
		unsigned char c = *p;
		if (c == '/')
			c = '\\';
		sKey.push_back(static_cast<char>(toupper(c)));
	}
	return sKey;
}

uint32_t CTextureAlphaLibrary::RegisterMask(
	const char *pTextureName,
	uint32_t nWidth,
	uint32_t nHeight,
	uint16_t nAlphaRef,
	const uint8_t *pAlphaBytes)
{
	if (!pTextureName || !pTextureName[0] || nAlphaRef == 0 || nWidth == 0 || nHeight == 0 || !pAlphaBytes)
		return 0xFFFFFFFFu;

	const std::string key = NormalizeKey(pTextureName);
	std::unordered_map<std::string, uint32_t>::const_iterator it = m_NameToIndex.find(key);
	if (it != m_NameToIndex.end())
		return it->second;

	const size_t pixelCount = (size_t)nWidth * (size_t)nHeight;
	uint8_t minAlpha = 255u;
	for (size_t i = 0; i < pixelCount; ++i)
	{
		if (pAlphaBytes[i] < minAlpha)
			minAlpha = pAlphaBytes[i];
	}

	// If every texel passes the alpha reference threshold, treat as fully opaque.
	if ((uint16_t)minAlpha >= nAlphaRef)
	{
		m_NameToIndex[key] = 0xFFFFFFFFu;
		return 0xFFFFFFFFu;
	}

	SAlphaTextureMask mask;
	mask.m_sNameUpper = key;
	mask.m_nWidth = nWidth;
	mask.m_nHeight = nHeight;
	mask.m_nAlphaRef = nAlphaRef;
	mask.m_aAlpha.assign(pAlphaBytes, pAlphaBytes + pixelCount);

	const uint32_t idx = (uint32_t)m_Textures.size();
	m_Textures.push_back(std::move(mask));
	m_NameToIndex[key] = idx;
	return idx;
}

uint32_t CTextureAlphaLibrary::AcquireTexture(const char *pProjectDir, const char *pTextureName, uint16_t nAlphaRef)
{
	if (!pProjectDir || !pProjectDir[0] || !pTextureName || !pTextureName[0] || nAlphaRef == 0)
		return 0xFFFFFFFFu;

	const std::string key = NormalizeKey(pTextureName);
	std::unordered_map<std::string, uint32_t>::const_iterator it = m_NameToIndex.find(key);
	if (it != m_NameToIndex.end())
		return it->second;

	char relPath[MAX_PATH];
	if (!ResolveTextureFileName(pProjectDir, pTextureName, relPath, sizeof(relPath)))
	{
		m_NameToIndex[key] = 0xFFFFFFFFu;
		return 0xFFFFFFFFu;
	}

	char fullPath[MAX_PATH];
	LTSNPrintF(fullPath, sizeof(fullPath), "%s\\%s", pProjectDir, relPath);

	ILTStream *pStream = streamsim_Open(fullPath, "rb");
	if (!pStream)
	{
		m_NameToIndex[key] = 0xFFFFFFFFu;
		return 0xFFFFFFFFu;
	}

	TextureData *pData = NULL;
	const LTRESULT res = dtx_Create(pStream, &pData, TRUE, FALSE);
	pStream->Release();

	if (res != DE_OK || !pData)
	{
		if (pData)
			dtx_Destroy(pData);
		m_NameToIndex[key] = 0xFFFFFFFFu;
		return 0xFFFFFFFFu;
	}

	const uint16_t effectiveAlphaRef = ParseTextureAlphaRef(pData->m_Header.m_CommandString);
	const uint16_t useAlphaRef = (effectiveAlphaRef > 0) ? effectiveAlphaRef : nAlphaRef;

	std::vector<uint8_t> alphaBytes;
	uint32_t w = 0, h = 0;
	const bool bDecoded = DecodeDtxMip0Alpha(pData, alphaBytes, w, h);
	dtx_Destroy(pData);

	if (!bDecoded || alphaBytes.empty())
	{
		m_NameToIndex[key] = 0xFFFFFFFFu;
		return 0xFFFFFFFFu;
	}

	return RegisterMask(pTextureName, w, h, useAlphaRef, alphaBytes.data());
}

bool CTextureAlphaLibrary::BuildPolyMapping(
	const CPrePoly *pPoly,
	const char *pProjectDir,
	bool bUseTransform,
	const LTMatrix &mInvTransform,
	SPolyAlphaMapping &outMapping)
{
	outMapping = SPolyAlphaMapping();
	if (!pPoly || !pPoly->GetSurface())
		return false;

	if (pPoly->GetSurfaceFlags() & SURF_SKY)
		return false;

	const CPreTexture &tex = pPoly->GetSurface()->m_Texture[0];
	if (!tex.IsValid() || tex.m_AlphaRef == 0 || tex.m_TextureWidth == 0 || tex.m_TextureHeight == 0)
		return false;

	const uint32_t nTexIdx = AcquireTexture(pProjectDir, tex.m_pTextureName, tex.m_AlphaRef);
	if (nTexIdx == 0xFFFFFFFFu)
		return false;

	const float invW = 1.0f / (float)tex.m_TextureWidth;
	const float invH = 1.0f / (float)tex.m_TextureHeight;

	LTVector axisU = tex.m_TextureP * invW;
	float offU = -axisU.Dot(tex.m_TextureO);
	LTVector axisV = tex.m_TextureQ * invH;
	float offV = -axisV.Dot(tex.m_TextureO);

	if (bUseTransform)
	{
		TransformAffineUVAxis(mInvTransform, axisU, offU);
		TransformAffineUVAxis(mInvTransform, axisV, offV);
	}

	outMapping.m_nTexIdx = nTexIdx;
	outMapping.m_vAxisU = axisU;
	outMapping.m_fOffsetU = offU;
	outMapping.m_vAxisV = axisV;
	outMapping.m_fOffsetV = offV;
	return true;
}

bool CTextureAlphaLibrary::SampleOpaque(uint32_t nTexIdx, float fTexU, float fTexV) const
{
	if (nTexIdx >= m_Textures.size())
		return true;

	if (!std::isfinite(fTexU) || !std::isfinite(fTexV))
		return true;

	const SAlphaTextureMask &tex = m_Textures[nTexIdx];
	const uint32_t w = tex.m_nWidth;
	const uint32_t h = tex.m_nHeight;
	if (w == 0 || h == 0 || tex.m_aAlpha.size() < (size_t)w * (size_t)h)
		return true;

	const float uWrap = (std::min)(1.0f, (std::max)(0.0f, fTexU - floorf(fTexU)));
	const float vWrap = (std::min)(1.0f, (std::max)(0.0f, fTexV - floorf(fTexV)));

	const float fx = uWrap * (float)w - 0.5f;
	const float fy = vWrap * (float)h - 0.5f;

	const int32_t x0 = (int32_t)floorf(fx);
	const int32_t y0 = (int32_t)floorf(fy);
	const float wx = fx - (float)x0;
	const float wy = fy - (float)y0;

	const uint32_t ux0 = (x0 < 0) ? (w - 1u) : (std::min)((uint32_t)x0, w - 1u);
	const uint32_t uy0 = (y0 < 0) ? (h - 1u) : (std::min)((uint32_t)y0, h - 1u);
	const uint32_t ux1 = (ux0 + 1u < w) ? (ux0 + 1u) : 0u;
	const uint32_t uy1 = (uy0 + 1u < h) ? (uy0 + 1u) : 0u;

	const uint8_t *pRow0 = &tex.m_aAlpha[(size_t)uy0 * (size_t)w];
	const uint8_t *pRow1 = &tex.m_aAlpha[(size_t)uy1 * (size_t)w];

	const float a00 = (float)pRow0[ux0];
	const float a10 = (float)pRow0[ux1];
	const float a01 = (float)pRow1[ux0];
	const float a11 = (float)pRow1[ux1];

	const float a0 = a00 + (a10 - a00) * wx;
	const float a1 = a01 + (a11 - a01) * wx;
	const float a = a0 + (a1 - a0) * wy;

	return (a + 1e-4f) >= (float)tex.m_nAlphaRef;
}

uint64_t CTextureAlphaLibrary::GetTotalAlphaBytes() const
{
	uint64_t total = 0;
	for (size_t i = 0; i < m_Textures.size(); ++i)
		total += (uint64_t)m_Textures[i].m_aAlpha.size();
	return total;
}
