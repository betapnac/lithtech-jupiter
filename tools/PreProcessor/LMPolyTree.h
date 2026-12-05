//////////////////////////////////////////////////////////////////////////////
// Lightmapping-specific poly-intersection tree implementation

#ifndef __LMPOLYTREE_H__
#define __LMPOLYTREE_H__

#include "lmaabb.h"
#include <vector>

// Parameter class declarations
class CPrePoly;

// CLMPolyTree-internal poly representation
class CLMPoly
{
public:
	CLMPoly() : m_vCenter(0.0f, 0.0f, 0.0f), m_fRadius(0.0f), m_nFirstVert(0), m_nNumVerts(0), m_pPrePoly(0) {}
	CLMPoly(const CLMPoly &cOther)
		: m_aPlanes(cOther.m_aPlanes),
		m_cAABB(cOther.m_cAABB),
		m_cVertBounds(cOther.m_cVertBounds),
		m_vCenter(cOther.m_vCenter),
		m_fRadius(cOther.m_fRadius),
		m_nFirstVert(cOther.m_nFirstVert),
		m_nNumVerts(cOther.m_nNumVerts),
		m_pPrePoly(cOther.m_pPrePoly) {}
	CLMPoly &operator=(const CLMPoly &cOther) {
		m_aPlanes = cOther.m_aPlanes;
		m_cAABB = cOther.m_cAABB;
		m_cVertBounds = cOther.m_cVertBounds;
		m_vCenter = cOther.m_vCenter;
		m_fRadius = cOther.m_fRadius;
		m_nFirstVert = cOther.m_nFirstVert;
		m_nNumVerts = cOther.m_nNumVerts;
		m_pPrePoly = cOther.m_pPrePoly;
		return *this;
	}

	// Segment intersection function
	bool IntersectSeg(const LTVector &vOrigin, const LTVector &vDest, LTVector *pIntersectPt) const;
	// Initialize based on a world poly
	void CopyPoly(const CPrePoly *pPoly, const CPrePoly *pOriginalPoly = 0, std::vector<LTVector> *pVertsOut = 0);
	// Swap with another poly
	void Swap(CLMPoly &cOther) {
		m_aPlanes.swap(cOther.m_aPlanes);
		std::swap(m_cAABB, cOther.m_cAABB);
		std::swap(m_cVertBounds, cOther.m_cVertBounds);
		std::swap(m_vCenter, cOther.m_vCenter);
		std::swap(m_fRadius, cOther.m_fRadius);
		std::swap(m_nFirstVert, cOther.m_nFirstVert);
		std::swap(m_nNumVerts, cOther.m_nNumVerts);
		std::swap(m_pPrePoly, cOther.m_pPrePoly);
	}
	// Bounds of the poly
	CAABB &GetBounds() { return m_cAABB; }
	const CAABB &GetBounds() const { return m_cAABB; }
	const CAABB &GetVertBounds() const { return m_cVertBounds; }
	const LTVector &GetCenter() const { return m_vCenter; }
	float GetRadius() const { return m_fRadius; }
	uint32 GetFirstVert() const { return m_nFirstVert; }
	uint32 GetNumVerts() const { return m_nNumVerts; }
	// Base plane of the poly (stored as the first in the list)
	LTPlane &GetPlane() { return m_aPlanes.front(); }
	const LTPlane &GetPlane() const { return m_aPlanes.front(); }
	bool HasPlane() const { return !m_aPlanes.empty(); }
	// What prepoly did this come from?
	const CPrePoly *GetPrePoly() const { return m_pPrePoly; }
private:
	typedef std::vector<LTPlane> TPlaneList;
	TPlaneList m_aPlanes;
	CAABB m_cAABB;
	CAABB m_cVertBounds;
	LTVector m_vCenter;
	float m_fRadius;
	uint32 m_nFirstVert;
	uint32 m_nNumVerts;
	const CPrePoly *m_pPrePoly;
};

// Detailed hit record returned by CLMPolyTree::GetClosestPolyEx
struct SClosestPolyHit
{
	const CPrePoly *m_pPoly;
	LTVector m_vClosestPt;
	LTVector m_vNormal;
	float m_fPlaneDist;
	float m_fMinDistSqr;
	float m_fReturnDist;
};

// CLMPolyTree-internal node representation
struct SLMPolyTreeNode
{
	uint m_nFirstPoly, m_nPolyCount;
	uint m_nLeftNode;
	CAABB m_cSubtreeBounds;
};

