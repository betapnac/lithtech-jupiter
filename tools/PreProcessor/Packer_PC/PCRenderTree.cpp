//////////////////////////////////////////////////////////////////////////////
// PC-specific octree representation of the world

#pragma warning(disable:4786)

#include "bdefs.h"

#include "preworld.h"
#include "prepoly.h"
#include "pcrendertree.h"
#include "pcrendertreenode.h"
#include "pcrendershaders.h"
#include "pcfileio.h"
#include <stack>
#include <vector>

#include "processing.h"
#include "threads.h"
#include <algorithm>

//////////////////////////////////////////////////////////////////////////////
// CPCRenderTree implementation

CPCRenderTree::CPCRenderTree() :
	m_pRoot(0)
{
}

CPCRenderTree::CPCRenderTree(const CPCRenderTree &cOther) :
	m_cLMData(cOther.m_cLMData),
	m_aLightGroupList(cOther.m_aLightGroupList),
	m_aLightGroupPolyKeys(cOther.m_aLightGroupPolyKeys)
{
	if (cOther.m_pRoot)
		m_pRoot = cOther.m_pRoot->Clone(this);
	else
		m_pRoot = 0;
}

CPCRenderTree &CPCRenderTree::operator=(const CPCRenderTree &cOther)
{
	delete m_pRoot;
	if (cOther.m_pRoot)
		m_pRoot = cOther.m_pRoot->Clone(this);
	else
		m_pRoot = 0;
	m_cLMData = cOther.m_cLMData;
	m_aLightGroupList = cOther.m_aLightGroupList;
	m_aLightGroupPolyKeys = cOther.m_aLightGroupPolyKeys;
	return *this;
}

CPCRenderTree::~CPCRenderTree()
{
	delete m_pRoot;
}

bool CPCRenderTree::ReadWorld(const CPreMainWorld *pMainWorld, const CPreWorld *pWorld)
{
	// Make sure the world's polys have bounding boxes
	for (GPOS iBoundsPoly = pWorld->m_Polies.GetHeadPosition(); iBoundsPoly; )
	{
		const CPrePoly *pCurPoly = pWorld->m_Polies.GetNext(iBoundsPoly);
		pCurPoly->CalcExtents(0.01f);
	}

	delete m_pRoot;

	// Set up the root node
	m_pRoot = new CPCRenderTreeNode(this);
	LTVector vHalfDims = (pWorld->m_PosMax - pWorld->m_PosMin) * 0.5f;
	m_pRoot->SetCenter(vHalfDims + pWorld->m_PosMin);
	m_pRoot->SetHalfDims(vHalfDims);

	uint32 nWorldIndex = pMainWorld->GetWorldIndex(pWorld);

	// Add the polys from the lightmaps
	if (pMainWorld->m_LightAnims.GetSize() > 0)
	{
		CPreLightAnim *pCurLMAnim = pMainWorld->m_LightAnims[0];
		m_pRoot->SetCurLightmap(pCurLMAnim);
		// Get the per-poly lightmap data map
		TPolyLMDataMap &cPolyLMData = m_cLMData[pCurLMAnim];

		// Add the polys to the root node
		for (uint32 nLMPoly = 0; nLMPoly < pCurLMAnim->m_Polies.GetSize(); ++nLMPoly)
		{
			CPrePolyRef cPolyRef = pCurLMAnim->m_Polies[nLMPoly];
			// Skip over lightmaps that aren't on the main world
			if (cPolyRef.m_iWorld != nWorldIndex)
				continue;
			const CPrePoly *pPoly = pMainWorld->GetLMPoly(&cPolyRef);
			if (!pPoly)
			{
				ASSERT(!"Invalid poly ref found in lightmap animation");
				continue;
			}
			// Add the poly to the lightmap data
			// Note : Only first frame of the animation is supported at this point.  :(
			cPolyLMData[pPoly] = pCurLMAnim->m_Frames[0]->m_PolyMaps[nLMPoly];

			// Add the poly to the root node
			m_pRoot->AddPoly(pPoly, false);
		}
	}

	m_pRoot->SetCurLightmap(LTNULL);
	// Add the polys for the texturing
	for (GPOS iAddPoly = pWorld->m_Polies.GetHeadPosition(); iAddPoly; )
	{
		const CPrePoly *pAddPoly = pWorld->m_Polies.GetNext(iAddPoly);
		if (pAddPoly->GetPPFlags() & PP_PHYSICSONLY)
			continue;
		m_pRoot->AddPoly(pAddPoly, true);
	}

	// Copy the light group list
	m_aLightGroupList.clear();
	m_aLightGroupList.insert(m_aLightGroupList.end(), pMainWorld->m_aLightGroups.begin(), pMainWorld->m_aLightGroups.end());

	m_aLightGroupPolyKeys.clear();
	for (size_t iGroup = 0; iGroup < m_aLightGroupList.size(); ++iGroup)
	{
		const CPreLightGroup *pGroup = m_aLightGroupList[iGroup];
		if (!pGroup)
			continue;
		const CPreLightGroup::TPolyDataList &aPolies = pGroup->GetPolyData();
		for (size_t iPD = 0; iPD < aPolies.size(); ++iPD)
		{
			if (!aPolies[iPD].m_pLightmap)
				continue;
			const uint64 key = (((uint64)aPolies[iPD].m_hPoly.m_iWorld) << 32) | (uint64)aPolies[iPD].m_hPoly.m_iPoly;
			m_aLightGroupPolyKeys.push_back(key);
		}
	}
	std::sort(m_aLightGroupPolyKeys.begin(), m_aLightGroupPolyKeys.end());
	m_aLightGroupPolyKeys.erase(std::unique(m_aLightGroupPolyKeys.begin(), m_aLightGroupPolyKeys.end()), m_aLightGroupPolyKeys.end());

	return true;
}

