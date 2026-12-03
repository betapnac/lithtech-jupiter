//
//   (c) 1998-1999 Monolith Productions, Inc.  All Rights Reserved
//
// ---------------------------------------------------------------
//

#include "bdefs.h"
#include "dedit.h"
#include "draw_d3d.h"
#include "d3d_texturemgr.h"
#include "projectbar.h"
#include "cyclemgr.h"
#include "lightmapdefs.h"
#include "meshshapelist.h"
#include "meshshape.h"
#include "geomroutines.h"
#include "optionsmodels.h"
#include "optionsprefabs.h"
#include "tdguard.h"

#include <vector>
#include <unordered_map>
#include <algorithm>
#include <mutex>


#define VERT_SIZE_BORDER_CUTOFF 2.0f
#define SPATIAL_CHUNK_SIZE		2048.0f
#define HUGE_BRUSH_RADIUS		2048.0f
#define HUGE_CHUNK_KEY			0xFFFFFFFFFFFFFFFFULL
#define MAX_CHUNK_VERTS			45000


float g_TextureMipScale = 1.0f;
float g_uMul = 1.0f, g_vMul = 1.0f;

float g_fDetailTextureScale = 1.0f;
float g_fDetailTextureAngleCos = 1.0f;
float g_fDetailTextureAngleSin = 0.0f;

extern SDWORD g_bBilinear;
extern SDWORD g_MipMapOffset;
extern BOOL g_bDetailStageActive;


// ------------------------------------------------------------------------ //
// Matrix & Math Helpers
// ------------------------------------------------------------------------ //

static void LTMatrixToD3D(const LTMatrix &m, D3DMATRIX &out)
{
	out._11 = m.m[0][0]; out._12 = m.m[1][0]; out._13 = m.m[2][0]; out._14 = m.m[3][0];
	out._21 = m.m[0][1]; out._22 = m.m[1][1]; out._23 = m.m[2][1]; out._24 = m.m[3][1];
	out._31 = m.m[0][2]; out._32 = m.m[1][2]; out._33 = m.m[2][2]; out._34 = m.m[3][2];
	out._41 = m.m[0][3]; out._42 = m.m[1][3]; out._43 = m.m[2][3]; out._44 = m.m[3][3];
}

static void MakeIdentityD3D(D3DMATRIX &out)
{
	memset(&out, 0, sizeof(out));
	out._11 = out._22 = out._33 = out._44 = 1.0f;
}

static uint64 MakeSpatialChunkKey(const LTVector &vCenter, float fRadius)
{
	if(fRadius >= HUGE_BRUSH_RADIUS)
		return HUGE_CHUNK_KEY;

	const int32 cx = (int32)floor(vCenter.x / SPATIAL_CHUNK_SIZE);
	const int32 cz = (int32)floor(vCenter.z / SPATIAL_CHUNK_SIZE);
	return (((uint64)(uint32)cx) << 32) | (uint64)(uint32)cz;
}

static bool IsAABBInsideFrustum(const LTVector &vMin, const LTVector &vMax, const LTMatrix &mView, const CPlane *pPlanes, uint32 nPlanes)
{
	LTVector corners[8];
	for(uint32 i = 0; i < 8; ++i)
	{
		LTVector w(
			(i & 1) ? vMax.x : vMin.x,
			(i & 2) ? vMax.y : vMin.y,
			(i & 4) ? vMax.z : vMin.z);
		mView.Apply4x4(w, corners[i]);
	}

	for(uint32 p = 0; p < nPlanes; ++p)
	{
		bool bAnyInside = false;
		const LTVector &n = pPlanes[p].m_Normal;
		const float d = pPlanes[p].m_Dist;
		for(uint32 c = 0; c < 8; ++c)
		{
			if(n.Dot(corners[c]) - d >= 0.0f)
			{
				bAnyInside = true;
				break;
			}
		}
		if(!bAnyInside)
			return false;
	}
	return true;
}

static DWORD ComputePolyShadeColor(const LTVector &normal)
{
	uint8 shade = 128;
	shade += (uint8)(fabsf(normal.x) * 96.0f);
	shade += (uint8)(fabsf(normal.z) * 32.0f);
	return D3DCOLOR_ARGB(255, shade, shade, shade);
}

static DWORD ComputePolyFlatColor(const CEditPoly *pPoly)
{
	const DWORD raw = ((DWORD)(uintptr_t)pPoly) * 634544u;
	return 0xFF000000u | (raw & 0x00FFFFFFu);
}


// ------------------------------------------------------------------------ //
// GPU Mesh Cache Structures
// ------------------------------------------------------------------------ //

struct SolidTexBatch
{
	DFileIdent_t	*m_pTextureFile;
	DFileIdent_t	*m_pDetailFile;
	UINT			m_StartIndex;
	UINT			m_NumTris;
};

struct ChunkPage
{
	ChunkPage()
		: m_pSolidVB(NULL), m_pFlatVB(NULL), m_pSolidIB(NULL),
		  m_pWireVB(NULL), m_pWireIB(NULL),
		  m_NumSolidVerts(0), m_NumSolidTris(0),
		  m_NumWireVerts(0), m_DefaultWireVerts(0), m_DefaultWireLines(0),
		  m_CustomWireStartIndex(0), m_CustomWireLines(0) {}

	void Release()
	{
		if(m_pSolidVB) { m_pSolidVB->Release(); m_pSolidVB = NULL; }
		if(m_pFlatVB)  { m_pFlatVB->Release();  m_pFlatVB = NULL; }
		if(m_pSolidIB) { m_pSolidIB->Release(); m_pSolidIB = NULL; }
		if(m_pWireVB)  { m_pWireVB->Release();  m_pWireVB = NULL; }
		if(m_pWireIB)  { m_pWireIB->Release();  m_pWireIB = NULL; }
		m_SolidBatches.clear();
		m_NumSolidVerts = m_NumSolidTris = 0;
		m_NumWireVerts = m_DefaultWireVerts = m_DefaultWireLines = 0;
		m_CustomWireStartIndex = m_CustomWireLines = 0;
	}

	IDirect3DVertexBuffer9	*m_pSolidVB;
	IDirect3DVertexBuffer9	*m_pFlatVB;
	IDirect3DIndexBuffer9	*m_pSolidIB;
	IDirect3DVertexBuffer9	*m_pWireVB;
	IDirect3DIndexBuffer9	*m_pWireIB;

	UINT					m_NumSolidVerts;
	UINT					m_NumSolidTris;
	UINT					m_NumWireVerts;
	UINT					m_DefaultWireVerts;
	UINT					m_DefaultWireLines;
	UINT					m_CustomWireStartIndex;
	UINT					m_CustomWireLines;

	std::vector<SolidTexBatch>	m_SolidBatches;
};

struct BrushBuildItem
{
	CEditBrush		*m_pBrush;
	const LTMatrix	*m_pLocalMat;
	bool			m_bHasLocalMat;
	LTMatrix		m_LocalMat;
};

struct WorldChunk
{
	WorldChunk() : m_bDirty(true), m_bHasBounds(false), m_vMin(0, 0, 0), m_vMax(0, 0, 0) {}

	void ReleaseGPU()
	{
		for(size_t i = 0; i < m_Pages.size(); ++i)
			m_Pages[i].Release();
		m_Pages.clear();
	}

	bool						m_bDirty;
	bool						m_bHasBounds;
	LTVector					m_vMin, m_vMax;
	std::vector<CEditBrush*>	m_Brushes;
	std::vector<ChunkPage>		m_Pages;
};

struct CachedBrushInfo
{
	uint32		m_nRevision;
	uint32		m_nFlags;
	uint8		m_R, m_G, m_B;
	uint64		m_nChunkKey;
};

struct PolyBuildEntry
{
	CEditBrush		*m_pBrush;
	CEditPoly		*m_pPoly;
	DFileIdent_t	*m_pTex;
	DFileIdent_t	*m_pDetail;
	const LTMatrix	*m_pMat;
};

static bool PolySortCmp(const PolyBuildEntry &a, const PolyBuildEntry &b)
{
	if(a.m_pTex != b.m_pTex)
		return a.m_pTex < b.m_pTex;
	if(a.m_pDetail != b.m_pDetail)
		return a.m_pDetail < b.m_pDetail;
	return a.m_pPoly < b.m_pPoly;
}