class CLMPolyTree
{
public:
	CLMPolyTree() : m_nLastPolyHit(k_InvalidNode) {}
	// Does the provided line segment intersect the tree?
	// Returns true/false and fills in the intersection point
	bool IntersectSeg(const LTVector &vOrigin, const LTVector &vDest, LTVector *pIntersectPt) const;
	// Speed optimization for pre-allocating the internal arrays
	void ReservePolys(uint32 nPolyCount) { m_aPolys.reserve(nPolyCount); m_aPolyVerts.reserve(nPolyCount * 4); m_aNodes.reserve((nPolyCount * 4) / k_nPolysPerNode); }
	// Add a poly to the tree (Do not call after BuildNodes has been called!)
	void AddPoly(const CPrePoly *pPoly, const CPrePoly *pOriginalPoly = 0);
	// Build the nodes of the tree
	void BuildNodes();
	// Clear the tree
	void Clear();
	// Information..
	uint GetPolyCount() const { return m_aPolys.size(); }
	uint GetNodeCount() const { return m_aNodes.size(); }
	const CAABB &GetBounds() const { return m_cBounds; }
	const std::vector<SLMPolyTreeNode> &GetNodes() const { return m_aNodes; }
	const std::vector<CLMPoly> &GetPolys() const { return m_aPolys; }
	const std::vector<LTVector> &GetPolyVerts() const { return m_aPolyVerts; }
	// Find the poly closest to a point
	// Returns an approximation of the maximum distance from the poly to the point
	float GetClosestPoly(const LTVector &vPos, const CPrePoly **pPoly) const;
	// Extended closest-poly query returning exact closest surface point, plane normal and distance
	bool GetClosestPolyEx(const LTVector &vPos, SClosestPolyHit *pOutHit, float fMaxDistSqr = FLT_MAX) const;
private:
	// Internal intersection structure
	struct SIntersectData
	{
		LTVector m_vOrigin, m_vDest;
		LTVector m_vOffset;
		LTVector *m_pResultPt;
	};
	// AABB/LineSeg intersection function that uses SIntersectData's precalculation
	static bool Intersect_AABB_LineSeg(const CAABB &cAABB, const LTVector &vOrigin, const LTVector &vDest);
	bool IntersectNodePolys(const SLMPolyTreeNode &sNode, const LTVector &vOrigin, const LTVector &vDest, const SIntersectData &sData, uint *pPolyHit) const;
	// Internal intersection routine
	bool InternalIntersectSeg(uint nNodeIndex, const CAABB &cBounds, const SIntersectData &sData, LTVector vBoxOrigin, LTVector vBoxDest) const;
	// Split a bounding box
	// Returns the split axis
	static uint SplitAABB(const CAABB &cCurAABB, CAABB *pLeft, CAABB *pRight);
	// Split a line segment along the provided axis
	enum ESplitLineSegResult {
		eSLS_Left, eSLS_Right, eSLS_Intersect 
	};
	static ESplitLineSegResult SplitLineSeg(const LTVector &vOrigin, const LTVector &vDest, 
		uint nAxis, float fSplit,
		LTVector *pLeftOrigin, LTVector *pLeftDest,
		LTVector *pRightOrigin, LTVector *pRightDest);
	// Clip the provided line segment to the bounding box
	static bool ClipLineSeg(const CAABB &cBounds, const LTVector &vOrigin, const LTVector &vDest, LTVector *pResultOrigin, LTVector *pResultDest);
	// Recursively split the provided node based on the polygon count
	void SplitNode(uint nIndex, const CAABB &cBounds);
	// Compute tight subtree bounds bottom-up for closest-poly pruning
	void ComputeSubtreeBounds();

	// The polys
	typedef std::vector<CLMPoly> TPolyList;
	TPolyList m_aPolys;
	std::vector<LTVector> m_aPolyVerts;

	// The nodes
	typedef std::vector<SLMPolyTreeNode> TNodeList;
	TNodeList m_aNodes;

	// Bounds of the world
	CAABB m_cBounds;

	// Polys/node threshold
	enum { k_nPolysPerNode = 32 };
	// Invalid node Index
	enum { k_InvalidNode = 0xFFFFFFFF };

	// Coherency caching data
	mutable uint m_nLastPolyHit;
};



#endif //__LMPOLYTREE_H__