//////////////////////////////////////////////////////////////////////////////
// PC Lightmap packer implementation

#include "bdefs.h"
#include "pcrendertree.h"
#include "pclmpacker.h"

#include "lightmapdefs.h"

#include "preworld.h"

#include <algorithm>
#include <list>
#include <unordered_map>

// Rectangular page fragment structure
struct CPCLMRectFragment
{
	CPCLMRectFragment(
		uint32 nMinX = 0, 
		uint32 nMinY = 0, 
		uint32 nSizeX = 0, 
		uint32 nSizeY = 0, 
		CPCLMRectFragment *pNeighborUp = 0,
		CPCLMRectFragment *pNeighborDown = 0,
		CPCLMRectFragment *pNeighborLeft = 0,
		CPCLMRectFragment *pNeighborRight = 0 
		)
	{
		m_nMin[0] = nMinX;
		m_nMin[1] = nMinY;
		m_nSize[0] = nSizeX;
		m_nSize[1] = nSizeY;
		m_aNeighbors[eDir_Up] = pNeighborUp;
		m_aNeighbors[eDir_Down] = pNeighborDown;
		m_aNeighbors[eDir_Left] = pNeighborLeft;
		m_aNeighbors[eDir_Right] = pNeighborRight;
	}

	uint32 m_nMin[2];
	uint32 m_nSize[2];

	enum EDirection { 
		eDir_Up = 0,
		eDir_Down = 1,
		eDir_Left = 2,
		eDir_Right = 3
	};
	CPCLMRectFragment *m_aNeighbors[4];

	void Detach();
};

//////////////////////////////////////////////////////////////////////////////
// CPCLMPacker::CPCLMRectFragment implementation

void CPCLMRectFragment::Detach()
{
	if (m_aNeighbors[eDir_Up])
		m_aNeighbors[eDir_Up]->m_aNeighbors[eDir_Down] = 0;
	m_aNeighbors[eDir_Up] = 0;
	if (m_aNeighbors[eDir_Down])
		m_aNeighbors[eDir_Down]->m_aNeighbors[eDir_Up] = 0;
	m_aNeighbors[eDir_Down] = 0;
	if (m_aNeighbors[eDir_Left])
		m_aNeighbors[eDir_Left]->m_aNeighbors[eDir_Right] = 0;
	m_aNeighbors[eDir_Left] = 0;
	if (m_aNeighbors[eDir_Right])
		m_aNeighbors[eDir_Right]->m_aNeighbors[eDir_Left] = 0;
	m_aNeighbors[eDir_Right] = 0;
}

//////////////////////////////////////////////////////////////////////////////
// CPCLMPage - Lightmap page tracking structure

struct CPCLMPage
{
	CPCLMPage(uint32 nDimX = k_MaxSize, uint32 nDimY = k_MaxSize);
	~CPCLMPage();
	// Split a fragment into 2 pieces
	void Split(
		CPCLMRectFragment *pFragment,
		// Coordinate along the split axis
		uint32 nSplit,
		// The splitting direction
		CPCLMRectFragment::EDirection eDir
	);
	// Pack a rectangle into this page
	// returns false if it wouldn't fit
	bool Pack(uint32 nSizeX, uint32 nSizeY, uint32 &nOfsX, uint32 &nOfsY);
	typedef std::list<CPCLMRectFragment*> TFragmentList;
	TFragmentList m_aFragments;

	uint32 GetWastedArea() const;

	// Maximum size of the page
	enum { k_MaxSize = 258 };
	// Minimum size of the page (4x4 usable + 2px border)
	enum { k_MinSize = 6 };

	// Size of this page and used extents
	uint32 m_nWidth, m_nHeight;
	uint32 m_nUsedEndX, m_nUsedEndY;
	uint32 m_nPlacedArea;
};

//////////////////////////////////////////////////////////////////////////////
// CPCLMPage implementation

CPCLMPage::CPCLMPage(uint32 nDimX, uint32 nDimY)
{
	// Add one rectangle fragment that takes up the whole page
	m_aFragments.push_front(new CPCLMRectFragment(0,0, nDimX, nDimY));
	m_nWidth = nDimX;
	m_nHeight = nDimY;
	m_nUsedEndX = 0;
	m_nUsedEndY = 0;
	m_nPlacedArea = 0;
}

CPCLMPage::~CPCLMPage()
{
	while (!m_aFragments.empty())
	{
		delete *(m_aFragments.begin());
		m_aFragments.erase(m_aFragments.begin());
	}
}

