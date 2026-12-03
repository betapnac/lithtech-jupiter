//
//   (c) 1998-1999 Monolith Productions, Inc.  All Rights Reserved
//
// ---------------------------------------------------------------
//

#include "bdefs.h"
#include "draw_d3d.h"
#include "d3d_texturemgr.h"
#include "texture.h"
#include "cyclemgr.h"
#include <vector>


#define NUM_VALID_TEXTURE_SIZES (sizeof(g_TextureSizes) / sizeof(g_TextureSizes[0]))


// ------------------------------------------------------------------------ //
// Structures.
// ------------------------------------------------------------------------ //

typedef struct Direct3dTexture_t
{
	Direct3dTexture_t()
	{
		m_Link.Init();
		m_pTexture = NULL;
		m_pSystemTexture = NULL;
		m_pTexturesList = NULL;
		m_uMul = m_vMul = 1.0f;
	}

	DLink				m_Link;
	IDirect3DTexture9	*m_pTexture;
	CTexture			*m_pSystemTexture;
	DLink				*m_pTexturesList;
	float				m_uMul, m_vMul;
} Direct3dTexture;


// ------------------------------------------------------------------------ //
// Globals.
// ------------------------------------------------------------------------ //

static DWORD g_TextureSizes[] = {4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096};

extern float g_TextureMipScale;
extern float g_uMul, g_vMul;

// Detail texture settings
extern float g_fDetailTextureScale;
extern float g_fDetailTextureAngleCos;
extern float g_fDetailTextureAngleSin;

BOOL g_bDetailStageActive = FALSE;


// ------------------------------------------------------------------------ //
// Helpers.
// ------------------------------------------------------------------------ //

static inline bool d3d_IsPowerOfTwo(DWORD val)
{
	return (val != 0) && ((val & (val - 1)) == 0);
}

static DWORD d3d_CountMipLevels(DWORD width, DWORD height)
{
	DWORD mipCount = 1;
	while(width > 1 || height > 1)
	{
		if(width > 1) width >>= 1;
		if(height > 1) height >>= 1;
		++mipCount;
	}
	return mipCount;
}

static void d3d_UnloadTexture(Direct3dTexture *pTexture, int iBindingNumber)
{
	if(!pTexture)
		return;

	dl_Remove(&pTexture->m_Link);

	if(pTexture->m_pTexture)
	{
		pTexture->m_pTexture->Release();
		pTexture->m_pTexture = NULL;
	}

	if(pTexture->m_pSystemTexture &&
	   pTexture->m_pSystemTexture->m_Bindings &&
	   iBindingNumber >= 0 &&
	   iBindingNumber < (int)pTexture->m_pSystemTexture->m_nBindings)
	{
		pTexture->m_pSystemTexture->m_Bindings[iBindingNumber] = NULL;
	}

	delete pTexture;
}

static void d3d_SetupTextureSlot(D3DRender *pRender, Direct3dTexture *pTexture)
{
	IDirect3DDevice9 *pDevice = pRender->GetD3D9Device();
	DLink *pList = pRender->GetSharedTexturesList();
	if(!pDevice || !pTexture)
		return;

	g_uMul = pTexture->m_uMul * g_TextureMipScale;
	g_vMul = pTexture->m_vMul * g_TextureMipScale;

	if(pList)
	{
		dl_Remove(&pTexture->m_Link);
		dl_Insert(pList->m_pPrev, &pTexture->m_Link);
	}

	pDevice->SetTexture(0, pTexture->m_pTexture);
}

static void d3d_SetupDetailTextureSlot(D3DRender *pRender, Direct3dTexture *pTexture)
{
	IDirect3DDevice9 *pDevice = pRender->GetD3D9Device();
	DLink *pList = pRender->GetSharedTexturesList();
	if(!pDevice || !pTexture)
		return;

	if(pList)
	{
		dl_Remove(&pTexture->m_Link);
		dl_Insert(pList->m_pPrev, &pTexture->m_Link);
	}

	pDevice->SetTexture(1, pTexture->m_pTexture);

	if(GetApp()->GetOptions().GetDisplayOptions()->IsDetailTexAdditive())
		pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADDSIGNED);
	else
		pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);

	pDevice->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
	pDevice->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
	pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
	g_bDetailStageActive = TRUE;
}