static bool BuildPagesFromBrushes(
	IDirect3DDevice9 *pDevice,
	const std::vector<BrushBuildItem> &items,
	bool bIncludeFlatVB,
	std::vector<ChunkPage> &outPages,
	LTVector &outMin,
	LTVector &outMax,
	bool &outHasBounds)
{
	for(size_t i = 0; i < outPages.size(); ++i)
		outPages[i].Release();
	outPages.clear();
	outHasBounds = false;

	if(!pDevice || items.empty())
		return true;

	// 1. Collect and sort solid polygons by (texture, detail) for maximum GPU batching
	std::vector<PolyBuildEntry> polies;
	polies.reserve(items.size() * 6);

	for(size_t i = 0; i < items.size(); ++i)
	{
		CEditBrush *pBrush = items[i].m_pBrush;
		if(!pBrush)
			continue;

		const LTMatrix *pMat = items[i].m_bHasLocalMat ? &items[i].m_LocalMat : NULL;

		for(uint32 p = 0; p < pBrush->m_Polies.GetSize(); ++p)
		{
			CEditPoly *pPoly = pBrush->m_Polies[p];
			if(!pPoly || pPoly->NumVerts() < 3)
				continue;

			const CTexturedPlane &tex = pPoly->GetTexture(GetCurrTexture());
			PolyBuildEntry e;
			e.m_pBrush = pBrush;
			e.m_pPoly = pPoly;
			e.m_pTex = tex.m_pTextureFile;
			e.m_pDetail = tex.m_pDetailTextureFile;
			e.m_pMat = pMat;
			polies.push_back(e);
		}
	}

	std::sort(polies.begin(), polies.end(), PolySortCmp);

	// 2. Partition into 16-bit index safe ChunkPages
	struct PageCPUData
	{
		std::vector<GPUWorldVert>	solidVerts;
		std::vector<GPULineVert>	flatVerts;
		std::vector<uint16>			solidIndices;
		std::vector<SolidTexBatch>	batches;

		std::vector<GPULineVert>	defaultWireVerts;
		std::vector<uint16>			defaultWireIndices;
		std::vector<GPULineVert>	customWireVerts;
		std::vector<uint16>			customWireIndices;
	};

	std::vector<PageCPUData> cpuPages(1);

	for(size_t i = 0; i < polies.size(); ++i)
	{
		const PolyBuildEntry &pe = polies[i];
		CEditPoly *pPoly = pe.m_pPoly;
		const uint32 nVerts = pPoly->NumVerts();
		if(nVerts > MAX_CHUNK_VERTS)
			continue;

		PageCPUData *pCur = &cpuPages.back();
		if(pCur->solidVerts.size() + nVerts > MAX_CHUNK_VERTS)
		{
			cpuPages.push_back(PageCPUData());
			pCur = &cpuPages.back();
		}

		const CTexturedPlane &tex = pPoly->GetTexture(GetCurrTexture());
		const float oDotP = tex.GetO().Dot(tex.GetP());
		const float oDotQ = tex.GetO().Dot(tex.GetQ());

		LTVector nrm = pPoly->Normal();
		if(pe.m_pMat)
			pe.m_pMat->Apply3x3(nrm);
		nrm.Norm();

		const DWORD flatColor = ComputePolyFlatColor(pPoly);
		const DWORD vertColor = (pe.m_pTex != NULL) ? ComputePolyShadeColor(nrm) : flatColor;

		const uint16 baseVert = (uint16)pCur->solidVerts.size();
		const UINT startIndex = (UINT)pCur->solidIndices.size();

		for(uint32 v = 0; v < nVerts; ++v)
		{
			const CEditVert &origPt = pPoly->Pt(v);
			LTVector worldPt = origPt;
			if(pe.m_pMat)
				pe.m_pMat->Apply4x4(origPt, worldPt);

			if(!outHasBounds)
			{
				outMin = outMax = worldPt;
				outHasBounds = true;
			}
			else
			{
				VEC_MIN(outMin, outMin, worldPt);
				VEC_MAX(outMax, outMax, worldPt);
			}

			GPUWorldVert gv;
			gv.x = worldPt.x;
			gv.y = worldPt.y;
			gv.z = worldPt.z;
			gv.color = vertColor;
			gv.tu = tex.GetP().Dot(origPt) - oDotP;
			gv.tv = tex.GetQ().Dot(origPt) - oDotQ;
			pCur->solidVerts.push_back(gv);

			if(bIncludeFlatVB)
			{
				GPULineVert fv;
				fv.x = worldPt.x;
				fv.y = worldPt.y;
				fv.z = worldPt.z;
				fv.color = flatColor;
				pCur->flatVerts.push_back(fv);
			}
		}

		for(uint32 t = 1; t + 1 < nVerts; ++t)
		{
			pCur->solidIndices.push_back(baseVert);
			pCur->solidIndices.push_back((uint16)(baseVert + t));
			pCur->solidIndices.push_back((uint16)(baseVert + t + 1));
		}

		const UINT numTris = nVerts - 2;
		if(!pCur->batches.empty() &&
		   pCur->batches.back().m_pTextureFile == pe.m_pTex &&
		   pCur->batches.back().m_pDetailFile == pe.m_pDetail &&
		   pCur->batches.back().m_StartIndex + pCur->batches.back().m_NumTris * 3 == startIndex)
		{
			pCur->batches.back().m_NumTris += numTris;
		}
		else
		{
			SolidTexBatch batch;
			batch.m_pTextureFile = pe.m_pTex;
			batch.m_pDetailFile = pe.m_pDetail;
			batch.m_StartIndex = startIndex;
			batch.m_NumTris = numTris;
			pCur->batches.push_back(batch);
		}
	}

	// 3. Build deduplicated wireframe edges per brush into default vs custom-color streams
	std::vector<uint64> edgeKeys;
	size_t wirePageIdx = 0;

	for(size_t i = 0; i < items.size(); ++i)
	{
		CEditBrush *pBrush = items[i].m_pBrush;
		if(!pBrush || pBrush->m_Points.GetSize() < 2)
			continue;

		const uint32 nPts = pBrush->m_Points.GetSize();
		if(nPts > MAX_CHUNK_VERTS)
			continue;

		const bool bCustomColor = !(pBrush->r == 255 && pBrush->g == 255 && pBrush->b == 255);
		const DWORD brushColor = bCustomColor ? D3DCOLOR_ARGB(255, pBrush->r, pBrush->g, pBrush->b) : 0xFFFFFFFFu;
		const LTMatrix *pMat = items[i].m_bHasLocalMat ? &items[i].m_LocalMat : NULL;

		edgeKeys.clear();
		for(uint32 p = 0; p < pBrush->m_Polies.GetSize(); ++p)
		{
			CEditPoly *pPoly = pBrush->m_Polies[p];
			if(!pPoly || pPoly->NumVerts() < 2)
				continue;

			const uint32 nv = pPoly->NumVerts();
			uint32 prevIdx = pPoly->m_Indices[nv - 1];
			for(uint32 v = 0; v < nv; ++v)
			{
				const uint32 curIdx = pPoly->m_Indices[v];
				if(prevIdx != curIdx && prevIdx < nPts && curIdx < nPts)
				{
					const uint32 lo = (prevIdx < curIdx) ? prevIdx : curIdx;
					const uint32 hi = (prevIdx < curIdx) ? curIdx : prevIdx;
					edgeKeys.push_back(((uint64)lo << 32) | (uint64)hi);
				}
				prevIdx = curIdx;
			}
		}

		if(edgeKeys.empty())
			continue;

		std::sort(edgeKeys.begin(), edgeKeys.end());
		edgeKeys.erase(std::unique(edgeKeys.begin(), edgeKeys.end()), edgeKeys.end());

		PageCPUData *pCur = &cpuPages[wirePageIdx];
		while(pCur->defaultWireVerts.size() + pCur->customWireVerts.size() + nPts > MAX_CHUNK_VERTS)
		{
			++wirePageIdx;
			if(wirePageIdx >= cpuPages.size())
				cpuPages.push_back(PageCPUData());
			pCur = &cpuPages[wirePageIdx];
		}

		if(!bCustomColor)
		{
			const uint16 baseV = (uint16)pCur->defaultWireVerts.size();
			for(uint32 k = 0; k < nPts; ++k)
			{
				LTVector pt = pBrush->m_Points[k];
				if(pMat)
					pMat->Apply4x4(pBrush->m_Points[k], pt);

				if(!outHasBounds)
				{
					outMin = outMax = pt;
					outHasBounds = true;
				}
				else
				{
					VEC_MIN(outMin, outMin, pt);
					VEC_MAX(outMax, outMax, pt);
				}

				GPULineVert lv;
				lv.x = pt.x;
				lv.y = pt.y;
				lv.z = pt.z;
				lv.color = brushColor;
				pCur->defaultWireVerts.push_back(lv);
			}
			for(size_t e = 0; e < edgeKeys.size(); ++e)
			{
				pCur->defaultWireIndices.push_back((uint16)(baseV + (uint32)(edgeKeys[e] >> 32)));
				pCur->defaultWireIndices.push_back((uint16)(baseV + (uint32)(edgeKeys[e] & 0xFFFFFFFFULL)));
			}
		}
		else
		{
			const uint16 baseV = (uint16)pCur->customWireVerts.size();
			for(uint32 k = 0; k < nPts; ++k)
			{
				LTVector pt = pBrush->m_Points[k];
				if(pMat)
					pMat->Apply4x4(pBrush->m_Points[k], pt);

				if(!outHasBounds)
				{
					outMin = outMax = pt;
					outHasBounds = true;
				}
				else
				{
					VEC_MIN(outMin, outMin, pt);
					VEC_MAX(outMax, outMax, pt);
				}

				GPULineVert lv;
				lv.x = pt.x;
				lv.y = pt.y;
				lv.z = pt.z;
				lv.color = brushColor;
				pCur->customWireVerts.push_back(lv);
			}
			for(size_t e = 0; e < edgeKeys.size(); ++e)
			{
				pCur->customWireIndices.push_back((uint16)(baseV + (uint32)(edgeKeys[e] >> 32)));
				pCur->customWireIndices.push_back((uint16)(baseV + (uint32)(edgeKeys[e] & 0xFFFFFFFFULL)));
			}
		}
	}

	// 4. Upload each CPU page into D3DPOOL_MANAGED Vertex/Index Buffers
	outPages.resize(cpuPages.size());
	for(size_t i = 0; i < cpuPages.size(); ++i)
	{
		const PageCPUData &src = cpuPages[i];
		ChunkPage &dst = outPages[i];

		if(!src.solidVerts.empty() && !src.solidIndices.empty())
		{
			const UINT vbBytes = (UINT)(src.solidVerts.size() * sizeof(GPUWorldVert));
			const UINT ibBytes = (UINT)(src.solidIndices.size() * sizeof(uint16));
			if(SUCCEEDED(pDevice->CreateVertexBuffer(vbBytes, 0, GPU_WORLDVERT_FVF, D3DPOOL_MANAGED, &dst.m_pSolidVB, NULL)) &&
			   SUCCEEDED(pDevice->CreateIndexBuffer(ibBytes, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &dst.m_pSolidIB, NULL)))
			{
				void *pData = NULL;
				if(SUCCEEDED(dst.m_pSolidVB->Lock(0, vbBytes, &pData, 0)))
				{
					memcpy(pData, &src.solidVerts[0], vbBytes);
					dst.m_pSolidVB->Unlock();
				}
				if(SUCCEEDED(dst.m_pSolidIB->Lock(0, ibBytes, &pData, 0)))
				{
					memcpy(pData, &src.solidIndices[0], ibBytes);
					dst.m_pSolidIB->Unlock();
				}
				dst.m_NumSolidVerts = (UINT)src.solidVerts.size();
				dst.m_NumSolidTris = (UINT)(src.solidIndices.size() / 3);
				dst.m_SolidBatches = src.batches;
			}
			else
			{
				dst.Release();
				return false;
			}

			if(bIncludeFlatVB && !src.flatVerts.empty())
			{
				const UINT flatBytes = (UINT)(src.flatVerts.size() * sizeof(GPULineVert));
				if(SUCCEEDED(pDevice->CreateVertexBuffer(flatBytes, 0, GPU_LINEVERT_FVF, D3DPOOL_MANAGED, &dst.m_pFlatVB, NULL)))
				{
					void *pData = NULL;
					if(SUCCEEDED(dst.m_pFlatVB->Lock(0, flatBytes, &pData, 0)))
					{
						memcpy(pData, &src.flatVerts[0], flatBytes);
						dst.m_pFlatVB->Unlock();
					}
				}
			}
		}

		const size_t totalWireVerts = src.defaultWireVerts.size() + src.customWireVerts.size();
		const size_t totalWireIndices = src.defaultWireIndices.size() + src.customWireIndices.size();
		if(totalWireVerts > 0 && totalWireIndices > 0)
		{
			const UINT wvbBytes = (UINT)(totalWireVerts * sizeof(GPULineVert));
			const UINT wibBytes = (UINT)(totalWireIndices * sizeof(uint16));
			if(SUCCEEDED(pDevice->CreateVertexBuffer(wvbBytes, 0, GPU_LINEVERT_FVF, D3DPOOL_MANAGED, &dst.m_pWireVB, NULL)) &&
			   SUCCEEDED(pDevice->CreateIndexBuffer(wibBytes, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &dst.m_pWireIB, NULL)))
			{
				BYTE *pVData = NULL;
				if(SUCCEEDED(dst.m_pWireVB->Lock(0, wvbBytes, (void**)&pVData, 0)))
				{
					if(!src.defaultWireVerts.empty())
						memcpy(pVData, &src.defaultWireVerts[0], src.defaultWireVerts.size() * sizeof(GPULineVert));
					if(!src.customWireVerts.empty())
						memcpy(pVData + src.defaultWireVerts.size() * sizeof(GPULineVert),
							   &src.customWireVerts[0],
							   src.customWireVerts.size() * sizeof(GPULineVert));
					dst.m_pWireVB->Unlock();
				}

				uint16 *pIData = NULL;
				if(SUCCEEDED(dst.m_pWireIB->Lock(0, wibBytes, (void**)&pIData, 0)))
				{
					if(!src.defaultWireIndices.empty())
						memcpy(pIData, &src.defaultWireIndices[0], src.defaultWireIndices.size() * sizeof(uint16));

					const UINT customVertOffset = (UINT)src.defaultWireVerts.size();
					const size_t customStart = src.defaultWireIndices.size();
					for(size_t k = 0; k < src.customWireIndices.size(); ++k)
						pIData[customStart + k] = (uint16)(customVertOffset + src.customWireIndices[k]);

					dst.m_pWireIB->Unlock();
				}

				dst.m_NumWireVerts = (UINT)totalWireVerts;
				dst.m_DefaultWireVerts = (UINT)src.defaultWireVerts.size();
				dst.m_DefaultWireLines = (UINT)(src.defaultWireIndices.size() / 2);
				dst.m_CustomWireStartIndex = (UINT)src.defaultWireIndices.size();
				dst.m_CustomWireLines = (UINT)(src.customWireIndices.size() / 2);
			}
		}
	}

	return true;
}

static void EnsureFlatVBForChunk(IDirect3DDevice9 *pDevice, WorldChunk &chunk)
{
	if(!pDevice || chunk.m_Brushes.empty() || chunk.m_Pages.empty())
		return;

	bool bMissingFlat = false;
	for(size_t i = 0; i < chunk.m_Pages.size(); ++i)
	{
		if(chunk.m_Pages[i].m_pSolidIB && !chunk.m_Pages[i].m_pFlatVB)
		{
			bMissingFlat = true;
			break;
		}
	}
	if(!bMissingFlat)
		return;

	std::vector<BrushBuildItem> items;
	items.reserve(chunk.m_Brushes.size());
	for(size_t i = 0; i < chunk.m_Brushes.size(); ++i)
	{
		BrushBuildItem item;
		item.m_pBrush = chunk.m_Brushes[i];
		item.m_pLocalMat = NULL;
		item.m_bHasLocalMat = false;
		items.push_back(item);
	}

	LTVector vMin, vMax;
	bool bHasBounds = false;
	BuildPagesFromBrushes(pDevice, items, true, chunk.m_Pages, vMin, vMax, bHasBounds);
}


// ------------------------------------------------------------------------ //
// Prefab & Model GPU Cache Entries
// ------------------------------------------------------------------------ //

struct PrefabGPUCacheEntry
{
	PrefabGPUCacheEntry() : m_nRevisionSum(0) {}

	void Release()
	{
		for(size_t i = 0; i < m_Pages.size(); ++i)
			m_Pages[i].Release();
		m_Pages.clear();
		m_Objects.clear();
		m_nRevisionSum = 0;
	}

	uint32						m_nRevisionSum;
	std::vector<ChunkPage>		m_Pages;
	std::vector<CWorldNode*>	m_Objects;
};

struct ModelGPUCacheEntry
{
	ModelGPUCacheEntry()
		: m_pVB(NULL), m_pIB(NULL), m_nVersion(0), m_nNumVerts(0), m_nNumTris(0) {}

	void Release()
	{
		if(m_pVB) { m_pVB->Release(); m_pVB = NULL; }
		if(m_pIB) { m_pIB->Release(); m_pIB = NULL; }
		m_nVersion = 0;
		m_nNumVerts = m_nNumTris = 0;
	}

	IDirect3DVertexBuffer9	*m_pVB;
	IDirect3DIndexBuffer9	*m_pIB;
	uint32					m_nVersion;
	uint32					m_nNumVerts;
	uint32					m_nNumTris;
};


// ------------------------------------------------------------------------ //
// World Scene Cache
// ------------------------------------------------------------------------ //

class CD3D9WorldCache
{
public:
	CD3D9WorldCache()
		: m_pRegion(NULL), m_nCachedRegionId(0), m_nCachedWorldRev(0), m_bCachedHideFrozen(false) {}

	~CD3D9WorldCache()
	{
		ReleaseAll();
	}

	void ReleaseAll()
	{
		for(auto it = m_Chunks.begin(); it != m_Chunks.end(); ++it)
			it->second.ReleaseGPU();
		m_Chunks.clear();
		m_BrushInfos.clear();
		m_DynamicBrushes.clear();
		m_WorldObjects.clear();
		m_WorldPrefabs.clear();

		for(auto it = m_PrefabCaches.begin(); it != m_PrefabCaches.end(); ++it)
			it->second.Release();
		m_PrefabCaches.clear();

		m_pRegion = NULL;
		m_nCachedRegionId = 0;
		m_nCachedWorldRev = 0;
	}