void CPCLMPage::Split(
		CPCLMRectFragment *pFragment,
		uint32 nSplit,
		CPCLMRectFragment::EDirection eDir
	)
{
	// Figure out our split axis
	uint32 nSplitAxis;
	switch (eDir)
	{
		case CPCLMRectFragment::eDir_Up :
		case CPCLMRectFragment::eDir_Down :
			nSplitAxis = 0;
			break;
		case CPCLMRectFragment::eDir_Left :
		case CPCLMRectFragment::eDir_Right :
			nSplitAxis = 1;
			break;
	}

	// Get the relative directions
	CPCLMRectFragment::EDirection eInvDir;
	CPCLMRectFragment::EDirection eLeftDir;
	CPCLMRectFragment::EDirection eRightDir;
	switch (eDir)
	{
		case CPCLMRectFragment::eDir_Up :
		case CPCLMRectFragment::eDir_Down :
			eLeftDir = CPCLMRectFragment::eDir_Left;
			eRightDir = CPCLMRectFragment::eDir_Right;
			break;
		case CPCLMRectFragment::eDir_Left :
		case CPCLMRectFragment::eDir_Right :
			eLeftDir = CPCLMRectFragment::eDir_Up;
			eRightDir = CPCLMRectFragment::eDir_Down;
			break;
	}

	switch (eDir)
	{
		case CPCLMRectFragment::eDir_Up :
			eInvDir = CPCLMRectFragment::eDir_Down;
			break;
		case CPCLMRectFragment::eDir_Down :
			eInvDir = CPCLMRectFragment::eDir_Up;
			break;
		case CPCLMRectFragment::eDir_Left :
			eInvDir = CPCLMRectFragment::eDir_Right;
			break;
		case CPCLMRectFragment::eDir_Right :
			eInvDir = CPCLMRectFragment::eDir_Left;
			break;
	}

	ASSERT((pFragment->m_nMin[nSplitAxis] < nSplit) && ((pFragment->m_nMin[nSplitAxis] + pFragment->m_nSize[nSplitAxis]) > nSplit));

	// Find the top of the field
	CPCLMRectFragment *pTop = pFragment;
	while (pTop->m_aNeighbors[eDir])
		pTop = pTop->m_aNeighbors[eDir];

	uint32 nLeftSize = nSplit - pFragment->m_nMin[nSplitAxis];
	uint32 nRightSize = pFragment->m_nSize[nSplitAxis] - nLeftSize;

	// Split the field along the axis
	CPCLMRectFragment *pFinger = pTop;
	while (pFinger)
	{
		// Shrink the current rectangle
		pFinger->m_nSize[nSplitAxis] = nLeftSize;

		// Create a rectangle for the right side
		CPCLMRectFragment *pRight = new CPCLMRectFragment;
		m_aFragments.push_front(pRight);
		pRight->m_nMin[nSplitAxis] = nSplit;
		pRight->m_nMin[!nSplitAxis] = pFinger->m_nMin[!nSplitAxis];
		pRight->m_nSize[nSplitAxis] = nRightSize;
		pRight->m_nSize[!nSplitAxis] = pFinger->m_nSize[!nSplitAxis];

		// Link the right neighbor
		if (pFinger->m_aNeighbors[eRightDir])
			pFinger->m_aNeighbors[eRightDir]->m_aNeighbors[eLeftDir] = pRight;
		pRight->m_aNeighbors[eRightDir] = pFinger->m_aNeighbors[eRightDir];

		// Link up along the split axis
		pFinger->m_aNeighbors[eRightDir] = pRight;
		pRight->m_aNeighbors[eLeftDir] = pFinger;

		// Next
		pFinger = pFinger->m_aNeighbors[eInvDir];
	}

	// Go back and link up the rectangles vertically
	pFinger = pTop;
	while (pFinger)
	{
		CPCLMRectFragment *pRight = pFinger->m_aNeighbors[eRightDir];
		CPCLMRectFragment *pUp = pFinger->m_aNeighbors[eDir];
		CPCLMRectFragment *pDown = pFinger->m_aNeighbors[eInvDir];

		pRight->m_aNeighbors[eDir] = (pUp) ? pUp->m_aNeighbors[eRightDir] : 0;
		pRight->m_aNeighbors[eInvDir] = (pDown) ? pDown->m_aNeighbors[eRightDir] : 0;

		// Next
		pFinger = pFinger->m_aNeighbors[eInvDir];
	}
}