uint32 CPCRenderTree::CountNodes()
{
	if (!m_pRoot)
		return 0;

	uint32 nResult = 0;

	std::stack<CPCRenderTreeNode*> cNodeStack;
	cNodeStack.push(m_pRoot);
	while (!cNodeStack.empty())
	{
		// Get the current node off the top
		CPCRenderTreeNode *pCurNode = cNodeStack.top();
		cNodeStack.pop();

		// Set the node's index
		pCurNode->SetIndex(nResult);

		// Count it
		++nResult;

		// Push the children on the stack
		for (uint32 nChildLoop = 0; nChildLoop < CPCRenderTreeNode::k_NumChildren; ++nChildLoop)
		{
			CPCRenderTreeNode *pChild = pCurNode->GetChild(nChildLoop);
			if (pChild)
				cNodeStack.push(pChild);
		}
	}

	return nResult;
}

bool CPCRenderTree::Write(CAbstractIO &file)
{
	// Count the nodes

	file << (uint32)CountNodes();

	// Write out the tree
	std::stack<CPCRenderTreeNode*> cNodeStack;
	cNodeStack.push(m_pRoot);
	while (!cNodeStack.empty())
	{
		// Get the current node off the top
		CPCRenderTreeNode *pCurNode = cNodeStack.top();
		cNodeStack.pop();

		// Write it
		if (!pCurNode->Write(file))
			return false;

		// Push the children on the stack
		for (uint32 nChildLoop = 0; nChildLoop < CPCRenderTreeNode::k_NumChildren; ++nChildLoop)
		{
			CPCRenderTreeNode *pChild = pCurNode->GetChild(nChildLoop);
			if (pChild)
				cNodeStack.push(pChild);
		}
	}

	return true;
}

namespace
{
	struct SOptimizeNodeContext
	{
		CPCRenderTreeNode **m_pNodes;
		uint32 m_nNumNodes;
		const CPreLightGroup * const *m_pLightGroups;
		uint32 m_nNumLightGroups;
		uint32 m_nNextNode;
		void *m_pCS;
		CPCRenderTreeNode::SOptimizeStats m_TotalStats;
	};

	static void OptimizeNodeWorker(void *pData)
	{
		SOptimizeNodeContext *pCtx = (SOptimizeNodeContext *)pData;
		CPCRenderTreeNode::SOptimizeStats localStats;

		for (;;)
		{
			uint32 nIndex;
			thd_EnterCriticalSection(pCtx->m_pCS);
				nIndex = pCtx->m_nNextNode;
				if (nIndex < pCtx->m_nNumNodes)
					pCtx->m_nNextNode++;
			thd_LeaveCriticalSection(pCtx->m_pCS);

			if (nIndex >= pCtx->m_nNumNodes)
				break;

			CPCRenderTreeNode *pNode = pCtx->m_pNodes[nIndex];
			pNode->Optimize(&localStats);
			pNode->ReadLightGroups(pCtx->m_pLightGroups, pCtx->m_nNumLightGroups);
		}

		thd_EnterCriticalSection(pCtx->m_pCS);
			pCtx->m_TotalStats.m_nLMPages += localStats.m_nLMPages;
			pCtx->m_TotalStats.m_nLMArea += localStats.m_nLMArea;
			pCtx->m_TotalStats.m_nLMPageArea += localStats.m_nLMPageArea;
		thd_LeaveCriticalSection(pCtx->m_pCS);
	}
}