	void Sync(IDirect3DDevice9 *pDevice, CEditRegion *pRegion, bool bHideFrozen)
	{
		if(!pRegion)
		{
			ReleaseAll();
			return;
		}

		if(m_pRegion == pRegion &&
		   m_nCachedRegionId == pRegion->GetRegionId() &&
		   m_nCachedWorldRev == pRegion->GetWorldRevision() &&
		   m_bCachedHideFrozen == bHideFrozen)
		{
			return;
		}

		if(m_pRegion != pRegion || m_nCachedRegionId != pRegion->GetRegionId())
		{
			ReleaseAll();
			m_pRegion = pRegion;
			m_nCachedRegionId = pRegion->GetRegionId();
		}

		m_DynamicBrushes.clear();
		m_WorldObjects.clear();
		m_WorldPrefabs.clear();

		std::unordered_map<CEditBrush*, bool> seenStaticBrushes;
		seenStaticBrushes.reserve(m_BrushInfos.size() + 64);

		CollectWorldNodes(pRegion->GetRootNode(), bHideFrozen, seenStaticBrushes);

		// Any previously cached static brush missing from seenStaticBrushes was removed, hidden, frozen, or selected
		for(auto it = m_BrushInfos.begin(); it != m_BrushInfos.end(); )
		{
			if(seenStaticBrushes.find(it->first) == seenStaticBrushes.end())
			{
				MarkChunkDirty(it->second.m_nChunkKey);
				it = m_BrushInfos.erase(it);
			}
			else
			{
				++it;
			}
		}

		// Rebuild chunk brush lists and GPU pages ONLY for dirty chunks
		bool bAnyDirty = false;
		for(auto it = m_Chunks.begin(); it != m_Chunks.end(); ++it)
		{
			if(it->second.m_bDirty)
			{
				bAnyDirty = true;
				it->second.m_Brushes.clear();
			}
		}

		if(bAnyDirty)
		{
			for(auto it = m_BrushInfos.begin(); it != m_BrushInfos.end(); ++it)
			{
				auto chunkIt = m_Chunks.find(it->second.m_nChunkKey);
				if(chunkIt != m_Chunks.end() && chunkIt->second.m_bDirty)
					chunkIt->second.m_Brushes.push_back(it->first);
			}

			for(auto it = m_Chunks.begin(); it != m_Chunks.end(); )
			{
				if(!it->second.m_bDirty)
				{
					++it;
					continue;
				}

				if(it->second.m_Brushes.empty())
				{
					it->second.ReleaseGPU();
					it = m_Chunks.erase(it);
					continue;
				}

				std::vector<BrushBuildItem> buildItems;
				buildItems.reserve(it->second.m_Brushes.size());
				for(size_t b = 0; b < it->second.m_Brushes.size(); ++b)
				{
					BrushBuildItem bi;
					bi.m_pBrush = it->second.m_Brushes[b];
					bi.m_pLocalMat = NULL;
					bi.m_bHasLocalMat = false;
					buildItems.push_back(bi);
				}

				BuildPagesFromBrushes(
					pDevice,
					buildItems,
					false,
					it->second.m_Pages,
					it->second.m_vMin,
					it->second.m_vMax,
					it->second.m_bHasBounds);
				it->second.m_bDirty = false;
				++it;
			}
		}

		m_nCachedWorldRev = pRegion->GetWorldRevision();
		m_bCachedHideFrozen = bHideFrozen;
	}

	PrefabGPUCacheEntry* GetOrBuildPrefabCache(IDirect3DDevice9 *pDevice, CWorldNode *pPrefabTree, bool bNeedFlatVB = false)
	{
		if(!pDevice || !pPrefabTree)
			return NULL;

		LTMatrix ident;
		ident.Identity();

		uint32 nCurRevSum = 1;
		std::vector<BrushBuildItem> brushItems;
		std::vector<CWorldNode*> objects;
		CollectPrefabBrushes(pPrefabTree, ident, brushItems, objects, nCurRevSum);

		PrefabGPUCacheEntry &entry = m_PrefabCaches[pPrefabTree];
		bool bHasFlat = !bNeedFlatVB;
		if(bNeedFlatVB && entry.m_nRevisionSum == nCurRevSum)
		{
			bHasFlat = true;
			for(size_t i = 0; i < entry.m_Pages.size(); ++i)
			{
				if(entry.m_Pages[i].m_pSolidIB && !entry.m_Pages[i].m_pFlatVB)
				{
					bHasFlat = false;
					break;
				}
			}
		}

		if(entry.m_nRevisionSum == nCurRevSum && bHasFlat)
			return &entry;

		entry.Release();
		entry.m_Objects.swap(objects);
		entry.m_nRevisionSum = nCurRevSum;

		LTVector vMin, vMax;
		bool bHasBounds = false;
		BuildPagesFromBrushes(pDevice, brushItems, bNeedFlatVB, entry.m_Pages, vMin, vMax, bHasBounds);
		return &entry;
	}

private:
	void MarkChunkDirty(uint64 key)
	{
		auto it = m_Chunks.find(key);
		if(it != m_Chunks.end())
			it->second.m_bDirty = true;
	}

	void CollectWorldNodes(
		CWorldNode *pNode,
		bool bHideFrozen,
		std::unordered_map<CEditBrush*, bool> &seenStaticBrushes)
	{
		if(!pNode)
			return;

		const bool bHidden = (pNode->IsFlagSet(NODEFLAG_HIDDEN) != FALSE) ||
							 (bHideFrozen && pNode->IsFlagSet(NODEFLAG_FROZEN) != FALSE);

		if(!bHidden)
		{
			switch(pNode->GetType())
			{
				case Node_Brush:
				{
					CEditBrush *pBrush = pNode->AsBrush();
					const bool bSelected = pNode->IsFlagSet(NODEFLAG_SELECTED) != FALSE;
					const bool bFrozen = pNode->IsFlagSet(NODEFLAG_FROZEN) != FALSE;

					if(bSelected || bFrozen)
					{
						m_DynamicBrushes.push_back(pBrush);
					}
					else
					{
						seenStaticBrushes[pBrush] = true;

						const uint64 key = MakeSpatialChunkKey(
							pBrush->m_BoundingSphere.GetPos(),
							pBrush->m_BoundingSphere.GetRadius());
						const uint32 rev = pBrush->GetRenderRevision();
						const uint32 flags = pBrush->GetFlags() & (NODEFLAG_HIDDEN | NODEFLAG_FROZEN | NODEFLAG_SELECTED);

						auto it = m_BrushInfos.find(pBrush);
						if(it == m_BrushInfos.end())
						{
							CachedBrushInfo info;
							info.m_nRevision = rev;
							info.m_nFlags = flags;
							info.m_R = pBrush->r;
							info.m_G = pBrush->g;
							info.m_B = pBrush->b;
							info.m_nChunkKey = key;
							m_BrushInfos[pBrush] = info;
							m_Chunks[key].m_bDirty = true;
						}
						else if(it->second.m_nRevision != rev ||
								it->second.m_nFlags != flags ||
								it->second.m_R != pBrush->r ||
								it->second.m_G != pBrush->g ||
								it->second.m_B != pBrush->b ||
								it->second.m_nChunkKey != key)
						{
							MarkChunkDirty(it->second.m_nChunkKey);
							it->second.m_nRevision = rev;
							it->second.m_nFlags = flags;
							it->second.m_R = pBrush->r;
							it->second.m_G = pBrush->g;
							it->second.m_B = pBrush->b;
							it->second.m_nChunkKey = key;
							m_Chunks[key].m_bDirty = true;
						}
					}
					break;
				}
				case Node_Object:
				{
					m_WorldObjects.push_back(pNode->AsObject());
					break;
				}
				case Node_PrefabRef:
				{
					m_WorldPrefabs.push_back((CPrefabRef*)pNode);
					break;
				}
				default:
					break;
			}
		}

		GPOS iChild = pNode->m_Children.GetHeadPosition();
		while(iChild)
		{
			CollectWorldNodes(pNode->m_Children.GetNext(iChild), bHideFrozen, seenStaticBrushes);
		}
	}

	static void CollectPrefabBrushes(
		CWorldNode *pNode,
		const LTMatrix &curMat,
		std::vector<BrushBuildItem> &outBrushes,
		std::vector<CWorldNode*> &outObjects,
		uint32 &ioRevSum)
	{
		if(!pNode)
			return;

		if(!pNode->IsFlagSet(NODEFLAG_HIDDEN))
		{
			if(pNode->GetType() == Node_Brush)
			{
				CEditBrush *pBrush = pNode->AsBrush();
				BrushBuildItem bi;
				bi.m_pBrush = pBrush;
				bi.m_LocalMat = curMat;
				bi.m_bHasLocalMat = true;
				bi.m_pLocalMat = NULL;
				outBrushes.push_back(bi);
				ioRevSum = ioRevSum * 1315423911u + pBrush->GetRenderRevision() + pBrush->m_Points.GetSize();
			}
			else if(pNode->GetType() == Node_Object)
			{
				outObjects.push_back(pNode);
			}
			else if(pNode->GetType() == Node_PrefabRef)
			{
				CPrefabRef *pSubPrefab = (CPrefabRef*)pNode;
				if(pSubPrefab->GetPrefabTree())
				{
					LTMatrix mT, mR;
					mT.Identity();
					mT.SetTranslation(pSubPrefab->GetPos());
					mR.Identity();
					gr_SetupMatrixEuler(pSubPrefab->GetOr(), mR.m);
					CollectPrefabBrushes((CWorldNode*)pSubPrefab->GetPrefabTree(), curMat * mT * mR, outBrushes, outObjects, ioRevSum);
				}
			}
		}

		GPOS iChild = pNode->m_Children.GetHeadPosition();
		while(iChild)
		{
			CollectPrefabBrushes(pNode->m_Children.GetNext(iChild), curMat, outBrushes, outObjects, ioRevSum);
		}
	}

public:
	CEditRegion									*m_pRegion;
	uint32										m_nCachedRegionId;
	uint32										m_nCachedWorldRev;
	bool										m_bCachedHideFrozen;

	std::unordered_map<uint64, WorldChunk>		m_Chunks;
	std::unordered_map<CEditBrush*, CachedBrushInfo> m_BrushInfos;

	std::vector<CEditBrush*>					m_DynamicBrushes;
	std::vector<CBaseEditObj*>					m_WorldObjects;
	std::vector<CPrefabRef*>					m_WorldPrefabs;
	std::unordered_map<CWorldNode*, PrefabGPUCacheEntry> m_PrefabCaches;
};


// ------------------------------------------------------------------------ //
// Shared Direct3D 9 Context
// ------------------------------------------------------------------------ //

class CD3D9SharedContext
{
public:
	static CD3D9SharedContext& Instance()
	{
		static CD3D9SharedContext s_Inst;
		return s_Inst;
	}

	bool AcquireForRenderer(D3DRender *pRender, int adapterNum, int renderMode)
	{
		if(!m_pD3D9)
		{
			m_pD3D9 = Direct3DCreate9(D3D_SDK_VERSION);
			if(!m_pD3D9)
				return false;
		}

		const UINT nAdapters = m_pD3D9->GetAdapterCount();
		if(nAdapters == 0)
			return false;

		UINT targetAdapter = (adapterNum >= 0 && (UINT)adapterNum < nAdapters) ? (UINT)adapterNum : D3DADAPTER_DEFAULT;
		if(m_pDevice && (targetAdapter != m_AdapterIndex || renderMode != m_RenderMode))
		{
			ReleaseDeviceResources();
		}

		if(!m_pDevice)
		{
			if(!CreateSharedDevice(targetAdapter, renderMode))
				return false;
		}

		if(!pRender->m_Link.m_pData)
		{
			pRender->m_Link.m_pData = pRender;
			dl_Insert(&m_ActiveRenderers, &pRender->m_Link);
			++m_RefCount;
		}

		return true;
	}

	void ReleaseRenderer(D3DRender *pRender)
	{
		if(pRender && pRender->m_Link.m_pData)
		{
			dl_Remove(&pRender->m_Link);
			pRender->m_Link.m_pData = NULL;
			if(m_RefCount > 0)
				--m_RefCount;
		}

		if(m_RefCount == 0)
		{
			ReleaseDeviceResources();
			if(m_pD3D9)
			{
				m_pD3D9->Release();
				m_pD3D9 = NULL;
			}
			if(m_hDummyWnd)
			{
				DestroyWindow(m_hDummyWnd);
				m_hDummyWnd = NULL;
			}
		}
	}

	bool EnsureDeviceReady()
	{
		if(!m_pDevice)
			return false;

		HRESULT hr = m_pDevice->TestCooperativeLevel();
		if(hr == D3D_OK)
			return true;

		if(hr == D3DERR_DEVICELOST)
			return false;

		if(hr == D3DERR_DEVICENOTRESET)
		{
			DLink *pCur = m_ActiveRenderers.m_pNext;
			while(pCur != &m_ActiveRenderers)
			{
				((D3DRender*)pCur->m_pData)->InvalidateSwapChain();
				pCur = pCur->m_pNext;
			}

			hr = m_pDevice->Reset(&m_BasePP);
			if(FAILED(hr))
				return false;

			pCur = m_ActiveRenderers.m_pNext;
			while(pCur != &m_ActiveRenderers)
			{
				((D3DRender*)pCur->m_pData)->RecreateSwapChain();
				pCur = pCur->m_pNext;
			}
			return true;
		}

		return false;
	}

