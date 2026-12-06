//
//   (c) 1998-1999 Monolith Productions, Inc.  All Rights Reserved
//
// ---------------------------------------------------------------
//
//------------------------------------------------------------------
//
//	FILE	  : LightMapMaker.cpp
//
//	PURPOSE	  : Implements the CLightMapMaker class.
//
//	CREATED	  : September 30 1996
//
//
//------------------------------------------------------------------

// Includes....
#include "bdefs.h"
#include "lightmapmaker.h"
#include "geomroutines.h"
#include "editpoly.h"
#include "editregion.h"
#include "editobjects.h"
#include "de_world.h"
#include "processing.h"
#include "gettextureinfo.h"
#include "pregeometry.h"
#include "conparse.h"
#include "parse_world_info.h"
#include "genericprop_setup.h"
#include "iobjectplugin.h"
#include "threads.h"
#include "lightmapdefs.h"
#include "prelightmap.h"
#include "noise.h"
#include "bspgen.h"

#include <algorithm>
#include <map>
#include <unordered_map>

//the name to use for the main base lightmap animation (every world has this one)
// This isn't used by the engine anymore, so it doesn't have much meaning anymore
#define BASE_LIGHTANIM_NAME "LightAnim_BASE"

//maximum number of iterations to run through while creating texture lights
//(max tiling that texture lights will be applied on)
#define TEXTURE_LIGHT_ITERATIONS	100

//this is the maximum number of lights that can affect a single
//lightmapped polygon (this should be plenty, since if each light
//only contributes 1 value, it will still max out at 255)
#define MAX_LIGHTS_PER_POLYGON		256

typedef CMoArray<PVector> PVectorArray;

// Lighting group base class name
#define LIGHTGROUP_CLASSNAME "Engine_LightGroup"
#define LIGHTGROUP_CLASSNAME_GAME "LightGroup"

// Lightgroup lightmap animation name
#define LIGHTGROUP_ANIMNAME "LG_ANIM"

// -------------------------------------------------------------------------------- //
// Helpers.
// -------------------------------------------------------------------------------- //

static inline bool ShouldLightmap(CPrePoly *pPoly)
{
	return (pPoly->GetSurfaceFlags() & SURF_LIGHTMAP) && 
		!(pPoly->GetSurfaceFlags() & SURF_INVISIBLE) &&
		!(pPoly->GetSurfaceFlags() & SURF_SKY) &&
		!(pPoly->GetPPFlags() & PP_PHYSICSONLY);
}

static inline float SafePowAtten(float fMaxDist, float fExp)
{
	if (fMaxDist > 0.0f)
		return powf(fMaxDist, fExp);
	return (fExp == 0.0f) ? 1.0f : 0.0f;
}

static inline PVector CalcLightSample(
							const CLightDef *pLight,
							const PVector &lightPos,
							const PVector &lightDir,
							const PVector &samplePos, 
							float fSurfaceDot,
							PReal distSqr)
{
	float distPercent = 0.0f;

	//calculate the distance attenuation
	switch (pLight->m_eAttenuation)
	{
		case CLightDef::eAttenuation_D3D :
		{
			const float denom = pLight->m_A + pLight->m_B * sqrtf(distSqr) + pLight->m_C * distSqr;
			distPercent = (fabsf(denom) > 1e-10f) ? (1.0f / denom) : 0.0f;
		}
		break;
		case CLightDef::eAttenuation_Quartic : 
		{
			const float ratio = (pLight->m_MaxDistSqr > 0.0f) ? (distSqr / pLight->m_MaxDistSqr) : 1.0f;
			const float f = LTMAX(0.0f, 1.0f - ratio);
			distPercent = f * f;
		}
		break;
		case CLightDef::eAttenuation_Linear : 
		{
			distPercent = (pLight->m_MaxDist > 0.0f)
				? LTMAX(0.0f, 1.0f - (sqrtf(distSqr) / pLight->m_MaxDist))
				: 0.0f;
		}
		break;
	}


	if(pLight->m_bDirectional)
	{
		const PVector rayDir = samplePos - lightPos;
		const float rayMagSqr = rayDir.MagSqr();
		if(rayMagSqr <= 1e-10f)
		{
			return PVector(0.0f, 0.0f, 0.0f);
		}

		const float dot			= rayDir.Dot(lightDir) / sqrtf(rayMagSqr);
		const float fovDotLimit	= pLight->GetCosFOV();

		if(dot > fovDotLimit)
		{
			const float fovDenom = 1.0f - fovDotLimit;
			const float anglePercent = (fovDenom > 1e-6f) ? ((dot - fovDotLimit) / fovDenom) : 1.0f;

			return pLight->m_InnerColor * (anglePercent * distPercent * fSurfaceDot);
		}
		else
		{
			return PVector(0.0f, 0.0f, 0.0f);
		}
	}
	else
	{
		return pLight->m_InnerColor * (distPercent * fSurfaceDot);
	}
}

static float CalcSampleSurfaceDot(const PVector &lightPos, const PVector &samplePos, const PVector &vNormal)
{
	LTVector vSampleDir = lightPos - samplePos;
	const float fMagSqr = vSampleDir.MagSqr();
	if (fMagSqr <= 1e-12f)
		return 0.0f;
	vSampleDir /= sqrtf(fMagSqr);
	float fSurfaceDot = vSampleDir.Dot(vNormal);
	return LTMAX(fSurfaceDot, 0.0f);
}

static inline PVector CalcLightSample(
							const CLightDef *pLight,
							const PVector &lightPos,
							const PVector &lightDir,
							const PVector &samplePos, 
							const PVector &surfNormal,
							PReal distSqr)
{
	float fSampleScale = CalcSampleSurfaceDot(lightPos, samplePos, surfNormal);
	return CalcLightSample(pLight, lightPos, lightDir, samplePos, fSampleScale, distSqr);
}

static inline uint8 RoundFloatToU8(float fVal)
{
	const float fClamped = LTCLAMP(fVal, 0.0f, 255.0f);
	const int32 nRounded = (int32)(fClamped + 0.5f);
	return (uint8)((nRounded > 255) ? 255 : nRounded);
}

static void InpaintSolidLightmapTexels(CFullLightMap &lm, const std::vector<uint8> &validMask);

// -------------------------------------------------------------------------------- //
// LMMWorld.
// -------------------------------------------------------------------------------- //

LMMWorld::LMMWorld()
{
	m_bUsingTransform = false;
}

// -------------------------------------------------------------------------------- //
// CLightMapMaker.
// -------------------------------------------------------------------------------- //

CLightMapMaker::CLightMapMaker()
{
	m_pWorld		= NULL; 
	m_pCurAnim		= NULL;
	m_pCurFrame		= NULL;
	m_ThreadCS		= NULL;
	m_iCurThreadPoly = 0;
	m_nLastProgressPct = -1;
	m_bThreadError	= false;
	m_fSunRayLength = 0.0f;
	m_bApplyBrushAmbient = true;
	m_bHasGridSampleCache = false;
	m_aCachedGridLookupSize[0] = m_aCachedGridLookupSize[1] = m_aCachedGridLookupSize[2] = 0;
}


CLightMapMaker::~CLightMapMaker()
{
	Term();
}


bool CLightMapMaker::Init(CPreMainWorld *pWorld,
                          bool bClipLight)
{
	LTVector vMin, vMax;
	ConParse cParse;
	uint32 i, nTotalPolies;
	CPreWorld *pModel;
	GPOS pos;


	Term();

	// Setup our critical section.
	m_ThreadCS = thd_CreateCriticalSection();
	if(!m_ThreadCS)
		return false;

	m_pWorld			= pWorld;
	m_bClipLight		= bClipLight;
	// SuperSample already runs a centered sub-texel tent filter; skip redundant LMOverSample 2x2 DownSample blur.
	m_bOverSample		= g_pGlobs->m_bLMOverSample && !g_pGlobs->m_bLMSuperSample;

	// Get ambient light levels out of the world info string.
	ParseAmbientLight(pWorld->m_pInfoString, &m_AmbientLight);

	if(!m_LMMWorlds.SetSize(pWorld->m_WorldModels.GetSize()))
		return false;

	// Setup our polygon list and extents.
	vMin.Init((PReal)MAX_CREAL, (PReal)MAX_CREAL, (PReal)MAX_CREAL);
	vMax.Init((PReal)-MAX_CREAL, (PReal)-MAX_CREAL, (PReal)-MAX_CREAL);

	nTotalPolies = 0;
	for(i=0; i < pWorld->m_WorldModels; i++)
	{
		pModel = pWorld->m_WorldModels[i];
		pModel->UpdateBoundingBox();
		m_LMMWorlds[i].m_pWorld = pModel;
		
		VEC_MIN(vMin, vMin, pModel->m_PosMin);
		VEC_MAX(vMax, vMax, pModel->m_PosMax);

		// Set up the poly indices
		pModel->SetPolyIndices();
		pModel->SetPolyWorldIndices();

		// Set its poly pointers.
		for(pos=pModel->m_Polies; pos; )
		{
			CPrePoly *pPoly = pModel->m_Polies.GetNext(pos);
			pPoly->m_pWorld = &m_LMMWorlds[i];
			if(!(pPoly->GetPPFlags() & PP_PHYSICSONLY))
			{
				nTotalPolies++;
			}
		}
	}

	m_fSunRayLength = (vMax - vMin).Mag() + 1.0f;


	// Setup our 'all polies' list.
	if(!m_Polies.SetSize(nTotalPolies))
	{
		return false;
	}

  	uint32 iOutPoly = 0;

  	for(i=0; i < pWorld->m_WorldModels; i++)
  	{
  		pModel = pWorld->m_WorldModels[i];
   
  		for(pos=pModel->m_Polies; pos; )
  		{
  			CPrePoly *pPoly = pModel->m_Polies.GetNext(pos);
  			if(pPoly->GetPPFlags() & PP_PHYSICSONLY)
  			{
  				continue;
  			}

  			m_Polies[iOutPoly] = pPoly;

			// Make sure the extents for this polygon have been calculated
			m_Polies[iOutPoly]->CalcExtents(1.0f);

  			iOutPoly++;
  		}
  	}
  
  	ASSERT(iOutPoly == m_Polies.GetSize());

	BuildPolyPlaneIndex();
	BuildAmbientBVH();
	
	m_pCurLightGroup = 0;

	DrawStatusTextIfMainWorld(eST_Normal, "Ambient light (%.1f, %.1f, %.1f)", VEC_EXPAND(m_AmbientLight));	
	return true;
}


void CLightMapMaker::Term()
{
	ClearGridSampleCache();
	std::vector<SGpuSolidWorld>().swap(m_aLightSolidWorlds);
	std::vector<SGpuSolidBSPNode>().swap(m_aLightSolidNodes);
	m_GPUBaker.Shutdown();
	m_AmbientBVH.Clear();

	m_cPolyTree_World.Clear();
	m_Polies.Term();
	m_LMMWorlds.Term();

	DeleteAndClearArray( m_LightDefs );
	std::vector<SPolyPlaneEntry>().swap(m_PoliesByPlaneDist);
	TPlaneList().swap(m_CachedPolyEdgePlanes);

	m_LightingBSP.FreeBSP();

	m_pCurAnim = NULL;
	m_pCurFrame = NULL;
	m_pCurLightGroup = NULL;

	if(m_ThreadCS)
	{
		thd_DeleteCriticalSection(m_ThreadCS);
		m_ThreadCS = NULL;
	}
}

//calculates the amount of shift that is necessary for the lightmap positions. This
//allows for super sampling of lightmaps by a pixel or two, yet still have the positions
//be correct
PReal CLightMapMaker::GetShiftAmount(const CPrePoly* pPoly) const
{
	if(m_bOverSample)
	{
		return -((m_pWorld->GetLMGridSize(pPoly)) / 2.0f);
	}

	//no oversampling, so no shift is needed
	return 0;
}


PVector CLightMapMaker::CalcSunLightSample(const PVector& dir) const
{
	PReal dot = -m_SunLightDir.Dot(dir) * m_SunLightBrightScale;	// -m_SunLightBrightScale to m_SunLightBrightScale
	if (dot < 0.0f)
	{
		dot = 0.0f;
	}
	
	return m_SunLightInner * dot;
}


void CLightMapMaker::InitPolyLightmapFill(CPrePoly *poly, CFullLightMap *lightmap) 
{
    //what color we will fill the lightmap with.
	PVector fillColor(m_AmbientLight);
	
	if(m_bApplyBrushAmbient)
	{
		fillColor += PVector(	poly->GetSurface()->m_Ambient[0],
								poly->GetSurface()->m_Ambient[1],
								poly->GetSurface()->m_Ambient[2]);
	}

	lightmap->ColorFill(fillColor);
}

void CLightMapMaker::InitPolyLightmapMinMax(CPrePoly *poly, CFullLightMap *lightmap) {
	lightmap->m_Min = lightmap->m_Max = poly->Pt(0);
	for(uint32 i=1; i < poly->NumVerts(); i++)
	{
		VEC_MIN(lightmap->m_Min, lightmap->m_Min, poly->Pt(i));
		VEC_MAX(lightmap->m_Max, lightmap->m_Max, poly->Pt(i));
	}
}


bool CLightMapMaker::SetupNewLightAnim(const char *pName)
{
	CPreLightAnim *pAnim;
	uint32 iWorld;
	CPrePoly *pPoly;
	CPrePolyRef newRef;
	CPreWorld *pModel;
	GPOS pos;


	// Setup the base light anim.
	pAnim = new CPreLightAnim;
	if(!pAnim)
		return false;
	
	if(!m_pWorld->m_LightAnims.Append(pAnim))
	{
		delete pAnim;
		return false;
	}

	SAFE_STRCPY(pAnim->m_Name, pName);
	pAnim->m_Polies.SetCacheSize(1024);

	// Add the polies that have lightmapping, which may be none if vertex
	//lighting is enabled
	if(!g_pGlobs->m_bVerticesOnly)
	{
		for(iWorld=0; iWorld < m_pWorld->m_WorldModels; iWorld++)
		{
			pModel = m_pWorld->m_WorldModels[iWorld];
			
			for(pos=pModel->m_Polies; pos; )
			{
				pPoly = pModel->m_Polies.GetNext(pos);

				if(ShouldLightmap(pPoly))
				{
					newRef.m_iWorld = pPoly->m_WorldIndex;
					newRef.m_iPoly = pPoly->m_Index;
					if(!pAnim->m_Polies.Append(newRef))
						return false;
				}
			}
		}
	}

	m_pCurAnim = pAnim;
	return true;
}


bool CLightMapMaker::AddAnimFrame()
{
	CPreLightFrame *pFrame;


	if(!m_pCurAnim)
		return false;

	pFrame = new CPreLightFrame;
	if(!pFrame)
		return false;

	if(!m_pCurAnim->m_Frames.Append(pFrame))
	{
		delete pFrame;
		return false;
	}

	m_pCurFrame = pFrame;
	return true;
}

// Build our internal poly intersection tree
bool CLightMapMaker::InitPolyTree()
{
	//sanity checks
	if(m_pWorld == NULL)
	{
		DrawStatusText(eST_Error, "World not initialized for InitPolyTree");
		return false;
	}

	DrawStatusText(eST_Normal, "  Setting up world for lighting");
	clock_t nStartTime = clock();

	// Clear the poly trees
	ClearGridSampleCache();
	m_cPolyTree_World.Clear();

	// Go count the polys that we're going to be using
	uint32 nNumSkyPolys = 0;
	uint32 nNumWorldPolys = 0;

	uint32 nCurrWorld; // Note : VC is evil
	for(nCurrWorld = 0; nCurrWorld < m_pWorld->m_WorldModels.GetSize(); nCurrWorld++)
	{

		CPreWorld* pWorld = m_pWorld->m_WorldModels[nCurrWorld];

		if(!(pWorld->m_WorldInfoFlags & WIF_PHYSICSBSP))
		{
			//determine if this world model should be factored into the BSP
			if(!ShouldBlockLight(pWorld))
			{
				continue;
			}
		}

		GPOS PolyPos;
		for(PolyPos = pWorld->m_Polies; PolyPos; )
		{
			CPrePoly* pPoly = pWorld->m_Polies.GetNext(PolyPos);

			// Skip render-split duplicates; the unsplit original (PP_PHYSICSONLY or unsplit poly) covers occlusion cleanly.
			if (pPoly->GetPPFlags() & PP_LM_SPLIT)
				continue;

			//see if this is a polygon we want
			if (!(pPoly->GetSurfaceFlags() & SURF_SKY))
				++nNumWorldPolys;
		}
	}

	// Reserve space in the poly trees
	m_cPolyTree_World.ReservePolys(nNumWorldPolys);

	// run through all the world models
	for(nCurrWorld = 0; nCurrWorld < m_pWorld->m_WorldModels.GetSize(); nCurrWorld++)
	{
		CPreWorld* pWorld = m_pWorld->m_WorldModels[nCurrWorld];

		if(!(pWorld->m_WorldInfoFlags & WIF_PHYSICSBSP))
		{
			//determine if this world model should be factored into the BSP
			if(!ShouldBlockLight(pWorld))
			{
				continue;
			}
		}

		GPOS PolyPos;
		for(PolyPos = pWorld->m_Polies; PolyPos; )
		{
			CPrePoly* pPoly = pWorld->m_Polies.GetNext(PolyPos);

			// Skip render-split duplicates for raytracing speedup without coplanar duplicates
			if(pPoly->GetPPFlags() & PP_LM_SPLIT)
				continue;

			//see if this is a polygon we want
			if((pPoly->GetSurfaceFlags() & SURF_CLIPLIGHT) == 0)
				continue;

			CPrePoly* pNewPoly = pPoly->Clone();

			//check for out of memory conditions
			if(pNewPoly == NULL)
			{
				DrawStatusText(eST_Error, "Could not clone polygon for building lightmapping data");
				return false;
			}

			//update the vectors for the new polygon
			for(uint32 nCurrVert = 0; nCurrVert < pNewPoly->NumVerts(); nCurrVert++)
			{
				pNewPoly->Pt(nCurrVert) = pWorld->PolyPt(pPoly, nCurrVert);
			}

			//this is a shadow casting light. Transform if we need to
			if(pPoly->m_pWorld->m_bUsingTransform)
			{
				//transform all of the vertices of the new polygon
				for(uint32 nCurrVert = 0; nCurrVert < pNewPoly->NumVerts(); nCurrVert++)
				{
					pNewPoly->Pt(nCurrVert) = pPoly->m_pWorld->m_mTransform * pNewPoly->Pt(nCurrVert);
				}					
			}

			// Add this polygon to the correct list
			if (!(pPoly->GetSurfaceFlags() & SURF_SKY))
				m_cPolyTree_World.AddPoly(pNewPoly, pPoly);

			// Delete the poly
			delete pNewPoly;
		}
	}

	ASSERT(m_cPolyTree_World.GetPolyCount() == nNumWorldPolys);

	m_cPolyTree_World.BuildNodes();

	clock_t nEndTime = clock();

	// Display statistics about the lighting data
	DrawStatusText(eST_Normal, "  Lighting data built in %.2f seconds", (nEndTime - nStartTime) / (float)CLOCKS_PER_SEC);
	DrawStatusText(eST_Normal, "  Lighting polys : %d", m_cPolyTree_World.GetPolyCount());
	DrawStatusText(eST_Normal, "  Lighting nodes : %d", m_cPolyTree_World.GetNodeCount());

	return true;
}

//used to build up our internal BSP used for segment intersections
bool CLightMapMaker::InitBSP()
{
	//sanity checks
	if(m_pWorld == NULL)
	{
		DrawStatusText(eST_Error, "World not initialized for InitBSP");
		return false;
	}
	ClearGridSampleCache();

	//we need to build up a list of every polygon that blocks light
	PrePolyArray	PolyList;
	PolyList.SetCacheSize(2048);

	//run through all the world models
	for(uint32 nCurrWorld = 0; nCurrWorld < m_pWorld->m_WorldModels.GetSize(); nCurrWorld++)
	{
		CPreWorld* pWorld = m_pWorld->m_WorldModels[nCurrWorld];

		//we want to have the physics and select world models block light
		if(pWorld->m_WorldInfoFlags & WIF_VISBSP)
		{
			continue;
		}

		if(!(pWorld->m_WorldInfoFlags & WIF_PHYSICSBSP))
		{
			//determine if this world model should be factored into the BSP
			if(!ShouldBlockLight(pWorld))
			{
				continue;
			}
		}

		GPOS PolyPos;
		for(PolyPos = pWorld->m_Polies; PolyPos; )
		{
			CPrePoly* pPoly = pWorld->m_Polies.GetNext(PolyPos);

			// Skip render-split duplicates for BSP light occlusion
			if(pPoly->GetPPFlags() & PP_LM_SPLIT)
				continue;

			//see if this is a polygon we want
			if(pPoly->GetSurfaceFlags() & SURF_CLIPLIGHT)
			{
				CPrePoly* pNewPoly = pPoly->Clone();

				//check for out of memory conditions
				if(pNewPoly == NULL)
				{
					DeleteAndClearArray(PolyList);
					DrawStatusText(eST_Error, "Not enough memory to allocate poly list for BSP");
					return false;
				}

				//update the vectors for the new polygon
				for(uint32 nCurrVert = 0; nCurrVert < pNewPoly->NumVerts(); nCurrVert++)
				{
					pNewPoly->Pt(nCurrVert) = pWorld->PolyPt(pPoly, nCurrVert);
				}

				//this is a shadow casting light. Transform if we need to
				if(pPoly->m_pWorld->m_bUsingTransform)
				{
					//transform all of the vertices of the new polygon
					for(uint32 nCurrVert = 0; nCurrVert < pNewPoly->NumVerts(); nCurrVert++)
					{
						pNewPoly->Pt(nCurrVert) = pPoly->m_pWorld->m_mTransform * pNewPoly->Pt(nCurrVert);
					}					
				}

				//add this polygon to the list
				PolyList.Add(pNewPoly);
			}			
		}
	}

	//now we need to create our BSP
	bool bSuccess = m_LightingBSP.BuildBSP(PolyList);

	if(!bSuccess)
	{
		DrawStatusText(eST_Error, "An error occurred while building the lighting BSP. This is most likely due to low memory");
	}
	else
	{

		//display statistics about the lighting BSP
		DrawStatusText(eST_Normal, "Number of polies in lighting: %d", PolyList.GetSize());
		DrawStatusText(eST_Normal, "Lighting BSP nodes: %d", m_LightingBSP.GetNumNodes());
		DrawStatusText(eST_Normal,	"Lighting BSP first null node: %d", m_LightingBSP.GetDepthOfFirstNullChild());
		DrawStatusText(eST_Normal,	"Lighting BSP longest chain: %d", m_LightingBSP.GetLongestChainLen());
		DrawStatusText(eST_Normal,	"Lighting BSP Full Nodes: %d", m_LightingBSP.GetTwoChildrenCount());
		
		//other stats that aren't quite as useful

		//DrawStatusText(eST_Normal, "Lighting BSP depth: %d", m_LightingBSP.GetTreeDepth());
		//DrawStatusText(eST_Normal, "Lighting BSP min depth: %d", m_LightingBSP.GetMinTreeDepth());
		//DrawStatusText(eST_Normal, "Lighting BSP Num Leaves: %d", m_LightingBSP.GetLeafCount());
		//DrawStatusText(eST_Normal, "Lighting BSP Num Single: %d", m_LightingBSP.GetSingleChildrenCount());
		
	}

	if (bSuccess)
	{
		BuildLightSolidBSP();
		SetProgressBar(0.0f);
		if (g_pGlobs && g_pGlobs->m_bUseGPU)
		{
			InitGPUBaker(PolyList);
		}
	}

	//clean up and return
	DeleteAndClearArray(PolyList);

	return bSuccess;
}

struct SLightGridJobState
{
	CLightMapMaker *m_pMaker;
	const LightTable *m_pDims;
	const float *m_pSampleFloats;
	PVector *m_pTable;
	bool m_bAmbient;
	uint32 m_nTotalPoints;
	uint32 m_nNextPoint;
	uint32 m_nCompletedPoints;
	int32 m_nLastPct;
	bool m_bError;
	void *m_pCS;
};

struct SGridSamplePrepState
{
	const CLightMapMaker *m_pMaker;
	const LightTable *m_pDims;
	uint8 *m_pSampleStates;
	float *m_pSampleFloats;
	uint32 m_nTotalPoints;
	uint32 m_nNextPoint;
	uint32 m_nCompletedPoints;
	int32 m_nLastPct;
	void *m_pCS;
};

void CLightMapMaker::ClearGridSampleCache()
{
	m_bHasGridSampleCache = false;
	m_aCachedGridLookupSize[0] = 0;
	m_aCachedGridLookupSize[1] = 0;
	m_aCachedGridLookupSize[2] = 0;
	std::vector<uint8>().swap(m_aGridSampleStates);
	std::vector<float>().swap(m_aGridSamplePosFloats);
}