bool CPCRenderTree::Optimize(bool bDisplayStats)
{
	CPCRenderTreeNode::SOptimizeStats sOptStats;

	m_pRoot->ReduceTriCount();

	std::vector<CPCRenderTreeNode*> aNodes;
	{
		std::stack<CPCRenderTreeNode*> cNodeStack;
		cNodeStack.push(m_pRoot);
		while (!cNodeStack.empty())
		{
			// Get the current node off the top
			CPCRenderTreeNode *pCurNode = cNodeStack.top();
			cNodeStack.pop();

			aNodes.push_back(pCurNode);

			// Push the children on the stack
			for (uint32 nChildLoop = 0; nChildLoop < CPCRenderTreeNode::k_NumChildren; ++nChildLoop)
			{
				CPCRenderTreeNode *pChild = pCurNode->GetChild(nChildLoop);
				if (pChild)
					cNodeStack.push(pChild);
			}
		}
	}

	if (!aNodes.empty())
	{
		const CPreLightGroup * const *pLightGroups = m_aLightGroupList.empty() ? NULL : &m_aLightGroupList[0];
		uint32 nNumLightGroups = (uint32)m_aLightGroupList.size();
		void *pCS = thd_CreateCriticalSection();
		if (pCS)
		{
			SOptimizeNodeContext sCtx;
			sCtx.m_pNodes = &aNodes[0];
			sCtx.m_nNumNodes = (uint32)aNodes.size();
			sCtx.m_pLightGroups = pLightGroups;
			sCtx.m_nNumLightGroups = nNumLightGroups;
			sCtx.m_nNextNode = 0;
			sCtx.m_pCS = pCS;

			uint32 nRequested = g_pGlobs ? g_pGlobs->m_nThreads : 0;
			uint32 nThreads = thd_ResolveThreadCount(nRequested, sCtx.m_nNumNodes, MAX_THREADS);
			thd_RunWorkers(OptimizeNodeWorker, &sCtx, nThreads);

			thd_DeleteCriticalSection(pCS);
			sOptStats = sCtx.m_TotalStats;
		}
		else
		{
			for (uint32 i = 0; i < (uint32)aNodes.size(); ++i)
			{
				aNodes[i]->Optimize(&sOptStats);
				aNodes[i]->ReadLightGroups(pLightGroups, nNumLightGroups);
			}
		}
	}

	if (sOptStats.m_nLMPages && bDisplayStats)
	{
		float fWastedSpace = ((float)sOptStats.m_nLMPageArea - (float)sOptStats.m_nLMArea) / (float)sOptStats.m_nLMPageArea;
		DrawStatusText(eST_Normal, "    LM Data: %d pages, %d bytes, %d%% wasted",
			sOptStats.m_nLMPages, sOptStats.m_nLMPageArea * 4, (uint32)((fWastedSpace * 100.0f) + 0.5f));
	}

	return true;
}

const CPreLightMap *CPCRenderTree::GetPolyLMData(const CPreLightAnim *pLMAnim, const CPrePoly *pPoly) const
{
	// Get the lightmap animation map
	TLMDataMap::const_iterator iLMAnim = m_cLMData.find(pLMAnim);
	// Cut out if we didn't find that lightmap animation
	if (iLMAnim == m_cLMData.end())
		return 0;
	// Find the poly
	TPolyLMDataMap::const_iterator iPolyLM = iLMAnim->second.find(pPoly);
	// Cut out if that poly's not in this lightmap animation
	if (iPolyLM == iLMAnim->second.end())
		return 0;
	// Return the lightmap
	return iPolyLM->second;
}

bool CPCRenderTree::IsPolyInLightGroup(const CPrePoly *pPoly) const
{
	if (!pPoly || m_aLightGroupPolyKeys.empty())
		return false;
	const uint64 key = (((uint64)pPoly->m_WorldIndex) << 32) | (uint64)pPoly->m_Index;
	return std::binary_search(m_aLightGroupPolyKeys.begin(), m_aLightGroupPolyKeys.end(), key);
}