	ModelGPUCacheEntry* GetOrBuildModelCache(CMeshShape *pShape)
	{
		if(!m_pDevice || !pShape || pShape->GetNumVertices() == 0 || pShape->GetNumTriangles() == 0)
			return NULL;

		std::lock_guard<std::mutex> lock(m_ModelMutex);
		ModelGPUCacheEntry &entry = m_ModelCaches[pShape];
		const uint32 ver = pShape->GetRenderVersion();
		if(entry.m_pVB && entry.m_pIB && entry.m_nVersion == ver)
			return &entry;

		entry.Release();

		const uint32 nVerts = pShape->GetNumVertices();
		const uint32 nTris = pShape->GetNumTriangles();
		const UINT vbBytes = nVerts * sizeof(GPUModelVert);
		const UINT ibBytes = nTris * 3 * sizeof(uint16);

		if(FAILED(m_pDevice->CreateVertexBuffer(vbBytes, 0, GPU_MODELVERT_FVF, D3DPOOL_MANAGED, &entry.m_pVB, NULL)) ||
		   FAILED(m_pDevice->CreateIndexBuffer(ibBytes, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &entry.m_pIB, NULL)))
		{
			entry.Release();
			return NULL;
		}

		LTVector *pPos = pShape->GetOriginalPosList();
		LTVector *pNrm = pShape->GetNormalList();
		TLVertex *pUV = pShape->GetVertexList();
		uint16 *pTris = pShape->GetTriangleList();

		GPUModelVert *pDstV = NULL;
		if(SUCCEEDED(entry.m_pVB->Lock(0, vbBytes, (void**)&pDstV, 0)))
		{
			for(uint32 i = 0; i < nVerts; ++i)
			{
				pDstV[i].x = pPos[i].x;
				pDstV[i].y = pPos[i].y;
				pDstV[i].z = pPos[i].z;
				pDstV[i].nx = pNrm[i].x;
				pDstV[i].ny = pNrm[i].y;
				pDstV[i].nz = pNrm[i].z;
				pDstV[i].tu = pUV[i].tu;
				pDstV[i].tv = pUV[i].tv;
			}
			entry.m_pVB->Unlock();
		}

		void *pDstI = NULL;
		if(SUCCEEDED(entry.m_pIB->Lock(0, ibBytes, &pDstI, 0)))
		{
			memcpy(pDstI, pTris, ibBytes);
			entry.m_pIB->Unlock();
		}

		entry.m_nVersion = ver;
		entry.m_nNumVerts = nVerts;
		entry.m_nNumTris = nTris;
		return &entry;
	}

	void ReleaseModelCache(CMeshShape *pShape)
	{
		if(!pShape)
			return;
		std::lock_guard<std::mutex> lock(m_ModelMutex);
		auto it = m_ModelCaches.find(pShape);
		if(it != m_ModelCaches.end())
		{
			it->second.Release();
			m_ModelCaches.erase(it);
		}
	}

	IDirect3D9* GetD3D9Object()
	{
		if(!m_pD3D9)
			m_pD3D9 = Direct3DCreate9(D3D_SDK_VERSION);
		return m_pD3D9;
	}

	IDirect3DDevice9	*m_pDevice;
	D3DCAPS9			m_Caps;
	D3DFORMAT			m_BackBufferFormat;
	D3DFORMAT			m_DepthFormat;
	DLink				m_Textures;
	CD3D9WorldCache		m_WorldCache;

private:
	CD3D9SharedContext()
		: m_pD3D9(NULL), m_pDevice(NULL), m_hDummyWnd(NULL),
		  m_AdapterIndex(D3DADAPTER_DEFAULT), m_RenderMode(RM_HARDWARE),
		  m_BehaviorFlags(0), m_BackBufferFormat(D3DFMT_X8R8G8B8),
		  m_DepthFormat(D3DFMT_D24S8), m_RefCount(0)
	{
		memset(&m_Caps, 0, sizeof(m_Caps));
		memset(&m_BasePP, 0, sizeof(m_BasePP));
		dl_TieOff(&m_ActiveRenderers);
		dl_TieOff(&m_Textures);
	}

	~CD3D9SharedContext()
	{
		ReleaseDeviceResources();
		if(m_pD3D9)
		{
			m_pD3D9->Release();
			m_pD3D9 = NULL;
		}
		if(m_hDummyWnd)
		{
			DestroyWindow(m_hDummyWnd);
			m_hDummyWnd = NULL;
		}
	}

	void ReleaseDeviceResources()
	{
		DLink *pCur = m_ActiveRenderers.m_pNext;
		while(pCur != &m_ActiveRenderers)
		{
			((D3DRender*)pCur->m_pData)->InvalidateSwapChain();
			pCur = pCur->m_pNext;
		}

		m_WorldCache.ReleaseAll();
		{
			std::lock_guard<std::mutex> lock(m_ModelMutex);
			for(auto it = m_ModelCaches.begin(); it != m_ModelCaches.end(); ++it)
				it->second.Release();
			m_ModelCaches.clear();
		}

		d3d_UnloadAllSharedTextures(&m_Textures);

		if(m_pDevice)
		{
			m_pDevice->Release();
			m_pDevice = NULL;
		}
	}

	bool CreateSharedDevice(UINT adapterIdx, int renderMode)
	{
		if(!m_hDummyWnd)
		{
			m_hDummyWnd = CreateWindowEx(
				0, "STATIC", "DEditD3D9Hidden", WS_POPUP,
				0, 0, 1, 1, NULL, NULL, AfxGetInstanceHandle(), NULL);
			if(!m_hDummyWnd)
				return false;
		}

		D3DDISPLAYMODE dm;
		memset(&dm, 0, sizeof(dm));
		if(FAILED(m_pD3D9->GetAdapterDisplayMode(adapterIdx, &dm)))
			dm.Format = D3DFMT_X8R8G8B8;

		const D3DDEVTYPE devTypes[2] = { D3DDEVTYPE_HAL, D3DDEVTYPE_REF };
		const int maxDevTry = (renderMode == RM_HARDWARE) ? 1 : 2;

		for(int dt = 0; dt < maxDevTry; ++dt)
		{
			const D3DDEVTYPE devType = devTypes[dt];
			if(FAILED(m_pD3D9->GetDeviceCaps(adapterIdx, devType, &m_Caps)))
				continue;

			// Pick highest depth buffer format matching adapter display mode
			static const D3DFORMAT kDepthCandidates[] = {
				D3DFMT_D24S8, D3DFMT_D24X8, D3DFMT_D32, D3DFMT_D16
			};
			D3DFORMAT chosenDepth = D3DFMT_D16;
			for(size_t i = 0; i < sizeof(kDepthCandidates) / sizeof(kDepthCandidates[0]); ++i)
			{
				if(SUCCEEDED(m_pD3D9->CheckDeviceFormat(adapterIdx, devType, dm.Format, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, kDepthCandidates[i])) &&
				   SUCCEEDED(m_pD3D9->CheckDepthStencilMatch(adapterIdx, devType, dm.Format, dm.Format, kDepthCandidates[i])))
				{
					chosenDepth = kDepthCandidates[i];
					break;
				}
			}

			DWORD behaviors[3];
			int numBehaviors = 0;
			if(renderMode == RM_HARDWARE && (m_Caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT))
			{
				behaviors[numBehaviors++] = D3DCREATE_HARDWARE_VERTEXPROCESSING;
				behaviors[numBehaviors++] = D3DCREATE_MIXED_VERTEXPROCESSING;
				behaviors[numBehaviors++] = D3DCREATE_SOFTWARE_VERTEXPROCESSING;
			}
			else
			{
				behaviors[numBehaviors++] = D3DCREATE_SOFTWARE_VERTEXPROCESSING;
			}

			memset(&m_BasePP, 0, sizeof(m_BasePP));
			m_BasePP.BackBufferWidth = 64;
			m_BasePP.BackBufferHeight = 64;
			m_BasePP.BackBufferFormat = D3DFMT_UNKNOWN;
			m_BasePP.BackBufferCount = 1;
			m_BasePP.SwapEffect = D3DSWAPEFFECT_DISCARD;
			m_BasePP.hDeviceWindow = m_hDummyWnd;
			m_BasePP.Windowed = TRUE;
			m_BasePP.EnableAutoDepthStencil = FALSE;
			m_BasePP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

			for(int b = 0; b < numBehaviors; ++b)
			{
				HRESULT hr = m_pD3D9->CreateDevice(
					adapterIdx,
					devType,
					m_hDummyWnd,
					behaviors[b],
					&m_BasePP,
					&m_pDevice);
				if(SUCCEEDED(hr) && m_pDevice)
				{
					m_AdapterIndex = adapterIdx;
					m_RenderMode = renderMode;
					m_BehaviorFlags = behaviors[b];
					m_BackBufferFormat = dm.Format;
					m_DepthFormat = chosenDepth;
					m_pD3D9->GetDeviceCaps(adapterIdx, devType, &m_Caps);
					return true;
				}
			}
		}

		return false;
	}

	IDirect3D9			*m_pD3D9;
	HWND				m_hDummyWnd;
	UINT				m_AdapterIndex;
	int					m_RenderMode;
	DWORD				m_BehaviorFlags;
	D3DPRESENT_PARAMETERS m_BasePP;
	DLink				m_ActiveRenderers;
	int					m_RefCount;

	std::mutex			m_ModelMutex;
	std::unordered_map<CMeshShape*, ModelGPUCacheEntry> m_ModelCaches;
};


// ------------------------------------------------------------------------ //
// D3DRender Implementation
// ------------------------------------------------------------------------ //

D3DRender::D3DRender(CRegionView *pView)
	: DrawBase(pView)
{
	m_Link.Init();
	m_pSwapChain = NULL;
	m_pBackBuffer = NULL;
	m_pDepthStencil = NULL;

	m_SurfaceWidth = m_SurfaceHeight = 0;
	m_DeviceNum = 0;
	m_RenderMode = RM_HARDWARE;
	m_BindingNumber = 0;
	m_pDibMgr = NULL;

	m_bDisplayLightMaps = false;
	m_bDisplayVertexLight = false;
	m_bShadePolygons = true;
	m_bPerspectiveProjection = TRUE;
	m_bZEnabled = TRUE;

	m_pLineBatch = NULL;
	m_nLineBatchCount = 0;
	m_nLineBatchCapacity = 0;
}

D3DRender::~D3DRender()
{
	Term();
	delete [] m_pLineBatch;
	m_pLineBatch = NULL;
	m_nLineBatchCount = 0;
	m_nLineBatchCapacity = 0;
}

IDirect3DDevice9* D3DRender::GetD3D9Device() const
{
	return CD3D9SharedContext::Instance().m_pDevice;
}

const D3DCAPS9& D3DRender::GetD3D9Caps() const
{
	return CD3D9SharedContext::Instance().m_Caps;
}

DLink* D3DRender::GetSharedTexturesList()
{
	return &CD3D9SharedContext::Instance().m_Textures;
}

BOOL D3DRender::Init(int deviceNum, int renderMode, CRect *pRect)
{
	if(!m_pView || !pRect || pRect->Width() <= 0 || pRect->Height() <= 0)
		return FALSE;

	if(renderMode < 0 || renderMode > RM_RGB)
		renderMode = RM_HARDWARE;

	if(!CD3D9SharedContext::Instance().AcquireForRenderer(this, deviceNum, renderMode))
		return FALSE;

	m_DeviceNum = deviceNum;
	m_RenderMode = renderMode;
	m_SurfaceWidth = (DWORD)pRect->Width();
	m_SurfaceHeight = (DWORD)pRect->Height();

	if(!RecreateSwapChain())
	{
		Term();
		return FALSE;
	}

	m_pDibMgr = GetProject()->GetDibMgr();
	if(!d3d_InitTextureStuff(this))
	{
		Term();
		return FALSE;
	}

	return TRUE;
}

void D3DRender::InvalidateSwapChain()
{
	if(m_pDepthStencil)
	{
		m_pDepthStencil->Release();
		m_pDepthStencil = NULL;
	}
	if(m_pBackBuffer)
	{
		m_pBackBuffer->Release();
		m_pBackBuffer = NULL;
	}
	if(m_pSwapChain)
	{
		m_pSwapChain->Release();
		m_pSwapChain = NULL;
	}
}

bool D3DRender::RecreateSwapChain()
{
	InvalidateSwapChain();

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !m_pView || !m_pView->GetSafeHwnd() || m_SurfaceWidth == 0 || m_SurfaceHeight == 0)
		return false;

	D3DPRESENT_PARAMETERS pp;
	memset(&pp, 0, sizeof(pp));
	pp.BackBufferWidth = m_SurfaceWidth;
	pp.BackBufferHeight = m_SurfaceHeight;
	pp.BackBufferFormat = CD3D9SharedContext::Instance().m_BackBufferFormat;
	pp.BackBufferCount = 1;
	pp.SwapEffect = D3DSWAPEFFECT_COPY;
	pp.hDeviceWindow = m_pView->GetSafeHwnd();
	pp.Windowed = TRUE;
	pp.EnableAutoDepthStencil = FALSE;
	pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

	if(FAILED(pDevice->CreateAdditionalSwapChain(&pp, &m_pSwapChain)) || !m_pSwapChain)
		return false;

	if(FAILED(m_pSwapChain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &m_pBackBuffer)) || !m_pBackBuffer)
	{
		InvalidateSwapChain();
		return false;
	}

	if(FAILED(pDevice->CreateDepthStencilSurface(
		m_SurfaceWidth,
		m_SurfaceHeight,
		CD3D9SharedContext::Instance().m_DepthFormat,
		D3DMULTISAMPLE_NONE,
		0,
		TRUE,
		&m_pDepthStencil,
		NULL)) || !m_pDepthStencil)
	{
		InvalidateSwapChain();
		return false;
	}

	return true;
}

void D3DRender::Term()
{
	d3d_TermTextureStuff(this);
	InvalidateSwapChain();
	CD3D9SharedContext::Instance().ReleaseRenderer(this);
}

void D3DRender::Resize(int width, int height)
{
	if(width <= 0 || height <= 0)
		return;

	m_SurfaceWidth = (DWORD)width;
	m_SurfaceHeight = (DWORD)height;
	if(!GetD3D9Device())
	{
		CRect rect(0, 0, width, height);
		Init(m_DeviceNum, m_RenderMode, &rect);
		return;
	}
	RecreateSwapChain();
}

BOOL D3DRender::ZEnable(BOOL bEnable)
{
	const BOOL prev = m_bZEnabled;
	if(prev != bEnable)
	{
		FlushWorldLines();
		m_bZEnabled = bEnable;
	}

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(pDevice)
	{
		pDevice->SetRenderState(D3DRS_ZENABLE, bEnable ? D3DZB_TRUE : D3DZB_FALSE);
		pDevice->SetRenderState(D3DRS_ZWRITEENABLE, bEnable ? TRUE : FALSE);
	}
	return prev;
}