bool CLightMapMaker::IsPointInWorldSolid(const LTVector &vPos) const
{
	const uint32_t nNodeCount = (uint32_t)m_aLightSolidNodes.size();
	for (size_t wi = 0; wi < m_aLightSolidWorlds.size(); ++wi)
	{
		const SGpuSolidWorld &sw = m_aLightSolidWorlds[wi];
		if (sw.bCheckAABB != 0u)
		{
			if (vPos.x < sw.minX || vPos.x > sw.maxX ||
				vPos.y < sw.minY || vPos.y > sw.maxY ||
				vPos.z < sw.minZ || vPos.z > sw.maxZ)
			{
				continue;
			}
		}

		uint32_t nodeIdx = sw.rootNode;
		for (uint32_t step = 0u; step < 16384u && nodeIdx < nNodeCount; ++step)
		{
			const SGpuSolidBSPNode &bn = m_aLightSolidNodes[nodeIdx];
			const float fDot = bn.nx * vPos.x + bn.ny * vPos.y + bn.nz * vPos.z - bn.dist;
			nodeIdx = (fDot >= 0.0f) ? bn.frontChild : bn.backChild;
		}
		if (nodeIdx == k_nGpuBspOut)
			return true;
	}

	return false;
}

void CLightMapMaker::ResolveGridPointSample(const LTVector &vGridPos, SLightGridSample &outSample) const
{
	outSample.m_vSamplePos = vGridPos;
	const bool bInSolid = IsPointInWorldSolid(vGridPos);

	// Open-air points only need polygons within < 0.05u, allowing tight BVH pruning on CPU.
	const float fMaxDistSqr = bInSolid ? FLT_MAX : (0.055f * 0.055f);
	SClosestPolyHit cHit;
	if (!m_cPolyTree_World.GetClosestPolyEx(vGridPos, &cHit, fMaxDistSqr))
	{
		outSample.m_nState = bInSolid ? eGridSample_UnresolvedSolid : eGridSample_OpenAir;
		return;
	}

	LTVector vNormal = cHit.m_vNormal;
	float fPlaneDist = cHit.m_fPlaneDist;
	const float fNormMagSqr = vNormal.MagSqr();
	if (fNormMagSqr > 1e-12f && fabsf(fNormMagSqr - 1.0f) > 1e-4f)
	{
		const float fInvMag = 1.0f / sqrtf(fNormMagSqr);
		vNormal *= fInvMag;
		fPlaneDist *= fInvMag;
	}

	const float fSignedPlaneDist = vNormal.Dot(vGridPos) - fPlaneDist;

	if (!bInSolid)
	{
		// If an open-air grid point sits flush against a front surface (< 0.05u),
		// nudge it slightly forward so light rays and volumetric ambient do not self-clip.
		if (cHit.m_fMinDistSqr < (0.05f * 0.05f) &&
			fSignedPlaneDist >= -0.01f &&
			fSignedPlaneDist < 0.05f)
		{
			const LTVector vNudged = vGridPos + vNormal * (0.05f - fSignedPlaneDist);
			if (!IsPointInWorldSolid(vNudged))
				outSample.m_vSamplePos = vNudged;
		}
		outSample.m_nState = eGridSample_OpenAir;
		return;
	}

	// Grid point sits inside a ClipLight=TRUE solid: push just outside the nearest front surface.
	LTVector aCandidates[4];
	uint32 nCandCount = 0;

	const LTVector vEscape = cHit.m_vClosestPt - vGridPos;
	const float fEscapeLenSqr = vEscape.MagSqr();
	bool bHasEscapeDir = false;
	LTVector vEscapeDir(0.0f, 0.0f, 0.0f);
	if (fEscapeLenSqr > 1e-6f)
	{
		vEscapeDir = vEscape / sqrtf(fEscapeLenSqr);
		if (vEscapeDir.Dot(vNormal) > 0.05f)
			bHasEscapeDir = true;
	}

	if (bHasEscapeDir)
		aCandidates[nCandCount++] = cHit.m_vClosestPt + vEscapeDir * 0.25f;
	aCandidates[nCandCount++] = cHit.m_vClosestPt + vNormal * 0.25f;
	if (bHasEscapeDir)
		aCandidates[nCandCount++] = cHit.m_vClosestPt + vEscapeDir * 0.50f;
	aCandidates[nCandCount++] = cHit.m_vClosestPt + vNormal * 0.50f;

	for (uint32 i = 0; i < nCandCount; ++i)
	{
		if (!IsPointInWorldSolid(aCandidates[i]))
		{
			outSample.m_vSamplePos = aCandidates[i];
			outSample.m_nState = eGridSample_Resolved;
			return;
		}
	}

	outSample.m_nState = eGridSample_UnresolvedSolid;
}

void CLightMapMaker::GridSamplePrepCB(void *pUser)
{
	SGridSamplePrepState *pState = (SGridSamplePrepState*)pUser;
	const LightTable &Dims = *pState->m_pDims;
	const uint32 nSizeX = Dims.m_LookupSize[0];
	const uint32 nSizeY = Dims.m_LookupSize[1];
	const PReal fXSize = (PReal)Dims.m_BlockSize.x;
	const PReal fYSize = (PReal)Dims.m_BlockSize.y;
	const PReal fZSize = (PReal)Dims.m_BlockSize.z;
	const uint32 k_nChunkSize = 128;

	for (;;)
	{
		uint32 nStart = 0, nEnd = 0;
		thd_EnterCriticalSection(pState->m_pCS);
			if (pState->m_nNextPoint < pState->m_nTotalPoints)
			{
				nStart = pState->m_nNextPoint;
				nEnd = nStart + k_nChunkSize;
				if (nEnd > pState->m_nTotalPoints)
					nEnd = pState->m_nTotalPoints;
				pState->m_nNextPoint = nEnd;
			}
		thd_LeaveCriticalSection(pState->m_pCS);

		if (nStart >= nEnd)
			break;

		uint32 nX = nStart % nSizeX;
		uint32 nTmp = nStart / nSizeX;
		uint32 nY = nTmp % nSizeY;
		uint32 nZ = nTmp / nSizeY;

		for (uint32 nIdx = nStart; nIdx < nEnd; ++nIdx)
		{
			const LTVector vGridPos = PVector(nX * fXSize, nY * fYSize, nZ * fZSize) + Dims.m_LookupStart;
			CLightMapMaker::SLightGridSample sample;
			pState->m_pMaker->ResolveGridPointSample(vGridPos, sample);

			pState->m_pSampleStates[nIdx] = sample.m_nState;
			pState->m_pSampleFloats[(size_t)nIdx * 3 + 0] = sample.m_vSamplePos.x;
			pState->m_pSampleFloats[(size_t)nIdx * 3 + 1] = sample.m_vSamplePos.y;
			pState->m_pSampleFloats[(size_t)nIdx * 3 + 2] = sample.m_vSamplePos.z;

			if (++nX >= nSizeX)
			{
				nX = 0;
				if (++nY >= nSizeY)
				{
					nY = 0;
					++nZ;
				}
			}
		}

		thd_EnterCriticalSection(pState->m_pCS);
			pState->m_nCompletedPoints += (nEnd - nStart);
			if (pState->m_nTotalPoints > 0)
			{
				const int32 nPct = (int32)(((uint64)pState->m_nCompletedPoints * 100) / pState->m_nTotalPoints);
				if (nPct != pState->m_nLastPct)
				{
					pState->m_nLastPct = nPct;
					SetProgressBar((float)pState->m_nCompletedPoints / (float)pState->m_nTotalPoints);
				}
			}
		thd_LeaveCriticalSection(pState->m_pCS);
	}
}

static bool CalcSafeGridTotalPoints(const LightTable &Dims, uint32 &outTotalPoints)
{
	outTotalPoints = 0;
	const uint32 x = Dims.m_LookupSize[0];
	const uint32 y = Dims.m_LookupSize[1];
	const uint32 z = Dims.m_LookupSize[2];
	if (x == 0 || y == 0 || z == 0)
		return true;

	static const uint64 k_nMaxPointsForGrid = (0xFFFFFFFFULL / 16ULL);
	const uint64 nXY = (uint64)x * (uint64)y;
	const uint64 nXYZ = nXY * (uint64)z;
	if (nXY > k_nMaxPointsForGrid || nXYZ > k_nMaxPointsForGrid)
		return false;

	if ((uint64)Dims.m_FullLookupSize != nXYZ)
		return false;

	outTotalPoints = (uint32)nXYZ;
	return true;
}

bool CLightMapMaker::PrepareLightGridSamples(const LightTable &Dims)
{
	if (m_bHasGridSampleCache &&
		m_CachedGridLookupStart == Dims.m_LookupStart &&
		m_CachedGridBlockSize == Dims.m_BlockSize &&
		m_aCachedGridLookupSize[0] == Dims.m_LookupSize[0] &&
		m_aCachedGridLookupSize[1] == Dims.m_LookupSize[1] &&
		m_aCachedGridLookupSize[2] == Dims.m_LookupSize[2])
	{
		return true;
	}

	uint32 nTotalPoints = 0;
	if (!CalcSafeGridTotalPoints(Dims, nTotalPoints))
		return false;
	if ((uint64)nTotalPoints > (uint64)(0xFFFFFFFFULL / (uint64)(sizeof(float) * 3)))
		return false;

	ClearGridSampleCache();

	try
	{
		m_aGridSamplePosFloats.resize((size_t)nTotalPoints * 3);
		m_aGridSampleStates.resize(nTotalPoints);
	}
	catch (...)
	{
		ClearGridSampleCache();
		return false;
	}

	if (nTotalPoints > 0)
	{
		bool bResolvedOnGPU = false;
		if (m_GPUBaker.IsReady() && m_GPUBaker.HasSolidBSP())
		{
			const float lookupStart[3] = { Dims.m_LookupStart.x, Dims.m_LookupStart.y, Dims.m_LookupStart.z };
			const float blockSize[3] = { (float)Dims.m_BlockSize.x, (float)Dims.m_BlockSize.y, (float)Dims.m_BlockSize.z };
			const uint32_t lookupSize[3] = { Dims.m_LookupSize[0], Dims.m_LookupSize[1], Dims.m_LookupSize[2] };
			bResolvedOnGPU = m_GPUBaker.ResolveGridSamples(
				lookupStart, blockSize, lookupSize,
				m_aGridSamplePosFloats.data(), m_aGridSampleStates.data());
			if (!bResolvedOnGPU)
			{
				DrawStatusText(eST_Warning, "GPU LightGrid sample prep failed (%s); falling back to CPU",
					m_GPUBaker.GetLastError().c_str());
			}
		}

		if (!bResolvedOnGPU)
		{
			void *pCS = thd_CreateCriticalSection();
			if (!pCS)
			{
				ClearGridSampleCache();
				return false;
			}

			SGridSamplePrepState prepState;
			prepState.m_pMaker = this;
			prepState.m_pDims = &Dims;
			prepState.m_pSampleStates = m_aGridSampleStates.data();
			prepState.m_pSampleFloats = m_aGridSamplePosFloats.data();
			prepState.m_nTotalPoints = nTotalPoints;
			prepState.m_nNextPoint = 0;
			prepState.m_nCompletedPoints = 0;
			prepState.m_nLastPct = -1;
			prepState.m_pCS = pCS;

			const uint32 nChunks = (nTotalPoints + 127) / 128;
			const uint32 nMaxThreads = (g_pGlobs) ? g_pGlobs->m_nThreads : 1;
			const uint32 nThreads = thd_ResolveThreadCount(nMaxThreads, nChunks, MAX_THREADS);
			thd_RunWorkers(GridSamplePrepCB, &prepState, nThreads);

			thd_DeleteCriticalSection(pCS);
			SetProgressBar(0.0f);
		}
	}

	m_CachedGridLookupStart = Dims.m_LookupStart;
	m_CachedGridBlockSize = Dims.m_BlockSize;
	m_aCachedGridLookupSize[0] = Dims.m_LookupSize[0];
	m_aCachedGridLookupSize[1] = Dims.m_LookupSize[1];
	m_aCachedGridLookupSize[2] = Dims.m_LookupSize[2];
	m_bHasGridSampleCache = true;
	return true;
}

static void InpaintUnresolvedGridPoints(
	const LightTable &Dims,
	const std::vector<uint8> &sampleStates,
	PVector *pTable)
{
	const uint32 nSizeX = Dims.m_LookupSize[0];
	const uint32 nSizeY = Dims.m_LookupSize[1];
	const uint32 nSizeZ = Dims.m_LookupSize[2];
	uint32 nTotalPoints = 0;
	if (!CalcSafeGridTotalPoints(Dims, nTotalPoints) || !pTable || nTotalPoints == 0 || sampleStates.size() != nTotalPoints)
		return;

	std::vector<uint8> aValid(nTotalPoints, 0);
	std::vector<uint32> aPending;
	for (uint32 i = 0; i < nTotalPoints; ++i)
	{
		if (sampleStates[i] != CLightMapMaker::eGridSample_UnresolvedSolid)
			aValid[i] = 1;
		else
			aPending.push_back(i);
	}
	if (aPending.empty())
		return;

	struct SInpaintUpdate
	{
		uint32 idx;
		PVector color;
	};

	const float fStepX = LTMAX(fabsf((float)Dims.m_BlockSize.x), 1.0f);
	const float fStepY = LTMAX(fabsf((float)Dims.m_BlockSize.y), 1.0f);
	const float fStepZ = LTMAX(fabsf((float)Dims.m_BlockSize.z), 1.0f);
	const uint32 nSliceStride = nSizeX * nSizeY;

	static const int32 k_aAxisDirs[6][3] = {
		{ -1, 0, 0 }, { 1, 0, 0 },
		{ 0, -1, 0 }, { 0, 1, 0 },
		{ 0, 0, -1 }, { 0, 0, 1 }
	};
	const float aAxisWeights[6] = {
		1.0f / fStepX, 1.0f / fStepX,
		1.0f / fStepY, 1.0f / fStepY,
		1.0f / fStepZ, 1.0f / fStepZ
	};

	enum { k_nMaxInpaintPasses = 8 };
	std::vector<SInpaintUpdate> aUpdates;
	aUpdates.reserve(aPending.size());
	std::vector<uint32> aNextPending;
	aNextPending.reserve(aPending.size());

	for (uint32 nPass = 0; nPass < k_nMaxInpaintPasses && !aPending.empty(); ++nPass)
	{
		aUpdates.clear();
		aNextPending.clear();

		for (size_t pi = 0; pi < aPending.size(); ++pi)
		{
			const uint32 nIdx = aPending[pi];
			const uint32 nX = nIdx % nSizeX;
			const uint32 nTmp = nIdx / nSizeX;
			const uint32 nY = nTmp % nSizeY;
			const uint32 nZ = nTmp / nSizeY;

			PVector vAccum(0.0f, 0.0f, 0.0f);
			float fWeightSum = 0.0f;

			for (uint32 d = 0; d < 6; ++d)
			{
				const int32 nx = (int32)nX + k_aAxisDirs[d][0];
				const int32 ny = (int32)nY + k_aAxisDirs[d][1];
				const int32 nz = (int32)nZ + k_aAxisDirs[d][2];
				if (nx < 0 || nx >= (int32)nSizeX ||
					ny < 0 || ny >= (int32)nSizeY ||
					nz < 0 || nz >= (int32)nSizeZ)
				{
					continue;
				}

				const uint32 nNIdx = (uint32)nz * nSliceStride + (uint32)ny * nSizeX + (uint32)nx;
				if (aValid[nNIdx])
				{
					const float w = aAxisWeights[d];
					vAccum += pTable[nNIdx] * w;
					fWeightSum += w;
				}
			}

			if (fWeightSum == 0.0f)
			{
				for (int32 dz = -1; dz <= 1; ++dz)
				{
					const int32 nz = (int32)nZ + dz;
					if (nz < 0 || nz >= (int32)nSizeZ) continue;
					for (int32 dy = -1; dy <= 1; ++dy)
					{
						const int32 ny = (int32)nY + dy;
						if (ny < 0 || ny >= (int32)nSizeY) continue;
						for (int32 dx = -1; dx <= 1; ++dx)
						{
							const int32 manhattan = abs(dx) + abs(dy) + abs(dz);
							if (manhattan <= 1) continue;
							const int32 nx = (int32)nX + dx;
							if (nx < 0 || nx >= (int32)nSizeX) continue;

							const uint32 nNIdx = (uint32)nz * nSliceStride + (uint32)ny * nSizeX + (uint32)nx;
							if (aValid[nNIdx])
							{
								const float rx = (float)dx * fStepX;
								const float ry = (float)dy * fStepY;
								const float rz = (float)dz * fStepZ;
								const float w = 1.0f / sqrtf(rx * rx + ry * ry + rz * rz);
								vAccum += pTable[nNIdx] * w;
								fWeightSum += w;
							}
						}
					}
				}
			}

			if (fWeightSum > 0.0f)
			{
				SInpaintUpdate upd;
				upd.idx = nIdx;
				upd.color = vAccum / fWeightSum;
				aUpdates.push_back(upd);
			}
			else
			{
				aNextPending.push_back(nIdx);
			}
		}

		if (aUpdates.empty())
			break;

		for (size_t i = 0; i < aUpdates.size(); ++i)
		{
			pTable[aUpdates[i].idx] = aUpdates[i].color;
			aValid[aUpdates[i].idx] = 1;
		}
		aPending.swap(aNextPending);
	}
}

void CLightMapMaker::LightGridCB(void *pUser)
{
	SLightGridJobState *pState = (SLightGridJobState *)pUser;
	CLightMapMaker *pMaker = pState->m_pMaker;

	const bool bHasBSP = (pMaker->m_LightingBSP.GetNumNodes() > 0);
	CLightBSPStack *pStack = bHasBSP ? pMaker->m_LightingBSP.CreateStack() : NULL;
	if(bHasBSP && !pStack)
	{
		thd_EnterCriticalSection(pState->m_pCS);
			pState->m_bError = true;
		thd_LeaveCriticalSection(pState->m_pCS);
		return;
	}

	const LightTable &Dims = *pState->m_pDims;
	const uint32 nSizeX = Dims.m_LookupSize[0];
	const uint32 nSizeY = Dims.m_LookupSize[1];
	const PReal fXSize = (PReal)Dims.m_BlockSize.x;
	const PReal fYSize = (PReal)Dims.m_BlockSize.y;
	const PReal fZSize = (PReal)Dims.m_BlockSize.z;
	const uint32 k_nChunkSize = 64;

	for(;;)
	{
		uint32 nStart = 0;
		uint32 nEnd = 0;

		thd_EnterCriticalSection(pState->m_pCS);
			if(!pState->m_bError && pState->m_nNextPoint < pState->m_nTotalPoints)
			{
				nStart = pState->m_nNextPoint;
				nEnd = nStart + k_nChunkSize;
				if(nEnd > pState->m_nTotalPoints)
					nEnd = pState->m_nTotalPoints;
				pState->m_nNextPoint = nEnd;
			}
		thd_LeaveCriticalSection(pState->m_pCS);

		if(nStart >= nEnd)
			break;

		uint32 nX = nStart % nSizeX;
		uint32 nTmp = nStart / nSizeX;
		uint32 nY = nTmp % nSizeY;
		uint32 nZ = nTmp / nSizeY;

		for(uint32 nIndex = nStart; nIndex < nEnd; ++nIndex)
		{
			PVector vSamplePos;
			if (pState->m_pSampleFloats)
			{
				const float *pSP = pState->m_pSampleFloats + (size_t)nIndex * 3;
				vSamplePos.Init((PReal)pSP[0], (PReal)pSP[1], (PReal)pSP[2]);
			}
			else
			{
				vSamplePos = PVector(nX * fXSize, nY * fYSize, nZ * fZSize) + Dims.m_LookupStart;
			}

			pState->m_pTable[nIndex] = pMaker->LightGridPoint(
				vSamplePos,
				pMaker->m_bClipLight, pState->m_bAmbient, pStack);

			if(++nX >= nSizeX)
			{
				nX = 0;
				if(++nY >= nSizeY)
				{
					nY = 0;
					++nZ;
				}
			}
		}

		thd_EnterCriticalSection(pState->m_pCS);
			pState->m_nCompletedPoints += (nEnd - nStart);
			if (pState->m_nTotalPoints > 0)
			{
				int32 nPct = (int32)(((uint64)pState->m_nCompletedPoints * 100) / pState->m_nTotalPoints);
				if(nPct != pState->m_nLastPct)
				{
					pState->m_nLastPct = nPct;
					SetProgressBar((float)pState->m_nCompletedPoints / (float)pState->m_nTotalPoints);
				}
			}
		thd_LeaveCriticalSection(pState->m_pCS);
	}

	if(pStack)
		pMaker->m_LightingBSP.FreeStack(pStack);
}

//generates a lighting grid based upon the table that is passed in. The Callee
//is responsible for freeing the associated memory
bool CLightMapMaker::CreateLightGrid(const LightTable &Dims, PVector** pTable, bool bAmbient)
{
	ASSERT(pTable);
	*pTable = NULL;

	uint32 nTotalPoints = 0;
	if (!CalcSafeGridTotalPoints(Dims, nTotalPoints))
	{
		DrawStatusText(eST_Error, "LightGrid dimensions (%ux%ux%u) overflow uint32 / memory limits",
			Dims.m_LookupSize[0], Dims.m_LookupSize[1], Dims.m_LookupSize[2]);
		Term();
		return false;
	}
	if(nTotalPoints == 0)
	{
		if (Dims.m_FullLookupSize > 0)
		{
			*pTable = new PVector[Dims.m_FullLookupSize];
			if (*pTable)
			{
				for (uint32 i = 0; i < Dims.m_FullLookupSize; ++i)
					(*pTable)[i].Init(0.0f, 0.0f, 0.0f);
			}
		}
		SetProgressBar(0.0f);
		return (Dims.m_FullLookupSize == 0 || *pTable != NULL);
	}

	if (!PrepareLightGridSamples(Dims))
	{
		DrawStatusText(eST_Error, "Unable to prepare LightGrid sample positions");
		Term();
		return false;
	}

	if(m_GPUBaker.IsReady())
	{
		if(CreateLightGridGPU(Dims, pTable, bAmbient))
		{
			InpaintUnresolvedGridPoints(Dims, m_aGridSampleStates, *pTable);
			SetProgressBar(0.0f);
			return true;
		}
		DrawStatusText(eST_Warning, "GPU LightGrid failed (%s); falling back to CPU", m_GPUBaker.GetLastError().c_str());
		m_GPUBaker.Shutdown();
		*pTable = NULL;
	}

	//allocate it for CPU path
	*pTable = new PVector[Dims.m_FullLookupSize];

	//see if it worked
	if(*pTable == NULL)
	{
		//failure
		const uint64 nKB = ((uint64)Dims.m_FullLookupSize * (uint64)sizeof(PVector)) / 1024ULL;
		DrawStatusText(eST_Error, "Unable to allocate %I64uk for light grid", nKB);
		Term();
		return false;
	}

	void *pCS = thd_CreateCriticalSection();
	if(!pCS)
	{
		DrawStatusText(eST_Error, "Unable to create critical section for light grid");
		delete[] *pTable;
		*pTable = NULL;
		Term();
		return false;
	}

	SLightGridJobState state;
	state.m_pMaker = this;
	state.m_pDims = &Dims;
	state.m_pSampleFloats = (m_aGridSamplePosFloats.size() == (size_t)nTotalPoints * 3) ? m_aGridSamplePosFloats.data() : NULL;
	state.m_pTable = *pTable;
	state.m_bAmbient = bAmbient;
	state.m_nTotalPoints = nTotalPoints;
	state.m_nNextPoint = 0;
	state.m_nCompletedPoints = 0;
	state.m_nLastPct = -1;
	state.m_bError = false;
	state.m_pCS = pCS;

	uint32 nChunks = (nTotalPoints + 63) / 64;
	uint32 nThreads = thd_ResolveThreadCount(g_pGlobs->m_nThreads, nChunks, MAX_THREADS);
	thd_RunWorkers(LightGridCB, &state, nThreads);

	thd_DeleteCriticalSection(pCS);

	if(state.m_bError)
	{
		//failure
		DrawStatusText(eST_Error, "Unable to allocate memory for the BSP stack");
		delete[] *pTable;
		*pTable = NULL;
		Term();
		return false;
	}

	InpaintUnresolvedGridPoints(Dims, m_aGridSampleStates, *pTable);

	//clear out our callback now
	SetProgressBar(0.0f);

	//success
	return true;
}