bool CPCLMPage::Pack(uint32 nSizeX, uint32 nSizeY, uint32 &nOfsX, uint32 &nOfsY)
{
	CPCLMRectFragment *pTopLeft = 0;
	CPCLMRectFragment *pBottomRight = 0;

	uint32 nRemainingWidth, nRemainingHeight;
	uint64 bestBoxArea = UINT64_MAX;
	uint32 bestEndY = UINT32_MAX;
	uint32 bestEndX = UINT32_MAX;
	bool bExactFound = false;

	// Choose placement minimizing bounding-box footprint (favoring exact matches).
	TFragmentList::iterator iTopLeft = m_aFragments.begin();
	for (; iTopLeft != m_aFragments.end(); ++iTopLeft)
	{
		CPCLMRectFragment *pCandTop = *iTopLeft;
		CPCLMRectFragment *pCandBot = 0;

		if ((pCandTop->m_nSize[0] == nSizeX) && (pCandTop->m_nSize[1] == nSizeY))
		{
			pCandBot = pCandTop;
		}
		else
		{
			CPCLMRectFragment *pVertFinger = pCandTop;
			CPCLMRectFragment *pHorizFinger = 0;
			nRemainingHeight = nSizeY;
			do
			{
				// Look to see if there is enough space horizontally
				pHorizFinger = pVertFinger;
				nRemainingWidth = nSizeX;
				while (pHorizFinger && (nRemainingWidth > pHorizFinger->m_nSize[0]))
				{
					nRemainingWidth -= pHorizFinger->m_nSize[0];
					pHorizFinger = pHorizFinger->m_aNeighbors[CPCLMRectFragment::eDir_Right];
				}

				// Make sure we've still got enough space vertically
				if (nRemainingHeight > pVertFinger->m_nSize[1])
				{
					nRemainingHeight -= pVertFinger->m_nSize[1];
					pVertFinger = pVertFinger->m_aNeighbors[CPCLMRectFragment::eDir_Down];
				}
				else
					break;
			} while (pVertFinger && pHorizFinger);

			if (pVertFinger && pHorizFinger)
				pCandBot = pHorizFinger;
		}

		if (!pCandBot)
			continue;

		const uint32 candEndX = pCandTop->m_nMin[0] + nSizeX;
		const uint32 candEndY = pCandTop->m_nMin[1] + nSizeY;
		const uint32 newBoxX = (candEndX > m_nUsedEndX) ? candEndX : m_nUsedEndX;
		const uint32 newBoxY = (candEndY > m_nUsedEndY) ? candEndY : m_nUsedEndY;
		const uint64 boxArea = (uint64)newBoxX * (uint64)newBoxY;
		const bool bExact = (pCandBot == pCandTop);

		bool bBetter = false;
		if (pBottomRight == 0)
		{
			bBetter = true;
		}
		else if (boxArea < bestBoxArea)
		{
			bBetter = true;
		}
		else if (boxArea == bestBoxArea)
		{
			if (bExact != bExactFound)
				bBetter = bExact;
			else if (candEndY != bestEndY)
				bBetter = (candEndY < bestEndY);
			else
				bBetter = (candEndX < bestEndX);
		}

		if (bBetter)
		{
			pTopLeft = pCandTop;
			pBottomRight = pCandBot;
			bestBoxArea = boxArea;
			bestEndY = candEndY;
			bestEndX = candEndX;
			bExactFound = bExact;
		}
	}

	// We didn't find a place to fit it.. :(
	if (!pBottomRight)
		return false;

	// Remember the top-left
	nOfsX = pTopLeft->m_nMin[0];
	nOfsY = pTopLeft->m_nMin[1];

	if ((nOfsX + nSizeX) > m_nUsedEndX)
		m_nUsedEndX = nOfsX + nSizeX;
	if ((nOfsY + nSizeY) > m_nUsedEndY)
		m_nUsedEndY = nOfsY + nSizeY;
	m_nPlacedArea += nSizeX * nSizeY;

	// Split the rectangle grid vertically
	if ((nOfsX + nSizeX) < (pBottomRight->m_nMin[0] + pBottomRight->m_nSize[0]))
		Split(pBottomRight, nOfsX + nSizeX, CPCLMRectFragment::eDir_Up);

	// Split the rectangle grid horizontally
	if ((nOfsY + nSizeY) < (pBottomRight->m_nMin[1] + pBottomRight->m_nSize[1]))
		Split(pBottomRight, nOfsY + nSizeY, CPCLMRectFragment::eDir_Left);

	// Remove the covered area from the rectangle grid
	CPCLMRectFragment *pRemoveLine = pTopLeft;
	uint32 nHeight = nSizeY;
	while (pRemoveLine)
	{
		CPCLMRectFragment *pRemoveFinger = pRemoveLine;
		nHeight -= pRemoveLine->m_nSize[1];
		if (!nHeight)
			pRemoveLine = 0;
		else
		{
			ASSERT(pRemoveLine->m_aNeighbors[CPCLMRectFragment::eDir_Down]);
			pRemoveLine = pRemoveLine->m_aNeighbors[CPCLMRectFragment::eDir_Down];
		}
		uint32 nWidth = nSizeX;
		while (pRemoveFinger)
		{
			CPCLMRectFragment *pTemp = pRemoveFinger;
			nWidth -= pRemoveFinger->m_nSize[0];
			if (!nWidth)
				pRemoveFinger = 0;
			else
			{
				ASSERT(pRemoveFinger->m_aNeighbors[CPCLMRectFragment::eDir_Right]);
				pRemoveFinger = pRemoveFinger->m_aNeighbors[CPCLMRectFragment::eDir_Right];
			}

			pTemp->Detach();
			m_aFragments.erase(std::remove(m_aFragments.begin(), m_aFragments.end(), pTemp), m_aFragments.end());
			delete pTemp;
		}
	}

	return true;
}

uint32 CPCLMPage::GetWastedArea() const
{
	uint32 nResult = 0;

	TFragmentList::const_iterator iCurFragment = m_aFragments.begin();
	for (; iCurFragment != m_aFragments.end(); ++iCurFragment)
		nResult += (*iCurFragment)->m_nSize[0] * (*iCurFragment)->m_nSize[1];

	return nResult;
}

//////////////////////////////////////////////////////////////////////////////
// CPCLMPacker implementation

CPCLMPacker::CPCLMPacker(const CPreLightAnim *pCurAnim, const CPCRenderTree *pRenderTree) :
	m_pCurAnim(pCurAnim),
	m_pRenderTree(pRenderTree),
	m_nDedupSavedBytes(0)
{
}

CPCLMPacker::~CPCLMPacker()
{
	for (size_t i = 0; i < m_aPages.size(); ++i)
		delete m_aPages[i];
	m_aPages.clear();
}

void CPCLMPacker::AddTri(uint32 nTriIndex, const CPrePoly *pPoly)
{
	CPolyTrack &cTracker = m_cPolyMap[pPoly];
	if (!cTracker.m_pLMData)
	{
		cTracker.m_pLMData = m_pRenderTree->GetPolyLMData(m_pCurAnim, pPoly);
		if (!cTracker.m_pLMData)
		{
			ASSERT(!"Triangle add for unknown poly encountered");
			m_cPolyMap.erase(m_cPolyMap.find(pPoly));
			return;
		}
		cTracker.m_nSize[0] = cTracker.m_pLMData->m_Width + 2;
		cTracker.m_nSize[1] = cTracker.m_pLMData->m_Height + 2;
		cTracker.m_nPlacedSize[0] = cTracker.m_nSize[0];
		cTracker.m_nPlacedSize[1] = cTracker.m_nSize[1];
		cTracker.m_bInLightGroup = m_pRenderTree && m_pRenderTree->IsPolyInLightGroup(pPoly);
	}

	cTracker.m_aPolyTris.push_back(nTriIndex);
}