void D3DRender::SetupCameraProjectionMatrices()
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !m_pView || !m_pViewDef || !m_pViewDef->m_pInfo)
		return;

	D3DMATRIX matWorld, matView, matProj;
	MakeIdentityD3D(matWorld);
	LTMatrixToD3D(m_pView->m_Transform, matView);

	const float halfW = LTMAX(0.5f, m_pViewDef->m_pInfo->m_fProjectHalfWidth);
	const float halfH = LTMAX(0.5f, m_pViewDef->m_pInfo->m_fProjectHalfHeight);

	memset(&matProj, 0, sizeof(matProj));
	if(m_pViewDef->ViewType() == PERSPECTIVE_VIEWTYPE)
	{
		const CPerspectiveViewDef *pPersp = (const CPerspectiveViewDef*)m_pViewDef;
		const double dNear = LTMAX((double)m_pViewDef->m_NearZ, 0.1);
		const double dFar  = LTMAX((double)m_pViewDef->m_FarZ, dNear + 10.0);
		const double q     = dFar / (dFar - dNear);

		matProj._11 = pPersp->GetAspectProjScale() / halfW;
		matProj._22 = pPersp->GetProjScale() / halfH;
		matProj._33 = (float)q;
		matProj._34 = 1.0f;
		matProj._43 = (float)(-q * dNear);
	}
	else
	{
		matProj._11 = m_pViewDef->m_Magnify / halfW;
		matProj._22 = m_pViewDef->m_Magnify / halfH;
		matProj._33 = 0.0f;
		matProj._43 = 0.5f;
		matProj._44 = 1.0f;
	}

	pDevice->SetTransform(D3DTS_WORLD, &matWorld);
	pDevice->SetTransform(D3DTS_VIEW, &matView);
	pDevice->SetTransform(D3DTS_PROJECTION, &matProj);
}

void D3DRender::InitVars()
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	m_bPerspectiveProjection = (m_pViewDef->ViewType() == PERSPECTIVE_VIEWTYPE);
	g_TextureMipScale = 1.0f;

	pDevice->SetRenderState(D3DRS_CLIPPING, TRUE);
	pDevice->SetRenderState(D3DRS_LIGHTING, FALSE);
	pDevice->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
	pDevice->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
	pDevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
	pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
	pDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	pDevice->SetRenderState(D3DRS_FOGENABLE, FALSE);
	pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

	const D3DCAPS9 &caps = GetD3D9Caps();
	for(DWORD s = 0; s < 2; ++s)
	{
		pDevice->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
		pDevice->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);

		if(g_bBilinear)
		{
			const bool bUseAniso = ((caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC) != 0) &&
								   (caps.MaxAnisotropy > 1);
			const DWORD minFilter = bUseAniso ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR;
			const DWORD mipFilter = (caps.TextureFilterCaps & D3DPTFILTERCAPS_MIPFLINEAR)
									? D3DTEXF_LINEAR
									: ((caps.TextureFilterCaps & D3DPTFILTERCAPS_MIPFPOINT) ? D3DTEXF_POINT : D3DTEXF_NONE);
			const DWORD maxAniso = bUseAniso ? LTMIN((DWORD)8, caps.MaxAnisotropy) : (DWORD)1;

			pDevice->SetSamplerState(s, D3DSAMP_MINFILTER, minFilter);
			pDevice->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			pDevice->SetSamplerState(s, D3DSAMP_MIPFILTER, mipFilter);
			pDevice->SetSamplerState(s, D3DSAMP_MAXANISOTROPY, maxAniso);
		}
		else
		{
			pDevice->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_POINT);
			pDevice->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
			pDevice->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		}
	}

	pDevice->SetTexture(0, NULL);
	pDevice->SetTexture(1, NULL);
	d3d_ResetTextureTransforms(this);

	SetupCameraProjectionMatrices();
}

void D3DRender::ApplyBlendTintState(BOOL bTint, DWORD nTintColor)
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	if(!bTint)
	{
		ClearBlendTintState();
		return;
	}

	const DWORD tintStage = g_bDetailStageActive ? 2 : 1;
	const D3DCAPS9 &caps = GetD3D9Caps();
	if((caps.TextureOpCaps & D3DTEXOPCAPS_BLENDFACTORALPHA) && caps.MaxTextureBlendStages > tintStage)
	{
		const DWORD tf = (0x40u << 24) | (nTintColor & 0x00FFFFFFu);
		pDevice->SetRenderState(D3DRS_TEXTUREFACTOR, tf);
		pDevice->SetTexture(tintStage, NULL);
		pDevice->SetTextureStageState(tintStage, D3DTSS_COLOROP, D3DTOP_BLENDFACTORALPHA);
		pDevice->SetTextureStageState(tintStage, D3DTSS_COLORARG1, D3DTA_TFACTOR);
		pDevice->SetTextureStageState(tintStage, D3DTSS_COLORARG2, D3DTA_CURRENT);
		pDevice->SetTextureStageState(tintStage, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
		if(tintStage == 1)
			pDevice->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
	}
}

void D3DRender::ClearBlendTintState()
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	pDevice->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
	pDevice->SetTextureStageState(2, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	if(!g_bDetailStageActive)
	{
		pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	}
}

void D3DRender::DrawWorldLine(const LTVector &p1, const LTVector &p2, DWORD color)
{
	if(m_nLineBatchCount + 2 > m_nLineBatchCapacity)
	{
		const uint32 newCap = m_nLineBatchCapacity ? (m_nLineBatchCapacity * 2) : 2048;
		GPULineVert *pNew = new GPULineVert[newCap];
		if(m_pLineBatch)
		{
			memcpy(pNew, m_pLineBatch, m_nLineBatchCount * sizeof(GPULineVert));
			delete [] m_pLineBatch;
		}
		m_pLineBatch = pNew;
		m_nLineBatchCapacity = newCap;
	}

	const DWORD argb = 0xFF000000u | (color & 0x00FFFFFFu);
	m_pLineBatch[m_nLineBatchCount].x = p1.x;
	m_pLineBatch[m_nLineBatchCount].y = p1.y;
	m_pLineBatch[m_nLineBatchCount].z = p1.z;
	m_pLineBatch[m_nLineBatchCount].color = argb;
	++m_nLineBatchCount;

	m_pLineBatch[m_nLineBatchCount].x = p2.x;
	m_pLineBatch[m_nLineBatchCount].y = p2.y;
	m_pLineBatch[m_nLineBatchCount].z = p2.z;
	m_pLineBatch[m_nLineBatchCount].color = argb;
	++m_nLineBatchCount;
}

void D3DRender::FlushWorldLines()
{
	if(m_nLineBatchCount < 2)
	{
		m_nLineBatchCount = 0;
		return;
	}

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
	{
		m_nLineBatchCount = 0;
		return;
	}

	D3DMATRIX matWorld;
	MakeIdentityD3D(matWorld);
	pDevice->SetTransform(D3DTS_WORLD, &matWorld);
	pDevice->SetTexture(0, NULL);
	d3d_ResetTextureTransforms(this);
	ClearBlendTintState();

	pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);

	const bool bBiasLines = m_bZEnabled && ((GetD3D9Caps().RasterCaps & D3DPRASTERCAPS_DEPTHBIAS) != 0);
	if(bBiasLines)
	{
		const float bias = -0.00001f;
		pDevice->SetRenderState(D3DRS_DEPTHBIAS, *(const DWORD*)&bias);
	}

	pDevice->SetFVF(GPU_LINEVERT_FVF);
	pDevice->DrawPrimitiveUP(D3DPT_LINELIST, m_nLineBatchCount / 2, m_pLineBatch, sizeof(GPULineVert));

	if(bBiasLines)
	{
		const float zero = 0.0f;
		pDevice->SetRenderState(D3DRS_DEPTHBIAS, *(const DWORD*)&zero);
	}

	m_nLineBatchCount = 0;
}

static void DrawPagesSolid(
	D3DRender *pRender,
	const std::vector<ChunkPage> &pages,
	uint32 nShadeMode,
	BOOL bShadePolygons,
	BOOL bTint,
	DWORD nTintColor)
{
	IDirect3DDevice9 *pDevice = pRender->GetD3D9Device();
	if(!pDevice || pages.empty())
		return;

	pRender->ApplyBlendTintState(bTint, nTintColor);

	if(nShadeMode == SM_FLAT)
	{
		pDevice->SetTexture(0, NULL);
		d3d_ResetTextureTransforms(pRender);
		pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
		pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
		pDevice->SetFVF(GPU_LINEVERT_FVF);

		for(size_t p = 0; p < pages.size(); ++p)
		{
			const ChunkPage &pg = pages[p];
			if(!pg.m_pFlatVB || !pg.m_pSolidIB || pg.m_NumSolidTris == 0)
				continue;

			pDevice->SetStreamSource(0, pg.m_pFlatVB, 0, sizeof(GPULineVert));
			pDevice->SetIndices(pg.m_pSolidIB);
			pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, pg.m_NumSolidVerts, 0, pg.m_NumSolidTris);
		}
	}
	else
	{
		pDevice->SetFVF(GPU_WORLDVERT_FVF);

		for(size_t p = 0; p < pages.size(); ++p)
		{
			const ChunkPage &pg = pages[p];
			if(!pg.m_pSolidVB || !pg.m_pSolidIB || pg.m_SolidBatches.empty())
				continue;

			pDevice->SetStreamSource(0, pg.m_pSolidVB, 0, sizeof(GPUWorldVert));
			pDevice->SetIndices(pg.m_pSolidIB);

			for(size_t b = 0; b < pg.m_SolidBatches.size(); ++b)
			{
				const SolidTexBatch &batch = pg.m_SolidBatches[b];
				if(batch.m_NumTris == 0)
					continue;

				if(batch.m_pTextureFile && d3d_SetupPolyTexture(pRender, batch.m_pTextureFile, batch.m_pDetailFile))
				{
					if(bShadePolygons)
					{
						pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
						pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
						pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
					}
					else
					{
						pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
						pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
					}
				}
				else
				{
					pDevice->SetTexture(0, NULL);
					d3d_ResetTextureTransforms(pRender);
					pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
					pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
				}

				pDevice->DrawIndexedPrimitive(
					D3DPT_TRIANGLELIST,
					0,
					0,
					pg.m_NumSolidVerts,
					batch.m_StartIndex,
					batch.m_NumTris);
			}
		}
	}

	pRender->ClearBlendTintState();
	d3d_ResetTextureTransforms(pRender);
	pDevice->SetTexture(0, NULL);
}

static void DrawPagesWireframe(
	D3DRender *pRender,
	const std::vector<ChunkPage> &pages,
	DWORD defaultColor,
	bool bForceOverrideColor)
{
	IDirect3DDevice9 *pDevice = pRender->GetD3D9Device();
	if(!pDevice || pages.empty())
		return;

	pDevice->SetTexture(0, NULL);
	d3d_ResetTextureTransforms(pRender);
	pRender->ClearBlendTintState();
	pDevice->SetFVF(GPU_LINEVERT_FVF);
	pDevice->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFF000000u | (defaultColor & 0x00FFFFFFu));

	for(size_t p = 0; p < pages.size(); ++p)
	{
		const ChunkPage &pg = pages[p];
		if(!pg.m_pWireVB || !pg.m_pWireIB || pg.m_NumWireVerts == 0)
			continue;

		pDevice->SetStreamSource(0, pg.m_pWireVB, 0, sizeof(GPULineVert));
		pDevice->SetIndices(pg.m_pWireIB);

		if(pg.m_DefaultWireLines > 0)
		{
			pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
			pDevice->DrawIndexedPrimitive(D3DPT_LINELIST, 0, 0, pg.m_NumWireVerts, 0, pg.m_DefaultWireLines);
		}

		if(pg.m_CustomWireLines > 0)
		{
			pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, bForceOverrideColor ? D3DTA_TFACTOR : D3DTA_DIFFUSE);
			pDevice->DrawIndexedPrimitive(D3DPT_LINELIST, 0, 0, pg.m_NumWireVerts, pg.m_CustomWireStartIndex, pg.m_CustomWireLines);
		}
	}
}