bool CLightMapMaker::LightLightingPoints( const std::vector<CLightingPoint>& lightingPoints )
{
	//create the stack for the ray casts
	const bool bHasBSP = (m_LightingBSP.GetNumNodes() > 0);
	CLightBSPStack *pStack = bHasBSP ? m_LightingBSP.CreateStack() : NULL;

	if(bHasBSP && !pStack)
	{
		//failure
		DrawStatusText(eST_Error, "Unable to allocate memory for the BSP stack");
		Term();
		return false;
	}


	std::vector<CLightingPoint>::const_iterator it = lightingPoints.begin();

	uint32 nNumPointsToLight = lightingPoints.size();
	uint32 nNumPointsLit = 0;

	for( ; it != lightingPoints.end(); it++ )
	{
		LTVector pos = (*it).pos;
		LTVector normal = (*it).normal;
		bool useNormal = !!((*it).lightingFlags & CLightingPoint::LIGHT_USENORMAL);
		bool useOnlyAmbient = !!((*it).lightingFlags & CLightingPoint::LIGHT_ONLYUSEAMBIENT);

		LTVector color = m_AmbientLight;

		if(!useOnlyAmbient)
		{
			for( uint32 curLight = 0; curLight < m_LightDefs; curLight++ )
			{
				CLightDef* light = m_LightDefs[curLight];

				if( !light->m_bLightWorld )
					continue;

				if( DoesLightHit( light, pos, true, pStack ) )
				{
					LTVector lightSample;

					if( useNormal )
						lightSample = CalcLightSample( light, light->m_Pos, light->m_Direction, pos, normal, (light->m_Pos - pos).MagSqr() );
					else
						lightSample = CalcLightSample( light, light->m_Pos, light->m_Direction, pos, 1.0f, (light->m_Pos - pos).MagSqr() );

					color += lightSample;
				}
			}

			if( DoesSunlightHit( pos, pStack ) )
			{
				if( useNormal )
					color += CalcSunLightSample( normal );
				else
					color += m_SunLightInner;
			}
		}

		color += (*it).colorOffset;

		uint32 pointColor = (0xff << 24);

		if( color.x >= 255.0f )
			pointColor |= (0xff << 16);
		else if( color.x > 0.0f )
			pointColor |= ((uint32)(color.x) << 16);

		if( color.y >= 255.0f )
			pointColor |= (0xff << 8);
		else if( color.y > 0.0f )
			pointColor |= ((uint32)(color.y) << 8);

		if( color.z >= 255.0f )
			pointColor |= 0xff;
		else if( color.z > 0.0f )
			pointColor |= (uint32)(color.z);

		*((*it).color) = pointColor;

		//update our status bar
		nNumPointsLit++;

		SetProgressBar((float)nNumPointsLit / (float)nNumPointsToLight);
	}

	if (pStack)
		m_LightingBSP.FreeStack(pStack);

	return true;
}


bool CLightMapMaker::ProcessLight(const LightTable &Dims, PVector** pTable, const std::vector<CLightingPoint>& lightingPoints)
{
	ASSERT( m_pWorld );

	// Setup.
	m_pWorld->RemoveAllLightMaps();

	// Add the main light animation.
	if(!SetupNewLightAnim(BASE_LIGHTANIM_NAME) || !AddAnimFrame())
	{
		Term();
		return false;
	}

	// Setup light definitions from the objects in the world.
	GetLightDefs();

	//create the BSP for lighting
	if(InitPolyTree() == false)
	{
		Term();
		return false;
	}

	ActivateSubTask("Building Lighting BSP");

	//create the BSP for lighting
	uint32 nLightBSPStart = clock();
	if(InitBSP() == false)
	{
		Term();
		return false;
	}
	uint32 nLightBSPElapsed = clock() - nLightBSPStart;	
	DrawStatusText(eST_Normal, "Lighting BSP took %.2f seconds to generate", (float)nLightBSPElapsed / (float)CLOCKS_PER_SEC);

	//calculate the light grid
	DrawStatusText(eST_Normal, "Light table resolution: (%dx%dx%d)",	Dims.m_LookupSize[0], 
																		Dims.m_LookupSize[1], 
																		Dims.m_LookupSize[2]);

	ActivateSubTask("Lighting Grid");

	uint32 nLightGridStart = clock();
	if(!CreateLightGrid(Dims, pTable, true))
	{
		DrawStatusText(eST_Error, "CreateLightGrid failed.");
		Term();
		return false;
	}
	uint32 nLightGridElapsed = clock() - nLightGridStart;	
	DrawStatusText(eST_Normal, "Lighting grid took %.2f seconds to generate", (float)nLightGridElapsed / (float)CLOCKS_PER_SEC);

	const uint64 nLGSize = (uint64)Dims.m_FullLookupSize * (uint64)sizeof(DRGBColor);
	DrawStatusText(eST_Normal, "Lighting grid size in memory: %I64uk", (nLGSize + 512ULL) / 1024ULL);


	uint32 nLightPointsStart = clock();

	if( !LightLightingPoints( lightingPoints ) )
	{
		DrawStatusText(eST_Error, "LightLightingPoints failed.");
		if (pTable) { delete[] *pTable; *pTable = NULL; }
		Term();
		return false;
	}

	uint32 nLightPointsElapsed = clock() - nLightPointsStart;
	DrawStatusText(eST_Normal, "Lighting points took %.2f seconds to generate", (float)nLightPointsElapsed / (float)CLOCKS_PER_SEC);

	// Setup vertex colors for non-lightmapped mode.
	ActivateSubTask("Lighting Vertices");

	uint32 nVertexStart = clock();

	if(!SetVertexColors())
	{
		DrawStatusText(eST_Error, "SetVertexColors failed.");
		if (pTable) { delete[] *pTable; *pTable = NULL; }
		Term();
		return false;
	}

	uint32 nVertexElapsed = clock() - nVertexStart;
	DrawStatusText(eST_Normal, "Vertex colors took %.2f seconds to generate", (float)nVertexElapsed / (float)CLOCKS_PER_SEC);

	if(!g_pGlobs->m_bVerticesOnly)
	{
		// Setup WorldModels with their regular info.
		SetupWorldModels();

		ActivateSubTask("Base Lightmaps");

		uint32 nBaseLMStart = clock();

		if(!CalculateLightFrame())
		{			
			if (pTable) { delete[] *pTable; *pTable = NULL; }
			Term();
			return false;
		}
		uint32 nBaseLMElapsed = clock() - nBaseLMStart;
		DrawStatusText(eST_Normal, "Base lightmaps took %.2f seconds to generate", (float)nBaseLMElapsed / (float)CLOCKS_PER_SEC);

	}

	// Now build the light animations.
	if(g_pGlobs->m_bLightAnimations)
	{
		uint32 nLGStart = clock();

		if (!BuildLightGroups(Dims))
		{
			if (pTable) { delete[] *pTable; *pTable = NULL; }
			Term();
			return false;
		}

		uint32 nLGElapsed = clock() - nLGStart;
		DrawStatusText(eST_Normal, "Lightgroups took %.2f seconds to generate", (float)nLGElapsed / (float)CLOCKS_PER_SEC);
	}

	CollapseUniformLightMaps();
	AdaptiveDownsampleLightMaps();

	Term();
	return true;
}

namespace
{
	struct SPolyRefKey
	{
		uint32 m_iWorld;
		uint32 m_iPoly;

		bool operator<(const SPolyRefKey &cOther) const
		{
			if (m_iWorld != cOther.m_iWorld)
				return m_iWorld < cOther.m_iWorld;
			return m_iPoly < cOther.m_iPoly;
		}
	};

	bool IsUniformLightMapRLE(const CPreLightMap *pLM, uint32 nMaxChannelDelta, LM_DATA aOutAvg[3])
	{
		if (!pLM || pLM->m_Width == 0 || pLM->m_Height == 0)
			return false;

		const uint64 nExpectedPixels = (uint64)pLM->m_Width * (uint64)pLM->m_Height;
		if (nExpectedPixels <= 1)
			return false;

		const uint32 nDataSize = pLM->m_Data.GetSize();
		const uint8 *pData = pLM->m_Data.GetArray();
		if (!pData || nDataSize == 0)
			return false;

		uint32 minR = 255, minG = 255, minB = 255;
		uint32 maxR = 0,   maxG = 0,   maxB = 0;
		unsigned long long sumR = 0, sumG = 0, sumB = 0;
		uint64 nSeenPixels = 0;
		uint32 nPos = 0;

		while (nPos < nDataSize)
		{
			uint8 nTag = pData[nPos++];
			bool bIsRun = (nTag & 0x80) != 0;
			uint32 nLen = (uint32)(nTag & 0x7Fu) + 1u;

			if (bIsRun)
			{
				if (nPos + 3 > nDataSize)
					return false;

				uint32 r = pData[nPos];
				uint32 g = pData[nPos + 1];
				uint32 b = pData[nPos + 2];
				nPos += 3;

				if (r < minR) minR = r; if (r > maxR) maxR = r;
				if (g < minG) minG = g; if (g > maxG) maxG = g;
				if (b < minB) minB = b; if (b > maxB) maxB = b;
				if ((maxR - minR) > nMaxChannelDelta ||
					(maxG - minG) > nMaxChannelDelta ||
					(maxB - minB) > nMaxChannelDelta)
				{
					return false;
				}

				sumR += (unsigned long long)r * nLen;
				sumG += (unsigned long long)g * nLen;
				sumB += (unsigned long long)b * nLen;
				nSeenPixels += nLen;
			}
			else
			{
				if (nPos + nLen * 3 > nDataSize)
					return false;

				for (uint32 i = 0; i < nLen; ++i)
				{
					uint32 r = pData[nPos];
					uint32 g = pData[nPos + 1];
					uint32 b = pData[nPos + 2];
					nPos += 3;

					if (r < minR) minR = r; if (r > maxR) maxR = r;
					if (g < minG) minG = g; if (g > maxG) maxG = g;
					if (b < minB) minB = b; if (b > maxB) maxB = b;
					if ((maxR - minR) > nMaxChannelDelta ||
						(maxG - minG) > nMaxChannelDelta ||
						(maxB - minB) > nMaxChannelDelta)
					{
						return false;
					}

					sumR += r;
					sumG += g;
					sumB += b;
				}
				nSeenPixels += nLen;
			}
		}

		if (nSeenPixels != nExpectedPixels || nSeenPixels == 0)
			return false;

		aOutAvg[0] = (LM_DATA)((sumR + nSeenPixels / 2) / nSeenPixels);
		aOutAvg[1] = (LM_DATA)((sumG + nSeenPixels / 2) / nSeenPixels);
		aOutAvg[2] = (LM_DATA)((sumB + nSeenPixels / 2) / nSeenPixels);
		return true;
	}

	void CollectLightGroupPolyKeys(const CPreMainWorld *pWorld, std::vector<SPolyRefKey> &aOutLGPolies)
	{
		aOutLGPolies.clear();
		if (!pWorld)
			return;

		for (uint32 iGroup = 0; iGroup < pWorld->m_aLightGroups.size(); ++iGroup)
		{
			const CPreLightGroup *pGroup = pWorld->m_aLightGroups[iGroup];
			if (!pGroup)
				continue;

			const CPreLightGroup::TPolyDataList &aGroupPolies = pGroup->GetPolyData();
			for (uint32 iPolyData = 0; iPolyData < aGroupPolies.size(); ++iPolyData)
			{
				if (!aGroupPolies[iPolyData].m_pLightmap)
					continue;

				SPolyRefKey key;
				key.m_iWorld = aGroupPolies[iPolyData].m_hPoly.m_iWorld;
				key.m_iPoly = aGroupPolies[iPolyData].m_hPoly.m_iPoly;
				aOutLGPolies.push_back(key);
			}
		}
		std::sort(aOutLGPolies.begin(), aOutLGPolies.end());
	}

	struct SAdaptiveLMJobState
	{
		CPreMainWorld *m_pWorld;
		CPreLightAnim *m_pBaseAnim;
		CPreLightFrame *m_pBaseFrame;
		const std::vector<SPolyRefKey> *m_pLGPolies;
		uint32 m_nNumPolies;
		uint32 m_nNextPoly;
		void *m_pCS;
		uint32 m_nOptimizedPolies;
		uint64 m_nOrigTexels;
		uint64 m_nFinalTexels;
	};

	void AdaptiveDownsampleWorker(void *pUser)
	{
		SAdaptiveLMJobState *pState = (SAdaptiveLMJobState *)pUser;
		std::vector<LM_DATA> origRGB(LIGHTMAP_MAX_TOTAL_PIXELS * 3u);
		std::vector<LM_DATA> downRGB;
		const uint32 k_nBatchSize = 64u;

		while (true)
		{
			uint32 nBegin = 0, nEnd = 0;
			thd_EnterCriticalSection(pState->m_pCS);
			if (pState->m_nNextPoly < pState->m_nNumPolies)
			{
				nBegin = pState->m_nNextPoly;
				nEnd = nBegin + k_nBatchSize;
				if (nEnd > pState->m_nNumPolies)
					nEnd = pState->m_nNumPolies;
				pState->m_nNextPoly = nEnd;
			}
			thd_LeaveCriticalSection(pState->m_pCS);

			if (nBegin >= nEnd)
				break;

			uint32 nLocalOpt = 0;
			uint64 nLocalOrigTexels = 0;
			uint64 nLocalFinalTexels = 0;

			for (uint32 iPoly = nBegin; iPoly < nEnd; ++iPoly)
			{
				CPreLightMap *pLM = pState->m_pBaseFrame->m_PolyMaps[iPoly];
				if (!pLM)
					continue;

				const uint32 origW = pLM->m_Width;
				const uint32 origH = pLM->m_Height;
				const uint64 nPolyTexels = (uint64)origW * (uint64)origH;
				nLocalOrigTexels += nPolyTexels;

				if (nPolyTexels <= 1ull)
				{
					nLocalFinalTexels += nPolyTexels;
					continue;
				}

				const CPrePolyRef &cRef = pState->m_pBaseAnim->m_Polies[iPoly];
				SPolyRefKey key;
				key.m_iWorld = cRef.m_iWorld;
				key.m_iPoly = cRef.m_iPoly;
				if (!pState->m_pLGPolies->empty() &&
					std::binary_search(pState->m_pLGPolies->begin(), pState->m_pLGPolies->end(), key))
				{
					nLocalFinalTexels += nPolyTexels;
					continue;
				}

				if (!pLM->Decompress(&origRGB[0]))
				{
					nLocalFinalTexels += nPolyTexels;
					continue;
				}

				uint32 newW = origW, newH = origH;
				if (!CPreLightMap::ComputeAdaptiveDownsample(&origRGB[0], origW, origH, newW, newH, downRGB))
				{
					nLocalFinalTexels += nPolyTexels;
					continue;
				}

				if (pLM->Compress(newW, newH, &downRGB[0]))
				{
					CPrePoly *pPoly = pState->m_pWorld->GetLMPoly(&cRef);
					if (pPoly)
					{
						pPoly->m_OrigLMWidth = (uint16)origW;
						pPoly->m_OrigLMHeight = (uint16)origH;
						pPoly->m_LMWidth = (uint16)newW;
						pPoly->m_LMHeight = (uint16)newH;
					}
					++nLocalOpt;
					nLocalFinalTexels += (uint64)newW * (uint64)newH;
				}
				else
				{
					nLocalFinalTexels += nPolyTexels;
				}
			}

			thd_EnterCriticalSection(pState->m_pCS);
			pState->m_nOptimizedPolies += nLocalOpt;
			pState->m_nOrigTexels += nLocalOrigTexels;
			pState->m_nFinalTexels += nLocalFinalTexels;
			thd_LeaveCriticalSection(pState->m_pCS);
		}
	}
}

void CLightMapMaker::CollapseUniformLightMaps()
{
	const uint32 k_nUniformLMChannelThreshold = 2;

	if (!m_pWorld || m_pWorld->m_LightAnims.GetSize() == 0)
		return;

	CPreLightAnim *pBaseAnim = m_pWorld->m_LightAnims[0];
	if (!pBaseAnim || pBaseAnim->m_Frames.GetSize() != 1 || !pBaseAnim->m_Frames[0])
		return;

	CPreLightFrame *pBaseFrame = pBaseAnim->m_Frames[0];
	const uint32 nNumPolies = pBaseAnim->m_Polies.GetSize();
	if (pBaseFrame->m_PolyMaps.GetSize() != nNumPolies || nNumPolies == 0)
		return;

	// Polies animated by a LightGroup lightmap must retain original base dimensions (LGSubLightmap requirement).
	std::vector<SPolyRefKey> aLGPolies;
	CollectLightGroupPolyKeys(m_pWorld, aLGPolies);

	uint32 nCollapsedPolies = 0;
	uint64 nOrigTexels = 0;
	uint64 nFinalTexels = 0;

	for (uint32 iPoly = 0; iPoly < nNumPolies; ++iPoly)
	{
		CPreLightMap *pLM = pBaseFrame->m_PolyMaps[iPoly];
		if (!pLM)
			continue;

		const uint64 nPolyTexels = (uint64)pLM->m_Width * (uint64)pLM->m_Height;
		nOrigTexels += nPolyTexels;
		if (nPolyTexels <= 1)
		{
			nFinalTexels += nPolyTexels;
			continue;
		}

		const CPrePolyRef &cRef = pBaseAnim->m_Polies[iPoly];
		SPolyRefKey key;
		key.m_iWorld = cRef.m_iWorld;
		key.m_iPoly = cRef.m_iPoly;
		if (!aLGPolies.empty() && std::binary_search(aLGPolies.begin(), aLGPolies.end(), key))
		{
			nFinalTexels += nPolyTexels;
			continue;
		}

		LM_DATA aAvg[3];
		if (!IsUniformLightMapRLE(pLM, k_nUniformLMChannelThreshold, aAvg))
		{
			nFinalTexels += nPolyTexels;
			continue;
		}

		if (pLM->Compress(1, 1, aAvg))
		{
			CPrePoly *pPoly = m_pWorld->GetLMPoly(&cRef);
			if (pPoly)
			{
				pPoly->m_LMWidth = 1;
				pPoly->m_LMHeight = 1;
			}
			++nCollapsedPolies;
			nFinalTexels += 1;
		}
		else
		{
			nFinalTexels += nPolyTexels;
		}
	}

	const uint32 nSavedPct = (nOrigTexels > 0)
		? (uint32)(((nOrigTexels - nFinalTexels) * 100ull) / nOrigTexels)
		: 0;
	DrawStatusText(eST_Normal, "Uniform lightmaps collapsed: %u / %u polies (texels %I64u -> %I64u, %u%% saved)",
		nCollapsedPolies, nNumPolies, nOrigTexels, nFinalTexels, nSavedPct);
}

void CLightMapMaker::AdaptiveDownsampleLightMaps()
{
	if (!m_pWorld || m_pWorld->m_LightAnims.GetSize() == 0)
		return;

	CPreLightAnim *pBaseAnim = m_pWorld->m_LightAnims[0];
	if (!pBaseAnim || pBaseAnim->m_Frames.GetSize() != 1 || !pBaseAnim->m_Frames[0])
		return;

	CPreLightFrame *pBaseFrame = pBaseAnim->m_Frames[0];
	const uint32 nNumPolies = pBaseAnim->m_Polies.GetSize();
	if (pBaseFrame->m_PolyMaps.GetSize() != nNumPolies || nNumPolies == 0)
		return;

	std::vector<SPolyRefKey> aLGPolies;
	CollectLightGroupPolyKeys(m_pWorld, aLGPolies);

	void *pCS = thd_CreateCriticalSection();
	if (!pCS)
		return;

	SAdaptiveLMJobState state;
	state.m_pWorld = m_pWorld;
	state.m_pBaseAnim = pBaseAnim;
	state.m_pBaseFrame = pBaseFrame;
	state.m_pLGPolies = &aLGPolies;
	state.m_nNumPolies = nNumPolies;
	state.m_nNextPoly = 0;
	state.m_pCS = pCS;
	state.m_nOptimizedPolies = 0;
	state.m_nOrigTexels = 0;
	state.m_nFinalTexels = 0;

	const uint32 nChunks = (nNumPolies + 63u) / 64u;
	const uint32 nThreads = thd_ResolveThreadCount(g_pGlobs->m_nThreads, nChunks, MAX_THREADS);
	thd_RunWorkers(AdaptiveDownsampleWorker, &state, nThreads);

	thd_DeleteCriticalSection(pCS);

	const uint32 nSavedPct = (state.m_nOrigTexels > 0)
		? (uint32)(((state.m_nOrigTexels - state.m_nFinalTexels) * 100ull) / state.m_nOrigTexels)
		: 0;
	DrawStatusText(eST_Normal, "Adaptive lightmaps downsampled: %u / %u polies (texels %I64u -> %I64u, %u%% saved)",
		state.m_nOptimizedPolies, nNumPolies, state.m_nOrigTexels, state.m_nFinalTexels, nSavedPct);
}


bool CLightMapMaker::BuildLightGroups(const LightTable &Dims)
{
	uint32 nCurObject;

	//while building lightgroups we shouldn't add the per brush ambient since they
	//are entirely additive
	m_bApplyBrushAmbient = false;

	uint32 nNumLightGroups = 0;
	for (nCurObject = 0; nCurObject < m_pWorld->m_Objects.GetSize(); ++nCurObject)
	{
		CBaseEditObj *pCurObject = m_pWorld->m_Objects[nCurObject];

		// We're only looking for lightgroup objects...
		if (IsLightGroupObject(pCurObject))
			++nNumLightGroups;
	}

	if (!nNumLightGroups)
		return true;

	const bool bHasBSP = (m_LightingBSP.GetNumNodes() > 0);
	CLightBSPStack* pStack = bHasBSP ? m_LightingBSP.CreateStack() : NULL;
	if(bHasBSP && !pStack)
	{
		m_bApplyBrushAmbient = true;
		return false;
	}


	// Turn off the ambient light
	m_AmbientLight.Init();

	uint32 nNumLightGroupsProcessed = 0;

	for (nCurObject = 0; nCurObject < m_pWorld->m_Objects.GetSize(); ++nCurObject)
	{
		CBaseEditObj *pCurObject = m_pWorld->m_Objects[nCurObject];

		// We're only looking for lightgroup objects...
		if (!IsLightGroupObject(pCurObject))
			continue;

		// Tell the user about our status
		++nNumLightGroupsProcessed;

		char pszBuffer[512];
		LTSNPrintF(pszBuffer, sizeof(pszBuffer), "Light Group %d of %d", nNumLightGroupsProcessed, nNumLightGroups);
		ActivateSubTask(pszBuffer);

		// Make a new group
		CPreLightGroup *pLightGroup = new CPreLightGroup;
		if (!pLightGroup)
			continue;
		pLightGroup->SetName(pCurObject->GetName());

		// Use the new group
		m_pCurLightGroup = pLightGroup;

		// Collect the lights in this group
		GetLightDefs();

		// Figure out the color of this group
		LTVector vColor;
		vColor.Init();
		for (uint32 nCurLight = 0; nCurLight < m_LightDefs.GetSize(); ++nCurLight)
		{
			CLightDef *pCurLight = m_LightDefs[nCurLight];
			
			vColor += pCurLight->m_InnerColor;
		}

		float fLargest = vColor.x;
		if (vColor.y > fLargest)
			fLargest = vColor.y;
		if (vColor.z > fLargest)
			fLargest = vColor.z;
		
		// Don't allow black light groups
		if (fLargest < 0.001f)
		{
			delete pLightGroup;
			m_pCurLightGroup = 0;
			continue;
		}

		vColor /= fLargest;

		pLightGroup->SetColor(vColor);

		// Calculate the lighting for this group
		if (!CalculateLightGroupData(Dims, pStack))
		{
			delete pLightGroup;
			m_pCurLightGroup = 0;
			continue;
		}

		// Add it to the list
		m_pWorld->m_aLightGroups.push_back(pLightGroup);
	}

	// Clear out the current light group out of paranoia
	m_pCurLightGroup = 0;

	//reenable the per brush ambient
	m_bApplyBrushAmbient = true;

	if (pStack)
		m_LightingBSP.FreeStack(pStack);

	return true;
}

void CLightMapMaker::ThreadCB(void *pUser)
{
	((CLightMapMaker*)pUser)->ThreadMain();
}


//creates the filter for the supersampled lighting. The callee is expected to free
//the allocated filter with delete[]
static PVector* CreateSubSampleFilter(uint32 nNumSamplesX, uint32 nNumSamplesY, uint32& nFilterSize)
{
	// Generate a symmetric periodic [0, 1) x [0, 1) lattice so axis offsets
	// (x/M, 0) and (0, y/M) are sampled uniformly without directional gaps.
	const uint32 nSideX = (nNumSamplesX == 0 || nNumSamplesY == 0) ? 1u : (nNumSamplesX + 1u);
	const uint32 nSideY = (nNumSamplesX == 0 || nNumSamplesY == 0) ? 1u : (nNumSamplesY + 1u);

	nFilterSize = nSideX * nSideY;

	PVector* pvFilter = new PVector[nFilterSize];
	if(pvFilter == NULL)
	{
		nFilterSize = 0;
		return NULL;
	}

	uint32 nOutIdx = 0;
	for(uint32 nCurrY = 0; nCurrY < nSideY; nCurrY++)
	{
		const float fY = (float)nCurrY / (float)nSideY;
		for(uint32 nCurrX = 0; nCurrX < nSideX; nCurrX++)
		{
			const float fX = (float)nCurrX / (float)nSideX;
			pvFilter[nOutIdx++].Init(fX, fY, 1.0f);
		}
	}

	return pvFilter;
}