void CPCLMPacker::GetPageTris(uint32 nPageIndex, TIndexList &aResults)
{
	aResults.clear();

	TPolyTrackMap::iterator iCurPoly = m_cPolyMap.begin();
	for (; iCurPoly != m_cPolyMap.end(); ++iCurPoly)
	{
		CPolyTrack &cCurPoly = iCurPoly->second;
		if (cCurPoly.m_nPageIndex != nPageIndex)
			continue;

		aResults.insert(aResults.end(), cCurPoly.m_aPolyTris.begin(), cCurPoly.m_aPolyTris.end());
	}
}

uint32 GetNextPow2(uint32 nValue)
{
	if (!nValue)
		return 0;

	uint32 nResult = nValue;
	while(1)
	{
		uint32 nOneBitLess = nResult & (nResult - 1);
		if (!nOneBitLess)
			break;
		nResult = nOneBitLess;
	}

	if (nResult == nValue || nResult >= 0x80000000u)
		return nResult;
	else
		return nResult << 1;
}

void CPCLMPacker::GetNewPageDims(TPolySortList::const_iterator iStart, TPolySortList::const_iterator iEnd, uint32 *pDimsX, uint32 *pDimsY)
{
	uint32 nMaxX = 0;
	uint32 nMaxY = 0;

	// Find the largest extents in each dimension and total packed area safely in 64-bit
	uint64 nTotalArea = 0;
	for (TPolySortList::const_iterator iCurPoly = iStart; iCurPoly != iEnd; ++iCurPoly)
	{
		const uint32 nSX = (*iCurPoly)->m_nSize[0];
		const uint32 nSY = (*iCurPoly)->m_nSize[1];
		nMaxX = LTMAX(nMaxX, nSX);
		nMaxY = LTMAX(nMaxY, nSY);
		nTotalArea += (uint64)nSX * (uint64)nSY;
	}

	// Only widen beyond nMaxX if total polygon area exceeds the bounding box nMaxX * nMaxY
	const uint64 nBoxArea = (uint64)nMaxX * (uint64)nMaxY;
	if (nTotalArea > nBoxArea && nMaxY > 0)
	{
		const uint64 nExcessArea = nTotalArea - nBoxArea;
		const uint64 nAddWidth = nExcessArea / ((uint64)nMaxY * 2ULL);
		nMaxX = (uint32)LTMIN<uint64>((uint64)nMaxX + nAddWidth, (uint64)CPCLMPage::k_MaxSize);
	}

	// m_nSize already includes the 2-pixel border; round the usable lightmap area to pow2, then add 2 back.
	const uint32 nUsableX = (nMaxX > 2) ? (nMaxX - 2) : 1;
	const uint32 nUsableY = (nMaxY > 2) ? (nMaxY - 2) : 1;

	*pDimsX = GetNextPow2(LTMIN(nUsableX, (uint32)(CPCLMPage::k_MaxSize - 2))) + 2;
	*pDimsX = LTCLAMP(*pDimsX, CPCLMPage::k_MinSize, CPCLMPage::k_MaxSize);
	*pDimsY = GetNextPow2(LTMIN(nUsableY, (uint32)(CPCLMPage::k_MaxSize - 2))) + 2;
	*pDimsY = LTCLAMP(*pDimsY, CPCLMPage::k_MinSize, CPCLMPage::k_MaxSize);
}

namespace
{
	inline uint64 HashLightMapData(const CPreLightMap *pLM)
	{
		uint64 h = 14695981039346656037ULL;
		auto Mix = [&h](uint64 v)
		{
			h ^= v;
			h *= 1099511628211ULL;
		};
		Mix((uint64)pLM->m_Width);
		Mix((uint64)pLM->m_Height);
		const uint32 nSize = pLM->m_Data.GetSize();
		Mix((uint64)nSize);
		const uint8 *pData = pLM->m_Data.GetArray();
		for (uint32 i = 0; i < nSize; ++i)
			Mix((uint64)pData[i]);
		return h;
	}

	inline bool AreLightMapsEqual(const CPreLightMap *pA, const CPreLightMap *pB)
	{
		if (pA == pB)
			return true;
		if (!pA || !pB)
			return false;
		if (pA->m_Width != pB->m_Width || pA->m_Height != pB->m_Height)
			return false;
		const uint32 nSize = pA->m_Data.GetSize();
		if (nSize != pB->m_Data.GetSize())
			return false;
		if (nSize == 0)
			return true;
		return memcmp(pA->m_Data.GetArray(), pB->m_Data.GetArray(), nSize) == 0;
	}

	inline bool IsLightMapNonBlackRLE(const CPreLightMap *pLM)
	{
		if (!pLM || pLM->m_Data.GetSize() == 0)
			return false;
		const uint8 *pData = pLM->m_Data.GetArray();
		const uint32 nSize = pLM->m_Data.GetSize();
		uint32 nPos = 0;
		while (nPos < nSize)
		{
			const uint8 tag = pData[nPos++];
			const bool bRun = (tag & 0x80u) != 0;
			const uint32 nLen = (uint32)(tag & 0x7Fu) + 1u;
			const uint32 nBytes = bRun ? 3u : (nLen * 3u);
			if (nPos + nBytes > nSize)
				return true;
			for (uint32 i = 0; i < nBytes; ++i)
			{
				if (pData[nPos + i] != 0)
					return true;
			}
			nPos += nBytes;
		}
		return false;
	}
}