void D3DRender::DrawSingleBrushGPU(
	CEditBrush *pBrush,
	BOOL bSolid,
	BOOL bWireframe,
	BOOL bTint,
	DWORD nTintColor,
	DWORD nWireColor,
	uint32 nShadeMode,
	const LTMatrix *pWorldMat)
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !pBrush)
		return;

	D3DMATRIX matWorld;
	if(pWorldMat)
		LTMatrixToD3D(*pWorldMat, matWorld);
	else
		MakeIdentityD3D(matWorld);
	pDevice->SetTransform(D3DTS_WORLD, &matWorld);

	if(bSolid && pBrush->m_Polies.GetSize() > 0)
	{
		std::vector<GPUWorldVert> triVerts;
		triVerts.reserve(16);
		pDevice->SetFVF(GPU_WORLDVERT_FVF);

		for(uint32 p = 0; p < pBrush->m_Polies.GetSize(); ++p)
		{
			CEditPoly *pPoly = pBrush->m_Polies[p];
			if(!pPoly || pPoly->NumVerts() < 3)
				continue;

			const CTexturedPlane &tex = pPoly->GetTexture(GetCurrTexture());
			const uint32 nVerts = pPoly->NumVerts();
			triVerts.resize(nVerts);

			DWORD vertColor = 0xFFFFFFFFu;
			bool bUseTexture = false;

			if(nShadeMode == SM_FLAT)
			{
				vertColor = pBrush->IsFlagSet(NODEFLAG_FROZEN) ? (0xFF000000u | nTintColor) : ComputePolyFlatColor(pPoly);
			}
			else if(tex.m_pTextureFile && d3d_SetupPolyTexture(this, tex.m_pTextureFile, tex.m_pDetailTextureFile))
			{
				bUseTexture = true;
				if(bTint)
					vertColor = D3DCOLOR_ARGB(255, 191, 191, 191);
				else if(m_bShadePolygons)
					vertColor = ComputePolyShadeColor(pPoly->Normal());
			}
			else
			{
				vertColor = ComputePolyFlatColor(pPoly);
			}

			if(bUseTexture)
			{
				ApplyBlendTintState(bTint, nTintColor);
				pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
				pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
			}
			else
			{
				ClearBlendTintState();
				pDevice->SetTexture(0, NULL);
				d3d_ResetTextureTransforms(this);
				pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
				pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
			}

			const float oDotP = tex.GetO().Dot(tex.GetP());
			const float oDotQ = tex.GetO().Dot(tex.GetQ());
			for(uint32 v = 0; v < nVerts; ++v)
			{
				const CEditVert &pt = pPoly->Pt(v);
				triVerts[v].x = pt.x;
				triVerts[v].y = pt.y;
				triVerts[v].z = pt.z;
				triVerts[v].color = vertColor;
				triVerts[v].tu = tex.GetP().Dot(pt) - oDotP;
				triVerts[v].tv = tex.GetQ().Dot(pt) - oDotQ;
			}

			pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, nVerts - 2, &triVerts[0], sizeof(GPUWorldVert));
		}

		ClearBlendTintState();
		d3d_ResetTextureTransforms(this);
		pDevice->SetTexture(0, NULL);
	}

	if(bWireframe && pBrush->m_Points.GetSize() >= 2)
	{
		const uint32 nPts = pBrush->m_Points.GetSize();
		std::vector<uint64> edgeKeys;
		for(uint32 p = 0; p < pBrush->m_Polies.GetSize(); ++p)
		{
			CEditPoly *pPoly = pBrush->m_Polies[p];
			if(!pPoly || pPoly->NumVerts() < 2)
				continue;

			const uint32 nv = pPoly->NumVerts();
			uint32 prevIdx = pPoly->m_Indices[nv - 1];
			for(uint32 v = 0; v < nv; ++v)
			{
				const uint32 curIdx = pPoly->m_Indices[v];
				if(prevIdx != curIdx && prevIdx < nPts && curIdx < nPts)
				{
					const uint32 lo = (prevIdx < curIdx) ? prevIdx : curIdx;
					const uint32 hi = (prevIdx < curIdx) ? curIdx : prevIdx;
					edgeKeys.push_back(((uint64)lo << 32) | (uint64)hi);
				}
				prevIdx = curIdx;
			}
		}

		if(!edgeKeys.empty())
		{
			std::sort(edgeKeys.begin(), edgeKeys.end());
			edgeKeys.erase(std::unique(edgeKeys.begin(), edgeKeys.end()), edgeKeys.end());

			if(!pWorldMat)
			{
				for(size_t e = 0; e < edgeKeys.size(); ++e)
				{
					const uint32 i0 = (uint32)(edgeKeys[e] >> 32);
					const uint32 i1 = (uint32)(edgeKeys[e] & 0xFFFFFFFFULL);
					DrawWorldLine(pBrush->m_Points[i0], pBrush->m_Points[i1], nWireColor);
				}
			}
			else
			{
				const DWORD wireARGB = 0xFF000000u | (nWireColor & 0x00FFFFFFu);
				std::vector<GPULineVert> lv(edgeKeys.size() * 2);
				for(size_t e = 0; e < edgeKeys.size(); ++e)
				{
					const LTVector &p0 = pBrush->m_Points[(uint32)(edgeKeys[e] >> 32)];
					const LTVector &p1 = pBrush->m_Points[(uint32)(edgeKeys[e] & 0xFFFFFFFFULL)];
					lv[e * 2].x = p0.x; lv[e * 2].y = p0.y; lv[e * 2].z = p0.z; lv[e * 2].color = wireARGB;
					lv[e * 2 + 1].x = p1.x; lv[e * 2 + 1].y = p1.y; lv[e * 2 + 1].z = p1.z; lv[e * 2 + 1].color = wireARGB;
				}
				pDevice->SetTexture(0, NULL);
				d3d_ResetTextureTransforms(this);
				pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
				pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
				pDevice->SetFVF(GPU_LINEVERT_FVF);
				pDevice->DrawPrimitiveUP(D3DPT_LINELIST, (UINT)edgeKeys.size(), &lv[0], sizeof(GPULineVert));
			}
		}
	}

	if(pWorldMat)
	{
		MakeIdentityD3D(matWorld);
		pDevice->SetTransform(D3DTS_WORLD, &matWorld);
	}
}

void D3DRender::DrawSinglePrefabGPU(CPrefabRef *pPrefabRef, BOOL bSolidPass, BOOL bWirePass)
{
	if(!pPrefabRef || !pPrefabRef->GetPrefabTree())
		return;

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	LTMatrix mTranslate, mRotation;
	mTranslate.Identity();
	mTranslate.SetTranslation(pPrefabRef->GetPos());
	mRotation.Identity();
	gr_SetupMatrixEuler(pPrefabRef->GetOr(), mRotation.m);

	CNodeStackInfo info;
	info.m_Transform = mTranslate * mRotation;
	info.m_bFrozen = pPrefabRef->IsFlagSet(NODEFLAG_FROZEN);
	info.m_bSelected = pPrefabRef->IsFlagSet(NODEFLAG_SELECTED);
	info.m_bForceShowModels = pPrefabRef->IsFlagSet(NODEFLAG_SHOWMODEL);

	const COptionsPrefabs *pDrawOptions = GetApp()->GetOptions().GetPrefabsOptions();
	const COptionsPrefabs::EViewMode eDrawContents = pDrawOptions->GetContentsView();

	const LTVector vDims = pPrefabRef->GetPrefabDims();
	const LTVector vCenter = pPrefabRef->GetPos() + mRotation * pPrefabRef->GetPrefabCenter();

	if(!info.m_bSelected || (eDrawContents != COptionsPrefabs::VIEWPREFAB_CONTENTS))
	{
		LTVector vCamCenter;
		m_pView->m_Transform.Apply4x4(vCenter, vCamCenter);
		if(!m_pView->SphereInsideFrustum(vCamCenter, vDims.Mag()))
			return;
	}

	const uint32 nShadeMode = m_pView->GetShadeMode();
	const int nVertexRule = m_pDisplayOptions->GetVertexDrawRule();
	const bool bDrawGlobalWire = m_pView->IsParallelViewType() ||
								 info.m_bFrozen || info.m_bSelected ||
								 (nShadeMode == SM_WIREFRAME) ||
								 m_pView->IsShowWireframe() ||
								 (nVertexRule == COptionsDisplay::kVertexDrawAll);

	if(eDrawContents == COptionsPrefabs::VIEWPREFAB_CONTENTS)
	{
		PrefabGPUCacheEntry *pCache = CD3D9SharedContext::Instance().m_WorldCache.GetOrBuildPrefabCache(
			pDevice,
			(CWorldNode*)pPrefabRef->GetPrefabTree(),
			bSolidPass && (nShadeMode == SM_FLAT));

		if(pCache)
		{
			D3DMATRIX matWorld;
			LTMatrixToD3D(info.m_Transform, matWorld);
			pDevice->SetTransform(D3DTS_WORLD, &matWorld);

			if(bSolidPass && m_pView->IsPerspectiveViewType() &&
			   (nShadeMode == SM_TEXTURED || nShadeMode == SM_FLAT))
			{
				BOOL bTint = TRUE;
				DWORD nTintColor = 0;
				if(info.m_bSelected && m_pDisplayOptions->IsTintSelected())
					nTintColor = GetDisplayColorD3D(COptionsDisplay::kColorSelectedBrush);
				else if(info.m_bFrozen && m_pDisplayOptions->IsTintFrozen())
					nTintColor = GetDisplayColorD3D(COptionsDisplay::kColorFrozenBrush);
				else
					bTint = FALSE;

				DrawPagesSolid(this, pCache->m_Pages, nShadeMode, m_bShadePolygons, bTint, nTintColor);
			}

			if(bWirePass && bDrawGlobalWire)
			{
				DWORD wireColor = GetDisplayColorD3D(COptionsDisplay::kColorBrushDrawLines);
				bool bOverride = false;
				if(info.m_bSelected)
				{
					wireColor = GetDisplayColorD3D(COptionsDisplay::kColorSelectedBrush);
					bOverride = true;
				}
				else if(info.m_bFrozen)
				{
					wireColor = GetDisplayColorD3D(COptionsDisplay::kColorFrozenBrush);
					bOverride = true;
				}
				DrawPagesWireframe(this, pCache->m_Pages, wireColor, bOverride);
			}

			MakeIdentityD3D(matWorld);
			pDevice->SetTransform(D3DTS_WORLD, &matWorld);

			// Draw objects inside the prefab (brushes are already drawn via GPU above)
			if(m_pView->IsShowObjects())
			{
				for(size_t i = 0; i < pCache->m_Objects.size(); ++i)
					DrawObject(pCache->m_Objects[i], &info);
			}
		}
	}

	if((m_pView->IsPerspectiveViewType() && bSolidPass && eDrawContents == COptionsPrefabs::VIEWPREFAB_BOX) ||
	   (!m_pView->IsPerspectiveViewType() && bWirePass && eDrawContents == COptionsPrefabs::VIEWPREFAB_BOX) ||
	   (bWirePass && eDrawContents != COptionsPrefabs::VIEWPREFAB_BOX && pDrawOptions->IsShowOutline()))
	{
		LTVector vRight, vUp, vForward;
		info.m_Transform.GetBasisVectors(&vRight, &vUp, &vForward);
		const DWORD nDimsColor = info.m_bSelected
			? GetDisplayColorD3D(COptionsDisplay::kColorObjectDims)
			: GetDisplayColorD3D(COptionsDisplay::kColorObject);

		if(eDrawContents == COptionsPrefabs::VIEWPREFAB_BOX)
		{
			if((m_pView->IsPerspectiveViewType() && bSolidPass) || (!m_pView->IsPerspectiveViewType() && bWirePass))
				DrawRotatedBox((CVector*)&vCenter, (CVector*)&vDims, vRight, vUp, vForward, TRUE, nDimsColor);
		}
		else if(pDrawOptions->IsShowOutline() && bWirePass)
		{
			DrawRotatedBox((CVector*)&vCenter, (CVector*)&vDims, vRight, vUp, vForward, FALSE, nDimsColor);
		}
	}

	if(bWirePass && pDrawOptions->IsShowOrientation())
	{
		LTVector vRight, vUp, vForward;
		info.m_Transform.GetBasisVectors(&vRight, &vUp, &vForward);
		TransformAndDrawLine(vCenter, vCenter + (vRight * (5 + vDims.x)), GetDisplayColorD3D(COptionsDisplay::kColorObjectOrientationX));
		TransformAndDrawLine(vCenter, vCenter + (vUp * (5 + vDims.y)), GetDisplayColorD3D(COptionsDisplay::kColorObjectOrientationY));
		TransformAndDrawLine(vCenter, vCenter + (vForward * (5 + vDims.z)), GetDisplayColorD3D(COptionsDisplay::kColorObjectOrientationZ));
	}
}