void CLightMapMaker::ThreadMain()
{
	//a pointer to the filter used for supersampling
	PVector*	pvFilter	= NULL;
	uint32		nFilterSize = 0;

	//create the stack that will be used for ray intersections
	CLightBSPStack *pStack = m_LightingBSP.CreateStack();

	if(!pStack)
	{
		return;
	}

	//if we are going to use super sampling, we need to create the filter
	if(g_pGlobs->m_bLMSuperSample)
	{
		uint32 nNumSamplesX			= g_pGlobs->m_nLMNumSamplesOnSide;
		uint32 nNumSamplesY			= g_pGlobs->m_nLMNumSamplesOnSide;

		 pvFilter = CreateSubSampleFilter(nNumSamplesX, nNumSamplesY, nFilterSize);

		 //make sure this worked. If it didn't we are in low memory conditions
		 if(pvFilter == NULL)
		 {
			 ThreadSignalError();
			 m_LightingBSP.FreeStack(pStack);
			 return;
		 }

	}

	uint32 iPoly;
	TPlaneList cEdgePlanes;
	TPlaneCountList cEdgeCounts;
	CFullLightMap cThreadLightMap;

	// Get polies to light..
	while(ThreadGetNextJob(iPoly))
	{
		//the success of lighting the polygon
		bool bStatus = true;

		//see if we want to use super sampling to generate our lightmaps
		if(g_pGlobs->m_bLMSuperSample)
		{
			bStatus = ThreadLightPolySuperSample(iPoly, nFilterSize, pvFilter, pStack, cEdgePlanes, cEdgeCounts, &cThreadLightMap);
		}
		else
		{
			//we want to use the old fashioned way
			bStatus = (ThreadLightPoly(iPoly, pStack, cEdgePlanes, cEdgeCounts, &cThreadLightMap)) ? true : false;
		}

		//check the status to see if we need to bail
		if(bStatus == false)
		{
			ThreadSignalError();
			break;
		}
	}

	//need to clean up the filter if we made one
	delete [] pvFilter;

	m_LightingBSP.FreeStack(pStack);
}


bool CLightMapMaker::ThreadLightPoly(uint32 iPoly, CLightBSPStack* pStack, TPlaneList &cEdgePlanes, TPlaneCountList &cEdgeCounts, CFullLightMap* pLightMap)
{
	CPrePoly				*pPoly;
	PVector					colorSum;
	PVector					shade;
	CPreLightMap			*pPreLightMap;
	GenListPos				lightPos;
	CLightDef*				pLightList[MAX_LIGHTS_PER_POLYGON];


	pPoly = m_pWorld->GetLMPoly(&m_pCurAnim->m_Polies[iPoly]);
	if(!pPoly)
		return false;

	if(!ShouldLightmap(pPoly))
		return true;

	// Make the output lightmap.
	pPreLightMap = m_pCurFrame->m_PolyMaps[iPoly];

	// Figure out how big this poly's lightmaps are.
	GetPolyLightmapSize(pPoly);

	// Setup the lightmap..
	
	if(!InitPolygonFullLightMap(pPoly, pLightMap))
		return false;

	ASSERT(LTDIFF(pLightMap->m_Width, pPoly->m_LMWidth) < 2 && 
		LTDIFF(pLightMap->m_Height, pPoly->m_LMHeight) < 2);

	//if this polygon is receiving lights, we need to calculate the positions and light them
	if(pPoly->GetSurfaceFlags() & SURF_RECEIVELIGHT)
	{
		// Make a list of lights that affect this poly.
		// We do this before calling ComputeLighmapPixelPositions so we can avoid calling
		// it if possible. This speeds up lightmap animations a lot because 
		// most of them only affect a few polies.
		uint32 nNumLights = CalcLightsTouchingPoly(pPoly, pLightMap, pLightList, MAX_LIGHTS_PER_POLYGON);

		// Light it
		if(!ApplyLightsToPoly(pPoly, pLightMap, nNumLights, pLightList, pStack, cEdgePlanes, cEdgeCounts))
			return false;
	}

	// Convert..
	return FinishLightMap(iPoly, pLightMap);
}

bool CLightMapMaker::ThreadGetNextJob(uint32 &iPoly)
{
	bool bRet;

	if(!m_ThreadCS)
		return false;

	bRet = true;

	thd_EnterCriticalSection(m_ThreadCS);
		
		if(m_bThreadError || !m_pCurAnim)
		{
			bRet = false;
		}
		else if(m_iCurThreadPoly < m_pCurAnim->m_Polies.GetSize())
		{
			uint32 nTotalPolies = m_pCurAnim->m_Polies.GetSize();
			iPoly = m_iCurThreadPoly;
			m_iCurThreadPoly++;

			// Throttle UI progress updates to percentage boundaries
			int32 nPct = (int32)(((uint64)m_iCurThreadPoly * 100) / nTotalPolies);
			if(nPct != m_nLastProgressPct)
			{
				m_nLastProgressPct = nPct;
				SetProgressBar((float)m_iCurThreadPoly / nTotalPolies);
			}
			
			bRet = true;
		}
		else
		{
			bRet = false;
		}
	
	thd_LeaveCriticalSection(m_ThreadCS);

	return bRet;
}


void CLightMapMaker::ThreadSignalError()
{
	if(!m_ThreadCS)
		return;

	thd_EnterCriticalSection(m_ThreadCS);
		m_bThreadError = true;
	thd_LeaveCriticalSection(m_ThreadCS);
}

static inline uint32 CanonFloatBits(float f)
{
	uint32 u = 0;
	memcpy(&u, &f, 4);
	return (u == 0x80000000u) ? 0u : u;
}

static inline uint64 MixHash64(uint64 h, uint32 v)
{
	h ^= (uint64)v;
	h *= 1099511628211ULL;
	return h;
}

void CLightMapMaker::BuildPolyPlaneIndex()
{
	m_PoliesByPlaneDist.clear();
	m_CachedPolyEdgePlanes.clear();
	if (!m_pWorld)
		return;

	static const uint32 k_nSkipEdgeSurfFlags =
		SURF_INVISIBLE | SURF_SKY | SURF_NONEXISTENT |
		SURF_VISBLOCKER | SURF_PHYSICSBLOCKER | SURF_PARTICLEBLOCKER | SURF_RBSPLITTER;

	std::vector<const CPrePoly*> indexPolies;
	for (uint32 iModel = 0; iModel < m_pWorld->m_WorldModels.GetSize(); ++iModel)
	{
		CPreWorld *pModel = m_pWorld->m_WorldModels[iModel];
		if (!pModel || (pModel->m_WorldInfoFlags & WIF_VISBSP))
			continue;
		for (GPOS pos = pModel->m_Polies; pos; )
		{
			const CPrePoly *pPoly = pModel->m_Polies.GetNext(pos);
			if (!pPoly || pPoly->NumVerts() < 3)
				continue;
			// Unsplit brush polies (including PP_PHYSICSONLY) already represent the full coplanar surface,
			// but skip invisible/sky/blocker surfaces so they never count as valid lightmap neighbors.
			if (pPoly->GetPPFlags() & PP_LM_SPLIT)
				continue;
			if (pPoly->GetSurfaceFlags() & k_nSkipEdgeSurfFlags)
				continue;
			pPoly->CalcExtents(1.0f);
			indexPolies.push_back(pPoly);
		}
	}

	const uint32 nCount = (uint32)indexPolies.size();
	if (nCount == 0)
		return;

	uint32 bucketCount = 1024;
	while (bucketCount < nCount * 2)
		bucketCount <<= 1;
	const uint32 bucketMask = bucketCount - 1;

	std::vector<uint32> buckets(bucketCount, 0xFFFFFFFFu);
	std::vector<uint32> nextEntry;
	nextEntry.reserve(nCount);
	m_PoliesByPlaneDist.reserve(nCount);
	m_CachedPolyEdgePlanes.reserve(nCount * 4);

	TPlaneList tmpEdges;
	tmpEdges.reserve(16);

	for (uint32 i = 0; i < nCount; ++i)
	{
		const CPrePoly *pPoly = indexPolies[i];
		tmpEdges.clear();
		const uint32 nEdges = AddPolyEdgesToList(pPoly, &tmpEdges);
		if (nEdges < 3)
			continue;

		const LTPlane *pPlane = pPoly->GetPlane();
		uint64 h = 14695981039346656037ULL;
		h = MixHash64(h, CanonFloatBits(pPlane->m_Dist));
		h = MixHash64(h, CanonFloatBits(pPlane->m_Normal.x));
		h = MixHash64(h, CanonFloatBits(pPlane->m_Normal.y));
		h = MixHash64(h, CanonFloatBits(pPlane->m_Normal.z));
		h = MixHash64(h, pPoly->m_WorldIndex);
		h = MixHash64(h, nEdges);
		for (uint32 e = 0; e < nEdges; ++e)
		{
			const LTPlane &ep = tmpEdges[e];
			h = MixHash64(h, CanonFloatBits(ep.m_Normal.x));
			h = MixHash64(h, CanonFloatBits(ep.m_Normal.y));
			h = MixHash64(h, CanonFloatBits(ep.m_Normal.z));
			h = MixHash64(h, CanonFloatBits(ep.m_Dist));
		}

		const uint32 b = (uint32)h & bucketMask;
		uint32 matchedIdx = 0xFFFFFFFFu;
		for (uint32 cur = buckets[b]; cur != 0xFFFFFFFFu; cur = nextEntry[cur])
		{
			const SPolyPlaneEntry &entry = m_PoliesByPlaneDist[cur];
			if (entry.m_nEdgeCount != nEdges || entry.m_pPoly->m_WorldIndex != pPoly->m_WorldIndex)
				continue;
			const LTPlane *pOtherPlane = entry.m_pPoly->GetPlane();
			if (CanonFloatBits(entry.m_fDist) != CanonFloatBits(pPlane->m_Dist) ||
				CanonFloatBits(pOtherPlane->m_Normal.x) != CanonFloatBits(pPlane->m_Normal.x) ||
				CanonFloatBits(pOtherPlane->m_Normal.y) != CanonFloatBits(pPlane->m_Normal.y) ||
				CanonFloatBits(pOtherPlane->m_Normal.z) != CanonFloatBits(pPlane->m_Normal.z))
				continue;

			bool bSameEdges = true;
			for (uint32 e = 0; e < nEdges; ++e)
			{
				const LTPlane &a = m_CachedPolyEdgePlanes[entry.m_nEdgeStart + e];
				const LTPlane &ep = tmpEdges[e];
				if (CanonFloatBits(a.m_Normal.x) != CanonFloatBits(ep.m_Normal.x) ||
					CanonFloatBits(a.m_Normal.y) != CanonFloatBits(ep.m_Normal.y) ||
					CanonFloatBits(a.m_Normal.z) != CanonFloatBits(ep.m_Normal.z) ||
					CanonFloatBits(a.m_Dist) != CanonFloatBits(ep.m_Dist))
				{
					bSameEdges = false;
					break;
				}
			}
			if (bSameEdges)
			{
				matchedIdx = cur;
				break;
			}
		}

		if (matchedIdx != 0xFFFFFFFFu)
		{
			SPolyPlaneEntry &entry = m_PoliesByPlaneDist[matchedIdx];
			VEC_MIN(entry.m_vExtentsMin, entry.m_vExtentsMin, pPoly->m_vExtentsMin);
			VEC_MAX(entry.m_vExtentsMax, entry.m_vExtentsMax, pPoly->m_vExtentsMax);
			continue;
		}

		SPolyPlaneEntry entry;
		entry.m_fDist = pPlane->m_Dist;
		entry.m_pPoly = pPoly;
		entry.m_vExtentsMin = pPoly->m_vExtentsMin;
		entry.m_vExtentsMax = pPoly->m_vExtentsMax;
		entry.m_nEdgeStart = (uint32)m_CachedPolyEdgePlanes.size();
		entry.m_nEdgeCount = nEdges;
		m_CachedPolyEdgePlanes.insert(m_CachedPolyEdgePlanes.end(), tmpEdges.begin(), tmpEdges.end());

		const uint32 newIdx = (uint32)m_PoliesByPlaneDist.size();
		m_PoliesByPlaneDist.push_back(entry);
		nextEntry.push_back(buckets[b]);
		buckets[b] = newIdx;
	}

	std::sort(m_PoliesByPlaneDist.begin(), m_PoliesByPlaneDist.end());
}

//called to add all the edges of a polygon into the list. Returns the number of edges that were added
uint32 CLightMapMaker::AddPolyEdgesToList(const CPrePoly* pPoly, CLightMapMaker::TPlaneList *pEdgePlanes) const
{
	uint32 nNumEdges = 0;

	LTVector vPrevPt = pPoly->Pt(pPoly->NumVerts() - 1);
	for (uint nCurPt = 0; nCurPt < pPoly->NumVerts(); ++nCurPt)
	{
		LTVector vNextPt = pPoly->Pt(nCurPt);
		LTVector vEdge = vNextPt - vPrevPt;
		float fMag = vEdge.Mag();
		if (fMag < 0.001f)
			continue;

		vEdge /= fMag;
		LTPlane cEdgePlane(pPoly->Normal().Cross(vEdge), vNextPt);

		pEdgePlanes->push_back(cEdgePlane);
		nNumEdges++;

		vPrevPt = vNextPt;
	}

	return nNumEdges;
}

// Note : This only calculates planes for edges which don't have a neighboring poly on the same plane
void CLightMapMaker::CalcPolyEdgePlanes(const CPrePoly *pPoly, CLightMapMaker::TPlaneList *pEdgePlanes, CLightMapMaker::TPlaneCountList *pEdgeCounts, std::vector<PVector> *pEdgeMins, std::vector<PVector> *pEdgeMaxs) const
{
	const float k_fDuplicateNormalEpsilon = 0.01f;
	const float k_fDuplicateDistanceEpsilon = 0.01f;
	const float k_fSearchMargin = k_fDuplicateDistanceEpsilon * 1.05f;

	//add this polygon's edges to the list
	uint32 nNumEdges = AddPolyEdgesToList(pPoly, pEdgePlanes);

	//add this onto our index list
	pEdgeCounts->push_back(nNumEdges);
	if (pEdgeMins && pEdgeMaxs)
	{
		pEdgeMins->push_back(pPoly->m_vExtentsMin);
		pEdgeMaxs->push_back(pPoly->m_vExtentsMax);
	}

	const float fTargetDist = pPoly->GetPlane()->m_Dist;
	SPolyPlaneEntry sKey;
	sKey.m_fDist = fTargetDist - k_fSearchMargin;
	sKey.m_pPoly = NULL;

	std::vector<SPolyPlaneEntry>::const_iterator it =
		std::lower_bound(m_PoliesByPlaneDist.begin(), m_PoliesByPlaneDist.end(), sKey);

	const float fMaxDist = fTargetDist + k_fSearchMargin;
	for (; it != m_PoliesByPlaneDist.end() && it->m_fDist <= fMaxDist; ++it)
	{
		const CPrePoly *pCurPoly = it->m_pPoly;

		// Skip the poly we're actually calculating or polies from another WorldModel...
		if (pCurPoly == pPoly || pCurPoly->m_WorldIndex != pPoly->m_WorldIndex)
			continue;

		// It's not a neighbor if it doesn't overlap
		if (!((it->m_vExtentsMin.x < pPoly->m_vExtentsMax.x) && (it->m_vExtentsMax.x > pPoly->m_vExtentsMin.x) &&
			  (it->m_vExtentsMin.y < pPoly->m_vExtentsMax.y) && (it->m_vExtentsMax.y > pPoly->m_vExtentsMin.y) &&
			  (it->m_vExtentsMin.z < pPoly->m_vExtentsMax.z) && (it->m_vExtentsMax.z > pPoly->m_vExtentsMin.z)))
			continue;

		// It's not a neighbor if it's not on the same plane
		if ((fabsf(fTargetDist - it->m_fDist) > k_fDuplicateDistanceEpsilon) ||
			!pPoly->GetPlane()->m_Normal.NearlyEquals(pCurPoly->GetPlane()->m_Normal, k_fDuplicateNormalEpsilon))
			continue;

		// Skip duplicate representative of pPoly itself
		if (it->m_nEdgeCount == nNumEdges)
		{
			bool bSameAsSelf = true;
			for (uint32 e = 0; e < nNumEdges; ++e)
			{
				const LTPlane &a = m_CachedPolyEdgePlanes[it->m_nEdgeStart + e];
				const LTPlane &b = (*pEdgePlanes)[e];
				if (CanonFloatBits(a.m_Normal.x) != CanonFloatBits(b.m_Normal.x) ||
					CanonFloatBits(a.m_Normal.y) != CanonFloatBits(b.m_Normal.y) ||
					CanonFloatBits(a.m_Normal.z) != CanonFloatBits(b.m_Normal.z) ||
					CanonFloatBits(a.m_Dist) != CanonFloatBits(b.m_Dist))
				{
					bSameAsSelf = false;
					break;
				}
			}
			if (bSameAsSelf)
				continue;
		}

		// Add precomputed edge planes to the edge list
		pEdgeCounts->push_back(it->m_nEdgeCount);
		if (pEdgeMins && pEdgeMaxs)
		{
			pEdgeMins->push_back(it->m_vExtentsMin);
			pEdgeMaxs->push_back(it->m_vExtentsMax);
		}
		if (it->m_nEdgeCount > 0)
		{
			const TPlaneList::const_iterator first = m_CachedPolyEdgePlanes.begin() + it->m_nEdgeStart;
			pEdgePlanes->insert(pEdgePlanes->end(), first, first + it->m_nEdgeCount);
		}
	}
}


LTVector CLightMapMaker::MovePointIntoPoly(const LTVector &vPos, const CLightMapMaker::TPlaneList &cEdgePlanes, const CLightMapMaker::TPlaneCountList &cEdgeCounts)
{
	//some sanity checks
	assert(cEdgeCounts.size() > 0);

	uint32 nEdgeStart = 0;

	bool bHasInside = false;
	float fClosestInsideDistSqr = 1.0e12f;
	LTVector vClosestInside = vPos;

	bool bHasFallback = false;
	float fClosestFallbackDistSqr = 1.0e12f;
	LTVector vClosestFallback = vPos;

	// Determine if vPos lies inside the source polygon or any neighboring coplanar polygon;
	// otherwise iteratively push it inside along violated edge planes (with acute-corner bisector fallback).
	for (uint32 nCurrPoly = 0; nCurrPoly < cEdgeCounts.size(); nCurrPoly++)
	{
		const uint32 nEndEdge = nEdgeStart + cEdgeCounts[nCurrPoly];
		LTVector vResult = vPos;
		bool bStartOutside = false;
		bool bResultInside = false;
		LTVector vViolNormSum(0.0f, 0.0f, 0.0f);

		static const uint32 k_MaxPocsIters = 8;
		for (uint32 iter = 0; iter < k_MaxPocsIters; ++iter)
		{
			const float fInset = (iter < 2) ? 0.1f : 0.005f;
			bool bIterOutside = false;
			for (uint32 e = nEdgeStart; e < nEndEdge; ++e)
			{
				const LTPlane &edgePlane = cEdgePlanes[e];
				const float fEdgeDist = edgePlane.DistTo(vResult);
				if (fEdgeDist > -0.0001f)
				{
					if (iter == 0)
						bStartOutside = true;
					bIterOutside = true;
					vViolNormSum += edgePlane.m_Normal;
					vResult -= edgePlane.m_Normal * (fEdgeDist + fInset);
				}
			}

			if (!bIterOutside)
			{
				if (!bStartOutside)
					return vPos;
				bResultInside = true;
				break;
			}

			if (iter == (k_MaxPocsIters - 1))
			{
				const float fNormSumMagSqr = vViolNormSum.MagSqr();
				if (fNormSumMagSqr > 1e-8f)
				{
					const LTVector vBisectIn = -vViolNormSum / sqrtf(fNormSumMagSqr);
					float fStep = 0.0f;
					bool bNeedStep = false;
					for (uint32 e = nEdgeStart; e < nEndEdge; ++e)
					{
						const LTPlane &edgePlane = cEdgePlanes[e];
						const float fEdgeDist = edgePlane.DistTo(vResult);
						if (fEdgeDist > -0.0001f)
						{
							const float fInRate = -edgePlane.m_Normal.Dot(vBisectIn);
							if (fInRate > 0.02f)
							{
								const float t = (fEdgeDist + 0.02f) / fInRate;
								if (!bNeedStep || t > fStep)
								{
									fStep = t;
									bNeedStep = true;
								}
							}
						}
					}
					if (bNeedStep && fStep > 0.0f)
					{
						vResult += vBisectIn * LTMIN(fStep, 32.0f);
						for (uint32 cIter = 0; cIter < 2; ++cIter)
						{
							bool bCleanupOut = false;
							for (uint32 e = nEdgeStart; e < nEndEdge; ++e)
							{
								const LTPlane &edgePlane = cEdgePlanes[e];
								const float fEdgeDist = edgePlane.DistTo(vResult);
								if (fEdgeDist > -0.0001f)
								{
									bCleanupOut = true;
									vResult -= edgePlane.m_Normal * (fEdgeDist + 0.005f);
								}
							}
							if (!bCleanupOut)
								break;
						}
					}
				}

				bResultInside = true;
				for (uint32 e = nEdgeStart; e < nEndEdge; ++e)
				{
					if (cEdgePlanes[e].DistTo(vResult) > 0.0001f)
					{
						bResultInside = false;
						break;
					}
				}
			}
		}

		const float fDistSqr = (vResult - vPos).MagSqr();
		if (bResultInside)
		{
			if (!bHasInside || fDistSqr < fClosestInsideDistSqr)
			{
				bHasInside = true;
				fClosestInsideDistSqr = fDistSqr;
				vClosestInside = vResult;
			}
		}
		else if (!bHasInside)
		{
			if (!bHasFallback || fDistSqr < fClosestFallbackDistSqr)
			{
				bHasFallback = true;
				fClosestFallbackDistSqr = fDistSqr;
				vClosestFallback = vResult;
			}
		}

		nEdgeStart = nEndEdge;
	}

	return bHasInside ? vClosestInside : (bHasFallback ? vClosestFallback : vPos);
}


bool CLightMapMaker::ApplyLightsToPoly(
	CPrePoly *pPoly, CFullLightMap *pLightMap,
	uint32 nNumLights, CLightDef **pLights, CLightBSPStack* pStack,
	TPlaneList &cEdgePlanes, TPlaneCountList &cEdgeCounts)
{
	uint32 x, y;
	PVector dir, norm, intersection, uVectorAdd, vVectorAdd;
	PVector uRayOrigin, vRayOrigin;
	PVector rayOrigin, rayDir, vecTo;
	PVector colorAdd, *pCurMapPos, neighborSum;

	PVector polyNorm = pPoly->GetPlane()->m_Normal;

	// Precalculate increments and stuff..
	vVectorAdd = pPoly->InverseQ() * (float)m_pWorld->GetLMGridSize(pPoly);
	uVectorAdd = pPoly->InverseP() * (float)m_pWorld->GetLMGridSize(pPoly);

	//determine if we need to shift the lightmap for supersampling
	PReal fShift = GetShiftAmount(pPoly);

	vRayOrigin = pPoly->PolyO() +	pPoly->InverseP() * fShift + 
									pPoly->InverseQ() * fShift;
	
	if(pPoly->m_pWorld->m_bUsingTransform)
	{
		// Transform into the world model's space.
		MatVMul_InPlace_3x3(&pPoly->m_pWorld->m_mTransform, &uVectorAdd);
		MatVMul_InPlace_3x3(&pPoly->m_pWorld->m_mTransform, &vVectorAdd);
		vRayOrigin = pPoly->m_pWorld->m_mTransform * vRayOrigin;
	}

	//determine if we want to clip the lights falling on this polygon
	bool bClipLight = (pPoly->GetSurfaceFlags() & SURF_RECEIVESHADOWS) && m_bClipLight;

	//determine if we want static sunlight
	bool bSunlight = m_bStaticSunLight && (pPoly->GetSurfaceFlags() & SURF_RECEIVESUNLIGHT);
	if(pPoly->Normal().Dot(m_SunLightDir) > 0.0f)
	{
		bSunlight = false;
	}

	// Create the edge planes using caller's reusable scratch buffers
	cEdgePlanes.clear();
	cEdgeCounts.clear();

	CalcPolyEdgePlanes(pPoly, &cEdgePlanes, &cEdgeCounts);

	const uint32 nTotalTexels = pLightMap->m_Width * pLightMap->m_Height;
	std::vector<uint8> aValidMask(nTotalTexels, 1);
	const bool bCheckSolid = bClipLight && !m_aLightSolidWorlds.empty();
	const PReal fSolidProbeExtrude = LTMAX(g_pGlobs->m_fLMSampleExtrude, (PReal)0.05);
	const LTVector &vPolyNorm = pPoly->Normal();
	const LTPlane *pPolyPlane = pPoly->GetPlane();
	
	pCurMapPos = pLightMap->m_Map.GetArray();
	for(y=0; y < pLightMap->m_Height; y++)
	{
		uRayOrigin = vRayOrigin;
		
		for(x=0; x < pLightMap->m_Width; x++)
		{
			const LTVector vIntersectPos = MovePointIntoPoly(uRayOrigin, cEdgePlanes, cEdgeCounts);
			bool bInSolid = false;
			if (bCheckSolid)
			{
				const LTVector vPlanePos = vIntersectPos - vPolyNorm * DIST_TO_PLANE(vIntersectPos, *pPolyPlane);
				const LTVector vProbePos = vPlanePos + vPolyNorm * fSolidProbeExtrude;
				bInSolid = IsPointInWorldSolid(vProbePos);
			}

			if (bInSolid)
			{
				aValidMask[y * pLightMap->m_Width + x] = 0;
			}
			else
			{
				LTVector vResult = LightDirectionalPoint(
					vIntersectPos, uRayOrigin, pPoly, 
					bSunlight, bClipLight, 
					pLights, nNumLights, pStack);

				*pCurMapPos += vResult;
			}
			
			uRayOrigin += uVectorAdd;
			++pCurMapPos;
		}

		vRayOrigin += vVectorAdd;
	}

	if (bCheckSolid)
	{
		InpaintSolidLightmapTexels(*pLightMap, aValidMask);
	}

	return true;
}