static BOOL d3d_UploadRGB555Texture(IDirect3DTexture9 *pTexture, CDib *pDib, DWORD levels)
{
	if(!pTexture || !pDib)
		return FALSE;

	const DWORD baseW = (DWORD)pDib->GetWidth();
	const DWORD baseH = (DWORD)pDib->GetHeight();
	if(baseW == 0 || baseH == 0)
		return FALSE;

	std::vector<uint32> curLevel((size_t)baseW * (size_t)baseH);
	std::vector<uint32> nextLevel;

	const DWORD srcPitch = (DWORD)pDib->GetPitch();
	const WORD *pSrcBuf = pDib->GetBuf16();
	if(!pSrcBuf)
		return FALSE;

	for(DWORD y = 0; y < baseH; ++y)
	{
		const WORD *pSrc = pSrcBuf + (size_t)y * (size_t)srcPitch;
		uint32 *pDst = &curLevel[(size_t)y * (size_t)baseW];
		for(DWORD x = 0; x < baseW; ++x)
		{
			const WORD c = pSrc[x];
			const uint32 r5 = (c >> 10) & 0x1F;
			const uint32 g5 = (c >> 5) & 0x1F;
			const uint32 b5 = c & 0x1F;
			const uint32 r8 = (r5 << 3) | (r5 >> 2);
			const uint32 g8 = (g5 << 3) | (g5 >> 2);
			const uint32 b8 = (b5 << 3) | (b5 >> 2);
			pDst[x] = 0xFF000000u | (r8 << 16) | (g8 << 8) | b8;
		}
	}

	DWORD w = baseW;
	DWORD h = baseH;
	for(DWORD level = 0; level < levels; ++level)
	{
		D3DLOCKED_RECT lr;
		HRESULT hr = pTexture->LockRect(level, &lr, NULL, 0);
		if(FAILED(hr))
			return (level > 0) ? TRUE : FALSE;

		BYTE *pOutRow = (BYTE*)lr.pBits;
		for(DWORD y = 0; y < h; ++y)
		{
			memcpy(pOutRow, &curLevel[(size_t)y * (size_t)w], (size_t)w * sizeof(uint32));
			pOutRow += lr.Pitch;
		}
		pTexture->UnlockRect(level);

		if(level + 1 >= levels || (w == 1 && h == 1))
			break;

		const DWORD nextW = (w > 1) ? (w >> 1) : 1;
		const DWORD nextH = (h > 1) ? (h >> 1) : 1;
		nextLevel.resize((size_t)nextW * (size_t)nextH);

		for(DWORD y = 0; y < nextH; ++y)
		{
			const DWORD sy0 = y * 2;
			const DWORD sy1 = (sy0 + 1 < h) ? (sy0 + 1) : sy0;
			const uint32 *row0 = &curLevel[(size_t)sy0 * (size_t)w];
			const uint32 *row1 = &curLevel[(size_t)sy1 * (size_t)w];
			uint32 *dstRow = &nextLevel[(size_t)y * (size_t)nextW];

			for(DWORD x = 0; x < nextW; ++x)
			{
				const DWORD sx0 = x * 2;
				const DWORD sx1 = (sx0 + 1 < w) ? (sx0 + 1) : sx0;

				const uint32 c00 = row0[sx0];
				const uint32 c10 = row0[sx1];
				const uint32 c01 = row1[sx0];
				const uint32 c11 = row1[sx1];

				const uint32 r = (((c00 >> 16) & 0xFF) + ((c10 >> 16) & 0xFF) + ((c01 >> 16) & 0xFF) + ((c11 >> 16) & 0xFF) + 2) >> 2;
				const uint32 g = (((c00 >> 8) & 0xFF) + ((c10 >> 8) & 0xFF) + ((c01 >> 8) & 0xFF) + ((c11 >> 8) & 0xFF) + 2) >> 2;
				const uint32 b = ((c00 & 0xFF) + (c10 & 0xFF) + (c01 & 0xFF) + (c11 & 0xFF) + 2) >> 2;

				dstRow[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
			}
		}

		curLevel.swap(nextLevel);
		w = nextW;
		h = nextH;
	}

	return TRUE;
}

static BOOL CheckTextureSize(D3DRender *pRender, DWORD width, DWORD height)
{
	const D3DCAPS9 &caps = pRender->GetD3D9Caps();
	if(caps.MaxTextureWidth == 0 || caps.MaxTextureHeight == 0)
		return TRUE;
	return width <= caps.MaxTextureWidth && height <= caps.MaxTextureHeight;
}

static BOOL d3d_FreeSomeSpace(D3DRender *pRender)
{
	DLink *pList = pRender->GetSharedTexturesList();
	if(!pList || pList->m_pNext == pList)
		return FALSE;

	d3d_UnloadTexture((Direct3dTexture*)pList->m_pNext->m_pData, 0);
	return TRUE;
}

static Direct3dTexture* d3d_SetupNewTexture(D3DRender *pRender, CTexture *pInTexture)
{
	IDirect3DDevice9 *pDevice = pRender->GetD3D9Device();
	DLink *pList = pRender->GetSharedTexturesList();
	if(!pDevice || !pList || !pInTexture || !pInTexture->m_pDib)
		return NULL;

	CTexture *pSystemTexture = pInTexture;
	CDib *pDib = pSystemTexture->m_pDib;
	BOOL bSpecialMipmap = FALSE;
	int iMipmap = 0;

	if(!CheckTextureSize(pRender, pDib->GetWidth(), pDib->GetHeight()))
	{
		DWORD testWidth = pSystemTexture->m_Header.m_BaseWidth;
		DWORD testHeight = pSystemTexture->m_Header.m_BaseHeight;
		DtxHeader *pHeader = &pSystemTexture->m_Header;
		for(DWORD i = 0; i < pHeader->m_nMipmaps; ++i)
		{
			if(CheckTextureSize(pRender, testWidth, testHeight))
			{
				iMipmap = (int)i;
				bSpecialMipmap = TRUE;
				break;
			}
			testWidth >>= 1;
			testHeight >>= 1;
		}
		if(!bSpecialMipmap)
			return NULL;
	}

	if(bSpecialMipmap)
	{
		pSystemTexture = dib_LoadMipmap(pInTexture->m_pIdent, iMipmap);
		if(!pSystemTexture)
			return NULL;
		pDib = pSystemTexture->m_pDib;
		if(!pDib || !CheckTextureSize(pRender, pDib->GetWidth(), pDib->GetHeight()))
		{
			dib_DestroyDibTexture(pSystemTexture);
			return NULL;
		}
	}

	const DWORD width = (DWORD)pDib->GetWidth();
	const DWORD height = (DWORD)pDib->GetHeight();
	const D3DCAPS9 &caps = pRender->GetD3D9Caps();
	const bool bCanMip =
		((caps.TextureCaps & D3DPTEXTURECAPS_MIPMAP) != 0) &&
		(width >= 2 && height >= 2) &&
		d3d_IsPowerOfTwo(width) && d3d_IsPowerOfTwo(height);

	DWORD levels = bCanMip ? d3d_CountMipLevels(width, height) : 1;
	IDirect3DTexture9 *pD3DTex = NULL;
	HRESULT hr = E_FAIL;

	while(1)
	{
		hr = pDevice->CreateTexture(width, height, levels, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &pD3DTex, NULL);
		if(SUCCEEDED(hr) && pD3DTex)
			break;

		if(levels > 1)
		{
			levels = 1;
			hr = pDevice->CreateTexture(width, height, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, &pD3DTex, NULL);
			if(SUCCEEDED(hr) && pD3DTex)
				break;
		}

		if(!d3d_FreeSomeSpace(pRender))
		{
			if(bSpecialMipmap)
				dib_DestroyDibTexture(pSystemTexture);
			return NULL;
		}
	}

	const DWORD actualLevels = pD3DTex->GetLevelCount();
	if(!d3d_UploadRGB555Texture(pD3DTex, pDib, actualLevels))
	{
		pD3DTex->Release();
		if(bSpecialMipmap)
			dib_DestroyDibTexture(pSystemTexture);
		return NULL;
	}

	Direct3dTexture *pRet = new Direct3dTexture;
	pRet->m_Link.m_pData = pRet;
	pRet->m_pTexture = pD3DTex;
	pRet->m_pSystemTexture = pInTexture;
	pRet->m_pTexturesList = pList;
	pRet->m_uMul = (1.0f / (float)pSystemTexture->m_Header.m_BaseWidth) * pInTexture->m_UIMipmapScale;
	pRet->m_vMul = (1.0f / (float)pSystemTexture->m_Header.m_BaseHeight) * pInTexture->m_UIMipmapScale;

	pInTexture->m_Bindings[0] = pRet;
	dl_Insert(pList->m_pPrev, &pRet->m_Link);

	if(bSpecialMipmap)
		dib_DestroyDibTexture(pSystemTexture);

	return pRet;
}

static void d3d_EnsureBindingSlot(CTexture *pSystemTexture)
{
	if(!pSystemTexture)
		return;

	if(pSystemTexture->m_nBindings >= 1 && pSystemTexture->m_Bindings)
		return;

	void **pNewBindings = (void**)dalloc(sizeof(void*));
	pNewBindings[0] = NULL;
	if(pSystemTexture->m_Bindings)
		dfree(pSystemTexture->m_Bindings);
	pSystemTexture->m_Bindings = pNewBindings;
	pSystemTexture->m_nBindings = 1;
}

static BOOL d3d_SetupPolyTextureBase(D3DRender *pRender, DFileIdent *pTextureFile)
{
	IDirect3DDevice9 *pDevice = pRender->GetD3D9Device();
	if(!pDevice || !pTextureFile)
		return FALSE;

	CTexture *pSystemTexture = dib_GetDibTexture(pTextureFile);
	if(!pSystemTexture)
	{
		pDevice->SetTexture(0, NULL);
		return FALSE;
	}

	d3d_EnsureBindingSlot(pSystemTexture);

	Direct3dTexture *pTexture = (Direct3dTexture*)pSystemTexture->m_Bindings[0];
	if(pTexture)
	{
		d3d_SetupTextureSlot(pRender, pTexture);
		return TRUE;
	}

	pTexture = d3d_SetupNewTexture(pRender, pSystemTexture);
	if(pTexture)
	{
		d3d_SetupTextureSlot(pRender, pTexture);
		return TRUE;
	}

	pDevice->SetTexture(0, NULL);
	return FALSE;
}

static BOOL d3d_SetupDetailTexture(D3DRender *pRender, DFileIdent *pDetailFile, DFileIdent *pBaseTexFile)
{
	ASSERT(pRender);
	if(!pDetailFile)
		return FALSE;

	CTexture *pSystemTexture = dib_GetDibTexture(pDetailFile);
	if(!pSystemTexture)
	{
		d3d_UnsetDetailTexture(pRender);
		return FALSE;
	}

	CTexture *pBaseTex = dib_GetDibTexture(pBaseTexFile);
	if(pBaseTex)
	{
		COptionsDisplay *pDisplayOpt = GetApp()->GetOptions().GetDisplayOptions();
		g_fDetailTextureScale = pBaseTex->m_Header.GetDetailTextureScale() * pDisplayOpt->GetDetailTexScale();

		const float fAngle = MATH_DEGREES_TO_RADIANS(
			pDisplayOpt->GetDetailTexAngle() + pBaseTex->m_Header.GetDetailTextureAngle());
		g_fDetailTextureAngleCos = (float)cos(fAngle);
		g_fDetailTextureAngleSin = (float)sin(fAngle);
	}

	d3d_EnsureBindingSlot(pSystemTexture);

	Direct3dTexture *pTexture = (Direct3dTexture*)pSystemTexture->m_Bindings[0];
	if(pTexture)
	{
		d3d_SetupDetailTextureSlot(pRender, pTexture);
		return TRUE;
	}

	pTexture = d3d_SetupNewTexture(pRender, pSystemTexture);
	if(pTexture)
	{
		d3d_SetupDetailTextureSlot(pRender, pTexture);
		return TRUE;
	}

	d3d_UnsetDetailTexture(pRender);
	return FALSE;
}


// ------------------------------------------------------------------------ //
// Interface functions.
// ------------------------------------------------------------------------ //

void d3d_FindTextureSize(uint32 nDesiredX, uint32 nDesiredY, uint32& nOutX, uint32& nOutY)
{
	nOutX = nOutY = 0;
	for(uint32 nCurrSize = 0; nCurrSize < NUM_VALID_TEXTURE_SIZES; ++nCurrSize)
	{
		if((nOutX == 0) && (nDesiredX <= g_TextureSizes[nCurrSize]))
			nOutX = g_TextureSizes[nCurrSize];

		if((nOutY == 0) && (nDesiredY <= g_TextureSizes[nCurrSize]))
			nOutY = g_TextureSizes[nCurrSize];
	}
}

void d3d_UnbindFromTexture(void *pBinding)
{
	Direct3dTexture *pTexture = (Direct3dTexture*)pBinding;
	d3d_UnloadTexture(pTexture, 0);
}

BOOL d3d_InitTextureStuff(D3DRender *pRender)
{
	return (pRender && pRender->GetD3D9Device() != NULL) ? TRUE : FALSE;
}

void d3d_TermTextureStuff(D3DRender *pRender)
{
	// Textures live on the shared D3D9 device; freed via d3d_UnloadAllSharedTextures().
	(void)pRender;
}

void d3d_UnloadAllSharedTextures(DLink *pTexturesList)
{
	if(!pTexturesList)
		return;

	DLink *pCur = pTexturesList->m_pNext;
	while(pCur && pCur != pTexturesList)
	{
		DLink *pNext = pCur->m_pNext;
		d3d_UnloadTexture((Direct3dTexture*)pCur->m_pData, 0);
		pCur = pNext;
	}
	dl_TieOff(pTexturesList);
}

void d3d_UnsetDetailTexture(D3DRender *pRender)
{
	g_bDetailStageActive = FALSE;
	IDirect3DDevice9 *pDevice = pRender ? pRender->GetD3D9Device() : NULL;
	if(pDevice)
	{
		pDevice->SetTexture(1, NULL);
		pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		pDevice->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	}
}

BOOL d3d_SetupPolyTexture(D3DRender *pRender, DFileIdent_t *pTextureFile, DFileIdent_t *pDetailFile)
{
	if(!pRender || !pTextureFile)
		return FALSE;

	BOOL retval = d3d_SetupPolyTextureBase(pRender, pTextureFile);
	if(retval && GetApp()->GetOptions().GetDisplayOptions()->IsDetailTexEnabled())
	{
		if(!d3d_SetupDetailTexture(pRender, pDetailFile, pTextureFile))
		{
			d3d_UnsetDetailTexture(pRender);
		}
		else
		{
			d3d_ApplyTextureTransforms(pRender, TRUE);
			return TRUE;
		}
	}
	else
	{
		d3d_UnsetDetailTexture(pRender);
	}

	if(retval)
	{
		d3d_ApplyTextureTransforms(pRender, FALSE);
	}
	return retval;
}

void d3d_ApplyTextureTransforms(D3DRender *pRender, BOOL bHasDetail)
{
	IDirect3DDevice9 *pDevice = pRender ? pRender->GetD3D9Device() : NULL;
	if(!pDevice)
		return;

	D3DMATRIX m0;
	memset(&m0, 0, sizeof(m0));
	m0._11 = g_uMul;
	m0._22 = g_vMul;
	m0._33 = 1.0f;
	m0._44 = 1.0f;
	pDevice->SetTransform(D3DTS_TEXTURE0, &m0);
	pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
	pDevice->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);

	if(bHasDetail)
	{
		D3DMATRIX m1;
		memset(&m1, 0, sizeof(m1));
		const float s0 = g_uMul * g_fDetailTextureScale;
		const float s1 = g_vMul * g_fDetailTextureScale;
		m1._11 = s0 * g_fDetailTextureAngleCos;
		m1._21 = s1 * -g_fDetailTextureAngleSin;
		m1._12 = s0 * g_fDetailTextureAngleSin;
		m1._22 = s1 * g_fDetailTextureAngleCos;
		m1._33 = 1.0f;
		m1._44 = 1.0f;
		pDevice->SetTransform(D3DTS_TEXTURE1, &m1);
		pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
		pDevice->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
	}
	else
	{
		pDevice->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	}
}

void d3d_ResetTextureTransforms(D3DRender *pRender)
{
	g_bDetailStageActive = FALSE;
	IDirect3DDevice9 *pDevice = pRender ? pRender->GetD3D9Device() : NULL;
	if(!pDevice)
		return;

	pDevice->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	pDevice->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	pDevice->SetTexture(1, NULL);
}