void D3DRender::RenderGPUScene()
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	CEditRegion *pRegion = m_pView ? m_pView->GetRegion() : NULL;
	if(!pDevice || !pRegion)
		return;

	const bool bHideFrozen = (m_pDisplayOptions->IsHideFrozenNodes() != FALSE);
	CD3D9WorldCache &cache = CD3D9SharedContext::Instance().m_WorldCache;
	cache.Sync(pDevice, pRegion, bHideFrozen);

	const uint32 nShadeMode = m_pView->GetShadeMode();
	const int nVertexRule = m_pDisplayOptions->GetVertexDrawRule();
	const bool bPerspective = (m_pView->IsPerspectiveViewType() != FALSE);
	const bool bZBufferLines = (m_pDisplayOptions->IsZBufferLines() != FALSE);
	const bool bShowWireAll = !bPerspective ||
							  (nShadeMode == SM_WIREFRAME) ||
							  (m_pView->IsShowWireframe() != FALSE) ||
							  (nVertexRule == COptionsDisplay::kVertexDrawAll);

	const D3DCAPS9 &caps = GetD3D9Caps();
	const bool bHasDepthBias = (caps.RasterCaps & D3DPRASTERCAPS_DEPTHBIAS) != 0;

	// Collect frustum-visible static chunks once for this viewport
	std::vector<WorldChunk*> visibleChunks;
	visibleChunks.reserve(cache.m_Chunks.size());
	for(auto it = cache.m_Chunks.begin(); it != cache.m_Chunks.end(); ++it)
	{
		WorldChunk &chunk = it->second;
		if(!chunk.m_bHasBounds || chunk.m_Pages.empty())
			continue;

		if(IsAABBInsideFrustum(chunk.m_vMin, chunk.m_vMax, m_pView->m_Transform, m_pView->m_ClipPlanes, m_pView->m_nClipPlanesToUse))
			visibleChunks.push_back(&chunk);
	}

	auto renderStaticSolid = [&]()
	{
		if(!bPerspective || (nShadeMode != SM_TEXTURED && nShadeMode != SM_FLAT))
			return;

		D3DMATRIX matWorld;
		MakeIdentityD3D(matWorld);
		pDevice->SetTransform(D3DTS_WORLD, &matWorld);

		for(size_t c = 0; c < visibleChunks.size(); ++c)
		{
			WorldChunk *pChunk = visibleChunks[c];
			if(nShadeMode == SM_FLAT)
				EnsureFlatVBForChunk(pDevice, *pChunk);

			DrawPagesSolid(this, pChunk->m_Pages, nShadeMode, m_bShadePolygons, FALSE, 0);
		}
	};

	auto renderStaticWire = [&]()
	{
		if(!bShowWireAll)
			return;

		D3DMATRIX matWorld;
		MakeIdentityD3D(matWorld);
		pDevice->SetTransform(D3DTS_WORLD, &matWorld);

		if(m_bZEnabled && bHasDepthBias)
		{
			const float bias = -0.00001f;
			pDevice->SetRenderState(D3DRS_DEPTHBIAS, *(const DWORD*)&bias);
		}

		const DWORD wireColor = GetDisplayColorD3D(COptionsDisplay::kColorBrushDrawLines);
		for(size_t c = 0; c < visibleChunks.size(); ++c)
		{
			DrawPagesWireframe(this, visibleChunks[c]->m_Pages, wireColor, false);
		}

		if(m_bZEnabled && bHasDepthBias)
		{
			const float zero = 0.0f;
			pDevice->SetRenderState(D3DRS_DEPTHBIAS, *(const DWORD*)&zero);
		}
	};

	auto renderDynamicBrushes = [&](bool bSolidPass, bool bWirePass, bool bSelectedOnlyWire)
	{
		for(size_t i = 0; i < cache.m_DynamicBrushes.size(); ++i)
		{
			CEditBrush *pBrush = cache.m_DynamicBrushes[i];
			const bool bSelected = pBrush->IsFlagSet(NODEFLAG_SELECTED) != FALSE;
			const bool bFrozen = pBrush->IsFlagSet(NODEFLAG_FROZEN) != FALSE;

			if(bSelectedOnlyWire && !bSelected)
				continue;
			if(!bPerspective && !bSelectedOnlyWire && bSelected)
				continue;

			LTVector vCamCenter;
			m_pView->m_Transform.Apply4x4(pBrush->m_BoundingSphere.GetPos(), vCamCenter);
			if(!m_pView->SphereInsideFrustum(vCamCenter, pBrush->m_BoundingSphere.GetRadius()))
			{
				pBrush->SetVisible(FALSE);
				continue;
			}
			pBrush->SetVisible(TRUE);

			BOOL bTint = TRUE;
			DWORD nTintColor = 0;
			if(bSelected && m_pDisplayOptions->IsTintSelected())
				nTintColor = GetDisplayColorD3D(COptionsDisplay::kColorSelectedBrush);
			else if(bFrozen && m_pDisplayOptions->IsTintFrozen())
				nTintColor = GetDisplayColorD3D(COptionsDisplay::kColorFrozenBrush);
			else
				bTint = FALSE;

			DWORD nWireColor;
			if(pBrush->r == 255 && pBrush->g == 255 && pBrush->b == 255)
			{
				nWireColor = bSelected
					? GetDisplayColorD3D(COptionsDisplay::kColorSelectedBrush)
					: (bFrozen ? GetDisplayColorD3D(COptionsDisplay::kColorFrozenBrush)
							   : GetDisplayColorD3D(COptionsDisplay::kColorBrushDrawLines));
			}
			else
			{
				nWireColor = D3DRGB_255(pBrush->r, pBrush->g, pBrush->b);
			}

			const bool bDrawSolidHere = bSolidPass && bPerspective && (nShadeMode == SM_TEXTURED || nShadeMode == SM_FLAT);
			const bool bDrawWireHere = bWirePass && (!bPerspective || bFrozen || bSelected || bShowWireAll);

			DrawSingleBrushGPU(pBrush, bDrawSolidHere, bDrawWireHere, bTint, nTintColor, nWireColor, nShadeMode);

			if(bWirePass && m_pView->IsShowNormals())
				DrawBrushNormals(pBrush, NULL);
		}
	};

	auto renderPrefabs = [&](bool bSolidPass, bool bWirePass)
	{
		for(size_t i = 0; i < cache.m_WorldPrefabs.size(); ++i)
			DrawSinglePrefabGPU(cache.m_WorldPrefabs[i], bSolidPass, bWirePass);
	};

	auto renderObjects = [&](bool bNoExtra, bool bNoBase)
	{
		if(!m_pView->IsShowObjects())
			return;

		const DWORD prevFlags = m_nRenderFlags;
		m_nRenderFlags = (bNoExtra ? RENDERFLAG_OBJECTNOEXTRA : 0) | (bNoBase ? RENDERFLAG_OBJECTNOBASE : 0);
		for(size_t i = 0; i < cache.m_WorldObjects.size(); ++i)
			DrawObject(cache.m_WorldObjects[i], NULL);
		m_nRenderFlags = prevFlags;
	};

	if(bPerspective)
	{
		if(bZBufferLines)
		{
			FlushWorldLines();
			ZEnable(TRUE);
			m_nRenderFlags = 0;

			renderStaticSolid();
			renderStaticWire();
			renderDynamicBrushes(true, true, false);
			renderPrefabs(true, true);
			renderObjects(false, false);

			if((m_pView->GetEditMode() == BRUSH_EDITMODE || m_pView->GetEditMode() == OBJECT_EDITMODE) &&
			   (pRegion->m_Selections > 0))
			{
				DrawSelectedBrushBox();
			}

			DrawDecals();
		}
		else
		{
			// Pass 1: Solid geometry with Z-buffer ON
			FlushWorldLines();
			ZEnable(TRUE);
			renderStaticSolid();
			renderDynamicBrushes(true, false, false);
			renderPrefabs(true, false);
			renderObjects(true, false);
			DrawDecals();

			// Pass 2: Selection box and wireframes with Z-buffer OFF
			if((m_pView->GetEditMode() == BRUSH_EDITMODE || m_pView->GetEditMode() == OBJECT_EDITMODE) &&
			   (pRegion->m_Selections > 0))
			{
				DrawSelectedBrushBox();
			}

			FlushWorldLines();
			ZEnable(FALSE);
			renderStaticWire();
			renderDynamicBrushes(false, true, false);
			renderPrefabs(false, true);
			renderObjects(false, true);
		}
	}
	else
	{
		// 2D Orthographic view: Z-buffer stays OFF
		FlushWorldLines();
		ZEnable(FALSE);

		renderStaticWire();
		renderDynamicBrushes(false, true, false);
		renderPrefabs(false, true);
		renderObjects(true, false);

		if((m_pView->GetEditMode() == BRUSH_EDITMODE || m_pView->GetEditMode() == OBJECT_EDITMODE) &&
		   (pRegion->m_Selections > 0))
		{
			DrawSelectedBrushBox();
		}

		// Selected brushes and object extras drawn on top
		renderDynamicBrushes(false, true, true);
		renderObjects(false, true);
	}

	// Ensure Brush normals on unselected brushes still draw if "Show Normals" is toggled on
	if(m_pView->IsShowNormals())
	{
		for(size_t c = 0; c < visibleChunks.size(); ++c)
		{
			const std::vector<CEditBrush*> &brushes = visibleChunks[c]->m_Brushes;
			for(size_t b = 0; b < brushes.size(); ++b)
				DrawBrushNormals(brushes[b], NULL);
		}
	}

	FlushWorldLines();
}


// ------------------------------------------------------------------------ //
// Camera-Space Dynamic Polys & Screen Overlays
// ------------------------------------------------------------------------ //

void D3DRender::DrawFlatPoly2(TLVertex *pPoints, DWORD nPoints, CVector *pNormal, COLORREF color)
{
	if(!pPoints || nPoints < 3)
		return;

	if(pNormal && pNormal->Dot(pPoints[0].m_Vec) >= 0.0f)
		return;

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	FlushWorldLines();

	std::vector<GPULineVert> verts(nPoints);
	const DWORD argb = 0xFF000000u | (color & 0x00FFFFFFu);
	for(DWORD i = 0; i < nPoints; ++i)
	{
		verts[i].x = pPoints[i].m_Vec.x;
		verts[i].y = pPoints[i].m_Vec.y;
		verts[i].z = pPoints[i].m_Vec.z;
		verts[i].color = argb;
	}

	// pPoints is in camera space, so use Identity view & world and let GPU clip/project
	D3DMATRIX matIdent, matView;
	MakeIdentityD3D(matIdent);
	LTMatrixToD3D(m_pView->m_Transform, matView);

	pDevice->SetTransform(D3DTS_WORLD, &matIdent);
	pDevice->SetTransform(D3DTS_VIEW, &matIdent);
	pDevice->SetTexture(0, NULL);
	d3d_ResetTextureTransforms(this);
	ClearBlendTintState();
	pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	pDevice->SetFVF(GPU_LINEVERT_FVF);
	pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, nPoints - 2, &verts[0], sizeof(GPULineVert));

	pDevice->SetTransform(D3DTS_VIEW, &matView);
}

void D3DRender::DrawTexturedPoly(CEditPoly *pPoly)
{
	InternalDrawTexturedPoly(pPoly, FALSE, 0);
}

void D3DRender::DrawTintedTexturedPoly(CEditPoly *pPoly, DWORD nTintColor)
{
	InternalDrawTexturedPoly(pPoly, TRUE, nTintColor);
}

void D3DRender::InternalDrawTexturedPoly(CEditPoly *pPoly, BOOL bTint, DWORD nTintColor)
{
	if(!pPoly || pPoly->NumVerts() < 3 || !pPoly->m_pBrush)
		return;

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	FlushWorldLines();

	const CTexturedPlane &tex = pPoly->GetTexture(GetCurrTexture());
	const uint32 nVerts = pPoly->NumVerts();
	std::vector<GPUWorldVert> verts(nVerts);

	DWORD vertColor = 0xFFFFFFFFu;
	bool bUseTexture = false;
	if(tex.m_pTextureFile && d3d_SetupPolyTexture(this, tex.m_pTextureFile, tex.m_pDetailTextureFile))
	{
		bUseTexture = true;
		if(bTint)
			vertColor = D3DCOLOR_ARGB(255, 191, 191, 191);
		else if(m_bShadePolygons)
			vertColor = ComputePolyShadeColor(pPoly->Normal());
	}
	else
	{
		vertColor = ComputePolyFlatColor(pPoly);
	}

	D3DMATRIX matWorld;
	MakeIdentityD3D(matWorld);
	pDevice->SetTransform(D3DTS_WORLD, &matWorld);

	if(bUseTexture)
	{
		ApplyBlendTintState(bTint, nTintColor);
		pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
		pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
	}
	else
	{
		ClearBlendTintState();
		pDevice->SetTexture(0, NULL);
		d3d_ResetTextureTransforms(this);
		pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
		pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	}

	const float oDotP = tex.GetO().Dot(tex.GetP());
	const float oDotQ = tex.GetO().Dot(tex.GetQ());
	for(uint32 i = 0; i < nVerts; ++i)
	{
		const CEditVert &pt = pPoly->Pt(i);
		verts[i].x = pt.x;
		verts[i].y = pt.y;
		verts[i].z = pt.z;
		verts[i].color = vertColor;
		verts[i].tu = tex.GetP().Dot(pt) - oDotP;
		verts[i].tv = tex.GetQ().Dot(pt) - oDotQ;
	}

	pDevice->SetFVF(GPU_WORLDVERT_FVF);
	pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, nVerts - 2, &verts[0], sizeof(GPUWorldVert));

	ClearBlendTintState();
	d3d_ResetTextureTransforms(this);
	pDevice->SetTexture(0, NULL);
}

void D3DRender::DrawTexturedPoly(
	TLVertex* pVerts, uint32 nNumVerts,
	BOOL bTint, DWORD nTintColor, DFileIdent_t *pTextureFile,
	DFileIdent_t *pDetailFile, DWORD nFlatShade, uint32 nClipMask)
{
	(void)nClipMask;
	if(!pVerts || nNumVerts < 3)
		return;

	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	FlushWorldLines();

	if(!d3d_SetupPolyTexture(this, pTextureFile, pDetailFile))
	{
		LTVector vNormal = (pVerts[2].m_Vec - pVerts[0].m_Vec).Cross(pVerts[1].m_Vec - pVerts[0].m_Vec);
		vNormal.Norm();
		DrawFlatPoly2(pVerts, nNumVerts, &vNormal, nFlatShade);
		d3d_UnsetDetailTexture(this);
		return;
	}

	std::vector<GPUWorldVert> verts(nNumVerts);
	for(uint32 i = 0; i < nNumVerts; ++i)
	{
		verts[i].x = pVerts[i].m_Vec.x;
		verts[i].y = pVerts[i].m_Vec.y;
		verts[i].z = pVerts[i].m_Vec.z;
		verts[i].color = 0xFF000000u | (pVerts[i].color & 0x00FFFFFFu);
		verts[i].tu = pVerts[i].tu;
		verts[i].tv = pVerts[i].tv;
	}

	// pVerts passed to this overload are already in camera space (decals & class icons)
	D3DMATRIX matIdent, matView;
	MakeIdentityD3D(matIdent);
	LTMatrixToD3D(m_pView->m_Transform, matView);

	pDevice->SetTransform(D3DTS_WORLD, &matIdent);
	pDevice->SetTransform(D3DTS_VIEW, &matIdent);

	ApplyBlendTintState(bTint, nTintColor);
	pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);

	pDevice->SetFVF(GPU_WORLDVERT_FVF);
	pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, nNumVerts - 2, &verts[0], sizeof(GPUWorldVert));

	ClearBlendTintState();
	d3d_ResetTextureTransforms(this);
	pDevice->SetTexture(0, NULL);
	pDevice->SetTransform(D3DTS_VIEW, &matView);
}