bool CLightMapMaker::CalculateLightFrame()
{
	if(!m_pCurAnim || !m_pCurFrame || !m_ThreadCS)
	{
		ASSERT(false);
		return false;
	}

	// Create only the compressed output objects; working CFullLightMaps live per worker thread.
	if(!m_pCurFrame->m_PolyMaps.SetSizeInit2(m_pCurAnim->m_Polies.GetSize(), NULL) ||
		!AllocateArray(m_pCurFrame->m_PolyMaps, (CPreLightMap*)NULL))
	{
		DeleteAndClearArray(m_pCurFrame->m_PolyMaps);
		return false;
	}

	
	// Pre-populate world model poly index tables before workers call FindPolyByIndex().
	if(m_pWorld)
	{
		for(uint32 nWorld = 0; nWorld < m_pWorld->m_WorldModels.GetSize(); ++nWorld)
		{
			m_pWorld->m_WorldModels[nWorld]->SetPolyWorldIndices();
		}
	}

	if(m_GPUBaker.IsReady())
	{
		if(CalculateLightFrameGPU())
		{
			return true;
		}
		DrawStatusText(eST_Warning, "GPU Base Lightmaps failed (%s); falling back to CPU", m_GPUBaker.GetLastError().c_str());
		m_GPUBaker.Shutdown();
	}

	// Spawn each thread.  Each thread will ask for a poly and provide notification
	// when it's done.
	m_iCurThreadPoly = 0;
	m_nLastProgressPct = -1;
	m_bThreadError = false;

	uint32 nNumPolies = m_pCurAnim->m_Polies.GetSize();
	uint32 nThreads = thd_ResolveThreadCount(g_pGlobs->m_nThreads, nNumPolies, MAX_THREADS);
	thd_RunWorkers(ThreadCB, this, nThreads);

	return !m_bThreadError;
}

// Changes a lightmap from raw color data to shades of grey based on a normalized color
void NormalizeLightmap(CPreLightMap *pLightmap, const LTVector &vColor)
{
	if (!pLightmap || pLightmap->m_Width == 0 || pLightmap->m_Height == 0 ||
		pLightmap->m_Width > LIGHTMAP_MAX_PIXELS_I || pLightmap->m_Height > LIGHTMAP_MAX_PIXELS_I)
	{
		return;
	}

	// Decompress it
	std::vector<LM_DATA> aDecompBuffer(LIGHTMAP_MAX_TOTAL_PIXELS * 3, 0);
	if (!pLightmap->Decompress(&aDecompBuffer[0]))
		return;

	LM_DATA *pCurData = &aDecompBuffer[0];
	LM_DATA *pEndOfData = pCurData + (size_t)pLightmap->m_Width * (size_t)pLightmap->m_Height * 3u;
	for (; pCurData != pEndOfData; pCurData += 3)
	{
		LTVector vLMColor((float)pCurData[0], (float)pCurData[1], (float)pCurData[2]);
		float fIntensity = vLMColor.Dot(vColor);
		pCurData[0] = pCurData[1] = pCurData[2] = RoundFloatToU8(fIntensity);
	}

	// Re-compress it
	pLightmap->Compress(pLightmap->m_Width, pLightmap->m_Height, &aDecompBuffer[0]);
}

bool CLightMapMaker::CalculateLightGroupLightGrid(const LightTable &Dims, const LTVector &vNormalizedColor)
{
	// Create the raw data
	LTVector *pRawData = NULL;
	if (!CreateLightGrid(Dims, &pRawData, false))
		return false;

	// Convert the raw data into byte intensities
	uint32 nNumSamples = Dims.m_FullLookupSize;
	if (nNumSamples == 0 || !pRawData)
	{
		delete[] pRawData;
		CPreLightGroup::SLightGrid &cLightGrid = m_pCurLightGroup->GetLightGrid();
		cLightGrid.m_vOffset.Init(0, 0, 0);
		cLightGrid.m_vSize.Init(0, 0, 0);
		return true;
	}

	uint8 *pCookedData = new uint8[nNumSamples];
	if (!pCookedData)
	{
		delete[] pRawData;
		return false;
	}
	LTVector *pRawFinger = pRawData;
	uint8 *pCookedFinger = pCookedData;
	LTVector *pRawEnd = &pRawData[nNumSamples];
	for (; pRawFinger != pRawEnd; ++pRawFinger, ++pCookedFinger)
	{
		float fIntensity = pRawFinger->Dot(vNormalizedColor);
		*pCookedFinger = RoundFloatToU8(fIntensity);
	}

	// Ok, we're done with the raw data now...
	delete[] pRawData;
	pRawData = 0;

	// Get the bounds of the data
	uint32 nMinX = Dims.m_LookupSize[0], nMaxX = 0;
	uint32 nMinY = Dims.m_LookupSize[1], nMaxY = 0;
	uint32 nMinZ = Dims.m_LookupSize[2], nMaxZ = 0;
	pCookedFinger = pCookedData;
	for (uint32 nCurZ = 0; nCurZ < Dims.m_LookupSize[2]; ++nCurZ)
	{
		for (uint32 nCurY = 0; nCurY < Dims.m_LookupSize[1]; ++nCurY)
		{
			for (uint32 nCurX = 0; nCurX < Dims.m_LookupSize[0]; ++nCurX, ++pCookedFinger)
			{
				if (*pCookedFinger == 0)
					continue;

				nMinX = LTMIN(nMinX, nCurX);
				nMaxX = LTMAX(nMaxX, nCurX);
				nMinY = LTMIN(nMinY, nCurY);
				nMaxY = LTMAX(nMaxY, nCurY);
				nMinZ = LTMIN(nMinZ, nCurZ);
				nMaxZ = LTMAX(nMaxZ, nCurZ);
			}
		}
	}

	// Set up the final data
	CPreLightGroup::SLightGrid &cLightGrid = m_pCurLightGroup->GetLightGrid();

	// Check for an empty set
	if ((nMinX > nMaxX) || (nMinY > nMaxY) || (nMinZ > nMaxZ))
	{
		cLightGrid.m_vOffset.Init(0,0,0);
		cLightGrid.m_vSize.Init(0,0,0);
		delete[] pCookedData;
		return true;
	}

	// Set up the bounds
	cLightGrid.m_vOffset.Init(nMinX, nMinY, nMinZ);
	cLightGrid.m_vSize.Init(nMaxX - nMinX + 1, nMaxY - nMinY + 1, nMaxZ - nMinZ + 1);

	// Allocate the data
	ASSERT(cLightGrid.m_pSamples == 0);
	const uint64 nLGSamples64 = (uint64)cLightGrid.m_vSize.x * (uint64)cLightGrid.m_vSize.y * (uint64)cLightGrid.m_vSize.z;
	if (nLGSamples64 > (uint64)nNumSamples || nLGSamples64 > 0xFFFFFFFFULL)
	{
		cLightGrid.m_vOffset.Init(0, 0, 0);
		cLightGrid.m_vSize.Init(0, 0, 0);
		delete[] pCookedData;
		return false;
	}
	cLightGrid.m_pSamples = new uint8[(size_t)nLGSamples64];
	if (!cLightGrid.m_pSamples)
	{
		cLightGrid.m_vOffset.Init(0, 0, 0);
		cLightGrid.m_vSize.Init(0, 0, 0);
		delete[] pCookedData;
		return false;
	}

	// Copy it into place
	uint32 nYStride = Dims.m_LookupSize[0];
	uint32 nZStride = Dims.m_LookupSize[1] * nYStride;
	uint8 *pZLine = &pCookedData[nZStride * nMinZ];
	uint8 *pSampleFinger = cLightGrid.m_pSamples;
	for (uint32 nCopyZ = nMinZ; nCopyZ <= nMaxZ; ++nCopyZ)
	{
		uint8 *pYLine = &pZLine[nYStride * nMinY];
		for (uint32 nCopyY = nMinY; nCopyY <= nMaxY; ++nCopyY)
		{
			ASSERT((&pSampleFinger[cLightGrid.m_vSize.x] <= &cLightGrid.m_pSamples[cLightGrid.GetTotalSampleCount()]) &&
				(&pYLine[nMinX + cLightGrid.m_vSize.x] <= &pCookedData[Dims.m_FullLookupSize]));
			memcpy(pSampleFinger, &pYLine[nMinX], cLightGrid.m_vSize.x);
			pSampleFinger += cLightGrid.m_vSize.x;
			pYLine += nYStride;
		}
		pZLine += nZStride;
	}

	delete[] pCookedData;
	return true;
}

bool CLightMapMaker::CalculateLightGroupData(const LightTable &Dims, CLightBSPStack* pStack)
{
	// Least-squares intensity projection so runtime (m_vColor * intensity) reconstructs saturated & white groups accurately.
	const LTVector &vGroupColor = m_pCurLightGroup->GetColor();
	const float fGroupColorMagSqr = vGroupColor.MagSqr();
	LTVector vNormalizedColor = (fGroupColorMagSqr > 1e-6f)
		? (vGroupColor / fGroupColorMagSqr)
		: LTVector(0.0f, 0.0f, 0.0f);

	// Generate the lighting grid
	if (!CalculateLightGroupLightGrid(Dims, vNormalizedColor))
		return false;

	// Calculate the lightmaps for this group
	if(SetupNewLightAnim(LIGHTGROUP_ANIMNAME) && AddAnimFrame() && CalculateLightFrame())
	{
		RemoveExcessPolies();
	}
	else
		m_pCurAnim = 0;

	typedef std::vector<LTVector> TRawList;
	TRawList aRawLightData;
	CPreLightGroup_PolyData::TVertexData aCookedLightData;
	CPreLightGroup_PolyData polyData;

	std::map<uint64, uint32> cLMPolyIndexMap;
	if (m_pCurAnim)
	{
		for (uint32 nLMPoly = 0; nLMPoly < m_pCurAnim->m_Polies.GetSize(); ++nLMPoly)
		{
			const CPrePolyRef &ref = m_pCurAnim->m_Polies[nLMPoly];
			uint64 nKey = (((uint64)ref.m_iWorld) << 32) | (uint64)ref.m_iPoly;
			cLMPolyIndexMap.insert(std::make_pair(nKey, nLMPoly));
		}
	}

	for (uint32 nCurPoly = 0; nCurPoly < m_Polies.GetSize(); ++nCurPoly)
	{
		CPrePoly *pCurPoly = m_Polies[nCurPoly];

		// Early-reject polygons that obviously won't touch this group
		// NYI

		CPrePolyRef hPoly;
		hPoly.m_iPoly = pCurPoly->m_Index;
		hPoly.m_iWorld = pCurPoly->m_WorldIndex;

		CPreLightMap *pLightmap = 0;
		// Try to steal the lightmap from the lightmap animation
		if (m_pCurAnim && ((pCurPoly->GetSurfaceFlags() & SURF_LIGHTMAP) != 0))
		{
			uint64 nKey = (((uint64)hPoly.m_iWorld) << 32) | (uint64)hPoly.m_iPoly;
			std::map<uint64, uint32>::const_iterator it = cLMPolyIndexMap.find(nKey);
			if (it != cLMPolyIndexMap.end())
			{
				uint32 nLMPoly = it->second;
				// Take it.
				pLightmap = m_pCurAnim->m_Frames[0]->m_PolyMaps[nLMPoly];
				m_pCurAnim->m_Frames[0]->m_PolyMaps[nLMPoly] = 0;
			}
		}

		bool bHasLitVerts = true;

		// Get the lighting for this polygon
		aRawLightData.resize(pCurPoly->NumVerts());
		if (!LightPolygon(pCurPoly, &aRawLightData.front(), pStack))
		{
			bHasLitVerts = false;
			if (!pLightmap)
				continue;
		}

		// Convert the lighting data to the right format
		aCookedLightData.clear();
		aCookedLightData.reserve(aRawLightData.size());

		uint8 nMax = 0;

		TRawList::const_iterator iCurRawSample = aRawLightData.begin();
		for (; iCurRawSample != aRawLightData.end(); ++iCurRawSample)
		{
			float fIntensity = iCurRawSample->Dot(vNormalizedColor);
			uint8 nValue = RoundFloatToU8(fIntensity);
			nMax = LTMAX(nMax, nValue);
			aCookedLightData.push_back(nValue);
		}

		if (!nMax)
			bHasLitVerts = false;

		// If it wouldn't add anything, skip this poly
		if (!bHasLitVerts && (pLightmap == 0))
			continue;

		// Normalize the lightmap
		if (pLightmap)
			NormalizeLightmap(pLightmap, vNormalizedColor);

		// Add an entry to the light group
		m_pCurLightGroup->GetPolyData().push_back(polyData);
		CPreLightGroup_PolyData &cNewData = m_pCurLightGroup->GetPolyData().back();
		cNewData.m_aVertexIntensities.swap(aCookedLightData);
		cNewData.m_hPoly = hPoly;
		cNewData.m_pLightmap = pLightmap;
	}

	// Get rid of the lightgroup LM animation
	if (m_pCurAnim)
	{
		m_pWorld->RemoveLightAnim(m_pCurAnim);
		// Yes, the above function call also deletes the animation.  Don't ask me why.
		m_pCurAnim = 0;
	}

	return true;
}


void CLightMapMaker::GetPolyLightmapSize(CPrePoly *pPoly)
{
	uint16 xPixels, yPixels;

	pPoly->CalculateTextureSize(FALSE, g_pGlobs->m_MaxLMSize, (float)m_pWorld->GetLMGridSize(pPoly),
		xPixels, yPixels);

	pPoly->m_LMWidth = xPixels / (uint16)m_pWorld->GetLMGridSize(pPoly) + 1;
	pPoly->m_LMHeight = yPixels / (uint16)m_pWorld->GetLMGridSize(pPoly) + 1;

	if(pPoly->m_LMWidth > LIGHTMAP_MAX_PIXELS_I || pPoly->m_LMHeight > LIGHTMAP_MAX_PIXELS_I)
	{
		LTVector vPolyCenter = pPoly->CalcCenter();

		if(m_ThreadCS)
			thd_EnterCriticalSection(m_ThreadCS);

		DrawStatusText(eST_Warning, "Invalid poly lightmap size (%dx%d), clamping. (Polygon center: %.2f %.2f %.2f)", pPoly->m_LMWidth, pPoly->m_LMHeight, VEC_EXPAND(vPolyCenter));

		if(m_ThreadCS)
			thd_LeaveCriticalSection(m_ThreadCS);

		pPoly->m_LMWidth = DMIN(pPoly->m_LMWidth, LIGHTMAP_MAX_PIXELS_I);
		pPoly->m_LMHeight = DMIN(pPoly->m_LMHeight, LIGHTMAP_MAX_PIXELS_I);
	}
}


// Helper function for LightPolygon to select the right destination for values
static LTVector &GetPolygonVertexColor(CPrePoly *pPoly, LTVector *pColorArray, uint32 nIndex)
{
	if (pColorArray)
		return pColorArray[nIndex];
	else
		return pPoly->Vert(nIndex).m_Color;
}

// Lights a polygon's vertices.  pColorArray is non-null for lightgroup processing
// Returns true if the polygon was affected by any lighting
bool CLightMapMaker::LightPolygon(CPrePoly *pPoly, LTVector *pColorArray, CLightBSPStack* pStack)
{
	uint32 k;

	//determine if this light should receive sunlight
	bool bReceiveSunlight = m_bStaticSunLight && (pPoly->GetSurfaceFlags() & SURF_RECEIVESUNLIGHT) && !pColorArray;
	
	//make sure that we want to light these verts
	if ((pPoly->GetSurfaceFlags() & (	SURF_GOURAUDSHADE |
										SURF_LIGHTMAP |
										SURF_FLATSHADE )) == 0)
	{
		//don't want to vertex light this polygon
		return false;
	}

	//get the ambient value of this brush
	PVector vAmbient(m_AmbientLight);
	
	if(m_bApplyBrushAmbient)
	{
		vAmbient += PVector(	pPoly->GetSurface()->m_Ambient[0], 
								pPoly->GetSurface()->m_Ambient[1], 
								pPoly->GetSurface()->m_Ambient[2]);

        // Make sure to clamp the ambient in case we
        // early out of this function.
        VEC_CLAMP(vAmbient, 0, 255);
	}

	//we do. Init all the colors to be that of the ambient light
	for(k=0; k < pPoly->NumVerts(); k++)
	{
		GetPolygonVertexColor(pPoly, pColorArray, k) = pColorArray ? LTVector(0,0,0) : vAmbient;
	}

	//now if this polygon is receiving light, give it the appropriate lighting
	if((pPoly->GetSurfaceFlags() & SURF_RECEIVELIGHT) == 0)
		return false;

	//determine if we are to receive shadows
	bool bClipLight = (m_bClipLight && (pPoly->GetSurfaceFlags() & SURF_RECEIVESHADOWS));

	if(pPoly->GetSurfaceFlags() & (SURF_GOURAUDSHADE|SURF_LIGHTMAP))
	{
		// Gouraud.
		for(k=0; k < pPoly->NumVerts(); k++)
		{
			GetPolygonVertexColor(pPoly, pColorArray, k) += 
				LightDirectionalPoint(pPoly->Vert(k).m_Vec,
					pPoly->Vert(k).m_Normal,
					bReceiveSunlight, 
					bClipLight, pStack);
		}
	}
	else if(pPoly->GetSurfaceFlags() & SURF_FLATSHADE)
	{
		CPolyVert center;
		center.m_Vec = pPoly->GetCenter();
		center.m_Color = LightDirectionalPoint(	center.m_Vec, pPoly->Normal(), bReceiveSunlight, 
															bClipLight, pStack);

		for(k=0; k < pPoly->NumVerts(); ++k)
		{
			GetPolygonVertexColor(pPoly, pColorArray, k) += center.m_Color;
		}
	}

	//we now need to clamp all the colors
	for(k=0; k < pPoly->NumVerts(); k++)
	{
		LTVector &vColor = GetPolygonVertexColor(pPoly, pColorArray, k);
		VEC_CLAMP(vColor, 0, 255);
	}

	return true;
}

struct SVertexColorsJobState
{
	CLightMapMaker *m_pMaker;
	uint32 m_nTotalPolies;
	uint32 m_nNextPoly;
	uint32 m_nCompletedPolies;
	int32 m_nLastPct;
	bool m_bError;
	void *m_pCS;
};

void CLightMapMaker::VertexColorsCB(void *pUser)
{
	SVertexColorsJobState *pState = (SVertexColorsJobState *)pUser;
	CLightMapMaker *pMaker = pState->m_pMaker;

	CLightBSPStack *pStack = pMaker->m_LightingBSP.CreateStack();
	if(!pStack)
	{
		thd_EnterCriticalSection(pState->m_pCS);
			pState->m_bError = true;
		thd_LeaveCriticalSection(pState->m_pCS);
		return;
	}

	const uint32 k_nChunkSize = 32;

	for(;;)
	{
		uint32 nStart = 0;
		uint32 nEnd = 0;

		thd_EnterCriticalSection(pState->m_pCS);
			if(!pState->m_bError && pState->m_nNextPoly < pState->m_nTotalPolies)
			{
				nStart = pState->m_nNextPoly;
				nEnd = nStart + k_nChunkSize;
				if(nEnd > pState->m_nTotalPolies)
					nEnd = pState->m_nTotalPolies;
				pState->m_nNextPoly = nEnd;
			}
		thd_LeaveCriticalSection(pState->m_pCS);

		if(nStart >= nEnd)
			break;

		for(uint32 i = nStart; i < nEnd; ++i)
		{
			pMaker->LightPolygon(pMaker->m_Polies[i], NULL, pStack);
		}

		thd_EnterCriticalSection(pState->m_pCS);
			pState->m_nCompletedPolies += (nEnd - nStart);
			int32 nPct = (int32)(((uint64)pState->m_nCompletedPolies * 100) / pState->m_nTotalPolies);
			if(nPct != pState->m_nLastPct)
			{
				pState->m_nLastPct = nPct;
				SetProgressBar((float)pState->m_nCompletedPolies / (float)pState->m_nTotalPolies);
			}
		thd_LeaveCriticalSection(pState->m_pCS);
	}

	pMaker->m_LightingBSP.FreeStack(pStack);
}

bool CLightMapMaker::SetVertexColors()
{
	uint32 nTotalPolies = m_Polies.GetSize();
	if(nTotalPolies == 0)
		return true;

	void *pCS = thd_CreateCriticalSection();
	if(!pCS)
		return false;

	SVertexColorsJobState state;
	state.m_pMaker = this;
	state.m_nTotalPolies = nTotalPolies;
	state.m_nNextPoly = 0;
	state.m_nCompletedPolies = 0;
	state.m_nLastPct = -1;
	state.m_bError = false;
	state.m_pCS = pCS;

	uint32 nChunks = (nTotalPolies + 31) / 32;
	uint32 nThreads = thd_ResolveThreadCount(g_pGlobs->m_nThreads, nChunks, MAX_THREADS);
	thd_RunWorkers(VertexColorsCB, &state, nThreads);

	thd_DeleteCriticalSection(pCS);

	return !state.m_bError;
}


void CLightMapMaker::AddLightDef(TLightDef *pLightDef, const PVector& pos, CPrePoly *pPoly)
{
	CLightDef *pLight;

	pLight = new CLightDef;
	m_LightDefs.Append( pLight );

	pLight->m_Pos				= pos;
	pLight->m_Direction			= pPoly->Normal();
	pLight->m_InnerColor		= pLightDef->m_InnerColor * pLightDef->m_BrightScale;
	pLight->m_bClip				= pLightDef->m_bClipLight;
	pLight->m_bDirectional		= pLightDef->m_bDirectional;
	
	pLight->m_MaxDist			= pLightDef->m_Radius;
	pLight->m_MaxDistSqr		= pLight->m_MaxDist * pLight->m_MaxDist;

	//now we need to set up the coefficients of the light
	if(pLightDef->m_bApproxLinear)
	{
		//need to use the default values, scaled appropriately
		pLight->m_A			= 1;
		pLight->m_B			= 0;
		pLight->m_C			= 19 / (pLightDef->m_Radius * pLightDef->m_Radius);
	}
	else
	{
		//use the given values
		pLight->m_A			= pLightDef->m_Coefficients.x; 
		pLight->m_B			= pLightDef->m_Coefficients.y;
		pLight->m_C			= pLightDef->m_Coefficients.z;
	}

	//set the default field of view
	pLight->SetFOV(pLightDef->m_FOVDegrees * MATH_PI / 180.0f);

	//need to check the bright scale, and if it is negative, we should make it
	//positive, but still get the same effect by negating the colors
	if(pLightDef->m_BrightScale < 0.0f)
	{
		pLight->m_InnerColor  = -pLight->m_InnerColor;
	}
}

bool CLightMapMaker::IsLightGroupObject(CBaseEditObj *pObject)
{
	if (strcmp(pObject->GetClassName(), LIGHTGROUP_CLASSNAME) == 0)
		return true;
	else if (strcmp(pObject->GetClassName(), LIGHTGROUP_CLASSNAME_GAME) == 0)
		return true;
	else
		return false;
}

// Walk up the heirarchy looking for a light group object
const char *CLightMapMaker::GetObjectLightGroupName(CBaseEditObj *pObject)
{
	//see if we can just read it in from the light property
	CBaseProp* pLightGroupProp = pObject->GetPropertyList()->GetProp("LightGroup");
	
	if(pLightGroupProp && (pLightGroupProp->GetType() == LT_PT_STRING))
	{
		//we can, but this function requires that if there is no light group, we return NULL
		const char* pszLG = ((CStringProp*)pLightGroupProp)->m_String;

		if(strlen(pszLG) > 0)
			return pszLG;

		//no light group
		return NULL;
	}

	//no such luck, we will have to run through the heirarchy and find any containing parents
	CBaseEditObj *pParent = (CBaseEditObj *)pObject->GetParent();

	while (pParent)
	{
		if (!ShouldIgnoreNode(pObject))
		{
			if (IsLightGroupObject(pParent))
				return pParent->GetName();
		}
		pParent = (CBaseEditObj *)pParent->GetParent();
	}

	// We got to the top without hitting a lightgroup object...  :(
	return NULL;
}

