//------------------------------------------------------------------
//
//  FILE      : TextureAlphaMask.h
//
//  PURPOSE   : Decodes and caches mip0 alpha cutout masks for DTX
//              textures that specify AlphaRef, enabling accurate
//              alpha-tested shadow raytracing on CPU and GPU.
//
//------------------------------------------------------------------

#ifndef __TEXTURE_ALPHA_MASK_H__
#define __TEXTURE_ALPHA_MASK_H__

#include <stdint.h>
#include <string>
#include <unordered_map>
#include <vector>

#include "ltvector.h"
#include "ltmatrix.h"

class CPrePoly;

struct SAlphaTextureMask
{
	std::string m_sNameUpper;
	uint32_t m_nWidth;
	uint32_t m_nHeight;
	uint16_t m_nAlphaRef; // 1..256 (hit is opaque iff (alpha + 1e-4f) >= m_nAlphaRef)
	std::vector<uint8_t> m_aAlpha;
};

struct SPolyAlphaMapping
{
	uint32_t m_nTexIdx; // 0xFFFFFFFFu = no alpha cutout (solid)
	LTVector m_vAxisU;
	float m_fOffsetU;
	LTVector m_vAxisV;
	float m_fOffsetV;

	SPolyAlphaMapping()
		: m_nTexIdx(0xFFFFFFFFu)
		, m_vAxisU(0.0f, 0.0f, 0.0f)
		, m_fOffsetU(0.0f)
		, m_vAxisV(0.0f, 0.0f, 0.0f)
		, m_fOffsetV(0.0f)
	{
	}

	inline void EvalUV(const LTVector &vWorldPos, float &outU, float &outV) const
	{
		outU = m_vAxisU.Dot(vWorldPos) + m_fOffsetU;
		outV = m_vAxisV.Dot(vWorldPos) + m_fOffsetV;
	}
};

class CTextureAlphaLibrary
{
public:
	void Clear();

	// Acquires (or returns cached index for) the alpha mask of a texture with AlphaRef > 0.
	// Returns 0xFFFFFFFFu if the texture is unavailable, unsupported, or completely opaque.
	uint32_t AcquireTexture(const char *pProjectDir, const char *pTextureName, uint16_t nAlphaRef);

	// Direct registration helper (also allows synthetic tests without disk I/O).
	uint32_t RegisterMask(const char *pTextureName, uint32_t nWidth, uint32_t nHeight, uint16_t nAlphaRef, const uint8_t *pAlphaBytes);

	// Computes world-space UV mapping for an occluder polygon; returns false if opaque.
	bool BuildPolyMapping(
		const CPrePoly *pPoly,
		const char *pProjectDir,
		bool bUseTransform,
		const LTMatrix &mInvTransform,
		SPolyAlphaMapping &outMapping);

	// Samples mip0 alpha using bilinear wrap filtering matching D3D9 D3DCMP_GREATEREQUAL.
	// Returns true when hit point is opaque (blocks light), false when transparent.
	bool SampleOpaque(uint32_t nTexIdx, float fTexU, float fTexV) const;

	uint32_t GetTextureCount() const { return (uint32_t)m_Textures.size(); }
	const std::vector<SAlphaTextureMask> &GetTextures() const { return m_Textures; }
	uint64_t GetTotalAlphaBytes() const;

private:
	static std::string NormalizeKey(const char *pName);

	std::vector<SAlphaTextureMask> m_Textures;
	std::unordered_map<std::string, uint32_t> m_NameToIndex;
};

#endif // __TEXTURE_ALPHA_MASK_H__