void D3DRender::DrawModel(CBaseEditObj* pObject, uint32 nMode, CMeshShapeList* pShapeList, LTMatrix& mObjTrans)
{
	(void)pObject;
	ASSERT(pShapeList);
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !pShapeList)
		return;

	FlushWorldLines();

	const bool bWireframe = (nMode == COptionsModels::VIEWMODEL_WIREFRAME);

	D3DMATRIX matWorld;
	LTMatrixToD3D(mObjTrans, matWorld);
	pDevice->SetTransform(D3DTS_WORLD, &matWorld);
	d3d_ResetTextureTransforms(this);
	ClearBlendTintState();

	pDevice->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE);
	pDevice->SetRenderState(D3DRS_FILLMODE, bWireframe ? D3DFILL_WIREFRAME : D3DFILL_SOLID);

	if(!bWireframe)
	{
		// Match DEdit's InitLighting(LTVector(2, 3, 4), 0.1f) model shading on GPU
		D3DLIGHT9 light;
		memset(&light, 0, sizeof(light));
		light.Type = D3DLIGHT_DIRECTIONAL;
		LTVector vLightDir = m_pView->m_vWorldSpaceLight;
		vLightDir.Norm();
		light.Direction.x = -vLightDir.x;
		light.Direction.y = -vLightDir.y;
		light.Direction.z = -vLightDir.z;
		light.Diffuse.r = light.Diffuse.g = light.Diffuse.b = 0.45f; light.Diffuse.a = 1.0f;
		light.Ambient.r = light.Ambient.g = light.Ambient.b = 0.55f; light.Ambient.a = 1.0f;

		D3DMATERIAL9 mat;
		memset(&mat, 0, sizeof(mat));
		mat.Diffuse.r = mat.Diffuse.g = mat.Diffuse.b = mat.Diffuse.a = 1.0f;
		mat.Ambient.r = mat.Ambient.g = mat.Ambient.b = mat.Ambient.a = 1.0f;

		pDevice->SetLight(0, &light);
		pDevice->LightEnable(0, TRUE);
		pDevice->SetMaterial(&mat);
		pDevice->SetRenderState(D3DRS_LIGHTING, TRUE);
	}
	else
	{
		pDevice->SetRenderState(D3DRS_LIGHTING, FALSE);
		pDevice->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFFFFFFFFu);
	}

	pDevice->SetFVF(GPU_MODELVERT_FVF);

	for(uint32 nCurrShape = 0; nCurrShape < pShapeList->GetNumShapes(); ++nCurrShape)
	{
		CMeshShape *pShape = pShapeList->GetShape(nCurrShape);
		if(!pShape)
			continue;

		ModelGPUCacheEntry *pCache = CD3D9SharedContext::Instance().GetOrBuildModelCache(pShape);
		if(!pCache || !pCache->m_pVB || !pCache->m_pIB)
			continue;

		bool bHasTex = false;
		if(nMode == COptionsModels::VIEWMODEL_TEXTURED && pShape->m_pTextureFile)
		{
			if(d3d_SetupPolyTexture(this, pShape->m_pTextureFile, NULL))
			{
				bHasTex = true;
				// Models use normalized [0, 1] UVs directly
				pDevice->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
				pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
				pDevice->SetTexture(1, NULL);
			}
		}

		if(!bHasTex)
		{
			pDevice->SetTexture(0, NULL);
			pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, bWireframe ? D3DTA_TFACTOR : D3DTA_DIFFUSE);
		}
		else
		{
			pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
			pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
			pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
		}

		pDevice->SetStreamSource(0, pCache->m_pVB, 0, sizeof(GPUModelVert));
		pDevice->SetIndices(pCache->m_pIB);
		pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, pCache->m_nNumVerts, 0, pCache->m_nNumTris);
	}

	pDevice->SetRenderState(D3DRS_LIGHTING, FALSE);
	pDevice->SetRenderState(D3DRS_NORMALIZENORMALS, FALSE);
	pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
	pDevice->SetTexture(0, NULL);

	MakeIdentityD3D(matWorld);
	pDevice->SetTransform(D3DTS_WORLD, &matWorld);
}

void D3DRender::DrawLine(TLVertex *pVerts)
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !pVerts)
		return;

	FlushWorldLines();

	const BOOL bOldZ = m_bZEnabled;
	if(!m_pDisplayOptions->IsZBufferLines())
		ZEnable(FALSE);

	GPUScreenVert line[2];
	for(int i = 0; i < 2; ++i)
	{
		line[i].sx = pVerts[i].m_Vec.x;
		line[i].sy = pVerts[i].m_Vec.y;
		line[i].sz = pVerts[i].m_Vec.z;
		line[i].rhw = pVerts[i].rhw;
		line[i].color = 0xFF000000u | (pVerts[i].color & 0x00FFFFFFu);
	}

	pDevice->SetTexture(0, NULL);
	d3d_ResetTextureTransforms(this);
	ClearBlendTintState();
	pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	pDevice->SetFVF(GPU_SCREENVERT_FVF);
	pDevice->DrawPrimitiveUP(D3DPT_LINELIST, 1, line, sizeof(GPUScreenVert));

	if(!m_pDisplayOptions->IsZBufferLines())
		ZEnable(bOldZ);
}

void D3DRender::DrawVert(CVector &pos, DWORD borderColor, DWORD fillColor, int nSize)
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice)
		return;

	FlushWorldLines();

	float oneOverZ = 1.0f;
	float vertSize = (float)nSize;
	float fSZ = 0.0f;
	bool bDrawOutline = true;

	if(m_bPerspectiveProjection)
	{
		const float z = pos.z;
		if(z > m_pViewDef->m_FarZ || z < m_pViewDef->m_NearZ)
			return;

		oneOverZ = 1.0f / z;
		vertSize = (1.0f - (z / m_pViewDef->m_FarZ)) * (float)nSize;
		bDrawOutline = vertSize > VERT_SIZE_BORDER_CUTOFF;
		fSZ = g_A - g_B * oneOverZ;
		if(fSZ < 0.0f) fSZ = 0.0f;
		else if(fSZ > 1.0f) fSZ = 1.0f;
	}

	const float xMax = (float)m_SurfaceWidth - 1.0f;
	const float yMax = (float)m_SurfaceHeight - 1.0f;
	const DWORD fillARGB = 0xFF000000u | (fillColor & 0x00FFFFFFu);
	const DWORD borderARGB = 0xFF000000u | (borderColor & 0x00FFFFFFu);

	GPUScreenVert verts[5];
	verts[0].sx = pos.x - vertSize; verts[0].sy = pos.y - vertSize;
	verts[1].sx = pos.x + vertSize; verts[1].sy = pos.y - vertSize;
	verts[2].sx = pos.x + vertSize; verts[2].sy = pos.y + vertSize;
	verts[3].sx = pos.x - vertSize; verts[3].sy = pos.y + vertSize;

	for(int i = 0; i < 4; ++i)
	{
		if(verts[i].sx < 0.0f || verts[i].sx > xMax || verts[i].sy < 0.0f || verts[i].sy > yMax)
			return;
		verts[i].sz = fSZ;
		verts[i].rhw = oneOverZ;
		verts[i].color = fillARGB;
	}

	const BOOL bOldZ = m_bZEnabled;
	if(!m_pDisplayOptions->IsZBufferLines())
		ZEnable(FALSE);

	pDevice->SetTexture(0, NULL);
	d3d_ResetTextureTransforms(this);
	ClearBlendTintState();
	pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	pDevice->SetFVF(GPU_SCREENVERT_FVF);

	pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, verts, sizeof(GPUScreenVert));

	if(bDrawOutline)
	{
		for(int i = 0; i < 4; ++i)
			verts[i].color = borderARGB;
		verts[4] = verts[0];
		pDevice->DrawPrimitiveUP(D3DPT_LINESTRIP, 4, verts, sizeof(GPUScreenVert));
	}

	if(!m_pDisplayOptions->IsZBufferLines())
		ZEnable(bOldZ);
}

void D3DRender::DrawTagRectPoly()
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !m_pView)
		return;

	CRect tagRect = m_pView->m_TagDrawRect;
	tagRect.NormalizeRect();

	CRect clientRect;
	m_pView->GetClientRect(&clientRect);
	tagRect.left = MAX(tagRect.left, 0);
	tagRect.top = MAX(tagRect.top, 0);
	tagRect.right = MIN(tagRect.right, clientRect.right);
	tagRect.bottom = MIN(tagRect.bottom, clientRect.bottom);

	if(tagRect.IsRectEmpty())
		return;

	FlushWorldLines();

	GPUScreenVert verts[4];
	verts[0].sx = (float)tagRect.left;  verts[0].sy = (float)tagRect.top;
	verts[1].sx = (float)tagRect.right; verts[1].sy = (float)tagRect.top;
	verts[2].sx = (float)tagRect.right; verts[2].sy = (float)tagRect.bottom;
	verts[3].sx = (float)tagRect.left;  verts[3].sy = (float)tagRect.bottom;
	for(int i = 0; i < 4; ++i)
	{
		verts[i].sz = 0.0f;
		verts[i].rhw = 1.0f;
		verts[i].color = 0xFFFFFFFFu;
	}

	DWORD oldAlpha = FALSE, oldSrc = D3DBLEND_ONE, oldDest = D3DBLEND_ZERO;
	DWORD oldZEnable = D3DZB_TRUE, oldZWrite = TRUE;
	pDevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldAlpha);
	pDevice->GetRenderState(D3DRS_SRCBLEND, &oldSrc);
	pDevice->GetRenderState(D3DRS_DESTBLEND, &oldDest);
	pDevice->GetRenderState(D3DRS_ZENABLE, &oldZEnable);
	pDevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWrite);

	pDevice->SetTexture(0, NULL);
	d3d_ResetTextureTransforms(this);
	ClearBlendTintState();
	pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_INVDESTCOLOR);
	pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ZERO);
	pDevice->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
	pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);

	pDevice->SetFVF(GPU_SCREENVERT_FVF);
	pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, verts, sizeof(GPUScreenVert));

	pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, oldAlpha);
	pDevice->SetRenderState(D3DRS_SRCBLEND, oldSrc);
	pDevice->SetRenderState(D3DRS_DESTBLEND, oldDest);
	pDevice->SetRenderState(D3DRS_ZENABLE, oldZEnable);
	pDevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWrite);
}

void D3DRender::Draw()
{
	IDirect3DDevice9 *pDevice = GetD3D9Device();
	if(!pDevice || !m_pSwapChain || !m_pBackBuffer || !m_pDepthStencil || !m_pView)
		return;

	if(!CD3D9SharedContext::Instance().EnsureDeviceReady())
		return;

	if(!DrawBase::InitFrame())
		return;

	ASSERT(m_pDisplayOptions);
	m_bShadePolygons = (m_pDisplayOptions->IsShadePolygons() != FALSE);
	m_nLineBatchCount = 0;

	pDevice->SetRenderTarget(0, m_pBackBuffer);
	pDevice->SetDepthStencilSurface(m_pDepthStencil);

	D3DVIEWPORT9 vp;
	vp.X = 0;
	vp.Y = 0;
	vp.Width = m_SurfaceWidth;
	vp.Height = m_SurfaceHeight;
	vp.MinZ = 0.0f;
	vp.MaxZ = 1.0f;
	pDevice->SetViewport(&vp);

	if(FAILED(pDevice->BeginScene()))
		return;

	const DWORD dwColor = 0xFF000000u | (GetDisplayColorD3D(COptionsDisplay::kColorBackground) & 0x00FFFFFFu);
	pDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, dwColor, 1.0f, 0);

	InitVars();
	DrawBase::Draw();
	DrawTagRectPoly();

	pDevice->EndScene();

	CRect srcRect(0, 0, (int)m_SurfaceWidth, (int)m_SurfaceHeight);
	CRect destRect;
	m_pView->GetRenderRect(&destRect, TRUE);

	if(!destRect.IsRectEmpty())
	{
		const int iWidthDiff = srcRect.Width() - destRect.Width();
		const int iHeightDiff = srcRect.Height() - destRect.Height();
		if(iWidthDiff >= 0 && iHeightDiff >= 0)
		{
			srcRect.DeflateRect(iWidthDiff / 2, iHeightDiff / 2, iWidthDiff - iWidthDiff / 2, iHeightDiff - iHeightDiff / 2);
			m_pSwapChain->Present(&srcRect, &destRect, NULL, NULL, 0);
		}
		else
		{
			m_pSwapChain->Present(NULL, NULL, NULL, NULL, 0);
		}
	}
}


// ------------------------------------------------------------------------ //
// Interface functions.
// ------------------------------------------------------------------------ //

void d3d_ReleaseMeshShapeCache(void *pMeshShape)
{
	CD3D9SharedContext::Instance().ReleaseModelCache((CMeshShape*)pMeshShape);
}

DrawMgr* dm_CreateDirect3dDrawMgr(CRegionView *pView, int *deviceNum, int *renderMode)
{
	D3DRender *pRet = new D3DRender(pView);

	CRect rect;
	pView->GetClientRect(&rect);

	int testDeviceNum = *deviceNum;
	int testRenderMode = *renderMode;

	if(pRet->Init(testDeviceNum, testRenderMode, &rect))
	{
		*deviceNum = testDeviceNum;
		*renderMode = testRenderMode;
		return pRet;
	}

	if(pRet->Init(0, RM_HARDWARE, &rect))
	{
		*deviceNum = 0;
		*renderMode = RM_HARDWARE;
		return pRet;
	}

	delete pRet;
	return NULL;
}

int dm_GetDirectDrawDeviceNames(char **pFillIn, int nMaxNames)
{
	IDirect3D9 *pD3D9 = CD3D9SharedContext::Instance().GetD3D9Object();
	if(!pD3D9 || !pFillIn || nMaxNames <= 0)
		return 0;

	const UINT nAdapters = pD3D9->GetAdapterCount();
	int count = 0;
	for(UINT i = 0; i < nAdapters && count < nMaxNames; ++i)
	{
		D3DADAPTER_IDENTIFIER9 ident;
		memset(&ident, 0, sizeof(ident));
		if(SUCCEEDED(pD3D9->GetAdapterIdentifier(i, 0, &ident)))
		{
			pFillIn[count] = new char[strlen(ident.Description) + 1];
			strcpy(pFillIn[count], ident.Description);
			++count;
		}
	}
	return count;
}