void CLightMapMaker::GetLightDefs()
{
	uint32			i;
	CPropList		*pPropList;
	CLightDef		*pLight;
	CColorProp		*pColor;
	CVectorProp		*pVectorProp;
	CBoolProp		*pBoolProp;
	CBaseEditObj	*pObject;
	CRealProp		*pRealProp;
	CStringProp		*pStringProp;
	CRotationProp	*pRot;
	LTVector		vUp, vRight, vForward;
	LTMatrix		mTemp;


	ClearLightDefs();

	for( i=0; i < m_pWorld->m_Objects.GetSize(); i++ )
	{
		pObject = m_pWorld->m_Objects[i];
		pPropList = &pObject->m_PropList;

		//skip over hidden items (this fixes the bug where hidden lights were
		//being processed). Note: This also relies on the LTA fix since in the
		//original ed version light flags were not being properly loaded in
		//-JohnO
		if(ShouldIgnoreNode(pObject))
		{
			continue;
		}  

		if(	(strcmp(pObject->GetClassName(), "Light") == 0) || 
			(strcmp(pObject->GetClassName(), "DirLight") == 0) ||
			(strcmp(pObject->GetClassName(), "ObjectLight") == 0))
		{
			// Make sure we're dealing with a light that fits into our current light group
			const char *pLightGroupName = GetObjectLightGroupName(pObject);
			if ((pLightGroupName && !m_pCurLightGroup) ||
				(!pLightGroupName && m_pCurLightGroup))
				continue;
			else if (m_pCurLightGroup && pLightGroupName)
			{
				if (stricmp(m_pCurLightGroup->GetName(), pLightGroupName) != 0)
					continue;
			}

			pLight = new CLightDef;
			m_LightDefs.Append( pLight );

			float fBrightScale = 1.0f;
			bool bLightObjects = true;

			pLight->m_pObject = pObject;

			//see if it is a directional light
			pLight->m_bDirectional = (strcmp(pObject->GetClassName(), "DirLight") == 0);

			//only light the world if it is not an object light
			pLight->m_bLightWorld = (strcmp(pObject->GetClassName(), "ObjectLight") != 0);

			// LightColor maps to InnerColor.
			if(pColor = (CColorProp*)pPropList->GetProp("LightColor"))
			{
				pLight->m_InnerColor = pColor->m_Vector;
			}
			if(pColor = (CColorProp*)pPropList->GetProp("InnerColor"))
			{
				pLight->m_InnerColor = pColor->m_Vector;
			}

			if(pVectorProp = (CVectorProp*)pPropList->GetProp("Pos"))
			{
				pLight->m_Pos = pVectorProp->m_Vector;
			}

			if((pRot = (CRotationProp*)pPropList->GetProp("Rotation")) && pRot->m_Type == PT_ROTATION)
			{
				gr_GetEulerVectors(
					pRot->GetEulerAngles(),
					vRight,
					vUp,
					vForward);
				pLight->m_Direction = vForward;
			}

			if((pBoolProp = (CBoolProp*)pPropList->GetProp("ClipLight")) && pBoolProp->m_Type == PT_BOOL)
			{
				pLight->m_bClip = (pBoolProp->m_Value) ? true : false;
			}

			if((pBoolProp = (CBoolProp*)pPropList->GetProp("CastShadowMesh")) && pBoolProp->m_Type == PT_BOOL)
			{
				pLight->m_bShadowMesh = (pBoolProp->m_Value) ? true : false;
			}

			if((pBoolProp = (CBoolProp*)pPropList->GetProp("LightObjects")) && pBoolProp->m_Type == PT_BOOL)
			{
				bLightObjects = (pBoolProp->m_Value) ? true : false;
			}

			if((pBoolProp = (CBoolProp*)pPropList->GetProp("FastLightObjects")) && pBoolProp->m_Type == PT_BOOL)
			{
				pLight->m_bLightGrid = (pBoolProp->m_Value) ? true : false;
			}

			if((pRealProp = (CRealProp*)pPropList->GetProp("ObjectBrightScale")) && pRealProp->m_Type == PT_REAL)
			{
				pLight->m_fObjectBrightScale = LTMAX(pRealProp->m_Value, 0.0f);
			}

			if((pRealProp = (CRealProp*)pPropList->GetProp("FOV")) && pRealProp->m_Type == PT_REAL)
			{
				pLight->SetFOV((pRealProp->m_Value / 360.0f) * MATH_CIRCLE);
			}

			if((pRealProp = (CRealProp*)pPropList->GetProp("LightRadius")) && pRealProp->m_Type == PT_REAL)
			{
				pLight->m_MaxDist = pRealProp->m_Value;
			}
			
			if((pRealProp = (CRealProp*)pPropList->GetProp("BrightScale")) && pRealProp->m_Type == PT_REAL)
			{
				fBrightScale = pRealProp->m_Value;
			}

			if((pRealProp = (CRealProp*)pPropList->GetProp("Size")) && pRealProp->m_Type == PT_REAL)
			{
				pLight->m_fSize = pRealProp->m_Value;
			}

			if((pStringProp = (CStringProp*)pPropList->GetProp("Attenuation")) && pStringProp->m_Type == PT_STRING)
			{
				if (stricmp(pStringProp->m_String, "D3D") == 0)
					pLight->m_eAttenuation = CLightDef::eAttenuation_D3D;
				else if (stricmp(pStringProp->m_String, "Quartic") == 0)
					pLight->m_eAttenuation = CLightDef::eAttenuation_Quartic;
				else if (stricmp(pStringProp->m_String, "Linear") == 0)
					pLight->m_eAttenuation = CLightDef::eAttenuation_Linear;
			}

			// setup the lighting attenuation constants
			PVector AttCoefs( 1.0f, 0.0f, 19.0f );
			PVector AttExps( 0.0f, 0.0f, -2.0f );

			if(pVectorProp = (CVectorProp*)pPropList->GetProp("AttCoefs"))
			{
				AttCoefs = pVectorProp->m_Vector;
			}

			if( pVectorProp = (CVectorProp*)pPropList->GetProp("AttExps"))
			{
				AttExps = pVectorProp->m_Vector;
			}

			// adjust for negative lights
			if(fBrightScale < 0.0f)
			{
				fBrightScale *= -1.0f;
			}

			pLight->m_InnerColor *= fBrightScale;

			// finalize lighting attenuation constants
			pLight->m_MaxDist = LTMAX(pLight->m_MaxDist, 0.0f);
			pLight->m_A = AttCoefs.x * SafePowAtten(pLight->m_MaxDist, AttExps.x);
			pLight->m_B = AttCoefs.y * SafePowAtten(pLight->m_MaxDist, AttExps.y);
			pLight->m_C = AttCoefs.z * SafePowAtten(pLight->m_MaxDist, AttExps.z);
			
			pLight->m_MaxDistSqr = pLight->m_MaxDist * pLight->m_MaxDist;

			if(!bLightObjects)
			{
				pLight->m_bLightGrid = false;
			}
		}
		else if((strcmp(pObject->GetClassName(), "StaticSunLight") == 0) && !m_pCurLightGroup)
		{
			m_bStaticSunLight = true;

			if((pColor = (CColorProp*)pPropList->GetProp("InnerColor")) &&
				pColor->m_Type == PT_COLOR)
			{
				m_SunLightInner = pColor->m_Vector;
			}

			if((pRot = (CRotationProp*)pPropList->GetProp("Rotation")) &&
				pRot->m_Type == PT_ROTATION)
			{
				gr_SetupMatrixEuler(pRot->GetEulerAngles(), mTemp.m);
				mTemp.GetBasisVectors(&vRight, &vUp, &m_SunLightDir);
			}

			if((pRealProp = (CRealProp*)pPropList->GetProp("BrightScale")) && 
				pRealProp->m_Type == PT_REAL)
			{
				m_SunLightBrightScale = pRealProp->m_Value;
			}
		}
	}
}


bool CLightMapMaker::ShouldBlockLight(const CPreWorld *pWorld) const
{
	uint32 i;
	CBaseEditObj *pObj;
	CBoolProp *pProp;

	// The physics BSP blocks light, but the vis bsp does not.
	if(pWorld->m_WorldInfoFlags & WIF_PHYSICSBSP)
		return true;

	// Find its object..
	for(i=0; i < m_pWorld->m_Objects; i++)
	{
		pObj = m_pWorld->m_Objects[i];

		if(stricmp(pObj->GetName(), pWorld->m_WorldName) == 0)
		{
			if(pProp = (CBoolProp*)pObj->m_PropList.GetMatchingProp("BlockLight", PT_BOOL))
			{
				if(pProp->m_Value)
					return true;
			}
		}
	}

	return false;
}


bool CLightMapMaker::SetupWorldModels()
{
	uint32 iModel;
	LMMWorld *pWorld;
	PVector pts[8];
	bool bInvisible;

	
	for(iModel=0; iModel < m_LMMWorlds; iModel++)
	{
		pWorld = &m_LMMWorlds[iModel];

		// Initialize its transform.
		pWorld->m_bUsingTransform = false;
		pWorld->m_mTransform.Identity();
		bInvisible = false;

		pWorld->m_mInverseTransform = pWorld->m_mTransform.MakeInverse();
	}

	return true;
}


void CLightMapMaker::ClearLightDefs()
{
	// Init the global dir light.
	m_SunLightInner.Init();
	m_bStaticSunLight = false;
	DeleteAndClearArray(m_LightDefs);
}


bool CLightMapMaker::LightTouchesPoly( CLightDef *pLight, CPrePoly *pPoly, const CFullLightMap* pLightMap )
{
	PVector tLightPos;
	if(pPoly->m_pWorld->m_bUsingTransform)
	{
		tLightPos = pPoly->m_pWorld->m_mInverseTransform * pLight->m_Pos;
	}
	else
	{
		tLightPos = pLight->m_Pos;
	}

	// Backface removal?
	if(m_bClipLight && pLight->m_bClip)
	{
		if(DIST_TO_PLANE(tLightPos, *pPoly->GetPlane()) < 0.0f)
			return false;
	}

	for(uint32 i=0; i < 3; i++)
	{
		if((tLightPos[i]-pLight->m_MaxDist) > pLightMap->m_Max[i])
			return false;
		else if((tLightPos[i]+pLight->m_MaxDist) < pLightMap->m_Min[i])
			return false;
	}

	return true;
}


void CLightMapMaker::ClampMapValues( CFullLightMap *pMap, uint32 nSamplesU, uint32 nSamplesV )
{
	// Clamp the values.
	uint32			u, v;
	for( u=0; u < nSamplesU; u++ )
	{
		for( v=0; v < nSamplesV; v++ )
		{
			PVector& Vec = pMap->Map( u, v );
			VEC_CLAMP(Vec, 0.0f, 255.0f);
		}
	}
}

void CLightMapMaker::DownSample( CFullLightMap *pIn, CFullLightMap *pOut )
{
	uint32 x, y;
	PVector *pCurTopIn, *pCurBottomIn, *pCurOut;

	
	if(pIn->m_Width == 0 || pIn->m_Height == 0)
		return;

	pOut->SetSize(pIn->m_Width-1, pIn->m_Height-1);
	pCurOut = pOut->m_Map.GetArray();

	for(y=0; y < pOut->m_Height; y++)
	{
		pCurTopIn = &pIn->m_Map[y*pIn->m_Width];
		pCurBottomIn = &pIn->m_Map[(y+1)*pIn->m_Width];

		for(x=0; x < pOut->m_Width; x++)
		{
			*pCurOut = (*pCurTopIn + *pCurBottomIn + *(pCurTopIn+1) + *(pCurBottomIn+1)) * 0.25f;
			++pCurOut;
			++pCurTopIn;
			++pCurBottomIn;
		}
	}
}


bool CLightMapMaker::ConvertMap( CFullLightMap *pIn, CPreLightMap *pOut )
{
	if(!pIn || !pOut ||
		pIn->m_Width == 0 || pIn->m_Height == 0 ||
		pIn->m_Width > LIGHTMAP_MAX_PIXELS_I || pIn->m_Height > LIGHTMAP_MAX_PIXELS_I ||
		(uint32)pIn->m_Map.GetSize() < (pIn->m_Width * pIn->m_Height))
	{
		ASSERT(false);
		return false;
	}

	std::vector<LM_DATA> tempData((size_t)pIn->m_Width * (size_t)pIn->m_Height * 3u);

	// Convert the values.
	LM_DATA *pCurOut = &tempData[0];
	PVector *pCurIn = pIn->m_Map.GetArray();
	for(uint32 v=0; v < pIn->m_Height; v++)
	{
		for(uint32 u=0; u < pIn->m_Width; u++)
		{
			//convert the vector into a RGB888 in bytes
			pCurOut[0] = (LM_DATA)RoundFloatToU8(pCurIn->x);
			pCurOut[1] = (LM_DATA)RoundFloatToU8(pCurIn->y);
			pCurOut[2] = (LM_DATA)RoundFloatToU8(pCurIn->z);
			pCurOut += 3;

			pCurIn++;
		}
	}

	return pOut->Compress(pIn->m_Width, pIn->m_Height, &tempData[0]);
}

bool CLightMapMaker::RemoveExcessPolies()
{
	uint32 iFrame, iPoly;
	bool bAllBlack;
	CPreLightFrame *pFrame;
	CPreLightMap *pMap;

	if(!m_pCurAnim)
		return false;

	for(iPoly=0; iPoly < m_pCurAnim->m_Polies; iPoly++)
	{
		// Are all the frames black?
		bAllBlack = true;
		for(iFrame=0; iFrame < m_pCurAnim->m_Frames; iFrame++)
		{
			pFrame = m_pCurAnim->m_Frames[iFrame];

			if(pFrame->m_PolyMaps.GetSize() != m_pCurAnim->m_Polies.GetSize())
				return false;

			pMap = pFrame->m_PolyMaps[iPoly];
			if(!pMap->AllBlack())
			{
				bAllBlack = false;
				break;
			}
		}

		if(bAllBlack)
		{
			// The lightmap is entirely black, we can simply disregard it
			m_pCurAnim->m_Polies.Remove(iPoly);
			
			for(iFrame=0; iFrame < m_pCurAnim->m_Frames; iFrame++)
			{
				pFrame = m_pCurAnim->m_Frames[iFrame];
				
				delete pFrame->m_PolyMaps[iPoly];
				pFrame->m_PolyMaps.Remove(iPoly);
			}

			--iPoly;
		}
	}

	return true;
}


//*****************************************************************************************
// Lightmapping using super sampling
// ****************************************************************************************
bool CLightMapMaker::InitPolygonFullLightMap(CPrePoly* pPoly, CFullLightMap* pLightMap)
{
	//Figure out how big this poly's lightmaps are.
    GetPolyLightmapSize(pPoly);

    // Setup the lightmap..

	//see if we are adding a buffer edge for the oversampling
	if(m_bOverSample)
	{
		pLightMap->SetSize(	pPoly->m_LMWidth + 1, pPoly->m_LMHeight + 1);
	}
	else
	{
		pLightMap->SetSize(	pPoly->m_LMWidth, pPoly->m_LMHeight);
	}


    //fill the lightmap with the initial color.
    InitPolyLightmapFill(pPoly, pLightMap);

    //compute the min/max of the lightmap.
    InitPolyLightmapMinMax(pPoly, pLightMap);

	return true;
}

//runs through the light definitions and determines which lights effect this polygon.
//returns the number of lights that touch the surface
uint32 CLightMapMaker::CalcLightsTouchingPoly(CPrePoly *pPoly, const CFullLightMap* pLightMap, CLightDef** pLightList, uint32 nMaxListSize)
{
	uint32 nNumLights = 0;

	//make a list of all the lights that touch this polygon.
    for (uint32 nCurrLight = 0; nCurrLight < m_LightDefs; nCurrLight++) {
        //get the light.
        CLightDef *pLight = m_LightDefs[nCurrLight];

		//make sure that this light is supposed to light the world
		if(!pLight->m_bLightWorld)
		{
			continue;
		}

        //check if it hits the poly
        if (LightTouchesPoly(pLight, pPoly, pLightMap)) {
            //it hits, add it to the list.
            pLightList[nNumLights] = pLight;

			nNumLights++;

			//see if we have to bail
			if(nNumLights >= nMaxListSize)
			{
				//Note: Should probably inform the user with some warning
				break;
			}
        }
    }

	//tell them how many hits
	return nNumLights;
}

//calculates the lighting for a directional point in space
PVector CLightMapMaker::LightDirectionalPoint(	const PVector& vPos, const PVector& vNormal,
												bool bApplySunLight, bool bClipLight, CLightBSPStack* pStack) const
{
	PVector vColor(0, 0, 0);

	//the position we will be taking the sample from
	PVector vSamplePos = vPos + vNormal * g_pGlobs->m_fLMSampleExtrude;

	//make a list of all the lights that touch this polygon.
    for (uint32 nCurrLight = 0; nCurrLight < m_LightDefs; nCurrLight++) {
        //get the light.
        CLightDef *pLight = m_LightDefs[nCurrLight];

		//make sure that this light is supposed to light the world
		if(!pLight->m_bLightWorld)
		{
			continue;
		}

		// Don't light back-facing polys
		LTVector vPtToLight = pLight->m_Pos - vPos;
		if (vPtToLight.Dot(vNormal) <= 0.0f)
			continue;

        //check if it hits the point
        if (DoesLightHit(pLight, vSamplePos, bClipLight, pStack)) 
		{
			//calculate the contribution of the light
			vColor += CalcLightSample(
							pLight,
							pLight->m_Pos,
							pLight->m_Direction,
							vPos, 
							vNormal,
							vPtToLight.MagSqr());
        }
    }
	//also need to see if the sunlight can hit this point
	if(bApplySunLight)
	{
		if(DoesSunlightHit(vSamplePos, pStack))
		{
			//we hit a sky portal
			vColor += CalcSunLightSample(vNormal);
		}
	}

	return vColor;
}

float GetAveragePolyDist(const LTVector &vPos, const CPrePoly *pPoly)
{
	if (pPoly->NumVerts() == 0)
		return 0.0f;

	float fMin = (vPos - pPoly->Pt(0)).Mag();
	float fMax = fMin;
	for (uint32 nCurPt = 1; nCurPt < pPoly->NumVerts(); ++nCurPt)
	{
		float fDist = (vPos - pPoly->Pt(nCurPt)).Mag();
		fMin = LTMIN(fMin, fDist);
		fMax = LTMAX(fMax, fDist);
	}

	return (fMin + fMax) / 2;
}

float GetPolyArea(const CPrePoly *pPoly)
{
	if (pPoly->NumVerts() < 3)
		return 0.0f;

	float fResult = 0.0f;

	for (uint32 nCurPt = 1; (nCurPt + 1) < pPoly->NumVerts(); ++nCurPt)
	{
		LTVector vEdge0 = pPoly->Pt(nCurPt) - pPoly->Pt(0);
		LTVector vEdge1 = pPoly->Pt(nCurPt + 1) - pPoly->Pt(0);
		fResult += vEdge1.Cross(vEdge0).Mag();
	}

	return fResult * 0.5f;
}

LTVector CLightMapMaker::CalcGridPointAmbient(const LTVector &vPos)
{
	// Find the exact closest polygon and actual surface distance for volumetric sampling
	SClosestPolyHit cHit;
	if (!m_cPolyTree_World.GetClosestPolyEx(vPos, &cHit) || !cHit.m_pPoly || !cHit.m_pPoly->GetSurface())
		return LTVector(0.0f, 0.0f, 0.0f);

	const uint8* pPolyAmbient = cHit.m_pPoly->GetSurface()->m_Ambient;

	// If not doing full ambient calc, use that ambient value
	if (!g_pGlobs->m_bVolumetricAmbient)
		return LTVector(pPolyAmbient[0], pPolyAmbient[1], pPolyAmbient[2]);

	// Use true distance to closest surface (not center + bounding radius) to prevent cross-room bleed
	const float fActualDist = sqrtf(LTMAX(cHit.m_fMinDistSqr, 0.0f));
	const float fAmbientVolume = fActualDist * 2.0f;

	float fTotalArea = 0.0f;
	float fAmbR = 0.0f, fAmbG = 0.0f, fAmbB = 0.0f;
	m_AmbientBVH.CalcVolumetricAmbient(vPos.x, vPos.y, vPos.z, fAmbientVolume, fTotalArea, fAmbR, fAmbG, fAmbB);

	// Return the result (fall back to closest polygon ambient if no surface faces the sample point)
	if (fTotalArea <= 0.0f)
		return LTVector(pPolyAmbient[0], pPolyAmbient[1], pPolyAmbient[2]);
	
	return LTVector(fAmbR, fAmbG, fAmbB) / fTotalArea;
}

//given a point in space it will calculate the light that hits it
PVector CLightMapMaker::LightGridPoint( const PVector& vPos, bool bClipLight, bool bAmbient, CLightBSPStack* pStack)
{
	PVector vColor(0.0f, 0.0f, 0.0f);

	if (bAmbient)
		vColor += m_AmbientLight + CalcGridPointAmbient(vPos);
	
	//make a list of all the lights that touch this polygon.
    for (uint32 nCurrLight = 0; nCurrLight < m_LightDefs; nCurrLight++) 
	{
        //get the light.
        CLightDef *pLight = m_LightDefs[nCurrLight];

		//make sure that this light lights the grid with positive object scale
		if(!pLight->m_bLightGrid || pLight->m_fObjectBrightScale <= 0.0f)
		{
			//doesn't light grid, don't consider it
			continue;
		}
		
        //check if it hits the point
        if (DoesLightHit(pLight, vPos, bClipLight, pStack))
		{
			//calculate the contribution of the light
			LTVector vLight = CalcLightSample(
								pLight,
								pLight->m_Pos,
								pLight->m_Direction,
								vPos, 
								1.0f,					// Always consider this to be maximum intensity
								(pLight->m_Pos - vPos).MagSqr());

			//we need to scale this based upon the object lighting scale since this lighting
			//only effects objects
			vLight *= pLight->m_fObjectBrightScale;

			//add it to our final color
			vColor += vLight;
		}
	}
	return vColor;
}


//given a position, it will calculate the amount of light that strikes the position of a 
//point on a polygon. This is intended for use on polygons (so the light list can
//be cached across the surface)
PVector CLightMapMaker::LightDirectionalPoint(	const PVector& vIntersectPos, const PVector &vLightPos, CPrePoly* pPoly,
												bool bApplySunLight, bool bClipLight, 
												CLightDef** pLightList, uint32 nNumLights, CLightBSPStack* pStack)
{
	//the color contribution
	PVector vColor(0, 0, 0);

	//the position we will be taking the sample from
	PVector vSamplePos = vIntersectPos;
	
	// Force it to be on the plane of the polygon for the purposes of the intersection
	vSamplePos -= pPoly->Normal() * pPoly->GetPlane()->DistTo(vSamplePos);
	// Adjust using the LMSampleExtrude value
	vSamplePos += pPoly->Normal() * g_pGlobs->m_fLMSampleExtrude;

	float fLightPenScale = pPoly->GetSurface()->m_fLightPenScale;

	//find the contribution to this point from all the lights
	for(uint32 nCurrLight = 0; nCurrLight < nNumLights; nCurrLight++)
	{
		//the light we will be processing
		CLightDef* pLight = pLightList[nCurrLight];

		LTVector vAdjSamplePos = vSamplePos;

		if (fLightPenScale > 0.001f)
		{
			LTVector vPtToLight = pLight->m_Pos - vSamplePos;
			float fPtToLightMag = vPtToLight.Mag();
			if (fPtToLightMag > 1e-6f && fLightPenScale < fPtToLightMag)
			{
				vPtToLight /= fPtToLightMag;
				vAdjSamplePos += vPtToLight * fLightPenScale;
			}
		}

		if(DoesLightHit(pLight, vAdjSamplePos, bClipLight, pStack))
		{

			//calculate the contribution of the light
			vColor += CalcLightSample(
							pLight,
							pLight->m_Pos,
							pLight->m_Direction,
							vLightPos,
							pPoly->Normal(),
							(pLight->m_Pos - vLightPos).MagSqr());
		}
		
	}//end for light

	//also need to see if the sunlight can hit this point
	if(bApplySunLight)
	{
		if(DoesSunlightHit(vSamplePos - m_SunLightDir * fLightPenScale, pStack))
		{
			//we hit a sky portal
			vColor += CalcSunLightSample(pPoly->Normal());
		}
	}

	return vColor;
}

//this will determine if a light hits the sample point specified
bool CLightMapMaker::DoesLightHit(const CLightDef* pLight, const PVector& vPos, bool bClipLight, CLightBSPStack* pStack) const
{
	LTVector vToLight = pLight->m_Pos - vPos;

	//distance cull the light
	float fOriginalDist = vToLight.MagSqr();
	if(fOriginalDist > pLight->m_MaxDistSqr)
	{
		return false;
	}

	//if this is a directional light, we can also do FOV culling here
	if(pLight->m_bDirectional && fOriginalDist > 1e-10f)
	{
		//we can dot the lights direction with the direction to
		//the point, and do a test
		vToLight /= sqrtf(fOriginalDist);

		if(pLight->m_Direction.Dot(-vToLight) < pLight->GetCosFOV())
		{
			return false;
		}
	}


	//see if we are clipping the light or not
	if(bClipLight && pLight->m_bClip)
	{
		
		if(m_LightingBSP.IntersectSegment(vPos, pLight->m_Pos, pStack, NULL))
			return false;
	}

	return true;
}

// Does sunlight fall on this point?
bool CLightMapMaker::DoesSunlightHit( const PVector& vPos, CLightBSPStack* pStack) const
{
	CIntersectInfo Info;
	if(!m_LightingBSP.IntersectSegment(vPos, vPos - m_SunLightDir * m_fSunRayLength, pStack, &Info))
		return false;

	return (Info.m_nFlags & LMPOLY_SKY) != 0;
}