void CPCLMPacker::Pack(CPCRenderTreeNode::TTriList &aTris, uint32 *pNumPages, uint32 *pArea, uint32 *pPageArea)
{
	m_nDedupSavedBytes = 0;

	// Collect all unique sharable lightmaps (excluding LightGroup polies) and pack only masters.
	TPolySortList aUniquePolys;
	aUniquePolys.reserve(m_cPolyMap.size());
	std::unordered_map<uint64, std::vector<CPolyTrack *> > cDedupBuckets;

	for (TPolyTrackMap::iterator iCurMap = m_cPolyMap.begin(); iCurMap != m_cPolyMap.end(); ++iCurMap)
	{
		CPolyTrack &cTrack = iCurMap->second;
		cTrack.m_pShareMaster = 0;
		cTrack.m_bRotated = false;
		cTrack.m_nPlacedSize[0] = cTrack.m_nSize[0];
		cTrack.m_nPlacedSize[1] = cTrack.m_nSize[1];

		const CPreLightMap *pLM = cTrack.m_pLMData;
		if (!cTrack.m_bInLightGroup && pLM && pLM->m_Width > 0 && pLM->m_Height > 0 && pLM->m_Data.GetSize() > 0)
		{
			const uint64 h = HashLightMapData(pLM);
			std::vector<CPolyTrack *> &bucket = cDedupBuckets[h];
			CPolyTrack *pMaster = 0;
			for (size_t i = 0; i < bucket.size(); ++i)
			{
				if (AreLightMapsEqual(pLM, bucket[i]->m_pLMData))
				{
					pMaster = bucket[i];
					break;
				}
			}
			if (pMaster)
			{
				cTrack.m_pShareMaster = pMaster;
				if (IsLightMapNonBlackRLE(pLM))
				{
					const uint32 nEstSaved = (pLM->m_Width == 1 && pLM->m_Height == 1)
						? 3u
						: LTMAX<uint32>(6u, pLM->m_Data.GetSize() / 2u);
					m_nDedupSavedBytes += nEstSaved;
				}
				continue;
			}
			bucket.push_back(&cTrack);
		}

		aUniquePolys.push_back(&cTrack);
	}
	
	// Sort the unique polys by lightmap area
	std::sort(aUniquePolys.begin(), aUniquePolys.end(), CPolyTrack_SortLargest());

	// Pack each unique poly into a page (trying 90-degree rotation if unrotated fails to fit existing pages).
	for (TPolySortList::iterator iCurPoly = aUniquePolys.begin(); iCurPoly != aUniquePolys.end(); ++iCurPoly)
	{
		CPolyTrack &cCurPoly = **iCurPoly;

		uint32 nPageIndex = 0;
		bool bPlaced = false;
		for (; nPageIndex < (uint32)m_aPages.size(); ++nPageIndex)
		{
			if (m_aPages[nPageIndex]->Pack(cCurPoly.m_nSize[0], cCurPoly.m_nSize[1], 
				cCurPoly.m_nMin[0], cCurPoly.m_nMin[1]))
			{
				cCurPoly.m_bRotated = false;
				cCurPoly.m_nPlacedSize[0] = cCurPoly.m_nSize[0];
				cCurPoly.m_nPlacedSize[1] = cCurPoly.m_nSize[1];
				bPlaced = true;
				break;
			}
			if (!cCurPoly.m_bInLightGroup && (cCurPoly.m_nSize[0] != cCurPoly.m_nSize[1]))
			{
				if (m_aPages[nPageIndex]->Pack(cCurPoly.m_nSize[1], cCurPoly.m_nSize[0],
					cCurPoly.m_nMin[0], cCurPoly.m_nMin[1]))
				{
					cCurPoly.m_bRotated = true;
					cCurPoly.m_nPlacedSize[0] = cCurPoly.m_nSize[1];
					cCurPoly.m_nPlacedSize[1] = cCurPoly.m_nSize[0];
					bPlaced = true;
					break;
				}
			}
		}
		if (!bPlaced)
		{
			uint32 nPageDimsX, nPageDimsY;
			GetNewPageDims(iCurPoly, aUniquePolys.end(), &nPageDimsX, &nPageDimsY);
			CPCLMPage *pNewPage = new CPCLMPage(nPageDimsX, nPageDimsY);
			m_aPages.push_back(pNewPage);
			bool bPackResult = pNewPage->Pack(cCurPoly.m_nSize[0], cCurPoly.m_nSize[1], 
				cCurPoly.m_nMin[0], cCurPoly.m_nMin[1]);
			cCurPoly.m_bRotated = false;
			cCurPoly.m_nPlacedSize[0] = cCurPoly.m_nSize[0];
			cCurPoly.m_nPlacedSize[1] = cCurPoly.m_nSize[1];
			ASSERT("Error packing polygon on empty page" && bPackResult);
			nPageIndex = (uint32)m_aPages.size() - 1u;
		}
		cCurPoly.m_nPageIndex = nPageIndex;
	}

	// Shrink each page down to the smallest valid power-of-2 usable size covering all placed patches.
	for (size_t iPage = 0; iPage < m_aPages.size(); ++iPage)
	{
		CPCLMPage *pPage = m_aPages[iPage];
		if (pPage->m_nUsedEndX == 0 && pPage->m_nUsedEndY == 0)
			continue;
		const uint32 nMinUsableX = (pPage->m_nUsedEndX > 2) ? (pPage->m_nUsedEndX - 2) : 1;
		const uint32 nMinUsableY = (pPage->m_nUsedEndY > 2) ? (pPage->m_nUsedEndY - 2) : 1;
		const uint32 nShrunkW = LTCLAMP(GetNextPow2(nMinUsableX) + 2, (uint32)CPCLMPage::k_MinSize, (uint32)CPCLMPage::k_MaxSize);
		const uint32 nShrunkH = LTCLAMP(GetNextPow2(nMinUsableY) + 2, (uint32)CPCLMPage::k_MinSize, (uint32)CPCLMPage::k_MaxSize);
		pPage->m_nWidth = LTMIN(pPage->m_nWidth, nShrunkW);
		pPage->m_nHeight = LTMIN(pPage->m_nHeight, nShrunkH);
	}

	// Propagate atlas slots from masters to deduplicated polygons.
	for (TPolyTrackMap::iterator iCurMap = m_cPolyMap.begin(); iCurMap != m_cPolyMap.end(); ++iCurMap)
	{
		CPolyTrack &cTrack = iCurMap->second;
		if (cTrack.m_pShareMaster)
		{
			cTrack.m_nPageIndex = cTrack.m_pShareMaster->m_nPageIndex;
			cTrack.m_nMin[0] = cTrack.m_pShareMaster->m_nMin[0];
			cTrack.m_nMin[1] = cTrack.m_pShareMaster->m_nMin[1];
			cTrack.m_nPlacedSize[0] = cTrack.m_pShareMaster->m_nPlacedSize[0];
			cTrack.m_nPlacedSize[1] = cTrack.m_pShareMaster->m_nPlacedSize[1];
			cTrack.m_bRotated = cTrack.m_pShareMaster->m_bRotated;
		}
	}

	// Go through all triangles and adjust their lightmap texture coordinates
	for (TPolyTrackMap::iterator iCurMap = m_cPolyMap.begin(); iCurMap != m_cPolyMap.end(); ++iCurMap)
	{
		CPolyTrack &cCurPoly = iCurMap->second;

		float fUOfs = (float)cCurPoly.m_nMin[0];
		float fVOfs = (float)cCurPoly.m_nMin[1];

		CPCLMPage *pCurPage = m_aPages[cCurPoly.m_nPageIndex];

		float fPageWidthScale = 1.0f / (float)(pCurPage->m_nWidth - 2);
		float fPageHeightScale = 1.0f / (float)(pCurPage->m_nHeight - 2);

		TIndexList::iterator iCurTri = cCurPoly.m_aPolyTris.begin();
		for (; iCurTri != cCurPoly.m_aPolyTris.end(); ++iCurTri)
		{
			CPCRenderTreeNode::CTri &cTri = aTris[*iCurTri];
			for (uint32 nCurVert = 0; nCurVert < 3; ++nCurVert)
			{
				CPCRenderVert3T &cCurVert = cTri.Vert(nCurVert);
				if (cCurPoly.m_bRotated)
				{
					const float fOldU = cCurVert.m_fU2;
					const float fOldV = cCurVert.m_fV2;
					cCurVert.m_fU2 = (fOldV + fUOfs) * fPageWidthScale;
					cCurVert.m_fV2 = (fOldU + fVOfs) * fPageHeightScale;
				}
				else
				{
					cCurVert.m_fU2 = (cCurVert.m_fU2 + fUOfs) * fPageWidthScale;
					cCurVert.m_fV2 = (cCurVert.m_fV2 + fVOfs) * fPageHeightScale;
				}
			}
		}
	}

	// Gather statistics
	*pNumPages = 0;
	*pPageArea = 0;
	*pArea = 0;

	TPageList::const_iterator iCurPage = m_aPages.begin();
	for (; iCurPage != m_aPages.end(); ++iCurPage)
	{
		++*pNumPages;
		uint32 nCurPageArea = (*iCurPage)->m_nWidth * (*iCurPage)->m_nHeight;
		
		*pPageArea += nCurPageArea;
		*pArea += LTMIN(nCurPageArea, (*iCurPage)->m_nPlacedArea);
	}
}

struct SLMDataGrid
{
	SLMDataGrid(LM_DATA *pData, uint32 nWidth, uint32 nHeight) :
		m_pData(pData),
		m_nWidth(nWidth),
		m_nHeight(nHeight)
	{}

	uint8 &Data(uint32 nX, uint32 nY, uint32 nIndex) {
		ASSERT(nX < m_nWidth);
		ASSERT(nY < m_nHeight);
		return m_pData[(nY * m_nWidth * 3) + (nX * 3) + nIndex];
	}

	uint8 *m_pData;
	uint32 m_nWidth;
	uint32 m_nHeight;
};

void CPCLMPacker::CompressLightmap(uint32 nPage, CPCRenderTreeNode::CSection &cSection, int64 *pNodeByteCredit)
{
	if (nPage >= m_aPages.size())
	{
		ASSERT(!"Invalid compression request found");
		return;
	}
	CPCLMPage *pPage = m_aPages[nPage];

	// Allocate a temporary array to dump the packed lightmaps into
	uint32 nDataStride = pPage->m_nWidth * 3;
	uint32 nImageDataSize = pPage->m_nHeight * nDataStride;
	LM_DATA *pTempData = new LM_DATA[nImageDataSize];
	memset(pTempData, 0, nImageDataSize);

	SLMDataGrid sLMGrid(pTempData, pPage->m_nWidth, pPage->m_nHeight);

	// Allocate a temporary array to get the old lightmaps from
	std::vector<LM_DATA> aDecompBuffer(LIGHTMAP_MAX_TOTAL_PIXELS * 3, 0);

	TPolyTrackMap::iterator iCurPoly = m_cPolyMap.begin();
	for (; iCurPoly != m_cPolyMap.end(); ++iCurPoly)
	{
		CPolyTrack &cCurPoly = iCurPoly->second;
		if (cCurPoly.m_nPageIndex != nPage)
			continue;
		if (cCurPoly.m_pShareMaster != 0)
			continue;

		const CPreLightMap *pLM = cCurPoly.m_pLMData;
		const uint32 nPlacedUsableW = cCurPoly.m_bRotated ? pLM->m_Height : pLM->m_Width;
		const uint32 nPlacedUsableH = cCurPoly.m_bRotated ? pLM->m_Width : pLM->m_Height;
		if (!pLM || pLM->m_Width == 0 || pLM->m_Height == 0 ||
			pLM->m_Width > LIGHTMAP_MAX_PIXELS_I || pLM->m_Height > LIGHTMAP_MAX_PIXELS_I ||
			(cCurPoly.m_nMin[0] + nPlacedUsableW + 2) > pPage->m_nWidth ||
			(cCurPoly.m_nMin[1] + nPlacedUsableH + 2) > pPage->m_nHeight)
		{
			ASSERT(!"Invalid lightmap dimensions for atlas packing");
			continue;
		}

		if (!pLM->Decompress(&aDecompBuffer[0]))
		{
			ASSERT(!"Failed to decompress lightmap during atlas packing");
			continue;
		}

		if (!cCurPoly.m_bRotated)
		{
			// Add the poly to the section's polygon map (for unrotated LightGroup sub-lightmaps)
			RECT rPolyRect;
			rPolyRect.left = cCurPoly.m_nMin[0];
			rPolyRect.top = cCurPoly.m_nMin[1];
			rPolyRect.right = rPolyRect.left + cCurPoly.m_nPlacedSize[0] - 2;
			rPolyRect.bottom = rPolyRect.top + cCurPoly.m_nPlacedSize[1] - 2;
			ASSERT(cSection.m_cLMPolyMap.find(iCurPoly->first) == cSection.m_cLMPolyMap.end());
			cSection.m_cLMPolyMap[iCurPoly->first] = rPolyRect;
		}

		// Copy the lightmap into the final buffer
		if (!cCurPoly.m_bRotated)
		{
			uint32 nDataOfs = (cCurPoly.m_nMin[0] + 1) * 3 + (cCurPoly.m_nMin[1] + 1) * nDataStride;
			LM_DATA *pDataLine = &pTempData[nDataOfs];
			LM_DATA *pDecompLine = &aDecompBuffer[0];
			uint32 nDecompStride = pLM->m_Width * 3;
			for (uint32 nCopyY = 0; nCopyY < pLM->m_Height; ++nCopyY)
			{
				memcpy(pDataLine, pDecompLine, nDecompStride);
				pDataLine += nDataStride;
				pDecompLine += nDecompStride;
			}
		}
		else
		{
			const uint32 nLeft = cCurPoly.m_nMin[0] + 1;
			const uint32 nTop = cCurPoly.m_nMin[1] + 1;
			for (uint32 srcY = 0; srcY < pLM->m_Height; ++srcY)
			{
				const LM_DATA *pSrcRow = &aDecompBuffer[(size_t)srcY * (size_t)pLM->m_Width * 3u];
				for (uint32 srcX = 0; srcX < pLM->m_Width; ++srcX)
				{
					const LM_DATA *pSrcPx = pSrcRow + (size_t)srcX * 3u;
					sLMGrid.Data(nLeft + srcY, nTop + srcX, 0) = pSrcPx[0];
					sLMGrid.Data(nLeft + srcY, nTop + srcX, 1) = pSrcPx[1];
					sLMGrid.Data(nLeft + srcY, nTop + srcX, 2) = pSrcPx[2];
				}
			}
		}

		// Duplicate the edge texels
		uint32 nLeft = cCurPoly.m_nMin[0] + 1;
		uint32 nTop = cCurPoly.m_nMin[1] + 1;
		uint32 nRight = nLeft + nPlacedUsableW - 1;
		uint32 nBottom = nTop + nPlacedUsableH - 1;
		ASSERT((cCurPoly.m_nPlacedSize[0] - 2) == nPlacedUsableW);
		ASSERT((cCurPoly.m_nPlacedSize[1] - 2) == nPlacedUsableH);
		for (uint32 nDupeX = 0; nDupeX < nPlacedUsableW; ++nDupeX)
		{
			sLMGrid.Data(nLeft + nDupeX, nTop - 1, 0) = sLMGrid.Data(nLeft + nDupeX, nTop, 0);
			sLMGrid.Data(nLeft + nDupeX, nTop - 1, 1) = sLMGrid.Data(nLeft + nDupeX, nTop, 1);
			sLMGrid.Data(nLeft + nDupeX, nTop - 1, 2) = sLMGrid.Data(nLeft + nDupeX, nTop, 2);

			sLMGrid.Data(nLeft + nDupeX, nBottom + 1, 0) = sLMGrid.Data(nLeft + nDupeX, nBottom, 0);
			sLMGrid.Data(nLeft + nDupeX, nBottom + 1, 1) = sLMGrid.Data(nLeft + nDupeX, nBottom, 1);
			sLMGrid.Data(nLeft + nDupeX, nBottom + 1, 2) = sLMGrid.Data(nLeft + nDupeX, nBottom, 2);
		}

		for (uint32 nDupeY = 0; nDupeY < nPlacedUsableH; ++nDupeY)
		{
			sLMGrid.Data(nLeft - 1, nTop + nDupeY, 0) = sLMGrid.Data(nLeft, nTop + nDupeY, 0);
			sLMGrid.Data(nLeft - 1, nTop + nDupeY, 1) = sLMGrid.Data(nLeft, nTop + nDupeY, 1);
			sLMGrid.Data(nLeft - 1, nTop + nDupeY, 2) = sLMGrid.Data(nLeft, nTop + nDupeY, 2);

			sLMGrid.Data(nRight + 1, nTop + nDupeY, 0) = sLMGrid.Data(nRight, nTop + nDupeY, 0);
			sLMGrid.Data(nRight + 1, nTop + nDupeY, 1) = sLMGrid.Data(nRight, nTop + nDupeY, 1);
			sLMGrid.Data(nRight + 1, nTop + nDupeY, 2) = sLMGrid.Data(nRight, nTop + nDupeY, 2);
		}

		// Blend the corner texels
		sLMGrid.Data(nLeft - 1, nTop - 1, 0) = sLMGrid.Data(nLeft - 1, nTop, 0) / 2 + sLMGrid.Data(nLeft, nTop - 1, 0) / 2;
		sLMGrid.Data(nLeft - 1, nTop - 1, 1) = sLMGrid.Data(nLeft - 1, nTop, 1) / 2 + sLMGrid.Data(nLeft, nTop - 1, 1) / 2;
		sLMGrid.Data(nLeft - 1, nTop - 1, 2) = sLMGrid.Data(nLeft - 1, nTop, 2) / 2 + sLMGrid.Data(nLeft, nTop - 1, 2) / 2;

		sLMGrid.Data(nRight + 1, nTop - 1, 0) = sLMGrid.Data(nRight + 1, nTop, 0) / 2 + sLMGrid.Data(nRight, nTop - 1, 0) / 2;
		sLMGrid.Data(nRight + 1, nTop - 1, 1) = sLMGrid.Data(nRight + 1, nTop, 1) / 2 + sLMGrid.Data(nRight, nTop - 1, 1) / 2;
		sLMGrid.Data(nRight + 1, nTop - 1, 2) = sLMGrid.Data(nRight + 1, nTop, 2) / 2 + sLMGrid.Data(nRight, nTop - 1, 2) / 2;

		sLMGrid.Data(nLeft - 1, nBottom + 1, 0) = sLMGrid.Data(nLeft - 1, nBottom, 0) / 2 + sLMGrid.Data(nLeft, nBottom + 1, 0) / 2;
		sLMGrid.Data(nLeft - 1, nBottom + 1, 1) = sLMGrid.Data(nLeft - 1, nBottom, 1) / 2 + sLMGrid.Data(nLeft, nBottom + 1, 1) / 2;
		sLMGrid.Data(nLeft - 1, nBottom + 1, 2) = sLMGrid.Data(nLeft - 1, nBottom, 2) / 2 + sLMGrid.Data(nLeft, nBottom + 1, 2) / 2;

		sLMGrid.Data(nRight + 1, nBottom + 1, 0) = sLMGrid.Data(nRight + 1, nBottom, 0) / 2 + sLMGrid.Data(nRight, nBottom + 1, 0) / 2;
		sLMGrid.Data(nRight + 1, nBottom + 1, 1) = sLMGrid.Data(nRight + 1, nBottom, 1) / 2 + sLMGrid.Data(nRight, nBottom + 1, 1) / 2;
		sLMGrid.Data(nRight + 1, nBottom + 1, 2) = sLMGrid.Data(nRight + 1, nBottom, 2) / 2 + sLMGrid.Data(nRight, nBottom + 1, 2) / 2;
	}

	// Strip off the outside edge, as that's going to be handled by texture clamping
	const uint32 nFinalW = pPage->m_nWidth - 2;
	const uint32 nFinalH = pPage->m_nHeight - 2;
	uint32 nFinalStride = nFinalW * 3;
	uint32 nFinalDataSize = nFinalH * nFinalStride;
	LM_DATA *pFinalData = new LM_DATA[nFinalDataSize];
	memset(pFinalData, 0, nFinalDataSize);
	LM_DATA *pFinalFinger = pFinalData;
	LM_DATA *pTempFinger = &pTempData[nDataStride + 3];
	for (uint32 nFinalY = 0; nFinalY < nFinalH; ++nFinalY)
	{
		memcpy(pFinalFinger, pTempFinger, nFinalStride);
		pFinalFinger += nFinalStride;
		pTempFinger += nDataStride;
	}

	// Try lossless (0u), ultra-tight (1u), and bounded-mean (2u) within banked dedup credit
	// so gradient banding is removed without increasing the compiled .dat size.
	int64 nLocalCredit = (int64)m_nDedupSavedBytes;
	int64 &creditRef = pNodeByteCredit ? *pNodeByteCredit : nLocalCredit;

	std::vector<uint8> buf2, buf1, buf0;
	uint32 len2 = 0, len1 = 0, len0 = 0;
	const bool bOk2 = CPreLightMap::EncodeRLE(nFinalW, nFinalH, pFinalData, 2u, buf2, len2);
	const bool bOk0 = CPreLightMap::EncodeRLE(nFinalW, nFinalH, pFinalData, 0u, buf0, len0);

	if (bOk0 && (!bOk2 || (int64)len0 <= (int64)len2 + creditRef))
	{
		if (bOk2 && len0 > len2)
			creditRef -= (int64)(len0 - len2);
		cSection.m_cLightmap.SetCompressedData(nFinalW, nFinalH, buf0.data(), len0);
	}
	else
	{
		const bool bOk1 = CPreLightMap::EncodeRLE(nFinalW, nFinalH, pFinalData, 1u, buf1, len1);
		if (bOk1 && (!bOk2 || (int64)len1 <= (int64)len2 + creditRef))
		{
			if (bOk2 && len1 > len2)
				creditRef -= (int64)(len1 - len2);
			cSection.m_cLightmap.SetCompressedData(nFinalW, nFinalH, buf1.data(), len1);
		}
		else if (bOk2)
		{
			cSection.m_cLightmap.SetCompressedData(nFinalW, nFinalH, buf2.data(), len2);
		}
		else
		{
			cSection.m_cLightmap.CompressTolerant(nFinalW, nFinalH, pFinalData, 2u);
		}
	}

	// Get rid of the temporary buffers
	delete[] pFinalData;
	delete[] pTempData;
}