// Fills texels whose sub-samples were completely buried inside solid geometry using
// neighboring open-air texels of the same polygon (blocking bright leaks across sharp edges).
static void InpaintSolidLightmapTexels(CFullLightMap &lm, const std::vector<uint8> &validMask)
{
	const uint32 w = lm.m_Width;
	const uint32 h = lm.m_Height;
	const uint32 nTotal = w * h;
	if (nTotal == 0 || validMask.size() < nTotal)
		return;

	uint32 nValid = 0;
	for (uint32 i = 0; i < nTotal; ++i)
	{
		if (validMask[i])
			++nValid;
	}
	if (nValid == 0 || nValid == nTotal)
		return;

	std::vector<uint8> mask(validMask.begin(), validMask.begin() + nTotal);
	std::vector<uint8> nextMask(mask);
	std::vector<PVector> nextColors(nTotal);
	PVector *pPixels = lm.m_Map.GetArray();
	for (uint32 i = 0; i < nTotal; ++i)
		nextColors[i] = pPixels[i];

	static const int32 k_dx4[4] = { -1, 1, 0, 0 };
	static const int32 k_dy4[4] = { 0, 0, -1, 1 };
	static const int32 k_dx8[8] = { -1, 1, 0, 0, -1, 1, -1, 1 };
	static const int32 k_dy8[8] = { 0, 0, -1, 1, -1, -1, 1, 1 };

	auto CalcLuma = [](const PVector &c) -> float
	{
		return 0.299f * c.x + 0.587f * c.y + 0.114f * c.z;
	};

	uint32 nRemaining = nTotal - nValid;
	bool bAllowDiagonal = false;
	while (nRemaining > 0)
	{
		bool bFilledAny = false;
		const int32 *pDX = bAllowDiagonal ? k_dx8 : k_dx4;
		const int32 *pDY = bAllowDiagonal ? k_dy8 : k_dy4;
		const uint32 nDirCount = bAllowDiagonal ? 8u : 4u;

		for (uint32 y = 0; y < h; ++y)
		{
			for (uint32 x = 0; x < w; ++x)
			{
				const uint32 idx = y * w + x;
				if (mask[idx])
					continue;

				PVector aNbrs[8];
				float aLumas[8];
				uint32 nNbrs = 0;
				float fMinL = FLT_MAX;
				float fMaxL = -FLT_MAX;

				for (uint32 d = 0; d < nDirCount; ++d)
				{
					const int32 nx = (int32)x + pDX[d];
					const int32 ny = (int32)y + pDY[d];
					if (nx < 0 || ny < 0 || nx >= (int32)w || ny >= (int32)h)
						continue;
					const uint32 nIdx = (uint32)ny * w + (uint32)nx;
					if (!mask[nIdx])
						continue;

					const PVector &c = pPixels[nIdx];
					const float l = CalcLuma(c);
					aNbrs[nNbrs] = c;
					aLumas[nNbrs] = l;
					++nNbrs;
					if (l < fMinL) fMinL = l;
					if (l > fMaxL) fMaxL = l;
				}

				if (nNbrs == 0)
					continue;

				PVector vAvg(0.0f, 0.0f, 0.0f);
				const float fSpread = fMaxL - fMinL;
				if (fSpread <= 48.0f)
				{
					for (uint32 i = 0; i < nNbrs; ++i)
						vAvg += aNbrs[i];
					vAvg /= (float)nNbrs;
				}
				else
				{
					// Sharp lit-vs-shadow boundary under an obstacle: stick to the dark/shadow side
					// so direct light does not bleed across thin walls or out behind pillars.
					const float fCut = fMinL + fSpread * 0.35f;
					uint32 nDarkCount = 0;
					for (uint32 i = 0; i < nNbrs; ++i)
					{
						if (aLumas[i] <= fCut)
						{
							vAvg += aNbrs[i];
							++nDarkCount;
						}
					}
					if (nDarkCount > 0)
						vAvg /= (float)nDarkCount;
					else
						vAvg = aNbrs[0];
				}

				nextColors[idx] = vAvg;
				nextMask[idx] = 1;
				--nRemaining;
				bFilledAny = true;
			}
		}

		if (bFilledAny)
		{
			for (uint32 i = 0; i < nTotal; ++i)
			{
				if (nextMask[i] && !mask[i])
					pPixels[i] = nextColors[i];
			}
			mask = nextMask;
			bAllowDiagonal = false;
		}
		else if (!bAllowDiagonal)
		{
			bAllowDiagonal = true;
		}
		else
		{
			break;
		}
	}
}

//runs through the list of samples, and adds the color to the output color
//based upon a weighting formula
static void GetContribution(LTVector* pvColors, const uint8* pValid, LTVector* pvSamples, 
							uint32 nNumSamples, float fXOff, float fYOff,
							LTVector& vColor, float& fTotalWeight)
{
	for(uint32 nCurrSample = 0; nCurrSample < nNumSamples; nCurrSample++)
	{
		if(pValid && !pValid[nCurrSample])
			continue;

		//get the position of this sample point
		float fXPos = fabsf(pvSamples[nCurrSample].x + fXOff);
		float fYPos = fabsf(pvSamples[nCurrSample].y + fYOff);

		//calculate the tent weight of this point within [-1, 1] x [-1, 1]
		float fWeight = LTMAX(0.0f, 1.0f - LTMAX(fXPos, fYPos)) * pvSamples[nCurrSample].z;
		if(fWeight > 0.0f)
		{
			//factor in the color contribution
			vColor += pvColors[nCurrSample] * fWeight;
			fTotalWeight += fWeight;
		}
	}
}

bool CLightMapMaker::FinishLightMap(uint32 nPolyIndex, CFullLightMap* pLightMap)
{
	CFullLightMap DownSampledMap;
	
	if(m_bOverSample)
	{
		DownSample(pLightMap, &DownSampledMap);
		pLightMap = &DownSampledMap;
	}

	//clamp the light values.
    ClampMapValues(pLightMap, pLightMap->m_Width, pLightMap->m_Height);

    //get the output lightmap.
    CPreLightMap *pOutputLM = m_pCurFrame->m_PolyMaps[nPolyIndex];

    //make our output lightmap.
    return ConvertMap(pLightMap, pOutputLM);
}

bool CLightMapMaker::ThreadLightPolySuperSample(uint32 nPolyIndex, uint32 nNumSamples, 
													LTVector* pvSampleList, CLightBSPStack* pStack,
													TPlaneList &cEdgePlanes, TPlaneCountList &cEdgeCounts,
													CFullLightMap* pLightMap)
{
	
	//get the polygon we are going to be lighting
	CPrePoly *pPoly = m_pWorld->GetLMPoly(&m_pCurAnim->m_Polies[nPolyIndex]);

    if (pPoly == NULL) 
	{
		ASSERT(false);
        return false;
    }

	//make sure that we should lightmap this polgon
	if(!ShouldLightmap(pPoly))
	{
		//done
		return true;
	}

	//initialize the lightmap
	InitPolygonFullLightMap(pPoly, pLightMap);

	//if we don't want the polygon to receive light, we are done here
	if(!(pPoly->GetSurfaceFlags() & SURF_RECEIVELIGHT))
	{
		return FinishLightMap(nPolyIndex, pLightMap);
	}

	//calculate the width and height of the lightmap
	int32 nLMWidth  = pPoly->m_LMWidth;
	int32 nLMHeight = pPoly->m_LMHeight;

	if(m_bOverSample)
	{
		nLMWidth++;
		nLMHeight++;
	}

	//determine if we need to apply sunlight to this polygon
	bool bApplySunLight = false;

	if(	m_bStaticSunLight && 
		(pPoly->Normal().Dot(m_SunLightDir) <= 0.0f) && 
		(pPoly->GetSurfaceFlags() & SURF_RECEIVESUNLIGHT))
	{
		bApplySunLight = true;
	}

	//determine if we want to clip the light
	bool bClipLight = (pPoly->GetSurfaceFlags() & SURF_RECEIVESHADOWS) && m_bClipLight;


	//the list of lights
	CLightDef*	pLightList[MAX_LIGHTS_PER_POLYGON];
	uint32		nNumLights = CalcLightsTouchingPoly(pPoly, pLightMap, pLightList, MAX_LIGHTS_PER_POLYGON);	

	if((nNumLights == 0) && !bApplySunLight)
	{
		return FinishLightMap(nPolyIndex, pLightMap);
	}

	//we need to allocate room for the sample buffer. This will need to have room for
	//an entire row above the current pixel, and one extra for the pixel that came
	//just before the one being processed, and one more for the current pixel
	//being processed.
	//SB = Sample Buffer
	LTVector*	pvSBColor	= new LTVector[nNumSamples * (nLMWidth + 3)];

	//figure out indices for where each subsample should be calculated
	uint32 nCurrentSample	= nNumSamples * (nLMWidth + 2);
	uint32 nPrevSample		= nNumSamples * (nLMWidth + 1);

	//make sure the allocation succeeded
	if(pvSBColor == NULL)
	{
		return false;
	}

	std::vector<uint8> aSBValid((size_t)nNumSamples * (size_t)(nLMWidth + 3), 1u);
	std::vector<uint8> aTexelValid((size_t)nLMWidth * (size_t)nLMHeight, 1u);
	const bool bCheckSolid = bClipLight && !m_aLightSolidWorlds.empty();
	const PReal fSolidProbeExtrude = LTMAX(g_pGlobs->m_fLMSampleExtrude, (PReal)0.05);
	const LTVector &vPolyNorm = pPoly->Normal();
	const LTPlane *pPolyPlane = pPoly->GetPlane();

	uint32 nGridSize = m_pWorld->GetLMGridSize(pPoly);

	//the increments per lm texel in each direction
	LTVector vColInc = pPoly->InverseP() * (float)nGridSize;
	LTVector vRowInc = pPoly->InverseQ() * (float)nGridSize;

	//determine if we need to shift the lightmap for supersampling
	PReal fShift = GetShiftAmount(pPoly);

	//the starting position for each row
	LTVector vRowStart =	pPoly->PolyO() + 
							pPoly->InverseP() * fShift + 
							pPoly->InverseQ() * fShift;

	//we also need to back up our start point to compensate for the fact that we calc
	//extra samples above and to the left
	vRowStart = vRowStart - vColInc - vRowInc;

	//see if these need to be adjusted based upon a world model transform
	if(pPoly->m_pWorld->m_bUsingTransform)
	{
		// Transform into the world model's space.
		MatVMul_InPlace_3x3(&pPoly->m_pWorld->m_mTransform, &vColInc);
		MatVMul_InPlace_3x3(&pPoly->m_pWorld->m_mTransform, &vRowInc);
		vRowStart = pPoly->m_pWorld->m_mTransform * vRowStart;
	}

	// Pre-calc the poly edge planes using caller's reusable scratch buffers
	cEdgePlanes.clear();
	cEdgeCounts.clear();

	CalcPolyEdgePlanes(pPoly, &cEdgePlanes, &cEdgeCounts);

	//the current lightmap pixel that is being set
	LTVector* pCurrTexel = pLightMap->m_Map.GetArray(); 

	//now we run through every pixel and light it
	for(int32 nCurrY = -1; nCurrY < nLMHeight; nCurrY++)
	{
		//reset the current position
		LTVector vCurrPos = vRowStart;

		for(int32 nCurrX = -1; nCurrX < nLMWidth; nCurrX++)
		{
			//now we need to run through every sample
			for(uint32 nCurrSub = 0; nCurrSub < nNumSamples; nCurrSub++)
			{
				//find the point we will be sampling
				LTVector vSubPos = vCurrPos +	vColInc * pvSampleList[nCurrSub].x + 
												vRowInc * pvSampleList[nCurrSub].y;

				//now we need to move the point onto the plane of the polygon
				vSubPos -= vPolyNorm * DIST_TO_PLANE(vSubPos, *pPolyPlane);

				const LTVector vIntersectPos = MovePointIntoPoly(vSubPos, cEdgePlanes, cEdgeCounts);
				bool bSubInSolid = false;
				if (bCheckSolid)
				{
					const LTVector vPlanePos = vIntersectPos - vPolyNorm * DIST_TO_PLANE(vIntersectPos, *pPolyPlane);
					const LTVector vProbePos = vPlanePos + vPolyNorm * fSolidProbeExtrude;
					bSubInSolid = IsPointInWorldSolid(vProbePos);
				}

				if (bSubInSolid)
				{
					aSBValid[nCurrentSample + nCurrSub] = 0u;
					pvSBColor[nCurrentSample + nCurrSub].Init(0.0f, 0.0f, 0.0f);
				}
				else
				{
					aSBValid[nCurrentSample + nCurrSub] = 1u;
					pvSBColor[nCurrentSample + nCurrSub] = 
							LightDirectionalPoint(	vIntersectPos, vSubPos,
													pPoly, bApplySunLight, 
													bClipLight, 
													pLightList, nNumLights, pStack); 
				}
				
			}//end for subsample

			//see if we need to modify the color
			if((nCurrX >= 0) && (nCurrY >= 0))
			{
				//init the actual pixel color
				LTVector vColor(0, 0, 0);

				//find the weight of the color
				float fTotalWeight = 0.0f;
				
				//now we run through the 4 quadrants and add up all the light
				//and factor in its weights

				//add the box to the upper left
				uint32 nSample = nCurrX * nNumSamples;
				GetContribution(&(pvSBColor[nSample]), &(aSBValid[nSample]), pvSampleList, nNumSamples, -1, -1, vColor, fTotalWeight);
				
				//add the box above
				nSample = (nCurrX + 1) * nNumSamples;
				GetContribution(&(pvSBColor[nSample]), &(aSBValid[nSample]), pvSampleList, nNumSamples, 0, -1, vColor, fTotalWeight);
				
				//add in the box to the left
				GetContribution(&(pvSBColor[nPrevSample]), &(aSBValid[nPrevSample]), pvSampleList, nNumSamples, -1, 0, vColor, fTotalWeight);
			
				//now we add up the current square
				GetContribution(&(pvSBColor[nCurrentSample]), &(aSBValid[nCurrentSample]), pvSampleList, nNumSamples, 0, 0, vColor, fTotalWeight);

				//now we need to normalize the light
				if(fTotalWeight > 1e-6f)
				{
					vColor /= fTotalWeight;
					*pCurrTexel += vColor;
					aTexelValid[(size_t)nCurrY * (size_t)nLMWidth + (size_t)nCurrX] = 1u;
				}
				else
				{
					aTexelValid[(size_t)nCurrY * (size_t)nLMWidth + (size_t)nCurrX] = 0u;
				}

				//move onto the next texel
				pCurrTexel++;

			}

			//now copy the previous square into the buffer
			if(nCurrX >= 0)
			{	
				for(uint32 nSample = 0; nSample < nNumSamples; nSample++)
				{
					pvSBColor[nCurrX * nNumSamples + nSample] =
						pvSBColor[nPrevSample + nSample];
					aSBValid[nCurrX * nNumSamples + nSample] =
						aSBValid[nPrevSample + nSample];
				}
			}

			//now we swap the buffers that are used for current and previous
			uint32 nTemp	= nCurrentSample;
			nCurrentSample	= nPrevSample;
			nPrevSample		= nTemp;

			//update where the next texel will be located
			vCurrPos += vColInc;

		}//end for X

		//now copy the previous square into the buffer
		if(nCurrX >= 0)
		{	
			for(uint32 nSample = 0; nSample < nNumSamples; nSample++)
			{
				pvSBColor[nCurrX * nNumSamples + nSample] =
					pvSBColor[nCurrentSample + nSample];
				aSBValid[nCurrX * nNumSamples + nSample] =
					aSBValid[nCurrentSample + nSample];
			}
		}

		//update where the next position will be
		vRowStart += vRowInc;

	}//end for Y

	if (bCheckSolid)
	{
		InpaintSolidLightmapTexels(*pLightMap, aTexelValid);
	}

	// Convert..
	FinishLightMap(nPolyIndex, pLightMap);

	//clean up the sample buffers
	delete [] pvSBColor;

    //make the lightmap correctly.
    return true;
}

void CLightMapMaker::BuildAmbientBVH()
{
	std::vector<SGpuAmbientPoly> ambPolys;
	std::vector<SGpuVec4> ambVerts;
	static const uint32 k_nSkipSurfFlags =
		SURF_INVISIBLE | SURF_SKY | SURF_NONEXISTENT |
		SURF_VISBLOCKER | SURF_PHYSICSBLOCKER | SURF_PARTICLEBLOCKER | SURF_RBSPLITTER;

	if (m_pWorld)
	{
		for (uint32 iModel = 0; iModel < m_pWorld->m_WorldModels.GetSize(); ++iModel)
		{
			CPreWorld *pModel = m_pWorld->m_WorldModels[iModel];
			if (!pModel || (pModel->m_WorldInfoFlags & WIF_VISBSP))
				continue;

			const bool bPhys = (pModel->m_WorldInfoFlags & WIF_PHYSICSBSP) != 0;
			if (!bPhys && !ShouldBlockLight(pModel))
				continue;

			for (GPOS pos = pModel->m_Polies; pos; )
			{
				const CPrePoly *pPoly = pModel->m_Polies.GetNext(pos);
				if (!pPoly || pPoly->NumVerts() < 3 || !pPoly->GetSurface() || !pPoly->GetPlane())
					continue;
				// Unsplit visible static brush polies represent each surface area once cleanly.
				if (pPoly->GetPPFlags() & (PP_LM_SPLIT | PP_PHYSICSONLY))
					continue;
				if (pPoly->GetSurfaceFlags() & k_nSkipSurfFlags)
					continue;
				if ((pPoly->GetSurfaceFlags() & SURF_CLIPLIGHT) == 0)
					continue;

				SGpuAmbientPoly ap;
				ap.cx = pPoly->GetCenter().x;
				ap.cy = pPoly->GetCenter().y;
				ap.cz = pPoly->GetCenter().z;
				ap.radius = pPoly->GetRadius();
				ap.nx = pPoly->GetPlane()->m_Normal.x;
				ap.ny = pPoly->GetPlane()->m_Normal.y;
				ap.nz = pPoly->GetPlane()->m_Normal.z;
				ap.dist = pPoly->GetPlane()->m_Dist;
				ap.area = GetPolyArea(pPoly);
				ap.ambR = (float)pPoly->GetSurface()->m_Ambient[0];
				ap.ambG = (float)pPoly->GetSurface()->m_Ambient[1];
				ap.ambB = (float)pPoly->GetSurface()->m_Ambient[2];
				ap.firstVert = (uint32)ambVerts.size();
				ap.numVerts = pPoly->NumVerts();
				ap.pad0 = ap.pad1 = 0;

				for (uint32 v = 0; v < ap.numVerts; ++v)
				{
					const LTVector &pt = pPoly->Pt(v);
					SGpuVec4 gv = { pt.x, pt.y, pt.z, 0.0f };
					ambVerts.push_back(gv);
				}
				ambPolys.push_back(ap);
			}
		}
	}

	m_AmbientBVH.Build(ambPolys, ambVerts);
}

void CLightMapMaker::InitGPUBaker(const PrePolyArray &polyList)
{
	std::vector<SGpuBVHTri> sceneTris;
	sceneTris.reserve(polyList.GetSize() * 2);

	for (uint32 i = 0; i < polyList.GetSize(); ++i)
	{
		const CPrePoly *pPoly = polyList[i];
		if (!pPoly || pPoly->NumVerts() < 3)
			continue;

		const uint32 skyFlag = (pPoly->GetSurfaceFlags() & SURF_SKY) ? 1u : 0u;
		const LTVector &v0 = pPoly->Pt(0);
		for (uint32 k = 2; k < pPoly->NumVerts(); ++k)
		{
			const LTVector &v1 = pPoly->Pt(k - 1);
			const LTVector &v2 = pPoly->Pt(k);
			SGpuBVHTri tri;
			tri.v0x = v0.x; tri.v0y = v0.y; tri.v0z = v0.z;
			tri.skyFlag = skyFlag;
			tri.e1x = v1.x - v0.x; tri.e1y = v1.y - v0.y; tri.e1z = v1.z - v0.z;
			tri.pad1 = 0;
			tri.e2x = v2.x - v0.x; tri.e2y = v2.y - v0.y; tri.e2z = v2.z - v0.z;
			tri.pad2 = 0;
			sceneTris.push_back(tri);
		}
	}

	const CAABB &cBounds = m_cPolyTree_World.GetBounds();
	float closestMin[3] = { cBounds.m_vMin.x, cBounds.m_vMin.y, cBounds.m_vMin.z };
	float closestMax[3] = { cBounds.m_vMax.x, cBounds.m_vMax.y, cBounds.m_vMax.z };

	const std::vector<SLMPolyTreeNode> &srcNodes = m_cPolyTree_World.GetNodes();
	std::vector<SGpuClosestTreeNode> closestNodes(srcNodes.size());
	for (size_t i = 0; i < srcNodes.size(); ++i)
	{
		const CAABB &cSubBounds = srcNodes[i].m_cSubtreeBounds;
		closestNodes[i].minX = cSubBounds.m_vMin.x;
		closestNodes[i].minY = cSubBounds.m_vMin.y;
		closestNodes[i].minZ = cSubBounds.m_vMin.z;
		closestNodes[i].firstPoly = srcNodes[i].m_nFirstPoly;
		closestNodes[i].maxX = cSubBounds.m_vMax.x;
		closestNodes[i].maxY = cSubBounds.m_vMax.y;
		closestNodes[i].maxZ = cSubBounds.m_vMax.z;
		closestNodes[i].polyCount = srcNodes[i].m_nPolyCount;
		closestNodes[i].leftNode = srcNodes[i].m_nLeftNode;
		closestNodes[i].pad0 = 0;
		closestNodes[i].pad1 = 0;
		closestNodes[i].pad2 = 0;
	}

	const std::vector<CLMPoly> &srcPolys = m_cPolyTree_World.GetPolys();
	std::vector<SGpuClosestPoly> closestPolys(srcPolys.size());
	for (size_t i = 0; i < srcPolys.size(); ++i)
	{
		const CLMPoly &cPoly = srcPolys[i];
		const CAABB &cVertBounds = cPoly.GetVertBounds();
		const LTVector &vCenter = cPoly.GetCenter();
		closestPolys[i].minX = cVertBounds.m_vMin.x;
		closestPolys[i].minY = cVertBounds.m_vMin.y;
		closestPolys[i].minZ = cVertBounds.m_vMin.z;
		closestPolys[i].radius = cPoly.GetRadius();
		closestPolys[i].maxX = cVertBounds.m_vMax.x;
		closestPolys[i].maxY = cVertBounds.m_vMax.y;
		closestPolys[i].maxZ = cVertBounds.m_vMax.z;
		closestPolys[i].firstVert = cPoly.GetFirstVert();
		closestPolys[i].cx = vCenter.x;
		closestPolys[i].cy = vCenter.y;
		closestPolys[i].cz = vCenter.z;
		closestPolys[i].numVerts = cPoly.GetNumVerts();

		const CPrePoly *pPre = cPoly.GetPrePoly();
		if (pPre && pPre->GetSurface())
		{
			closestPolys[i].ambR = (float)pPre->GetSurface()->m_Ambient[0];
			closestPolys[i].ambG = (float)pPre->GetSurface()->m_Ambient[1];
			closestPolys[i].ambB = (float)pPre->GetSurface()->m_Ambient[2];
		}
		else
		{
			closestPolys[i].ambR = 0.0f;
			closestPolys[i].ambG = 0.0f;
			closestPolys[i].ambB = 0.0f;
		}
		closestPolys[i].pad = 0;
		if (cPoly.HasPlane())
		{
			const LTPlane &cPlane = cPoly.GetPlane();
			closestPolys[i].normX = cPlane.m_Normal.x;
			closestPolys[i].normY = cPlane.m_Normal.y;
			closestPolys[i].normZ = cPlane.m_Normal.z;
			closestPolys[i].planeDist = cPlane.m_Dist;
		}
		else
		{
			closestPolys[i].normX = 0.0f;
			closestPolys[i].normY = 1.0f;
			closestPolys[i].normZ = 0.0f;
			closestPolys[i].planeDist = 0.0f;
		}
	}

	const std::vector<LTVector> &srcVerts = m_cPolyTree_World.GetPolyVerts();
	std::vector<SGpuVec4> closestVerts(srcVerts.size());
	for (size_t i = 0; i < srcVerts.size(); ++i)
	{
		closestVerts[i].x = srcVerts[i].x;
		closestVerts[i].y = srcVerts[i].y;
		closestVerts[i].z = srcVerts[i].z;
		closestVerts[i].w = 0.0f;
	}

	std::string statusMsg;
	if (m_GPUBaker.Init(sceneTris, m_AmbientBVH, closestMin, closestMax, closestNodes, closestPolys, closestVerts, statusMsg))
	{
		if (!m_GPUBaker.UploadSolidBSP(m_aLightSolidWorlds, m_aLightSolidNodes))
			DrawStatusText(eST_Warning, "GPU solid BSP upload failed (%s); sample prep will use CPU", m_GPUBaker.GetLastError().c_str());
	}
	if (!statusMsg.empty())
		DrawStatusText(eST_Normal, "%s", statusMsg.c_str());
}

static void AppendFlattenedSolidWorld(
	const CPreWorld *pTreeWorld,
	const LTVector &vBoundsMin,
	const LTVector &vBoundsMax,
	bool bCheckAABB,
	std::vector<SGpuSolidWorld> &outWorlds,
	std::vector<SGpuSolidBSPNode> &outNodes)
{
	if (!pTreeWorld || !IsValidNode(pTreeWorld->m_RootNode))
		return;

	std::unordered_map<const CNode*, uint32_t> nodeMap;
	std::vector< std::pair<const CNode*, uint32_t> > workStack;

	auto EncodeNode = [&](const CNode *pNode) -> uint32_t
	{
		if (pNode == NODE_OUT)
			return k_nGpuBspOut;
		if (!IsValidNode(const_cast<CNode*>(pNode)))
			return k_nGpuBspIn;

		auto it = nodeMap.find(pNode);
		if (it != nodeMap.end())
			return it->second;

		const uint32_t newIdx = (uint32_t)outNodes.size();
		SGpuSolidBSPNode bn;
		bn.nx = pNode->Normal().x;
		bn.ny = pNode->Normal().y;
		bn.nz = pNode->Normal().z;
		bn.dist = pNode->Dist();
		bn.frontChild = k_nGpuBspIn;
		bn.backChild = k_nGpuBspIn;
		bn.pad0 = bn.pad1 = 0;
		outNodes.push_back(bn);
		nodeMap.insert(std::make_pair(pNode, newIdx));
		workStack.push_back(std::make_pair(pNode, newIdx));
		return newIdx;
	};

	const uint32_t rootIdx = EncodeNode(pTreeWorld->m_RootNode);
	while (!workStack.empty())
	{
		const CNode *pCur = workStack.back().first;
		const uint32_t idx = workStack.back().second;
		workStack.pop_back();

		const uint32_t frontIdx = EncodeNode(pCur->m_Sides[FrontSide]);
		const uint32_t backIdx = EncodeNode(pCur->m_Sides[BackSide]);
		outNodes[idx].frontChild = frontIdx;
		outNodes[idx].backChild = backIdx;
	}

	SGpuSolidWorld sw;
	sw.minX = vBoundsMin.x;
	sw.minY = vBoundsMin.y;
	sw.minZ = vBoundsMin.z;
	sw.rootNode = rootIdx;
	sw.maxX = vBoundsMax.x;
	sw.maxY = vBoundsMax.y;
	sw.maxZ = vBoundsMax.z;
	sw.bCheckAABB = bCheckAABB ? 1u : 0u;
	outWorlds.push_back(sw);
}

void CLightMapMaker::BuildLightSolidBSP()
{
	m_aLightSolidWorlds.clear();
	m_aLightSolidNodes.clear();
	if (!m_pWorld)
		return;

	static const uint32 k_nNonBspFlags =
		SURF_VISBLOCKER | SURF_NONEXISTENT | SURF_PHYSICSBLOCKER | SURF_PARTICLEBLOCKER;

	for (uint32 iWorld = 0; iWorld < m_pWorld->m_WorldModels.GetSize(); ++iWorld)
	{
		CPreWorld *pWorld = m_pWorld->m_WorldModels[iWorld];
		if (!pWorld || (pWorld->m_WorldInfoFlags & WIF_VISBSP))
			continue;
		if (!IsValidNode(pWorld->m_RootNode))
			continue;

		const bool bPhys = (pWorld->m_WorldInfoFlags & WIF_PHYSICSBSP) != 0;
		if (!bPhys && !ShouldBlockLight(pWorld))
			continue;

		bool bHasNonClipLight = false;
		std::vector<CPrePoly*> clipPolies;
		for (GPOS pos = pWorld->m_Polies; pos; )
		{
			CPrePoly *pPoly = pWorld->m_Polies.GetNext(pos);
			if (!pPoly || pPoly->NumVerts() < 3 || !pPoly->GetSurface() || !pPoly->GetPlane())
				continue;
			if (pPoly->GetPPFlags() & PP_LM_SPLIT)
				continue;
			const uint32 nFlags = pPoly->GetSurfaceFlags();
			if (nFlags & k_nNonBspFlags)
				continue;
			if (nFlags & SURF_CLIPLIGHT)
				clipPolies.push_back(pPoly);
			else
				bHasNonClipLight = true;
		}

		// World model contains no light-clipping geometry at all -> never treat as light solid.
		if (clipPolies.empty())
			continue;

		// Fast path: every BSP-active surface already clips light, reuse existing BSP nodes directly.
		if (!bHasNonClipLight)
		{
			AppendFlattenedSolidWorld(
				pWorld, pWorld->m_PosMin, pWorld->m_PosMax, !bPhys,
				m_aLightSolidWorlds, m_aLightSolidNodes);
			continue;
		}

		// Mixed ClipLight=TRUE / ClipLight=FALSE geometry: build a solid BSP over SURF_CLIPLIGHT
		// polies only so LightGrid points inside ClipLight=FALSE brushes are never blocked.
		CPreWorld lightSolidWorld(m_pWorld);
		lightSolidWorld.m_WorldInfoFlags = 0;

		const bool bHasWorldPoints = (pWorld->m_Points.GetSize() > 0);
		bool bCloneOK = true;
		for (size_t iPoly = 0; iPoly < clipPolies.size(); ++iPoly)
		{
			CPrePoly *pSrc = clipPolies[iPoly];
			CPrePoly *pClone = pSrc->Clone();
			if (!pClone)
			{
				bCloneOK = false;
				break;
			}
			pClone->m_pOriginalBrushPoly = NULL;
			pClone->m_pReplacement = NULL;
			for (uint32 v = 0; v < pClone->NumVerts(); ++v)
			{
				pClone->Pt(v) = (bHasWorldPoints && pSrc->Index(v) < pWorld->m_Points.GetSize())
					? pWorld->PolyPt(pSrc, v)
					: pSrc->Pt(v);
			}
			pClone->FlushCenter();
			lightSolidWorld.m_Polies.Append(pClone);
		}

		bool bBuilt = false;
		if (bCloneOK)
		{
			struct SMakingWorldModelGuard
			{
				CProcessorGlobs *pGlobs;
				bool bSaved;
				explicit SMakingWorldModelGuard(CProcessorGlobs *g) : pGlobs(g), bSaved(g ? g->m_bMakingWorldModel : false)
				{
					if (pGlobs) pGlobs->m_bMakingWorldModel = true;
				}
				~SMakingWorldModelGuard()
				{
					if (pGlobs) pGlobs->m_bMakingWorldModel = bSaved;
				}
			} wmGuard(g_pGlobs);

			CBspGen bspGen;
			CBspGenOptions opts;
			opts.m_pWorld = &lightSolidWorld;
			opts.m_bPostProcess = false;
			opts.m_nThreadsToUse = 0;
			bBuilt = bspGen.GenerateBspTree(&opts) && IsValidNode(lightSolidWorld.m_RootNode);
		}

		if (bBuilt)
		{
			AppendFlattenedSolidWorld(
				&lightSolidWorld, pWorld->m_PosMin, pWorld->m_PosMax, !bPhys,
				m_aLightSolidWorlds, m_aLightSolidNodes);
		}
		else
		{
			AppendFlattenedSolidWorld(
				pWorld, pWorld->m_PosMin, pWorld->m_PosMax, !bPhys,
				m_aLightSolidWorlds, m_aLightSolidNodes);
		}
	}
}

void CLightMapMaker::BuildGPULights(bool bOnlyGrid, std::vector<SGpuLight> &outLights) const
{
	outLights.clear();
	outLights.reserve(m_LightDefs.GetSize());
	for (uint32 i = 0; i < m_LightDefs.GetSize(); ++i)
	{
		const CLightDef *pLight = m_LightDefs[i];
		if (!pLight)
			continue;
		if (bOnlyGrid && (!pLight->m_bLightGrid || pLight->m_fObjectBrightScale <= 0.0f))
			continue;

		SGpuLight gl;
		gl.posX = pLight->m_Pos.x; gl.posY = pLight->m_Pos.y; gl.posZ = pLight->m_Pos.z;
		gl.maxDistSqr = pLight->m_MaxDistSqr;
		gl.dirX = pLight->m_Direction.x; gl.dirY = pLight->m_Direction.y; gl.dirZ = pLight->m_Direction.z;
		gl.maxDist = pLight->m_MaxDist;
		gl.colorR = pLight->m_InnerColor.x; gl.colorG = pLight->m_InnerColor.y; gl.colorB = pLight->m_InnerColor.z;
		gl.cosFOV = pLight->GetCosFOV();
		gl.attType = (uint32)pLight->m_eAttenuation;
		gl.bClip = pLight->m_bClip ? 1u : 0u;
		gl.bDirectional = pLight->m_bDirectional ? 1u : 0u;
		gl.pad0 = 0;
		gl.attA = pLight->m_A;
		gl.attB = pLight->m_B;
		gl.attC = pLight->m_C;
		gl.objBrightScale = pLight->m_fObjectBrightScale;
		outLights.push_back(gl);
	}
}

uint32 CLightMapMaker::CalcLightIndicesTouchingPoly(
	CPrePoly *pPoly, const CFullLightMap *pLightMap, uint32 *pLightIndices, uint32 nMaxListSize) const
{
	uint32 nNumLights = 0;
	for (uint32 nCurrLight = 0; nCurrLight < m_LightDefs.GetSize(); ++nCurrLight)
	{
		CLightDef *pLight = m_LightDefs[nCurrLight];
		if (!pLight->m_bLightWorld)
			continue;

		if (const_cast<CLightMapMaker*>(this)->LightTouchesPoly(pLight, pPoly, pLightMap))
		{
			pLightIndices[nNumLights++] = nCurrLight;
			if (nNumLights >= nMaxListSize)
				break;
		}
	}
	return nNumLights;
}

bool CLightMapMaker::CreateLightGridGPU(const LightTable &Dims, PVector **pTable, bool bAmbient)
{
	uint32 nTotalPoints = 0;
	if (!CalcSafeGridTotalPoints(Dims, nTotalPoints))
		return false;
	if (nTotalPoints == 0)
		return true;

	std::vector<SGpuLight> gridLights;
	BuildGPULights(true, gridLights);

	const float lookupStart[3] = { Dims.m_LookupStart.x, Dims.m_LookupStart.y, Dims.m_LookupStart.z };
	const float blockSize[3] = { (float)Dims.m_BlockSize.x, (float)Dims.m_BlockSize.y, (float)Dims.m_BlockSize.z };
	const uint32_t lookupSize[3] = { Dims.m_LookupSize[0], Dims.m_LookupSize[1], Dims.m_LookupSize[2] };
	const float ambientLight[3] = { m_AmbientLight.x, m_AmbientLight.y, m_AmbientLight.z };

	const float *pSamplePositionsXYZ =
		(m_aGridSamplePosFloats.size() == (size_t)nTotalPoints * 3) ? m_aGridSamplePosFloats.data() : NULL;

	PVector *pLocal = new PVector[Dims.m_FullLookupSize];
	if (!pLocal)
		return false;

	if (sizeof(PVector) == sizeof(float) * 3)
	{
		if (!m_GPUBaker.ComputeLightGrid(
			lookupStart, blockSize, lookupSize, ambientLight,
			m_bClipLight, bAmbient, (g_pGlobs && g_pGlobs->m_bVolumetricAmbient),
			gridLights, reinterpret_cast<float*>(pLocal), pSamplePositionsXYZ))
		{
			delete[] pLocal;
			return false;
		}
	}
	else
	{
		std::vector<float> rgbFloats((size_t)nTotalPoints * 3);
		if (!m_GPUBaker.ComputeLightGrid(
			lookupStart, blockSize, lookupSize, ambientLight,
			m_bClipLight, bAmbient, (g_pGlobs && g_pGlobs->m_bVolumetricAmbient),
			gridLights, rgbFloats.data(), pSamplePositionsXYZ))
		{
			delete[] pLocal;
			return false;
		}
		for (uint32 i = 0; i < nTotalPoints; ++i)
		{
			pLocal[i].Init(rgbFloats[(size_t)i * 3 + 0], rgbFloats[(size_t)i * 3 + 1], rgbFloats[(size_t)i * 3 + 2]);
		}
	}

	*pTable = pLocal;
	return true;
}

namespace
{
	struct SBatchPolyMeta
	{
		uint32 iPoly;
		uint32 lmWidth;
		uint32 lmHeight;
		uint32 gridW;
		uint32 gridH;
		uint32 cellOffset;
		PVector fillColor;
	};

	struct SBatchFinishJobState
	{
		CLightMapMaker *pMaker;
		const std::vector<SBatchPolyMeta> *pMeta;
		const std::vector<SGpuVec4> *pCellColors;
		bool bSuperSample;
		uint32 nextIdx;
		void *pCS;
	};
}

void CLightMapMaker::BatchFinishCB(void *pUser)
{
	SBatchFinishJobState *pState = (SBatchFinishJobState*)pUser;
	CFullLightMap workerLM;

	for (;;)
	{
		uint32 idx = 0xFFFFFFFFu;
		thd_EnterCriticalSection(pState->pCS);
		if (pState->nextIdx < (uint32)pState->pMeta->size())
			idx = pState->nextIdx++;
		thd_LeaveCriticalSection(pState->pCS);

		if (idx >= (uint32)pState->pMeta->size())
			break;

		const SBatchPolyMeta &meta = (*pState->pMeta)[idx];
		workerLM.SetSize(meta.lmWidth, meta.lmHeight);

		const SGpuVec4 *pCells = &(*pState->pCellColors)[pState->bSuperSample ? (meta.cellOffset * 4u) : meta.cellOffset];
		PVector *pOut = workerLM.m_Map.GetArray();
		const uint32 nTotalTexels = meta.lmWidth * meta.lmHeight;
		std::vector<uint8> aValidMask(nTotalTexels, 1u);

		for (uint32 y = 0; y < meta.lmHeight; ++y)
		{
			for (uint32 x = 0; x < meta.lmWidth; ++x)
			{
				const uint32 dstIdx = y * meta.lmWidth + x;
				if (pState->bSuperSample)
				{
					const SGpuVec4 &c00 = pCells[((y * meta.gridW + x) * 4u) + 3u];
					const SGpuVec4 &c10 = pCells[((y * meta.gridW + (x + 1)) * 4u) + 2u];
					const SGpuVec4 &c01 = pCells[(((y + 1) * meta.gridW + x) * 4u) + 1u];
					const SGpuVec4 &c11 = pCells[(((y + 1) * meta.gridW + (x + 1)) * 4u) + 0u];
					const float wTotal = c00.w + c10.w + c01.w + c11.w;
					if (wTotal > 1e-6f)
					{
						const float invW = 1.0f / wTotal;
						pOut[dstIdx].Init(
							meta.fillColor.x + invW * (c00.x + c10.x + c01.x + c11.x),
							meta.fillColor.y + invW * (c00.y + c10.y + c01.y + c11.y),
							meta.fillColor.z + invW * (c00.z + c10.z + c01.z + c11.z));
					}
					else
					{
						pOut[dstIdx] = meta.fillColor;
						aValidMask[dstIdx] = 0u;
					}
				}
				else
				{
					const SGpuVec4 &c = pCells[y * meta.gridW + x];
					if (c.w > 1e-6f)
					{
						const float invW = 1.0f / c.w;
						pOut[dstIdx].Init(
							meta.fillColor.x + invW * c.x,
							meta.fillColor.y + invW * c.y,
							meta.fillColor.z + invW * c.z);
					}
					else
					{
						pOut[dstIdx] = meta.fillColor;
						aValidMask[dstIdx] = 0u;
					}
				}
			}
		}

		InpaintSolidLightmapTexels(workerLM, aValidMask);
		pState->pMaker->FinishLightMap(meta.iPoly, &workerLM);
	}
}

bool CLightMapMaker::CalculateLightFrameGPU()
{
	const uint32 nTotalPolies = m_pCurAnim->m_Polies.GetSize();
	if (nTotalPolies == 0)
		return true;

	std::vector<SGpuLight> allLights;
	BuildGPULights(false, allLights);
	if (!m_GPUBaker.UpdateLights(allLights))
		return false;

	const bool bSuperSample = g_pGlobs->m_bLMSuperSample;
	std::vector<SGpuVec4> filterSamples;
	if (bSuperSample)
	{
		uint32 nFilterSize = 0;
		PVector *pvFilter = CreateSubSampleFilter(
			g_pGlobs->m_nLMNumSamplesOnSide,
			g_pGlobs->m_nLMNumSamplesOnSide,
			nFilterSize);
		if (!pvFilter)
			return false;

		filterSamples.resize(nFilterSize);
		for (uint32 i = 0; i < nFilterSize; ++i)
		{
			filterSamples[i].x = pvFilter[i].x;
			filterSamples[i].y = pvFilter[i].y;
			filterSamples[i].z = pvFilter[i].z;
			filterSamples[i].w = 0.0f;
		}
		delete [] pvFilter;
	}
	else
	{
		SGpuVec4 s = { 0.0f, 0.0f, 1.0f, 0.0f };
		filterSamples.push_back(s);
	}

	const float sunDir[3] = { m_SunLightDir.x, m_SunLightDir.y, m_SunLightDir.z };
	const float sunColor[3] = { m_SunLightInner.x, m_SunLightInner.y, m_SunLightInner.z };

	const uint32 k_nMaxBatchPolies = 2048;
	const uint32 k_nMaxBatchCells = bSuperSample ? 131072u : 524288u;
	const uint32 k_nMaxBatchEdgePolys = 524288;
	const uint32 k_nMaxBatchEdgePlanes = 1048576;

	std::vector<SGpuPolyJob> jobs;
	std::vector<SBatchPolyMeta> batchMeta;
	std::vector<uint32_t> polyLightIndices;
	std::vector<SGpuEdgePoly> edgePolys;
	std::vector<SGpuVec4> edgePlanes;
	std::vector<SGpuVec4> outCellColors;

	TPlaneList cEdgePlanes;
	TPlaneCountList cEdgeCounts;
	std::vector<PVector> cEdgeMins;
	std::vector<PVector> cEdgeMaxs;
	CFullLightMap scratchLM;
	uint32 lightIdxBuf[MAX_LIGHTS_PER_POLYGON];
	uint32 totalCells = 0;
	int32 lastPct = -1;

	auto FlushBatch = [&]() -> bool
	{
		if (jobs.empty())
			return true;

		if (!m_GPUBaker.ComputeLightmapBatch(
			sunDir, m_fSunRayLength, sunColor, m_SunLightBrightScale,
			g_pGlobs->m_fLMSampleExtrude, filterSamples, jobs,
			polyLightIndices, edgePolys, edgePlanes, totalCells, outCellColors, bSuperSample))
		{
			return false;
		}

		SBatchFinishJobState finState;
		finState.pMaker = this;
		finState.pMeta = &batchMeta;
		finState.pCellColors = &outCellColors;
		finState.bSuperSample = bSuperSample;
		finState.nextIdx = 0;
		finState.pCS = m_ThreadCS;

		const uint32 nWorkers = thd_ResolveThreadCount(g_pGlobs->m_nThreads, (uint32)batchMeta.size(), MAX_THREADS);
		thd_RunWorkers(BatchFinishCB, &finState, nWorkers);

		jobs.clear();
		batchMeta.clear();
		polyLightIndices.clear();
		edgePolys.clear();
		edgePlanes.clear();
		totalCells = 0;
		return true;
	};

	for (uint32 iPoly = 0; iPoly < nTotalPolies; ++iPoly)
	{
		CPrePoly *pPoly = m_pWorld->GetLMPoly(&m_pCurAnim->m_Polies[iPoly]);
		if (!pPoly)
			return false;

		const int32 nPct = (int32)(((uint64)(iPoly + 1) * 100) / nTotalPolies);
		if (nPct != lastPct)
		{
			lastPct = nPct;
			SetProgressBar((float)(iPoly + 1) / (float)nTotalPolies);
		}

		if (!ShouldLightmap(pPoly))
			continue;

		if (!InitPolygonFullLightMap(pPoly, &scratchLM))
			return false;

		if (!(pPoly->GetSurfaceFlags() & SURF_RECEIVELIGHT))
		{
			FinishLightMap(iPoly, &scratchLM);
			continue;
		}

		bool bApplySunLight = m_bStaticSunLight &&
			(pPoly->Normal().Dot(m_SunLightDir) <= 0.0f) &&
			(pPoly->GetSurfaceFlags() & SURF_RECEIVESUNLIGHT);
		const bool bClipLight = (pPoly->GetSurfaceFlags() & SURF_RECEIVESHADOWS) && m_bClipLight;

		const uint32 nNumLights = CalcLightIndicesTouchingPoly(pPoly, &scratchLM, lightIdxBuf, MAX_LIGHTS_PER_POLYGON);
		if (nNumLights == 0 && !bApplySunLight)
		{
			FinishLightMap(iPoly, &scratchLM);
			continue;
		}

		const uint32 gridW = bSuperSample ? (scratchLM.m_Width + 1) : scratchLM.m_Width;
		const uint32 gridH = bSuperSample ? (scratchLM.m_Height + 1) : scratchLM.m_Height;
		const uint32 polyCells = gridW * gridH;

		cEdgePlanes.clear();
		cEdgeCounts.clear();
		cEdgeMins.clear();
		cEdgeMaxs.clear();
		CalcPolyEdgePlanes(pPoly, &cEdgePlanes, &cEdgeCounts, &cEdgeMins, &cEdgeMaxs);

		if (!jobs.empty() && (
			(jobs.size() >= k_nMaxBatchPolies) ||
			(totalCells + polyCells > k_nMaxBatchCells) ||
			(edgePolys.size() + cEdgeCounts.size() > k_nMaxBatchEdgePolys) ||
			(edgePlanes.size() + cEdgePlanes.size() > k_nMaxBatchEdgePlanes)))
		{
			if (!FlushBatch())
				return false;
		}

		const uint32 nGridSize = m_pWorld->GetLMGridSize(pPoly);
		LTVector vColInc = pPoly->InverseP() * (float)nGridSize;
		LTVector vRowInc = pPoly->InverseQ() * (float)nGridSize;
		const PReal fShift = GetShiftAmount(pPoly);
		LTVector vRowStart = pPoly->PolyO() + pPoly->InverseP() * fShift + pPoly->InverseQ() * fShift;
		if (bSuperSample)
			vRowStart = vRowStart - vColInc - vRowInc;

		const bool bTransformed = pPoly->m_pWorld->m_bUsingTransform;
		if (bTransformed)
		{
			MatVMul_InPlace_3x3(&pPoly->m_pWorld->m_mTransform, &vColInc);
			MatVMul_InPlace_3x3(&pPoly->m_pWorld->m_mTransform, &vRowInc);
			vRowStart = pPoly->m_pWorld->m_mTransform * vRowStart;
		}

		const uint32 edgePolyStart = (uint32)edgePolys.size();
		uint32 planeCursor = 0;
		for (uint32 epIdx = 0; epIdx < (uint32)cEdgeCounts.size(); ++epIdx)
		{
			SGpuEdgePoly gep;
			if (bTransformed)
			{
				gep.minX = gep.minY = gep.minZ = -1.0e20f;
				gep.maxX = gep.maxY = gep.maxZ =  1.0e20f;
			}
			else
			{
				gep.minX = cEdgeMins[epIdx].x;
				gep.minY = cEdgeMins[epIdx].y;
				gep.minZ = cEdgeMins[epIdx].z;
				gep.maxX = cEdgeMaxs[epIdx].x;
				gep.maxY = cEdgeMaxs[epIdx].y;
				gep.maxZ = cEdgeMaxs[epIdx].z;
			}
			gep.firstPlane = (uint32)edgePlanes.size();
			gep.numPlanes = cEdgeCounts[epIdx];
			edgePolys.push_back(gep);
			for (uint32 pi = 0; pi < gep.numPlanes; ++pi)
			{
				const LTPlane &pl = cEdgePlanes[planeCursor + pi];
				SGpuVec4 gp = { pl.m_Normal.x, pl.m_Normal.y, pl.m_Normal.z, pl.m_Dist };
				edgePlanes.push_back(gp);
			}
			planeCursor += gep.numPlanes;
		}

		const uint32 lightStart = (uint32)polyLightIndices.size();
		for (uint32 li = 0; li < nNumLights; ++li)
			polyLightIndices.push_back(lightIdxBuf[li]);

		SGpuPolyJob job;
		job.rowStartX = vRowStart.x; job.rowStartY = vRowStart.y; job.rowStartZ = vRowStart.z;
		job.lmWidth = scratchLM.m_Width;
		job.uVecX = vColInc.x; job.uVecY = vColInc.y; job.uVecZ = vColInc.z;
		job.lmHeight = scratchLM.m_Height;
		job.vVecX = vRowInc.x; job.vVecY = vRowInc.y; job.vVecZ = vRowInc.z;
		job.gridW = gridW;
		job.normX = pPoly->Normal().x; job.normY = pPoly->Normal().y; job.normZ = pPoly->Normal().z;
		job.gridH = gridH;
		job.planeDist = pPoly->GetPlane()->m_Dist;
		job.lightPenScale = pPoly->GetSurface()->m_fLightPenScale;
		job.applySun = bApplySunLight ? 1u : 0u;
		job.clipLight = bClipLight ? 1u : 0u;
		job.lightStart = lightStart;
		job.lightCount = nNumLights;
		job.edgePolyStart = edgePolyStart;
		job.edgePolyCount = (uint32)cEdgeCounts.size();
		job.cellOffset = totalCells;
		job.pad0 = job.pad1 = job.pad2 = 0;
		jobs.push_back(job);

		SBatchPolyMeta meta;
		meta.iPoly = iPoly;
		meta.lmWidth = scratchLM.m_Width;
		meta.lmHeight = scratchLM.m_Height;
		meta.gridW = gridW;
		meta.gridH = gridH;
		meta.cellOffset = totalCells;
		meta.fillColor = m_AmbientLight;
		if (m_bApplyBrushAmbient)
		{
			meta.fillColor += PVector(
				pPoly->GetSurface()->m_Ambient[0],
				pPoly->GetSurface()->m_Ambient[1],
				pPoly->GetSurface()->m_Ambient[2]);
		}
		batchMeta.push_back(meta);

		totalCells += polyCells;
	}

	if (!FlushBatch())
		return false;

	SetProgressBar(0.0f);
	return true;
}



