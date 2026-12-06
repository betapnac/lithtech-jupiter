//------------------------------------------------------------------
//
//  FILE      : GPULightBaker.cpp
//
//  PURPOSE   : Direct3D 11 Compute Shader raytracer and shared
//              SAH BVH acceleration structures for LightGrid & LightMap.
//
//------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>

#include "GPULightBaker.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
	const uint32_t k_nBVHMaxDepth = 40;
	const uint32_t k_nBVHLeafSize = 4;
	const uint32_t k_nSAHBins     = 12;
	const uint32_t k_nGridBrickSz = 8;

	struct SGpuBox
	{
		float minX, minY, minZ;
		float maxX, maxY, maxZ;
		float cx, cy, cz;
	};

	struct SGpuGridBrick
	{
		uint32_t lightStart;
		uint32_t lightCount;
	};

	struct CBGridParams
	{
		float g_LookupStart[3];
		uint32_t g_SizeX;

		float g_BlockSize[3];
		uint32_t g_SizeY;

		float g_AmbientLight[3];
		uint32_t g_SizeZ;

		float g_ClosestMin[3];
		uint32_t g_TotalPoints;

		float g_ClosestMax[3];
		uint32_t g_NumLights;

		uint32_t g_PointOffset;
		uint32_t g_PointCount;
		uint32_t g_bClipLight;
		uint32_t g_bAmbient;

		uint32_t g_bVolumetricAmbient;
		uint32_t g_HasClosestTree;
		uint32_t g_BricksX;
		uint32_t g_BricksY;

		uint32_t g_UseSamplePositions;
		uint32_t g_NumSolidWorlds;
		uint32_t g_GridPad[2];
	};

	struct CBPolyParams
	{
		float g_SunDir[3];
		float g_SunRayLength;

		float g_SunColor[3];
		float g_SunBrightScale;

		float g_LMSampleExtrude;
		uint32_t g_NumFilterSamples;
		uint32_t g_CellStart;
		uint32_t g_CellCount;

		uint32_t g_NumPolyJobs;
		uint32_t g_SuperSample;
		uint32_t g_NumSolidWorlds;
		uint32_t g_Pad2;
	};

	inline float DistPointToAABBSqr(float px, float py, float pz,
		float minX, float minY, float minZ,
		float maxX, float maxY, float maxZ)
	{
		float dx = (px < minX) ? (minX - px) : ((px > maxX) ? (px - maxX) : 0.0f);
		float dy = (py < minY) ? (minY - py) : ((py > maxY) ? (py - maxY) : 0.0f);
		float dz = (pz < minZ) ? (minZ - pz) : ((pz > maxZ) ? (pz - maxZ) : 0.0f);
		return dx * dx + dy * dy + dz * dz;
	}

	inline void ExpandBox(SGpuBox &dst, const SGpuBox &src)
	{
		if (src.minX < dst.minX) dst.minX = src.minX;
		if (src.minY < dst.minY) dst.minY = src.minY;
		if (src.minZ < dst.minZ) dst.minZ = src.minZ;
		if (src.maxX > dst.maxX) dst.maxX = src.maxX;
		if (src.maxY > dst.maxY) dst.maxY = src.maxY;
		if (src.maxZ > dst.maxZ) dst.maxZ = src.maxZ;
	}

	inline float BoxSurfaceArea(const SGpuBox &b)
	{
		float ex = (std::max)(0.0f, b.maxX - b.minX);
		float ey = (std::max)(0.0f, b.maxY - b.minY);
		float ez = (std::max)(0.0f, b.maxZ - b.minZ);
		return 2.0f * (ex * ey + ey * ez + ez * ex);
	}

	inline SGpuBox ComputeItemBox(const SGpuBVHTri &tri)
	{
		const float x1 = tri.v0x + tri.e1x;
		const float y1 = tri.v0y + tri.e1y;
		const float z1 = tri.v0z + tri.e1z;
		const float x2 = tri.v0x + tri.e2x;
		const float y2 = tri.v0y + tri.e2y;
		const float z2 = tri.v0z + tri.e2z;

		SGpuBox b;
		b.minX = (std::min)(tri.v0x, (std::min)(x1, x2)) - 1e-4f;
		b.minY = (std::min)(tri.v0y, (std::min)(y1, y2)) - 1e-4f;
		b.minZ = (std::min)(tri.v0z, (std::min)(z1, z2)) - 1e-4f;
		b.maxX = (std::max)(tri.v0x, (std::max)(x1, x2)) + 1e-4f;
		b.maxY = (std::max)(tri.v0y, (std::max)(y1, y2)) + 1e-4f;
		b.maxZ = (std::max)(tri.v0z, (std::max)(z1, z2)) + 1e-4f;
		b.cx = (tri.v0x + x1 + x2) * (1.0f / 3.0f);
		b.cy = (tri.v0y + y1 + y2) * (1.0f / 3.0f);
		b.cz = (tri.v0z + z1 + z2) * (1.0f / 3.0f);
		return b;
	}

	inline SGpuBox ComputeItemBox(const SGpuAmbientPoly &poly)
	{
		SGpuBox b;
		b.minX = poly.cx - poly.radius - 1e-3f;
		b.minY = poly.cy - poly.radius - 1e-3f;
		b.minZ = poly.cz - poly.radius - 1e-3f;
		b.maxX = poly.cx + poly.radius + 1e-3f;
		b.maxY = poly.cy + poly.radius + 1e-3f;
		b.maxZ = poly.cz + poly.radius + 1e-3f;
		b.cx = poly.cx;
		b.cy = poly.cy;
		b.cz = poly.cz;
		return b;
	}

	template <typename TItem>
	void BuildBinnedSAHBVHRecursive(
		uint32_t nodeIdx,
		uint32_t first,
		uint32_t count,
		uint32_t depth,
		std::vector<TItem> &items,
		std::vector<SGpuBox> &boxes,
		std::vector<SGpuBVHNode> &nodes)
	{
		SGpuBox nodeBox = boxes[first];
		float cMin[3] = { nodeBox.cx, nodeBox.cy, nodeBox.cz };
		float cMax[3] = { nodeBox.cx, nodeBox.cy, nodeBox.cz };
		for (uint32_t i = 1; i < count; ++i)
		{
			const SGpuBox &b = boxes[first + i];
			ExpandBox(nodeBox, b);
			if (b.cx < cMin[0]) cMin[0] = b.cx; if (b.cx > cMax[0]) cMax[0] = b.cx;
			if (b.cy < cMin[1]) cMin[1] = b.cy; if (b.cy > cMax[1]) cMax[1] = b.cy;
			if (b.cz < cMin[2]) cMin[2] = b.cz; if (b.cz > cMax[2]) cMax[2] = b.cz;
		}

		nodes[nodeIdx].minX = nodeBox.minX;
		nodes[nodeIdx].minY = nodeBox.minY;
		nodes[nodeIdx].minZ = nodeBox.minZ;
		nodes[nodeIdx].maxX = nodeBox.maxX;
		nodes[nodeIdx].maxY = nodeBox.maxY;
		nodes[nodeIdx].maxZ = nodeBox.maxZ;

		if (count <= k_nBVHLeafSize || depth >= k_nBVHMaxDepth)
		{
			nodes[nodeIdx].leftOrFirst = first;
			nodes[nodeIdx].triCount = count;
			return;
		}

		uint32_t bestAxis = 0;
		float ext[3] = { cMax[0] - cMin[0], cMax[1] - cMin[1], cMax[2] - cMin[2] };
		if (ext[1] > ext[bestAxis]) bestAxis = 1;
		if (ext[2] > ext[bestAxis]) bestAxis = 2;

		uint32_t leftCount = count / 2;

		if (ext[bestAxis] > 1e-5f)
		{
			struct Bin { SGpuBox bounds; uint32_t count; };
			Bin bins[k_nSAHBins];
			for (uint32_t b = 0; b < k_nSAHBins; ++b)
			{
				bins[b].bounds.minX = bins[b].bounds.minY = bins[b].bounds.minZ = FLT_MAX;
				bins[b].bounds.maxX = bins[b].bounds.maxY = bins[b].bounds.maxZ = -FLT_MAX;
				bins[b].count = 0;
			}

			const float scale = (float)k_nSAHBins / ext[bestAxis];
			const float axisMin = cMin[bestAxis];
			for (uint32_t i = 0; i < count; ++i)
			{
				const SGpuBox &b = boxes[first + i];
				const float c = (bestAxis == 0) ? b.cx : ((bestAxis == 1) ? b.cy : b.cz);
				int binIdx = (int)((c - axisMin) * scale);
				if (binIdx < 0) binIdx = 0;
				if (binIdx >= (int)k_nSAHBins) binIdx = (int)k_nSAHBins - 1;
				ExpandBox(bins[binIdx].bounds, b);
				bins[binIdx].count++;
			}

			SGpuBox leftBoxes[k_nSAHBins - 1], rightBoxes[k_nSAHBins - 1];
			uint32_t leftCounts[k_nSAHBins - 1], rightCounts[k_nSAHBins - 1];

			SGpuBox curL;
			curL.minX = curL.minY = curL.minZ = FLT_MAX;
			curL.maxX = curL.maxY = curL.maxZ = -FLT_MAX;
			uint32_t sumL = 0;
			for (uint32_t i = 0; i < k_nSAHBins - 1; ++i)
			{
				if (bins[i].count > 0) ExpandBox(curL, bins[i].bounds);
				sumL += bins[i].count;
				leftBoxes[i] = curL;
				leftCounts[i] = sumL;
			}

			SGpuBox curR;
			curR.minX = curR.minY = curR.minZ = FLT_MAX;
			curR.maxX = curR.maxY = curR.maxZ = -FLT_MAX;
			uint32_t sumR = 0;
			for (int i = (int)k_nSAHBins - 2; i >= 0; --i)
			{
				if (bins[i + 1].count > 0) ExpandBox(curR, bins[i + 1].bounds);
				sumR += bins[i + 1].count;
				rightBoxes[i] = curR;
				rightCounts[i] = sumR;
			}

			float bestCost = FLT_MAX;
			int bestSplit = -1;
			for (uint32_t i = 0; i < k_nSAHBins - 1; ++i)
			{
				if (leftCounts[i] == 0 || rightCounts[i] == 0)
					continue;
				float cost = (float)leftCounts[i] * BoxSurfaceArea(leftBoxes[i]) +
							 (float)rightCounts[i] * BoxSurfaceArea(rightBoxes[i]);
				if (cost < bestCost)
				{
					bestCost = cost;
					bestSplit = (int)i;
				}
			}

			if (bestSplit >= 0)
			{
				uint32_t i = first;
				uint32_t j = first + count - 1;
				while (i <= j)
				{
					const SGpuBox &b = boxes[i];
					const float c = (bestAxis == 0) ? b.cx : ((bestAxis == 1) ? b.cy : b.cz);
					int binIdx = (int)((c - axisMin) * scale);
					if (binIdx < 0) binIdx = 0;
					if (binIdx >= (int)k_nSAHBins) binIdx = (int)k_nSAHBins - 1;
					if (binIdx <= bestSplit)
					{
						++i;
					}
					else
					{
						std::swap(items[i], items[j]);
						std::swap(boxes[i], boxes[j]);
						if (j == 0) break;
						--j;
					}
				}
				leftCount = i - first;
			}
		}

		if (leftCount == 0 || leftCount == count)
			leftCount = count / 2;

		const uint32_t leftNodeIdx = (uint32_t)nodes.size();
		nodes.resize(leftNodeIdx + 2);
		nodes[nodeIdx].leftOrFirst = leftNodeIdx;
		nodes[nodeIdx].triCount = 0;

		BuildBinnedSAHBVHRecursive(leftNodeIdx, first, leftCount, depth + 1, items, boxes, nodes);
		BuildBinnedSAHBVHRecursive(leftNodeIdx + 1, first + leftCount, count - leftCount, depth + 1, items, boxes, nodes);
	}

	template <typename TItem>
	void BuildBinnedSAHBVH(std::vector<TItem> &items, std::vector<SGpuBVHNode> &nodes)
	{
		nodes.clear();
		if (items.empty())
			return;

		std::vector<SGpuBox> boxes(items.size());
		for (size_t i = 0; i < items.size(); ++i)
			boxes[i] = ComputeItemBox(items[i]);

		nodes.reserve(items.size() * 2);
		nodes.resize(1);
		BuildBinnedSAHBVHRecursive(0, 0, (uint32_t)items.size(), 0, items, boxes, nodes);
	}

	template <typename T>
	void SafeRelease(T *&p)
	{
		if (p)
		{
			p->Release();
			p = NULL;
		}
	}

	const char *g_pszGridAmbientHLSL = R"HLSL(
struct BVHNode {
	float3 bMin;
	uint leftOrFirst;
	float3 bMax;
	uint triCount;
};

struct AmbPoly {
	float3 center;
	float radius;
	float3 normal;
	float dist;
	float area;
	float3 amb;
	uint firstVert;
	uint numVerts;
	uint pad0;
	uint pad1;
};

struct ClosestNode {
	float3 bMin;
	uint firstPoly;
	float3 bMax;
	uint polyCount;
	uint leftNode;
	uint3 pad;
};

struct ClosestPoly {
	float3 bMin;
	float radius;
	float3 bMax;
	uint firstVert;
	float3 center;
	uint numVerts;
	float3 amb;
	uint pad;
	float3 normal;
	float planeDist;
};

struct SolidWorld {
	float3 bMin;
	uint rootNode;
	float3 bMax;
	uint bCheckAABB;
};

struct SolidBSPNode {
	float3 normal;
	float dist;
	uint frontChild;
	uint backChild;
	uint2 pad;
};

cbuffer CBGridParams : register(b0) {
	float3 g_LookupStart;
	uint g_SizeX;

	float3 g_BlockSize;
	uint g_SizeY;

	float3 g_AmbientLight;
	uint g_SizeZ;

	float3 g_ClosestMin;
	uint g_TotalPoints;

	float3 g_ClosestMax;
	uint g_NumLights;

	uint g_PointOffset;
	uint g_PointCount;
	uint g_bClipLight;
	uint g_bAmbient;

	uint g_bVolumetricAmbient;
	uint g_HasClosestTree;
	uint g_BricksX;
	uint g_BricksY;

	uint g_UseSamplePositions;
	uint g_NumSolidWorlds;
	uint2 g_GridPad;
};

StructuredBuffer<BVHNode>      g_AmbNodes     : register(t3);
StructuredBuffer<AmbPoly>      g_AmbPolys     : register(t4);
StructuredBuffer<float4>       g_AmbVerts     : register(t5);
StructuredBuffer<ClosestNode>  g_ClosestNodes : register(t6);
StructuredBuffer<ClosestPoly>  g_ClosestPolys : register(t7);
StructuredBuffer<SolidWorld>   g_SolidWorlds  : register(t8);
StructuredBuffer<SolidBSPNode> g_SolidNodes   : register(t9);
StructuredBuffer<float4>       g_ClosestVerts : register(t10);
StructuredBuffer<float4>       g_GridSamples  : register(t11);

RWStructuredBuffer<float4>    g_OutColors    : register(u0);

float CalcClosestTieEps(float distSqr) {
	return max(1e-5f, distSqr * 1e-6f);
}

bool IsAABBEmpty(float3 bMin, float3 bMax) {
	return any(bMin > bMax);
}

float DistPointToAABBSqr(float3 p, float3 bMin, float3 bMax) {
	float3 d = max(max(bMin - p, p - bMax), float3(0.0f, 0.0f, 0.0f));
	return dot(d, d);
}

float DistSqrPointToTriangle(float3 p, float3 a, float3 b, float3 c, out float3 outPt) {
	float3 ab = b - a;
	float3 ac = c - a;
	float3 ap = p - a;
	float d1 = dot(ab, ap);
	float d2 = dot(ac, ap);
	if (d1 <= 0.0f && d2 <= 0.0f) {
		outPt = a;
		return dot(ap, ap);
	}

	float3 bp = p - b;
	float d3 = dot(ab, bp);
	float d4 = dot(ac, bp);
	if (d3 >= 0.0f && d4 <= d3) {
		outPt = b;
		return dot(bp, bp);
	}

	float vc = d1 * d4 - d3 * d2;
	if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
		float denom = d1 - d3;
		float v = (denom > 1e-20f) ? (d1 / denom) : 0.0f;
		outPt = a + v * ab;
		float3 d = p - outPt;
		return dot(d, d);
	}

	float3 cp = p - c;
	float d5 = dot(ab, cp);
	float d6 = dot(ac, cp);
	if (d6 >= 0.0f && d5 <= d6) {
		outPt = c;
		return dot(cp, cp);
	}

	float vb = d5 * d2 - d1 * d6;
	if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
		float denom = d2 - d6;
		float w = (denom > 1e-20f) ? (d2 / denom) : 0.0f;
		outPt = a + w * ac;
		float3 d = p - outPt;
		return dot(d, d);
	}

	float va = d3 * d6 - d5 * d4;
	if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
		float t1 = d4 - d3;
		float t2 = d5 - d6;
		float denom = t1 + t2;
		float w = (denom > 1e-20f) ? (t1 / denom) : 0.0f;
		outPt = b + w * (c - b);
		float3 d = p - outPt;
		return dot(d, d);
	}

	float sum = va + vb + vc;
	if (sum <= 1e-20f) {
		float aa = dot(ap, ap);
		float bb = dot(bp, bp);
		float cc = dot(cp, cp);
		outPt = a;
		float best = aa;
		if (bb < best) { best = bb; outPt = b; }
		if (cc < best) { best = cc; outPt = c; }
		return best;
	}
	float invSum = 1.0f / sum;
	float v = vb * invSum;
	float w = vc * invSum;
	outPt = a + ab * v + ac * w;
	float3 d = p - outPt;
	return dot(d, d);
}

float DistSqrPointToClosestPoly(float3 p, ClosestPoly cp, out float3 outPt) {
	if (cp.numVerts >= 3u) {
		float3 v0 = g_ClosestVerts[cp.firstVert].xyz;
		float3 bestPt = v0;
		float bestDistSqr = DistSqrPointToTriangle(
			p, v0, g_ClosestVerts[cp.firstVert + 1u].xyz, g_ClosestVerts[cp.firstVert + 2u].xyz, bestPt);
		[loop]
		for (uint k = 3u; k < cp.numVerts; ++k) {
			float3 triPt;
			float d = DistSqrPointToTriangle(
				p, v0, g_ClosestVerts[cp.firstVert + k - 1u].xyz, g_ClosestVerts[cp.firstVert + k].xyz, triPt);
			if (d < bestDistSqr) {
				bestDistSqr = d;
				bestPt = triPt;
			}
		}
		outPt = bestPt;
		return bestDistSqr;
	}
	if (cp.numVerts == 2u) {
		float3 v1 = g_ClosestVerts[cp.firstVert + 1u].xyz;
		return DistSqrPointToTriangle(p, g_ClosestVerts[cp.firstVert].xyz, v1, v1, outPt);
	}
	if (cp.numVerts == 1u) {
		outPt = g_ClosestVerts[cp.firstVert].xyz;
		float3 d = p - outPt;
		return dot(d, d);
	}
	outPt = cp.center;
	float3 d = p - cp.center;
	return dot(d, d);
}

bool GetClosestPolyGPUEx(
	float3 vPos,
	float fInitialLimitSqr,
	out float outClosestDist,
	out float3 outAmb,
	out float3 outClosestPt,
	out float3 outNormal,
	out float outPlaneDist,
	out float outMinDistSqr)
{
	outClosestDist = 1e30f;
	outAmb = float3(0.0f, 0.0f, 0.0f);
	outClosestPt = vPos;
	outNormal = float3(0.0f, 1.0f, 0.0f);
	outPlaneDist = 0.0f;
	outMinDistSqr = 1e30f;
	if (g_HasClosestTree == 0) return false;

	uint stack[64];
	int sp = 0;
	ClosestNode root = g_ClosestNodes[0];
	if (!IsAABBEmpty(root.bMin, root.bMax)) {
		stack[sp++] = 0;
	}

	bool bLimited = (fInitialLimitSqr < 1e29f);
	float fBoundLimit = bLimited ? (fInitialLimitSqr + CalcClosestTieEps(fInitialLimitSqr)) : 1e30f;

	bool bFound = false;
	float fMinDistSqr = 1e30f;

	[loop]
	while (sp > 0) {
		uint nodeIdx = stack[--sp];
		ClosestNode cn = g_ClosestNodes[nodeIdx];
		if (IsAABBEmpty(cn.bMin, cn.bMax))
			continue;

		float nodePruneLimit = bFound ? (fMinDistSqr + CalcClosestTieEps(fMinDistSqr)) : fBoundLimit;
		if ((bFound || bLimited) && DistPointToAABBSqr(vPos, cn.bMin, cn.bMax) > nodePruneLimit)
			continue;

		[loop]
		for (uint i = 0; i < cn.polyCount; ++i) {
			ClosestPoly cp = g_ClosestPolys[cn.firstPoly + i];
			float polyPruneLimit = bFound ? (fMinDistSqr + CalcClosestTieEps(fMinDistSqr)) : fBoundLimit;
			if ((bFound || bLimited) && !IsAABBEmpty(cp.bMin, cp.bMax) && DistPointToAABBSqr(vPos, cp.bMin, cp.bMax) > polyPruneLimit)
				continue;

			float fCenterDist = length(vPos - cp.center);
			float fSphereLower = fCenterDist - cp.radius;
			if ((bFound || bLimited) && fSphereLower > 0.0f && (fSphereLower * fSphereLower) > polyPruneLimit)
				continue;

			float3 polyPt;
			float fPolyDistSqr = DistSqrPointToClosestPoly(vPos, cp, polyPt);
			if (!bFound && bLimited && fPolyDistSqr > fBoundLimit)
				continue;
			float fTieDist = fCenterDist + cp.radius;

			if (!bFound) {
				bFound = true;
				fMinDistSqr = fPolyDistSqr;
				outClosestDist = fTieDist;
				outAmb = cp.amb;
				outClosestPt = polyPt;
				outNormal = cp.normal;
				outPlaneDist = cp.planeDist;
			} else {
				float fTieEps = CalcClosestTieEps(fMinDistSqr);
				if (fPolyDistSqr + fTieEps < fMinDistSqr) {
					fMinDistSqr = fPolyDistSqr;
					outClosestDist = fTieDist;
					outAmb = cp.amb;
					outClosestPt = polyPt;
					outNormal = cp.normal;
					outPlaneDist = cp.planeDist;
				} else if (fPolyDistSqr <= fMinDistSqr + fTieEps) {
					fMinDistSqr = min(fMinDistSqr, fPolyDistSqr);
					if (fTieDist < outClosestDist) {
						outClosestDist = fTieDist;
						outAmb = cp.amb;
						outClosestPt = polyPt;
						outNormal = cp.normal;
						outPlaneDist = cp.planeDist;
					}
				}
			}
		}

		if (cn.leftNode == 0xFFFFFFFFu)
			continue;

		uint leftIdx = cn.leftNode;
		uint rightIdx = cn.leftNode + 1u;
		ClosestNode leftN = g_ClosestNodes[leftIdx];
		ClosestNode rightN = g_ClosestNodes[rightIdx];

		bool leftEmpty = IsAABBEmpty(leftN.bMin, leftN.bMax);
		bool rightEmpty = IsAABBEmpty(rightN.bMin, rightN.bMax);
		float leftLB = leftEmpty ? 1e30f : DistPointToAABBSqr(vPos, leftN.bMin, leftN.bMax);
		float rightLB = rightEmpty ? 1e30f : DistPointToAABBSqr(vPos, rightN.bMin, rightN.bMax);

		float childLimit = bFound ? (fMinDistSqr + CalcClosestTieEps(fMinDistSqr)) : fBoundLimit;
		bool visitLeft = !leftEmpty && ((!bFound && !bLimited) || leftLB <= childLimit);
		bool visitRight = !rightEmpty && ((!bFound && !bLimited) || rightLB <= childLimit);

		if (visitLeft && visitRight) {
			uint nearIdx = (leftLB <= rightLB) ? leftIdx : rightIdx;
			uint farIdx  = (leftLB <= rightLB) ? rightIdx : leftIdx;
			if (sp < 63) stack[sp++] = farIdx;
			if (sp < 64) stack[sp++] = nearIdx;
		} else if (visitLeft) {
			if (sp < 64) stack[sp++] = leftIdx;
		} else if (visitRight) {
			if (sp < 64) stack[sp++] = rightIdx;
		}
	}
	if (!bFound || (bLimited && fMinDistSqr > fInitialLimitSqr))
		return false;
	outMinDistSqr = fMinDistSqr;
	return true;
}

bool GetClosestPolyGPU(float3 vPos, out float outClosestDist, out float3 outAmb) {
	float3 dummyPt, dummyNorm;
	float dummyPlaneDist, dummyMinSqr;
	return GetClosestPolyGPUEx(vPos, 1e30f, outClosestDist, outAmb, dummyPt, dummyNorm, dummyPlaneDist, dummyMinSqr);
}

bool IsPointInWorldSolidGPU(float3 vPos) {
	[loop]
	for (uint wi = 0; wi < g_NumSolidWorlds; ++wi) {
		SolidWorld sw = g_SolidWorlds[wi];
		if (sw.bCheckAABB != 0u) {
			if (vPos.x < sw.bMin.x || vPos.x > sw.bMax.x ||
				vPos.y < sw.bMin.y || vPos.y > sw.bMax.y ||
				vPos.z < sw.bMin.z || vPos.z > sw.bMax.z)
				continue;
		}
		uint nodeIdx = sw.rootNode;
		[loop]
		for (uint step = 0u; step < 16384u && nodeIdx < 0xFFFFFFFEu; ++step) {
			SolidBSPNode bn = g_SolidNodes[nodeIdx];
			float fDot = dot(bn.normal, vPos) - bn.dist;
			nodeIdx = (fDot >= 0.0f) ? bn.frontChild : bn.backChild;
		}
		if (nodeIdx == 0xFFFFFFFFu)
			return true;
	}
	return false;
}

[numthreads(64, 1, 1)]
void CSGridAmbient(uint3 DTid : SV_DispatchThreadID) {
	if (DTid.x >= g_PointCount) return;

	uint globalIdx = g_PointOffset + DTid.x;
	uint nX = globalIdx % g_SizeX;
	uint tmp = globalIdx / g_SizeX;
	uint nY = tmp % g_SizeY;
	uint nZ = tmp / g_SizeY;

	float3 vPos = (g_UseSamplePositions != 0u)
		? g_GridSamples[DTid.x].xyz
		: (g_LookupStart + float3((float)nX, (float)nY, (float)nZ) * g_BlockSize);
	float3 vColor = g_AmbientLight;

	float fClosestDist;
	float3 vFallbackAmb;
	float3 dummyPt, dummyNorm;
	float dummyPlaneDist, fMinDistSqr;
	if (GetClosestPolyGPUEx(vPos, 1e30f, fClosestDist, vFallbackAmb, dummyPt, dummyNorm, dummyPlaneDist, fMinDistSqr)) {
		if (g_bVolumetricAmbient == 0) {
			vColor += vFallbackAmb;
		} else {
			float fActualDist = sqrt(max(fMinDistSqr, 0.0f));
			float fAmbientVol = fActualDist * 2.0f;
			float fAmbientVolSq = fAmbientVol * fAmbientVol;
			float fTotalArea = 0.0f;
			float3 vTotalAmb = float3(0.0f, 0.0f, 0.0f);

			uint stack[44];
			int sp = 0;
			stack[sp++] = 0;

			[loop]
			while (sp > 0) {
				uint nodeIdx = stack[--sp];
				BVHNode node = g_AmbNodes[nodeIdx];
				if (DistPointToAABBSqr(vPos, node.bMin, node.bMax) <= fAmbientVolSq) {
					if (node.triCount > 0) {
						[loop]
						for (uint i = 0; i < node.triCount; ++i) {
							AmbPoly ap = g_AmbPolys[node.leftOrFirst + i];
							float fPlaneDist = dot(ap.normal, vPos) - ap.dist;
							if (fPlaneDist >= 0.01f && ap.numVerts > 0) {
								float fPolyDist = length(vPos - ap.center) - ap.radius;
								if (fPolyDist <= fAmbientVol) {
									float3 pt0 = g_AmbVerts[ap.firstVert].xyz;
									float fMin = length(vPos - pt0);
									float fMax = fMin;
									[loop]
									for (uint k = 1; k < ap.numVerts; ++k) {
										float d = length(vPos - g_AmbVerts[ap.firstVert + k].xyz);
										fMin = min(fMin, d);
										fMax = max(fMax, d);
									}
									float fAve = 0.5f * (fMin + fMax);
									if (fAve > 0.0f) {
										float fPolyArea = ap.area / fAve;
										fTotalArea += fPolyArea;
										vTotalAmb += ap.amb * fPolyArea;
									}
								}
							}
						}
					} else {
						if (sp + 2 <= 44) {
							stack[sp++] = node.leftOrFirst + 1;
							stack[sp++] = node.leftOrFirst;
						}
					}
				}
			}

			if (fTotalArea > 0.0f)
				vColor += vTotalAmb / fTotalArea;
			else
				vColor += vFallbackAmb;
		}
	}

	g_OutColors[DTid.x] = float4(vColor, 0.0f);
}

[numthreads(64, 1, 1)]
void CSResolveGridSamples(uint3 DTid : SV_DispatchThreadID) {
	if (DTid.x >= g_PointCount) return;

	uint globalIdx = g_PointOffset + DTid.x;
	uint nX = globalIdx % g_SizeX;
	uint tmp = globalIdx / g_SizeX;
	uint nY = tmp % g_SizeY;
	uint nZ = tmp / g_SizeY;

	float3 vGridPos = g_LookupStart + float3((float)nX, (float)nY, (float)nZ) * g_BlockSize;
	float3 outPos = vGridPos;
	bool bInSolid = IsPointInWorldSolidGPU(vGridPos);

	float fClosestDist;
	float3 vFallbackAmb;
	float3 vClosestPt;
	float3 vNormal;
	float fPlaneDist;
	float fMinDistSqr;
	float fInitialLimitSqr = bInSolid ? 1e30f : (0.055f * 0.055f);

	if (!GetClosestPolyGPUEx(vGridPos, fInitialLimitSqr,
			fClosestDist, vFallbackAmb, vClosestPt, vNormal, fPlaneDist, fMinDistSqr)) {
		g_OutColors[DTid.x] = float4(outPos, bInSolid ? 2.0f : 0.0f);
		return;
	}

	float fNormMagSqr = dot(vNormal, vNormal);
	if (fNormMagSqr > 1e-12f && abs(fNormMagSqr - 1.0f) > 1e-4f) {
		float fInvMag = 1.0f / sqrt(fNormMagSqr);
		vNormal *= fInvMag;
		fPlaneDist *= fInvMag;
	}

	float fSignedPlaneDist = dot(vNormal, vGridPos) - fPlaneDist;

	if (!bInSolid) {
		if (fMinDistSqr < (0.05f * 0.05f) &&
			fSignedPlaneDist >= -0.01f &&
			fSignedPlaneDist < 0.05f) {
			float3 vNudged = vGridPos + vNormal * (0.05f - fSignedPlaneDist);
			if (!IsPointInWorldSolidGPU(vNudged))
				outPos = vNudged;
		}
		g_OutColors[DTid.x] = float4(outPos, 0.0f);
		return;
	}

	// Grid point sits inside a ClipLight=TRUE solid: push just outside the nearest front surface.
	float3 vEscape = vClosestPt - vGridPos;
	float fEscapeLenSqr = dot(vEscape, vEscape);
	bool bHasEscapeDir = false;
	float3 vEscapeDir = float3(0.0f, 0.0f, 0.0f);
	if (fEscapeLenSqr > 1e-6f) {
		vEscapeDir = vEscape / sqrt(fEscapeLenSqr);
		if (dot(vEscapeDir, vNormal) > 0.05f)
			bHasEscapeDir = true;
	}

	float3 cands[4];
	uint nCands = 0;
	if (bHasEscapeDir) cands[nCands++] = vClosestPt + vEscapeDir * 0.25f;
	cands[nCands++] = vClosestPt + vNormal * 0.25f;
	if (bHasEscapeDir) cands[nCands++] = vClosestPt + vEscapeDir * 0.50f;
	cands[nCands++] = vClosestPt + vNormal * 0.50f;

	for (uint i = 0u; i < nCands; ++i) {
		if (!IsPointInWorldSolidGPU(cands[i])) {
			g_OutColors[DTid.x] = float4(cands[i], 1.0f);
			return;
		}
	}

	g_OutColors[DTid.x] = float4(outPos, 2.0f);
}
)HLSL";

	const char *g_pszGridLightsHLSL = R"HLSL(
struct BVHNode {
	float3 bMin;
	uint leftOrFirst;
	float3 bMax;
	uint triCount;
};

struct BVHTri {
	float3 v0;
	uint skyFlag;
	float3 e1;
	uint pad1;
	float3 e2;
	uint pad2;
};

struct GpuLight {
	float3 pos;
	float maxDistSqr;
	float3 dir;
	float maxDist;
	float3 color;
	float cosFOV;
	uint attType;
	uint bClip;
	uint bDirectional;
	uint pad0;
	float attA;
	float attB;
	float attC;
	float objBrightScale;
};

struct GridBrick {
	uint lightStart;
	uint lightCount;
};

cbuffer CBGridParams : register(b0) {
	float3 g_LookupStart;
	uint g_SizeX;

	float3 g_BlockSize;
	uint g_SizeY;

	float3 g_AmbientLight;
	uint g_SizeZ;

	float3 g_ClosestMin;
	uint g_TotalPoints;

	float3 g_ClosestMax;
	uint g_NumLights;

	uint g_PointOffset;
	uint g_PointCount;
	uint g_bClipLight;
	uint g_bAmbient;

	uint g_bVolumetricAmbient;
	uint g_HasClosestTree;
	uint g_BricksX;
	uint g_BricksY;

	uint g_UseSamplePositions;
	uint3 g_GridPad;
};

StructuredBuffer<BVHNode>   g_SceneNodes  : register(t0);
StructuredBuffer<BVHTri>    g_SceneTris   : register(t1);
StructuredBuffer<GpuLight>  g_Lights      : register(t2);
StructuredBuffer<GridBrick> g_GridBricks  : register(t8);
StructuredBuffer<uint>      g_BrickLights : register(t9);
StructuredBuffer<float4>    g_GridSamples : register(t11);

RWStructuredBuffer<float4>  g_OutColors   : register(u0);

float3 MakeSafeInvDir(float3 d) {
	return float3(
		(abs(d.x) > 1e-12f) ? (1.0f / d.x) : ((d.x >= 0.0f) ? 1e12f : -1e12f),
		(abs(d.y) > 1e-12f) ? (1.0f / d.y) : ((d.y >= 0.0f) ? 1e12f : -1e12f),
		(abs(d.z) > 1e-12f) ? (1.0f / d.z) : ((d.z >= 0.0f) ? 1e12f : -1e12f));
}

bool RayAABB(float3 orig, float3 invDir, float tMinW, float tMaxW, float3 bMin, float3 bMax) {
	float3 t0 = (bMin - orig) * invDir;
	float3 t1 = (bMax - orig) * invDir;
	float3 tSmall = min(t0, t1);
	float3 tBig   = max(t0, t1);
	float tmin = max(tMinW, max(tSmall.x, max(tSmall.y, tSmall.z)));
	float tmax = min(tMaxW, min(tBig.x, min(tBig.y, tBig.z)));
	return tmax >= tmin;
}

bool TraceSceneAnyHit(float3 vStart, float3 vEnd) {
	float3 seg = vEnd - vStart;
	float lenSq = dot(seg, seg);
	if (lenSq <= 1e-10f) return false;
	float rayLen = sqrt(lenSq);
	float3 dir = seg / rayLen;
	float3 invDir = MakeSafeInvDir(dir);
	const float tMinW = 0.001f;

	uint stack[44];
	int sp = 0;
	stack[sp++] = 0;
	bool bHit = false;

	[loop]
	while (sp > 0 && !bHit) {
		uint nodeIdx = stack[--sp];
		BVHNode node = g_SceneNodes[nodeIdx];
		if (RayAABB(vStart, invDir, tMinW, rayLen, node.bMin, node.bMax)) {
			if (node.triCount > 0) {
				[loop]
				for (uint i = 0; i < node.triCount && !bHit; ++i) {
					BVHTri tri = g_SceneTris[node.leftOrFirst + i];
					float3 pvec = cross(dir, tri.e2);
					float det = dot(tri.e1, pvec);
					if (abs(det) > 1e-10f) {
						float invDet = 1.0f / det;
						float3 tvec = vStart - tri.v0;
						float u = dot(tvec, pvec) * invDet;
						if (u >= -1e-4f && u <= 1.0001f) {
							float3 qvec = cross(tvec, tri.e1);
							float v = dot(dir, qvec) * invDet;
							if (v >= -1e-4f && (u + v) <= 1.0001f) {
								float t = dot(tri.e2, qvec) * invDet;
								if (t >= tMinW && t <= rayLen)
									bHit = true;
							}
						}
					}
				}
			} else if (sp + 2 <= 44) {
				stack[sp++] = node.leftOrFirst + 1;
				stack[sp++] = node.leftOrFirst;
			}
		}
	}
	return bHit;
}

[numthreads(64, 1, 1)]
void CSGridLights(uint3 DTid : SV_DispatchThreadID) {
	if (DTid.x >= g_PointCount) return;

	uint globalIdx = g_PointOffset + DTid.x;
	uint nX = globalIdx % g_SizeX;
	uint tmp = globalIdx / g_SizeX;
	uint nY = tmp % g_SizeY;
	uint nZ = tmp / g_SizeY;

	float3 vPos = (g_UseSamplePositions != 0u)
		? g_GridSamples[DTid.x].xyz
		: (g_LookupStart + float3((float)nX, (float)nY, (float)nZ) * g_BlockSize);
	float3 vColor = (g_bAmbient != 0) ? g_OutColors[DTid.x].xyz : float3(0.0f, 0.0f, 0.0f);

	if (g_NumLights > 0) {
		uint bx = nX >> 3;
		uint by = nY >> 3;
		uint bz = nZ >> 3;
		uint brickIdx = (bz * g_BricksY + by) * g_BricksX + bx;
		GridBrick brick = g_GridBricks[brickIdx];

		[loop]
		for (uint i = 0; i < brick.lightCount; ++i) {
			GpuLight light = g_Lights[g_BrickLights[brick.lightStart + i]];
			float3 vToLight = light.pos - vPos;
			float distSqr = dot(vToLight, vToLight);
			bool bLit = (light.objBrightScale > 0.0f) && (distSqr <= light.maxDistSqr);

			if (bLit && light.bDirectional != 0 && distSqr > 1e-10f) {
				float3 dirNorm = -vToLight / sqrt(distSqr);
				if (dot(light.dir, dirNorm) < light.cosFOV)
					bLit = false;
			}

			if (bLit && g_bClipLight != 0 && light.bClip != 0) {
				if (TraceSceneAnyHit(vPos, light.pos))
					bLit = false;
			}

			if (bLit) {
				float distPercent = 1.0f;
				if (light.attType == 2u) {
					float denom = light.attA + light.attB * sqrt(distSqr) + light.attC * distSqr;
					distPercent = (abs(denom) > 1e-10f) ? (1.0f / denom) : 0.0f;
				} else if (light.attType == 0u) {
					float r = (light.maxDistSqr > 0.0f) ? (distSqr / light.maxDistSqr) : 1.0f;
					float f = max(0.0f, 1.0f - r);
					distPercent = f * f;
				} else {
					distPercent = (light.maxDist > 0.0f) ? max(0.0f, 1.0f - sqrt(distSqr) / light.maxDist) : 0.0f;
				}

				if (light.bDirectional != 0) {
					if (distSqr > 1e-10f) {
						float3 rayDir = vPos - light.pos;
						float d = dot(rayDir, light.dir) / sqrt(distSqr);
						if (d > light.cosFOV) {
							float anglePercent = (1.0f - light.cosFOV > 1e-6f) ? ((d - light.cosFOV) / (1.0f - light.cosFOV)) : 1.0f;
							vColor += light.color * (anglePercent * distPercent * light.objBrightScale);
						}
					}
				} else {
					vColor += light.color * (distPercent * light.objBrightScale);
				}
			}
		}
	}

	g_OutColors[DTid.x] = float4(vColor, 0.0f);
}
)HLSL";

	const char *g_pszLightmapLightsHLSL = R"HLSL(
struct BVHNode {
	float3 bMin;
	uint leftOrFirst;
	float3 bMax;
	uint triCount;
};

struct BVHTri {
	float3 v0;
	uint skyFlag;
	float3 e1;
	uint pad1;
	float3 e2;
	uint pad2;
};

struct GpuLight {
	float3 pos;
	float maxDistSqr;
	float3 dir;
	float maxDist;
	float3 color;
	float cosFOV;
	uint attType;
	uint bClip;
	uint bDirectional;
	uint pad0;
	float attA;
	float attB;
	float attC;
	float objBrightScale;
};

struct PolyJob {
	float3 rowStart; uint lmWidth;
	float3 uVec;     uint lmHeight;
	float3 vVec;     uint gridW;
	float3 norm;     uint gridH;
	float planeDist;
	float lightPenScale;
	uint applySun;
	uint clipLight;
	uint lightStart;
	uint lightCount;
	uint edgePolyStart;
	uint edgePolyCount;
	uint cellOffset;
	uint pad0; uint pad1; uint pad2;
};

struct EdgePoly {
	float3 aabbMin;
	uint firstPlane;
	float3 aabbMax;
	uint numPlanes;
};

struct SolidWorld {
	float3 bMin;
	uint rootNode;
	float3 bMax;
	uint bCheckAABB;
};

struct SolidBSPNode {
	float3 normal;
	float dist;
	uint frontChild;
	uint backChild;
	uint2 pad;
};

cbuffer CBPolyParams : register(b0) {
	float3 g_SunDir;
	float g_SunRayLength;

	float3 g_SunColor;
	float g_SunBrightScale;

	float g_LMSampleExtrude;
	uint g_NumFilterSamples;
	uint g_CellStart;
	uint g_CellCount;

	uint g_NumPolyJobs;
	uint g_SuperSample;
	uint g_NumSolidWorlds;
	uint g_Pad2;
};

StructuredBuffer<BVHNode>      g_SceneNodes      : register(t0);
StructuredBuffer<BVHTri>       g_SceneTris       : register(t1);
StructuredBuffer<GpuLight>     g_Lights          : register(t2);
StructuredBuffer<PolyJob>      g_PolyJobs        : register(t3);
StructuredBuffer<uint>         g_PolyLightIdx    : register(t4);
StructuredBuffer<EdgePoly>     g_EdgePolys       : register(t5);
StructuredBuffer<float4>       g_EdgePlanes      : register(t6);
StructuredBuffer<float4>       g_FilterSamples   : register(t7);
StructuredBuffer<SolidWorld>   g_SolidWorlds     : register(t8);
StructuredBuffer<SolidBSPNode> g_SolidNodes      : register(t9);

RWStructuredBuffer<float4>     g_OutColors       : register(u0);

bool IsPointInWorldSolidGPU(float3 vPos) {
	[loop]
	for (uint wi = 0; wi < g_NumSolidWorlds; ++wi) {
		SolidWorld sw = g_SolidWorlds[wi];
		if (sw.bCheckAABB != 0u) {
			if (vPos.x < sw.bMin.x || vPos.x > sw.bMax.x ||
				vPos.y < sw.bMin.y || vPos.y > sw.bMax.y ||
				vPos.z < sw.bMin.z || vPos.z > sw.bMax.z)
				continue;
		}
		uint nodeIdx = sw.rootNode;
		[loop]
		for (uint step = 0u; step < 16384u && nodeIdx < 0xFFFFFFFEu; ++step) {
			SolidBSPNode bn = g_SolidNodes[nodeIdx];
			float fDot = dot(bn.normal, vPos) - bn.dist;
			nodeIdx = (fDot >= 0.0f) ? bn.frontChild : bn.backChild;
		}
		if (nodeIdx == 0xFFFFFFFFu)
			return true;
	}
	return false;
}

float3 MakeSafeInvDir(float3 d) {
	return float3(
		(abs(d.x) > 1e-12f) ? (1.0f / d.x) : ((d.x >= 0.0f) ? 1e12f : -1e12f),
		(abs(d.y) > 1e-12f) ? (1.0f / d.y) : ((d.y >= 0.0f) ? 1e12f : -1e12f),
		(abs(d.z) > 1e-12f) ? (1.0f / d.z) : ((d.z >= 0.0f) ? 1e12f : -1e12f));
}

bool RayAABB(float3 orig, float3 invDir, float tMinW, float tMaxW, float3 bMin, float3 bMax) {
	float3 t0 = (bMin - orig) * invDir;
	float3 t1 = (bMax - orig) * invDir;
	float3 tSmall = min(t0, t1);
	float3 tBig   = max(t0, t1);
	float tmin = max(tMinW, max(tSmall.x, max(tSmall.y, tSmall.z)));
	float tmax = min(tMaxW, min(tBig.x, min(tBig.y, tBig.z)));
	return tmax >= tmin;
}

bool TraceSceneAnyHit(float3 vStart, float3 vEnd) {
	float3 seg = vEnd - vStart;
	float lenSq = dot(seg, seg);
	if (lenSq <= 1e-10f) return false;
	float rayLen = sqrt(lenSq);
	float3 dir = seg / rayLen;
	float3 invDir = MakeSafeInvDir(dir);
	const float tMinW = 0.001f;

	uint stack[44];
	int sp = 0;
	stack[sp++] = 0;
	bool bHit = false;

	[loop]
	while (sp > 0 && !bHit) {
		uint nodeIdx = stack[--sp];
		BVHNode node = g_SceneNodes[nodeIdx];
		if (RayAABB(vStart, invDir, tMinW, rayLen, node.bMin, node.bMax)) {
			if (node.triCount > 0) {
				[loop]
				for (uint i = 0; i < node.triCount && !bHit; ++i) {
					BVHTri tri = g_SceneTris[node.leftOrFirst + i];
					float3 pvec = cross(dir, tri.e2);
					float det = dot(tri.e1, pvec);
					if (abs(det) > 1e-10f) {
						float invDet = 1.0f / det;
						float3 tvec = vStart - tri.v0;
						float u = dot(tvec, pvec) * invDet;
						if (u >= -1e-4f && u <= 1.0001f) {
							float3 qvec = cross(tvec, tri.e1);
							float v = dot(dir, qvec) * invDet;
							if (v >= -1e-4f && (u + v) <= 1.0001f) {
								float t = dot(tri.e2, qvec) * invDet;
								if (t >= tMinW && t <= rayLen)
									bHit = true;
							}
						}
					}
				}
			} else if (sp + 2 <= 44) {
				stack[sp++] = node.leftOrFirst + 1;
				stack[sp++] = node.leftOrFirst;
			}
		}
	}
	return bHit;
}

float3 MovePointIntoPolyGPU(float3 vPos, uint edgePolyStart, uint edgePolyCount) {
	if (edgePolyCount == 0) return vPos;
	bool bFoundOrigInside = false;
	bool bHasInside = false;
	float fClosestInsideDistSqr = 1.0e12f;
	float3 vClosestInside = vPos;

	bool bHasFallback = false;
	float fClosestFallbackDistSqr = 1.0e12f;
	float3 vClosestFallback = vPos;

	[loop]
	for (uint p = 0; p < edgePolyCount && !bFoundOrigInside; ++p) {
		EdgePoly ep = g_EdgePolys[edgePolyStart + p];
		float3 dBox = max(float3(0.0f, 0.0f, 0.0f), max(ep.aabbMin - vPos, vPos - ep.aabbMax));
		if (p == 0 || !bHasInside || dot(dBox, dBox) <= fClosestInsideDistSqr) {
			float3 vResult = vPos;
			bool bStartOutside = false;
			bool bResultInside = false;
			float3 vViolNormSum = float3(0.0f, 0.0f, 0.0f);

			[loop]
			for (uint iter = 0; iter < 8u; ++iter) {
				float fInset = (iter < 2u) ? 0.1f : 0.005f;
				bool bIterOutside = false;

				[loop]
				for (uint e = 0; e < ep.numPlanes; ++e) {
					float4 pl = g_EdgePlanes[ep.firstPlane + e];
					float fEdgeDist = dot(pl.xyz, vResult) - pl.w;
					if (fEdgeDist > -0.0001f) {
						if (iter == 0u) bStartOutside = true;
						bIterOutside = true;
						vViolNormSum += pl.xyz;
						vResult -= pl.xyz * (fEdgeDist + fInset);
					}
				}

				if (!bIterOutside) {
					if (!bStartOutside) {
						vClosestInside = vPos;
						bFoundOrigInside = true;
						bHasInside = true;
					} else {
						bResultInside = true;
					}
					break;
				}

				if (iter == 7u) {
					float normMagSq = dot(vViolNormSum, vViolNormSum);
					if (normMagSq > 1e-8f) {
						float3 vBisectIn = -vViolNormSum / sqrt(normMagSq);
						float fStep = 0.0f;
						bool bNeedStep = false;
						[loop]
						for (uint eBisect = 0; eBisect < ep.numPlanes; ++eBisect) {
							float4 pl = g_EdgePlanes[ep.firstPlane + eBisect];
							float fEdgeDist = dot(pl.xyz, vResult) - pl.w;
							if (fEdgeDist > -0.0001f) {
								float fInRate = -dot(pl.xyz, vBisectIn);
								if (fInRate > 0.02f) {
									float t = (fEdgeDist + 0.02f) / fInRate;
									if (!bNeedStep || t > fStep) {
										fStep = t;
										bNeedStep = true;
									}
								}
							}
						}
						if (bNeedStep && fStep > 0.0f) {
							vResult += vBisectIn * min(fStep, 32.0f);
							[loop]
							for (uint cIter = 0; cIter < 2u; ++cIter) {
								bool bCleanupOut = false;
								[loop]
								for (uint eClean = 0; eClean < ep.numPlanes; ++eClean) {
									float4 pl = g_EdgePlanes[ep.firstPlane + eClean];
									float fEdgeDist = dot(pl.xyz, vResult) - pl.w;
									if (fEdgeDist > -0.0001f) {
										bCleanupOut = true;
										vResult -= pl.xyz * (fEdgeDist + 0.005f);
									}
								}
								if (!bCleanupOut) break;
							}
						}
					}

					bResultInside = true;
					[loop]
					for (uint eVerify = 0; eVerify < ep.numPlanes; ++eVerify) {
						float4 pl = g_EdgePlanes[ep.firstPlane + eVerify];
						if (dot(pl.xyz, vResult) - pl.w > 0.0001f) {
							bResultInside = false;
							break;
						}
					}
				}
			}

			if (!bFoundOrigInside) {
				float3 d = vResult - vPos;
				float dSqr = dot(d, d);
				if (bResultInside) {
					if (!bHasInside || dSqr < fClosestInsideDistSqr) {
						bHasInside = true;
						fClosestInsideDistSqr = dSqr;
						vClosestInside = vResult;
					}
				} else if (!bHasInside) {
					if (!bHasFallback || dSqr < fClosestFallbackDistSqr) {
						bHasFallback = true;
						fClosestFallbackDistSqr = dSqr;
						vClosestFallback = vResult;
					}
				}
			}
		}
	}
	return bHasInside ? vClosestInside : (bHasFallback ? vClosestFallback : vPos);
}

float4 CalcTentWeights(float sx, float sy, float sz) {
	return float4(
		max(0.0f, 1.0f - max(abs(sx),        abs(sy))),
		max(0.0f, 1.0f - max(abs(sx - 1.0f), abs(sy))),
		max(0.0f, 1.0f - max(abs(sx),        abs(sy - 1.0f))),
		max(0.0f, 1.0f - max(abs(sx - 1.0f), abs(sy - 1.0f)))
	) * sz;
}

[numthreads(64, 1, 1)]
void CSLightmapLights(uint3 DTid : SV_DispatchThreadID) {
	if (DTid.x >= g_CellCount) return;

	uint globalCell = g_CellStart + DTid.x;

	uint lo = 0;
	uint hi = g_NumPolyJobs - 1;
	[loop]
	while (lo < hi) {
		uint mid = (lo + hi + 1) >> 1;
		if (g_PolyJobs[mid].cellOffset <= globalCell) lo = mid;
		else hi = mid - 1;
	}

	PolyJob job = g_PolyJobs[lo];
	if (job.lightCount == 0) {
		if (g_SuperSample != 0) {
			uint baseIdx = globalCell * 4u;
			g_OutColors[baseIdx + 0u] = float4(0.0f, 0.0f, 0.0f, 0.0f);
			g_OutColors[baseIdx + 1u] = float4(0.0f, 0.0f, 0.0f, 0.0f);
			g_OutColors[baseIdx + 2u] = float4(0.0f, 0.0f, 0.0f, 0.0f);
			g_OutColors[baseIdx + 3u] = float4(0.0f, 0.0f, 0.0f, 0.0f);
		} else {
			g_OutColors[globalCell] = float4(0.0f, 0.0f, 0.0f, 0.0f);
		}
		return;
	}

	uint localCell = globalCell - job.cellOffset;
	uint cy = localCell / job.gridW;
	uint cx = localCell - cy * job.gridW;
	float3 basePos = job.rowStart + job.uVec * (float)cx + job.vVec * (float)cy;

	float3 sumColor = float3(0.0f, 0.0f, 0.0f);
	float sumWeight = 0.0f;
	float3 sumQ0 = float3(0.0f, 0.0f, 0.0f);
	float3 sumQ1 = float3(0.0f, 0.0f, 0.0f);
	float3 sumQ2 = float3(0.0f, 0.0f, 0.0f);
	float3 sumQ3 = float3(0.0f, 0.0f, 0.0f);
	float wValid0 = 0.0f;
	float wValid1 = 0.0f;
	float wValid2 = 0.0f;
	float wValid3 = 0.0f;

	[loop]
	for (uint s = 0; s < g_NumFilterSamples; ++s) {
		float4 samp = g_FilterSamples[s];
		float3 vLightPos = basePos + job.uVec * samp.x + job.vVec * samp.y;
		vLightPos -= job.norm * (dot(job.norm, vLightPos) - job.planeDist);

		float3 vIntersectPos = MovePointIntoPolyGPU(vLightPos, job.edgePolyStart, job.edgePolyCount);
		float3 vPlanePos = vIntersectPos - job.norm * (dot(job.norm, vIntersectPos) - job.planeDist);
		if (job.clipLight != 0u && g_NumSolidWorlds != 0u) {
			float3 vProbePos = vPlanePos + job.norm * max(g_LMSampleExtrude, 0.05f);
			if (IsPointInWorldSolidGPU(vProbePos))
				continue;
		}
		float3 vSamplePos = vPlanePos + job.norm * g_LMSampleExtrude;
		float3 vSampleColor = float3(0.0f, 0.0f, 0.0f);

		[loop]
		for (uint i = 0; i < job.lightCount; ++i) {
			GpuLight light = g_Lights[g_PolyLightIdx[job.lightStart + i]];
			float3 vAdjSamplePos = vSamplePos;

			if (job.lightPenScale > 0.001f) {
				float3 vPtToLight = light.pos - vSamplePos;
				float magSq = dot(vPtToLight, vPtToLight);
				if (magSq > 1e-10f) {
					float mag = sqrt(magSq);
					if (job.lightPenScale < mag)
						vAdjSamplePos += (vPtToLight / mag) * job.lightPenScale;
				}
			}

			float3 vToLightVis = light.pos - vAdjSamplePos;
			float visDistSqr = dot(vToLightVis, vToLightVis);
			bool bLit = (visDistSqr <= light.maxDistSqr);

			if (bLit && light.bDirectional != 0 && visDistSqr > 1e-10f) {
				float3 dirNorm = -vToLightVis / sqrt(visDistSqr);
				if (dot(light.dir, dirNorm) < light.cosFOV)
					bLit = false;
			}

			if (bLit && job.clipLight != 0 && light.bClip != 0) {
				if (TraceSceneAnyHit(vAdjSamplePos, light.pos))
					bLit = false;
			}

			if (bLit) {
				float3 vSampleDir = light.pos - vLightPos;
				float distSqr = dot(vSampleDir, vSampleDir);
				if (distSqr > 1e-10f) {
					float distLen = sqrt(distSqr);
					float fSampleScale = max(dot(vSampleDir / distLen, job.norm), 0.0f);

					float distPercent = 1.0f;
					if (light.attType == 2u) {
						float denom = light.attA + light.attB * distLen + light.attC * distSqr;
						distPercent = (abs(denom) > 1e-10f) ? (1.0f / denom) : 0.0f;
					} else if (light.attType == 0u) {
						float r = (light.maxDistSqr > 0.0f) ? (distSqr / light.maxDistSqr) : 1.0f;
						float f = max(0.0f, 1.0f - r);
						distPercent = f * f;
					} else {
						distPercent = (light.maxDist > 0.0f) ? max(0.0f, 1.0f - distLen / light.maxDist) : 0.0f;
					}

					if (light.bDirectional != 0) {
						float3 rayDir = vLightPos - light.pos;
						float d = dot(rayDir, light.dir) / distLen;
						if (d > light.cosFOV) {
							float anglePercent = (1.0f - light.cosFOV > 1e-6f) ? ((d - light.cosFOV) / (1.0f - light.cosFOV)) : 1.0f;
							vSampleColor += light.color * (anglePercent * distPercent * fSampleScale);
						}
					} else {
						vSampleColor += light.color * (distPercent * fSampleScale);
					}
				}
			}
		}

		if (g_SuperSample != 0) {
			float4 w = CalcTentWeights(samp.x, samp.y, samp.z);
			sumQ0 += vSampleColor * w.x; wValid0 += w.x;
			sumQ1 += vSampleColor * w.y; wValid1 += w.y;
			sumQ2 += vSampleColor * w.z; wValid2 += w.z;
			sumQ3 += vSampleColor * w.w; wValid3 += w.w;
		} else {
			sumColor += vSampleColor * samp.z;
			sumWeight += samp.z;
		}
	}

	if (g_SuperSample != 0) {
		uint baseIdx = globalCell * 4u;
		g_OutColors[baseIdx + 0u] = float4(sumQ0, wValid0);
		g_OutColors[baseIdx + 1u] = float4(sumQ1, wValid1);
		g_OutColors[baseIdx + 2u] = float4(sumQ2, wValid2);
		g_OutColors[baseIdx + 3u] = float4(sumQ3, wValid3);
	} else {
		g_OutColors[globalCell] = float4(sumColor, sumWeight);
	}
}
)HLSL";

	const char *g_pszLightmapSunHLSL = R"HLSL(
struct BVHNode {
	float3 bMin;
	uint leftOrFirst;
	float3 bMax;
	uint triCount;
};

struct BVHTri {
	float3 v0;
	uint skyFlag;
	float3 e1;
	uint pad1;
	float3 e2;
	uint pad2;
};

struct PolyJob {
	float3 rowStart; uint lmWidth;
	float3 uVec;     uint lmHeight;
	float3 vVec;     uint gridW;
	float3 norm;     uint gridH;
	float planeDist;
	float lightPenScale;
	uint applySun;
	uint clipLight;
	uint lightStart;
	uint lightCount;
	uint edgePolyStart;
	uint edgePolyCount;
	uint cellOffset;
	uint pad0; uint pad1; uint pad2;
};

struct EdgePoly {
	float3 aabbMin;
	uint firstPlane;
	float3 aabbMax;
	uint numPlanes;
};

struct SolidWorld {
	float3 bMin;
	uint rootNode;
	float3 bMax;
	uint bCheckAABB;
};

struct SolidBSPNode {
	float3 normal;
	float dist;
	uint frontChild;
	uint backChild;
	uint2 pad;
};

cbuffer CBPolyParams : register(b0) {
	float3 g_SunDir;
	float g_SunRayLength;

	float3 g_SunColor;
	float g_SunBrightScale;

	float g_LMSampleExtrude;
	uint g_NumFilterSamples;
	uint g_CellStart;
	uint g_CellCount;

	uint g_NumPolyJobs;
	uint g_SuperSample;
	uint g_NumSolidWorlds;
	uint g_Pad2;
};

StructuredBuffer<BVHNode>      g_SceneNodes    : register(t0);
StructuredBuffer<BVHTri>       g_SceneTris     : register(t1);
StructuredBuffer<PolyJob>      g_PolyJobs      : register(t3);
StructuredBuffer<EdgePoly>     g_EdgePolys     : register(t5);
StructuredBuffer<float4>       g_EdgePlanes    : register(t6);
StructuredBuffer<float4>       g_FilterSamples : register(t7);
StructuredBuffer<SolidWorld>   g_SolidWorlds   : register(t8);
StructuredBuffer<SolidBSPNode> g_SolidNodes    : register(t9);

RWStructuredBuffer<float4>     g_OutColors     : register(u0);

bool IsPointInWorldSolidGPU(float3 vPos) {
	[loop]
	for (uint wi = 0; wi < g_NumSolidWorlds; ++wi) {
		SolidWorld sw = g_SolidWorlds[wi];
		if (sw.bCheckAABB != 0u) {
			if (vPos.x < sw.bMin.x || vPos.x > sw.bMax.x ||
				vPos.y < sw.bMin.y || vPos.y > sw.bMax.y ||
				vPos.z < sw.bMin.z || vPos.z > sw.bMax.z)
				continue;
		}
		uint nodeIdx = sw.rootNode;
		[loop]
		for (uint step = 0u; step < 16384u && nodeIdx < 0xFFFFFFFEu; ++step) {
			SolidBSPNode bn = g_SolidNodes[nodeIdx];
			float fDot = dot(bn.normal, vPos) - bn.dist;
			nodeIdx = (fDot >= 0.0f) ? bn.frontChild : bn.backChild;
		}
		if (nodeIdx == 0xFFFFFFFFu)
			return true;
	}
	return false;
}

float3 MakeSafeInvDir(float3 d) {
	return float3(
		(abs(d.x) > 1e-12f) ? (1.0f / d.x) : ((d.x >= 0.0f) ? 1e12f : -1e12f),
		(abs(d.y) > 1e-12f) ? (1.0f / d.y) : ((d.y >= 0.0f) ? 1e12f : -1e12f),
		(abs(d.z) > 1e-12f) ? (1.0f / d.z) : ((d.z >= 0.0f) ? 1e12f : -1e12f));
}

bool RayAABB(float3 orig, float3 invDir, float tMinW, float tMaxW, float3 bMin, float3 bMax, out float outTMin) {
	float3 t0 = (bMin - orig) * invDir;
	float3 t1 = (bMax - orig) * invDir;
	float3 tSmall = min(t0, t1);
	float3 tBig   = max(t0, t1);
	float tmin = max(tMinW, max(tSmall.x, max(tSmall.y, tSmall.z)));
	float tmax = min(tMaxW, min(tBig.x, min(tBig.y, tBig.z)));
	outTMin = tmin;
	return tmax >= tmin;
}

bool TraceSceneClosestSky(float3 vStart, float3 vEnd) {
	float3 seg = vEnd - vStart;
	float lenSq = dot(seg, seg);
	if (lenSq <= 1e-10f) return false;
	float bestT = sqrt(lenSq);
	float3 dir = seg / bestT;
	float3 invDir = MakeSafeInvDir(dir);
	const float tMinW = 0.001f;

	bool hitAny = false;
	uint hitSky = 0;

	uint stack[44];
	int sp = 0;
	stack[sp++] = 0;

		[loop]
		while (sp > 0) {
			uint nodeIdx = stack[--sp];
			BVHNode node = g_SceneNodes[nodeIdx];
			float boxT;
			if (RayAABB(vStart, invDir, tMinW, bestT, node.bMin, node.bMax, boxT)) {
				if (node.triCount > 0) {
					[loop]
					for (uint i = 0; i < node.triCount; ++i) {
						BVHTri tri = g_SceneTris[node.leftOrFirst + i];
						float3 pvec = cross(dir, tri.e2);
						float det = dot(tri.e1, pvec);
						if (abs(det) > 1e-10f) {
							float invDet = 1.0f / det;
							float3 tvec = vStart - tri.v0;
							float u = dot(tvec, pvec) * invDet;
							if (u >= -1e-4f && u <= 1.0001f) {
								float3 qvec = cross(tvec, tri.e1);
								float v = dot(dir, qvec) * invDet;
								if (v >= -1e-4f && (u + v) <= 1.0001f) {
									float t = dot(tri.e2, qvec) * invDet;
									if (t >= tMinW && (!hitAny || t < bestT - 1e-4f || (t <= bestT + 1e-4f && tri.skyFlag == 0u))) {
										if (!hitAny || t < bestT) bestT = t;
										hitSky = tri.skyFlag;
										hitAny = true;
									}
								}
							}
						}
					}
				} else {
					uint lIdx = node.leftOrFirst;
					uint rIdx = lIdx + 1;
					BVHNode ln = g_SceneNodes[lIdx];
					BVHNode rn = g_SceneNodes[rIdx];
					float tL, tR;
					bool hL = RayAABB(vStart, invDir, tMinW, bestT, ln.bMin, ln.bMax, tL);
					bool hR = RayAABB(vStart, invDir, tMinW, bestT, rn.bMin, rn.bMax, tR);
					if (hL && hR) {
						if (sp + 2 <= 44) {
							if (tL < tR) { stack[sp++] = rIdx; stack[sp++] = lIdx; }
							else         { stack[sp++] = lIdx; stack[sp++] = rIdx; }
						}
					} else if (hL && sp < 44) {
						stack[sp++] = lIdx;
					} else if (hR && sp < 44) {
						stack[sp++] = rIdx;
					}
				}
			}
		}

	return hitAny && (hitSky != 0);
}

float3 MovePointIntoPolyGPU(float3 vPos, uint edgePolyStart, uint edgePolyCount) {
	if (edgePolyCount == 0) return vPos;
	bool bFoundOrigInside = false;
	bool bHasInside = false;
	float fClosestInsideDistSqr = 1.0e12f;
	float3 vClosestInside = vPos;

	bool bHasFallback = false;
	float fClosestFallbackDistSqr = 1.0e12f;
	float3 vClosestFallback = vPos;

	[loop]
	for (uint p = 0; p < edgePolyCount && !bFoundOrigInside; ++p) {
		EdgePoly ep = g_EdgePolys[edgePolyStart + p];
		float3 dBox = max(float3(0.0f, 0.0f, 0.0f), max(ep.aabbMin - vPos, vPos - ep.aabbMax));
		if (p == 0 || !bHasInside || dot(dBox, dBox) <= fClosestInsideDistSqr) {
			float3 vResult = vPos;
			bool bStartOutside = false;
			bool bResultInside = false;
			float3 vViolNormSum = float3(0.0f, 0.0f, 0.0f);

			[loop]
			for (uint iter = 0; iter < 8u; ++iter) {
				float fInset = (iter < 2u) ? 0.1f : 0.005f;
				bool bIterOutside = false;

				[loop]
				for (uint e = 0; e < ep.numPlanes; ++e) {
					float4 pl = g_EdgePlanes[ep.firstPlane + e];
					float fEdgeDist = dot(pl.xyz, vResult) - pl.w;
					if (fEdgeDist > -0.0001f) {
						if (iter == 0u) bStartOutside = true;
						bIterOutside = true;
						vViolNormSum += pl.xyz;
						vResult -= pl.xyz * (fEdgeDist + fInset);
					}
				}

				if (!bIterOutside) {
					if (!bStartOutside) {
						vClosestInside = vPos;
						bFoundOrigInside = true;
						bHasInside = true;
					} else {
						bResultInside = true;
					}
					break;
				}

				if (iter == 7u) {
					float normMagSq = dot(vViolNormSum, vViolNormSum);
					if (normMagSq > 1e-8f) {
						float3 vBisectIn = -vViolNormSum / sqrt(normMagSq);
						float fStep = 0.0f;
						bool bNeedStep = false;
						[loop]
						for (uint eBisect = 0; eBisect < ep.numPlanes; ++eBisect) {
							float4 pl = g_EdgePlanes[ep.firstPlane + eBisect];
							float fEdgeDist = dot(pl.xyz, vResult) - pl.w;
							if (fEdgeDist > -0.0001f) {
								float fInRate = -dot(pl.xyz, vBisectIn);
								if (fInRate > 0.02f) {
									float t = (fEdgeDist + 0.02f) / fInRate;
									if (!bNeedStep || t > fStep) {
										fStep = t;
										bNeedStep = true;
									}
								}
							}
						}
						if (bNeedStep && fStep > 0.0f) {
							vResult += vBisectIn * min(fStep, 32.0f);
							[loop]
							for (uint cIter = 0; cIter < 2u; ++cIter) {
								bool bCleanupOut = false;
								[loop]
								for (uint eClean = 0; eClean < ep.numPlanes; ++eClean) {
									float4 pl = g_EdgePlanes[ep.firstPlane + eClean];
									float fEdgeDist = dot(pl.xyz, vResult) - pl.w;
									if (fEdgeDist > -0.0001f) {
										bCleanupOut = true;
										vResult -= pl.xyz * (fEdgeDist + 0.005f);
									}
								}
								if (!bCleanupOut) break;
							}
						}
					}

					bResultInside = true;
					[loop]
					for (uint eVerify = 0; eVerify < ep.numPlanes; ++eVerify) {
						float4 pl = g_EdgePlanes[ep.firstPlane + eVerify];
						if (dot(pl.xyz, vResult) - pl.w > 0.0001f) {
							bResultInside = false;
							break;
						}
					}
				}
			}

			if (!bFoundOrigInside) {
				float3 d = vResult - vPos;
				float dSqr = dot(d, d);
				if (bResultInside) {
					if (!bHasInside || dSqr < fClosestInsideDistSqr) {
						bHasInside = true;
						fClosestInsideDistSqr = dSqr;
						vClosestInside = vResult;
					}
				} else if (!bHasInside) {
					if (!bHasFallback || dSqr < fClosestFallbackDistSqr) {
						bHasFallback = true;
						fClosestFallbackDistSqr = dSqr;
						vClosestFallback = vResult;
					}
				}
			}
		}
	}
	return bHasInside ? vClosestInside : (bHasFallback ? vClosestFallback : vPos);
}

float4 CalcTentWeights(float sx, float sy, float sz) {
	return float4(
		max(0.0f, 1.0f - max(abs(sx),        abs(sy))),
		max(0.0f, 1.0f - max(abs(sx - 1.0f), abs(sy))),
		max(0.0f, 1.0f - max(abs(sx),        abs(sy - 1.0f))),
		max(0.0f, 1.0f - max(abs(sx - 1.0f), abs(sy - 1.0f)))
	) * sz;
}

[numthreads(64, 1, 1)]
void CSLightmapSun(uint3 DTid : SV_DispatchThreadID) {
	if (DTid.x >= g_CellCount) return;

	uint globalCell = g_CellStart + DTid.x;

	uint lo = 0;
	uint hi = g_NumPolyJobs - 1;
	[loop]
	while (lo < hi) {
		uint mid = (lo + hi + 1) >> 1;
		if (g_PolyJobs[mid].cellOffset <= globalCell) lo = mid;
		else hi = mid - 1;
	}

	PolyJob job = g_PolyJobs[lo];
	if (job.applySun == 0)
		return;

	uint localCell = globalCell - job.cellOffset;
	uint cy = localCell / job.gridW;
	uint cx = localCell - cy * job.gridW;
	float3 basePos = job.rowStart + job.uVec * (float)cx + job.vVec * (float)cy;

	float sunDot = max(0.0f, -dot(g_SunDir, job.norm) * g_SunBrightScale);
	float3 sunContrib = g_SunColor * sunDot;

	float3 sumColor = float3(0.0f, 0.0f, 0.0f);
	float sumWeight = 0.0f;
	float3 sumQ0 = float3(0.0f, 0.0f, 0.0f);
	float3 sumQ1 = float3(0.0f, 0.0f, 0.0f);
	float3 sumQ2 = float3(0.0f, 0.0f, 0.0f);
	float3 sumQ3 = float3(0.0f, 0.0f, 0.0f);
	float wValid0 = 0.0f;
	float wValid1 = 0.0f;
	float wValid2 = 0.0f;
	float wValid3 = 0.0f;

	[loop]
	for (uint s = 0; s < g_NumFilterSamples; ++s) {
		float4 samp = g_FilterSamples[s];
		float3 vLightPos = basePos + job.uVec * samp.x + job.vVec * samp.y;
		vLightPos -= job.norm * (dot(job.norm, vLightPos) - job.planeDist);

		float3 vIntersectPos = MovePointIntoPolyGPU(vLightPos, job.edgePolyStart, job.edgePolyCount);
		float3 vPlanePos = vIntersectPos - job.norm * (dot(job.norm, vIntersectPos) - job.planeDist);
		if (job.clipLight != 0u && g_NumSolidWorlds != 0u) {
			float3 vProbePos = vPlanePos + job.norm * max(g_LMSampleExtrude, 0.05f);
			if (IsPointInWorldSolidGPU(vProbePos))
				continue;
		}
		float3 vSamplePos = vPlanePos + job.norm * g_LMSampleExtrude;

		float3 sunStart = vSamplePos - g_SunDir * job.lightPenScale;
		float3 sunEnd = sunStart - g_SunDir * g_SunRayLength;
		bool bSunLit = TraceSceneClosestSky(sunStart, sunEnd);
		if (g_SuperSample != 0) {
			float4 w = CalcTentWeights(samp.x, samp.y, samp.z);
			wValid0 += w.x;
			wValid1 += w.y;
			wValid2 += w.z;
			wValid3 += w.w;
			if (bSunLit) {
				sumQ0 += sunContrib * w.x;
				sumQ1 += sunContrib * w.y;
				sumQ2 += sunContrib * w.z;
				sumQ3 += sunContrib * w.w;
			}
		} else {
			if (bSunLit) {
				sumColor += sunContrib * samp.z;
			}
			sumWeight += samp.z;
		}
	}

	if (g_SuperSample != 0) {
		uint baseIdx = globalCell * 4u;
		g_OutColors[baseIdx + 0u] = float4(g_OutColors[baseIdx + 0u].xyz + sumQ0, wValid0);
		g_OutColors[baseIdx + 1u] = float4(g_OutColors[baseIdx + 1u].xyz + sumQ1, wValid1);
		g_OutColors[baseIdx + 2u] = float4(g_OutColors[baseIdx + 2u].xyz + sumQ2, wValid2);
		g_OutColors[baseIdx + 3u] = float4(g_OutColors[baseIdx + 3u].xyz + sumQ3, wValid3);
	} else {
		g_OutColors[globalCell] = float4(g_OutColors[globalCell].xyz + sumColor, sumWeight);
	}
}
)HLSL";
}

//------------------------------------------------------------------
// CAmbientPolyBVH
//------------------------------------------------------------------

void CAmbientPolyBVH::Clear()
{
	std::vector<SGpuBVHNode>().swap(m_Nodes);
	std::vector<SGpuAmbientPoly>().swap(m_Polys);
	std::vector<SGpuVec4>().swap(m_Verts);
}

void CAmbientPolyBVH::Build(std::vector<SGpuAmbientPoly> &polys, std::vector<SGpuVec4> &verts)
{
	Clear();
	m_Polys.swap(polys);
	m_Verts.swap(verts);
	BuildBinnedSAHBVH(m_Polys, m_Nodes);
}

void CAmbientPolyBVH::CalcVolumetricAmbient(
	float px, float py, float pz,
	float ambientVolume,
	float &outTotalArea,
	float &outAmbR, float &outAmbG, float &outAmbB) const
{
	outTotalArea = 0.0f;
	outAmbR = outAmbG = outAmbB = 0.0f;
	if (m_Nodes.empty())
		return;

	const float ambVolSq = ambientVolume * ambientVolume;
	uint32_t stack[64];
	int sp = 0;
	stack[sp++] = 0;

	while (sp > 0)
	{
		const uint32_t nodeIdx = stack[--sp];
		const SGpuBVHNode &node = m_Nodes[nodeIdx];
		if (DistPointToAABBSqr(px, py, pz,
			node.minX, node.minY, node.minZ,
			node.maxX, node.maxY, node.maxZ) > ambVolSq)
		{
			continue;
		}

		if (node.triCount > 0)
		{
			for (uint32_t i = 0; i < node.triCount; ++i)
			{
				const SGpuAmbientPoly &ap = m_Polys[node.leftOrFirst + i];
				const float dx = px - ap.cx;
				const float dy = py - ap.cy;
				const float dz = pz - ap.cz;
				const float polyDist = sqrtf(dx * dx + dy * dy + dz * dz) - ap.radius;
				const float planeDist = ap.nx * px + ap.ny * py + ap.nz * pz - ap.dist;
				if (polyDist > ambientVolume || planeDist < 0.01f || ap.numVerts == 0)
					continue;

				const SGpuVec4 &v0 = m_Verts[ap.firstVert];
				float d0x = px - v0.x, d0y = py - v0.y, d0z = pz - v0.z;
				float fMin = sqrtf(d0x * d0x + d0y * d0y + d0z * d0z);
				float fMax = fMin;
				for (uint32_t k = 1; k < ap.numVerts; ++k)
				{
					const SGpuVec4 &vk = m_Verts[ap.firstVert + k];
					float kx = px - vk.x, ky = py - vk.y, kz = pz - vk.z;
					float d = sqrtf(kx * kx + ky * ky + kz * kz);
					if (d < fMin) fMin = d;
					if (d > fMax) fMax = d;
				}

				const float fAve = 0.5f * (fMin + fMax);
				if (fAve > 0.0f)
				{
					const float fPolyArea = ap.area / fAve;
					outTotalArea += fPolyArea;
					outAmbR += ap.ambR * fPolyArea;
					outAmbG += ap.ambG * fPolyArea;
					outAmbB += ap.ambB * fPolyArea;
				}
			}
		}
		else
		{
			if (sp + 2 <= 64)
			{
				stack[sp++] = node.leftOrFirst + 1;
				stack[sp++] = node.leftOrFirst;
			}
		}
	}
}

//------------------------------------------------------------------
// CGPULightBaker::Impl
//------------------------------------------------------------------

struct CGPULightBaker::Impl
{
	HMODULE hD3D11 = NULL;
	HMODULE hDXGI = NULL;
	HMODULE hD3DCompiler = NULL;

	ID3D11Device *pDevice = NULL;
	ID3D11DeviceContext *pCtx = NULL;
	ID3D11ComputeShader *pCSGridAmb = NULL;
	ID3D11ComputeShader *pCSGridResolve = NULL;
	ID3D11ComputeShader *pCSGridLights = NULL;
	ID3D11ComputeShader *pCSLMLights = NULL;
	ID3D11ComputeShader *pCSLMSun = NULL;

	ID3D11Buffer *pCBGrid = NULL;
	ID3D11Buffer *pCBPoly = NULL;

	// Static scene buffers
	ID3D11Buffer *pSceneNodesBuf = NULL; ID3D11ShaderResourceView *pSceneNodesSRV = NULL;
	ID3D11Buffer *pSceneTrisBuf  = NULL; ID3D11ShaderResourceView *pSceneTrisSRV  = NULL;
	ID3D11Buffer *pAmbNodesBuf   = NULL; ID3D11ShaderResourceView *pAmbNodesSRV   = NULL;
	ID3D11Buffer *pAmbPolysBuf   = NULL; ID3D11ShaderResourceView *pAmbPolysSRV   = NULL;
	ID3D11Buffer *pAmbVertsBuf   = NULL; ID3D11ShaderResourceView *pAmbVertsSRV   = NULL;
	ID3D11Buffer *pClosNodesBuf   = NULL; ID3D11ShaderResourceView *pClosNodesSRV   = NULL;
	ID3D11Buffer *pClosPolysBuf   = NULL; ID3D11ShaderResourceView *pClosPolysSRV   = NULL;
	ID3D11Buffer *pClosVertsBuf   = NULL; ID3D11ShaderResourceView *pClosVertsSRV   = NULL;
	ID3D11Buffer *pSolidWorldsBuf = NULL; ID3D11ShaderResourceView *pSolidWorldsSRV = NULL;
	ID3D11Buffer *pSolidNodesBuf  = NULL; ID3D11ShaderResourceView *pSolidNodesSRV  = NULL;

	// Reusable dynamic buffers
	ID3D11Buffer *pLightsBuf     = NULL; ID3D11ShaderResourceView *pLightsSRV     = NULL; size_t lightsCap = 0;
	ID3D11Buffer *pBrickBuf      = NULL; ID3D11ShaderResourceView *pBrickSRV      = NULL; size_t brickCap = 0;
	ID3D11Buffer *pBrickLightBuf = NULL; ID3D11ShaderResourceView *pBrickLightSRV = NULL; size_t brickLightCap = 0;
	ID3D11Buffer *pGridSamplesBuf= NULL; ID3D11ShaderResourceView *pGridSamplesSRV= NULL; size_t gridSamplesCap = 0;
	ID3D11Buffer *pJobsBuf       = NULL; ID3D11ShaderResourceView *pJobsSRV       = NULL; size_t jobsCap = 0;
	ID3D11Buffer *pPolyLightBuf  = NULL; ID3D11ShaderResourceView *pPolyLightSRV  = NULL; size_t polyLightCap = 0;
	ID3D11Buffer *pEdgePolyBuf   = NULL; ID3D11ShaderResourceView *pEdgePolySRV   = NULL; size_t edgePolyCap = 0;
	ID3D11Buffer *pEdgePlaneBuf  = NULL; ID3D11ShaderResourceView *pEdgePlaneSRV  = NULL; size_t edgePlaneCap = 0;
	ID3D11Buffer *pFilterBuf     = NULL; ID3D11ShaderResourceView *pFilterSRV     = NULL; size_t filterCap = 0;

	ID3D11Buffer *pOutUAVBuf     = NULL; ID3D11UnorderedAccessView *pOutUAV       = NULL;
	ID3D11Buffer *pOutStageBuf   = NULL; size_t outCap = 0;

	bool hasClosestTree = false;
	bool hasSolidBSP = false;
	uint32_t numSolidWorlds = 0;
	float closestMin[3] = { 0, 0, 0 };
	float closestMax[3] = { 0, 0, 0 };
	uint32_t currentLightsCount = 0;
	std::string lastError;

	bool RecordFail(const char *stage, HRESULT hr, size_t n1 = 0, size_t n2 = 0)
	{
		HRESULT devReason = (pDevice) ? pDevice->GetDeviceRemovedReason() : S_OK;
		char buf[256];
		_snprintf_s(buf, sizeof(buf), _TRUNCATE,
			"%s hr=0x%08X devRemoved=0x%08X (%u, %u)",
			stage, (unsigned)hr, (unsigned)devReason, (unsigned)n1, (unsigned)n2);
		lastError = buf;
		return false;
	}

	bool CreateStructuredSRV(
		const void *pData, size_t count, size_t elemSize, bool bDynamic,
		ID3D11Buffer **ppBuf, ID3D11ShaderResourceView **ppSRV)
	{
		size_t safeCount = (count > 0) ? count : 1;
		std::vector<uint8_t> dummyZero;
		const void *pSrc = pData;
		if (count == 0 || !pData)
		{
			dummyZero.assign(safeCount * elemSize, 0);
			pSrc = dummyZero.data();
		}

		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = (UINT)(safeCount * elemSize);
		bd.Usage = bDynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_IMMUTABLE;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.CPUAccessFlags = bDynamic ? D3D11_CPU_ACCESS_WRITE : 0;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.StructureByteStride = (UINT)elemSize;

		D3D11_SUBRESOURCE_DATA initData = {};
		initData.pSysMem = pSrc;

		if (FAILED(pDevice->CreateBuffer(&bd, &initData, ppBuf)))
			return false;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.FirstElement = 0;
		srvd.Buffer.NumElements = (UINT)safeCount;
		return SUCCEEDED(pDevice->CreateShaderResourceView(*ppBuf, &srvd, ppSRV));
	}

	template <typename T>
	bool UploadDynamicArray(
		const char *tag,
		const std::vector<T> &vec,
		ID3D11Buffer **ppBuf, ID3D11ShaderResourceView **ppSRV, size_t *pCap)
	{
		size_t needed = (vec.empty()) ? 1 : vec.size();
		if (!*ppBuf || needed > *pCap)
		{
			SafeRelease(*ppSRV);
			SafeRelease(*ppBuf);
			*pCap = needed + needed / 2;

			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = (UINT)(*pCap * sizeof(T));
			bd.Usage = D3D11_USAGE_DYNAMIC;
			bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			bd.StructureByteStride = (UINT)sizeof(T);

			HRESULT hr = pDevice->CreateBuffer(&bd, NULL, ppBuf);
			if (FAILED(hr))
				return RecordFail(tag, hr, *pCap, sizeof(T));

			D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
			srvd.Format = DXGI_FORMAT_UNKNOWN;
			srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srvd.Buffer.FirstElement = 0;
			srvd.Buffer.NumElements = (UINT)*pCap;
			hr = pDevice->CreateShaderResourceView(*ppBuf, &srvd, ppSRV);
			if (FAILED(hr))
				return RecordFail(tag, hr, *pCap, sizeof(T));
		}

		D3D11_MAPPED_SUBRESOURCE mapped = {};
		HRESULT hr = pCtx->Map(*ppBuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		if (FAILED(hr))
			return RecordFail(tag, hr, vec.size(), sizeof(T));

		if (vec.empty())
			memset(mapped.pData, 0, sizeof(T));
		else
			memcpy(mapped.pData, vec.data(), vec.size() * sizeof(T));

		pCtx->Unmap(*ppBuf, 0);
		return true;
	}

	bool EnsureOutputBuffers(size_t elemCount)
	{
		if (elemCount == 0) elemCount = 1;
		if (pOutUAVBuf && pOutStageBuf && elemCount <= outCap)
			return true;

		SafeRelease(pOutUAV);
		SafeRelease(pOutUAVBuf);
		SafeRelease(pOutStageBuf);
		outCap = elemCount;

		D3D11_BUFFER_DESC uavDesc = {};
		uavDesc.ByteWidth = (UINT)(outCap * sizeof(SGpuVec4));
		uavDesc.Usage = D3D11_USAGE_DEFAULT;
		uavDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		uavDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		uavDesc.StructureByteStride = sizeof(SGpuVec4);
		HRESULT hr = pDevice->CreateBuffer(&uavDesc, NULL, &pOutUAVBuf);
		if (FAILED(hr))
			return RecordFail("EnsureOutputUAV", hr, outCap, sizeof(SGpuVec4));

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavView = {};
		uavView.Format = DXGI_FORMAT_UNKNOWN;
		uavView.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavView.Buffer.NumElements = (UINT)outCap;
		hr = pDevice->CreateUnorderedAccessView(pOutUAVBuf, &uavView, &pOutUAV);
		if (FAILED(hr))
			return RecordFail("EnsureOutputUAVView", hr, outCap, sizeof(SGpuVec4));

		D3D11_BUFFER_DESC stageDesc = {};
		stageDesc.ByteWidth = (UINT)(outCap * sizeof(SGpuVec4));
		stageDesc.Usage = D3D11_USAGE_STAGING;
		stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		hr = pDevice->CreateBuffer(&stageDesc, NULL, &pOutStageBuf);
		if (FAILED(hr))
			return RecordFail("EnsureOutputStage", hr, outCap, sizeof(SGpuVec4));

		return true;
	}
};

CGPULightBaker::CGPULightBaker()
	: m_pImpl(NULL), m_bReady(false)
{
}

CGPULightBaker::~CGPULightBaker()
{
	Shutdown();
}

void CGPULightBaker::Shutdown()
{
	m_bReady = false;
	if (!m_pImpl)
		return;

	SafeRelease(m_pImpl->pOutUAV);
	SafeRelease(m_pImpl->pOutUAVBuf);
	SafeRelease(m_pImpl->pOutStageBuf);

	SafeRelease(m_pImpl->pFilterSRV);     SafeRelease(m_pImpl->pFilterBuf);
	SafeRelease(m_pImpl->pEdgePlaneSRV);  SafeRelease(m_pImpl->pEdgePlaneBuf);
	SafeRelease(m_pImpl->pEdgePolySRV);   SafeRelease(m_pImpl->pEdgePolyBuf);
	SafeRelease(m_pImpl->pPolyLightSRV);  SafeRelease(m_pImpl->pPolyLightBuf);
	SafeRelease(m_pImpl->pJobsSRV);       SafeRelease(m_pImpl->pJobsBuf);
	SafeRelease(m_pImpl->pGridSamplesSRV);SafeRelease(m_pImpl->pGridSamplesBuf);
	SafeRelease(m_pImpl->pBrickLightSRV); SafeRelease(m_pImpl->pBrickLightBuf);
	SafeRelease(m_pImpl->pBrickSRV);      SafeRelease(m_pImpl->pBrickBuf);
	SafeRelease(m_pImpl->pLightsSRV);     SafeRelease(m_pImpl->pLightsBuf);

	SafeRelease(m_pImpl->pSolidNodesSRV);  SafeRelease(m_pImpl->pSolidNodesBuf);
	SafeRelease(m_pImpl->pSolidWorldsSRV); SafeRelease(m_pImpl->pSolidWorldsBuf);
	SafeRelease(m_pImpl->pClosVertsSRV);   SafeRelease(m_pImpl->pClosVertsBuf);
	SafeRelease(m_pImpl->pClosPolysSRV);  SafeRelease(m_pImpl->pClosPolysBuf);
	SafeRelease(m_pImpl->pClosNodesSRV);  SafeRelease(m_pImpl->pClosNodesBuf);
	SafeRelease(m_pImpl->pAmbVertsSRV);   SafeRelease(m_pImpl->pAmbVertsBuf);
	SafeRelease(m_pImpl->pAmbPolysSRV);   SafeRelease(m_pImpl->pAmbPolysBuf);
	SafeRelease(m_pImpl->pAmbNodesSRV);   SafeRelease(m_pImpl->pAmbNodesBuf);
	SafeRelease(m_pImpl->pSceneTrisSRV);  SafeRelease(m_pImpl->pSceneTrisBuf);
	SafeRelease(m_pImpl->pSceneNodesSRV); SafeRelease(m_pImpl->pSceneNodesBuf);

	SafeRelease(m_pImpl->pCBPoly);
	SafeRelease(m_pImpl->pCBGrid);
	SafeRelease(m_pImpl->pCSLMSun);
	SafeRelease(m_pImpl->pCSLMLights);
	SafeRelease(m_pImpl->pCSGridLights);
	SafeRelease(m_pImpl->pCSGridResolve);
	SafeRelease(m_pImpl->pCSGridAmb);
	SafeRelease(m_pImpl->pCtx);
	SafeRelease(m_pImpl->pDevice);

	if (m_pImpl->hD3DCompiler) FreeLibrary(m_pImpl->hD3DCompiler);
	if (m_pImpl->hD3D11)       FreeLibrary(m_pImpl->hD3D11);
	if (m_pImpl->hDXGI)        FreeLibrary(m_pImpl->hDXGI);

	delete m_pImpl;
	m_pImpl = NULL;
}

bool CGPULightBaker::Init(
	std::vector<SGpuBVHTri> &sceneTris,
	const CAmbientPolyBVH &ambientBVH,
	const float closestMin[3],
	const float closestMax[3],
	const std::vector<SGpuClosestTreeNode> &closestNodes,
	const std::vector<SGpuClosestPoly> &closestPolys,
	const std::vector<SGpuVec4> &closestVerts,
	std::string &outStatusMsg)
{
	Shutdown();
	m_sAdapterDesc.clear();
	outStatusMsg.clear();

	if (sceneTris.empty())
	{
		outStatusMsg = "GPU LightBaker skipped: empty occlusion scene";
		return false;
	}

	Impl *pImpl = new Impl();
	m_pImpl = pImpl;

	pImpl->hDXGI = LoadLibraryA("dxgi.dll");
	pImpl->hD3D11 = LoadLibraryA("d3d11.dll");
	pImpl->hD3DCompiler = LoadLibraryA("d3dcompiler_47.dll");
	if (!pImpl->hD3DCompiler)
		pImpl->hD3DCompiler = LoadLibraryA("d3dcompiler_43.dll");

	if (!pImpl->hDXGI || !pImpl->hD3D11 || !pImpl->hD3DCompiler)
	{
		outStatusMsg = "GPU LightBaker unavailable (missing D3D11/D3DCompiler DLL); falling back to CPU";
		Shutdown();
		return false;
	}

	typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void**);
	PFN_CreateDXGIFactory1 fnCreateDXGIFactory1 =
		(PFN_CreateDXGIFactory1)GetProcAddress(pImpl->hDXGI, "CreateDXGIFactory1");
	PFN_D3D11_CREATE_DEVICE fnD3D11CreateDevice =
		(PFN_D3D11_CREATE_DEVICE)GetProcAddress(pImpl->hD3D11, "D3D11CreateDevice");
	pD3DCompile fnD3DCompile =
		(pD3DCompile)GetProcAddress(pImpl->hD3DCompiler, "D3DCompile");

	if (!fnCreateDXGIFactory1 || !fnD3D11CreateDevice || !fnD3DCompile)
	{
		outStatusMsg = "GPU LightBaker unavailable (entry points missing); falling back to CPU";
		Shutdown();
		return false;
	}

	IDXGIFactory1 *pFactory = NULL;
	IDXGIAdapter1 *pBestAdapter = NULL;
	SIZE_T bestVRAM = 0;
	char bestName[256] = "Hardware GPU";

	if (SUCCEEDED(fnCreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&pFactory)))
	{
		IDXGIAdapter1 *pCand = NULL;
		for (UINT idx = 0; pFactory->EnumAdapters1(idx, &pCand) != DXGI_ERROR_NOT_FOUND; ++idx)
		{
			DXGI_ADAPTER_DESC1 desc = {};
			if (SUCCEEDED(pCand->GetDesc1(&desc)))
			{
				const bool isSW = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
				if (!isSW && (!pBestAdapter || desc.DedicatedVideoMemory > bestVRAM))
				{
					SafeRelease(pBestAdapter);
					pBestAdapter = pCand;
					pBestAdapter->AddRef();
					bestVRAM = desc.DedicatedVideoMemory;
					WideCharToMultiByte(CP_ACP, 0, desc.Description, -1, bestName, sizeof(bestName), NULL, NULL);
				}
			}
			SafeRelease(pCand);
		}
		SafeRelease(pFactory);
	}

	const D3D_FEATURE_LEVEL reqLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	D3D_FEATURE_LEVEL gotLevel = D3D_FEATURE_LEVEL_11_0;
	HRESULT hr = fnD3D11CreateDevice(
		pBestAdapter,
		pBestAdapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
		NULL,
		0,
		reqLevels,
		2,
		D3D11_SDK_VERSION,
		&pImpl->pDevice,
		&gotLevel,
		&pImpl->pCtx);
	SafeRelease(pBestAdapter);

	if (FAILED(hr) || !pImpl->pDevice || !pImpl->pCtx)
	{
		outStatusMsg = "GPU LightBaker failed to create D3D11 Feature Level 11.0 device; falling back to CPU";
		Shutdown();
		return false;
	}

	auto CompileCS = [&](const char *src, const char *name, const char *entry, UINT flags, ID3D11ComputeShader **ppOutCS) -> bool
	{
		ID3DBlob *pBlob = NULL;
		ID3DBlob *pErr = NULL;
		HRESULT chr = fnD3DCompile(src, strlen(src), name, NULL, NULL, entry, "cs_5_0",
			flags, 0, &pBlob, &pErr);
		if (FAILED(chr) || !pBlob)
		{
			outStatusMsg = std::string("GPU shader ") + entry + " compile failed: " +
				(pErr ? (const char*)pErr->GetBufferPointer() : "unknown");
			SafeRelease(pErr);
			SafeRelease(pBlob);
			return false;
		}
		SafeRelease(pErr);
		HRESULT cr = pImpl->pDevice->CreateComputeShader(pBlob->GetBufferPointer(), pBlob->GetBufferSize(), NULL, ppOutCS);
		SafeRelease(pBlob);
		if (FAILED(cr))
		{
			outStatusMsg = std::string("GPU shader ") + entry + " creation failed";
			return false;
		}
		return true;
	};

	if (!CompileCS(g_pszGridAmbientHLSL, "GridAmbCS", "CSGridAmbient", D3DCOMPILE_OPTIMIZATION_LEVEL1, &pImpl->pCSGridAmb) ||
		!CompileCS(g_pszGridAmbientHLSL, "GridAmbCS", "CSResolveGridSamples", D3DCOMPILE_OPTIMIZATION_LEVEL1, &pImpl->pCSGridResolve) ||
		!CompileCS(g_pszGridLightsHLSL, "GridLightsCS", "CSGridLights", D3DCOMPILE_OPTIMIZATION_LEVEL1, &pImpl->pCSGridLights) ||
		!CompileCS(g_pszLightmapLightsHLSL, "LMLightsCS", "CSLightmapLights", D3DCOMPILE_SKIP_OPTIMIZATION, &pImpl->pCSLMLights) ||
		!CompileCS(g_pszLightmapSunHLSL, "LMSunCS", "CSLightmapSun", D3DCOMPILE_SKIP_OPTIMIZATION, &pImpl->pCSLMSun))
	{
		Shutdown();
		return false;
	}

	D3D11_BUFFER_DESC cbDesc = {};
	cbDesc.Usage = D3D11_USAGE_DYNAMIC;
	cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	cbDesc.ByteWidth = sizeof(CBGridParams);
	if (FAILED(pImpl->pDevice->CreateBuffer(&cbDesc, NULL, &pImpl->pCBGrid)))
	{
		Shutdown();
		return false;
	}
	cbDesc.ByteWidth = sizeof(CBPolyParams);
	if (FAILED(pImpl->pDevice->CreateBuffer(&cbDesc, NULL, &pImpl->pCBPoly)))
	{
		Shutdown();
		return false;
	}

	std::vector<SGpuBVHNode> sceneNodes;
	BuildBinnedSAHBVH(sceneTris, sceneNodes);

	if (!pImpl->CreateStructuredSRV(sceneNodes.data(), sceneNodes.size(), sizeof(SGpuBVHNode), false, &pImpl->pSceneNodesBuf, &pImpl->pSceneNodesSRV) ||
		!pImpl->CreateStructuredSRV(sceneTris.data(), sceneTris.size(), sizeof(SGpuBVHTri), false, &pImpl->pSceneTrisBuf, &pImpl->pSceneTrisSRV) ||
		!pImpl->CreateStructuredSRV(ambientBVH.GetNodes().data(), ambientBVH.GetNodes().size(), sizeof(SGpuBVHNode), false, &pImpl->pAmbNodesBuf, &pImpl->pAmbNodesSRV) ||
		!pImpl->CreateStructuredSRV(ambientBVH.GetPolys().data(), ambientBVH.GetPolys().size(), sizeof(SGpuAmbientPoly), false, &pImpl->pAmbPolysBuf, &pImpl->pAmbPolysSRV) ||
		!pImpl->CreateStructuredSRV(ambientBVH.GetVerts().data(), ambientBVH.GetVerts().size(), sizeof(SGpuVec4), false, &pImpl->pAmbVertsBuf, &pImpl->pAmbVertsSRV) ||
		!pImpl->CreateStructuredSRV(closestNodes.data(), closestNodes.size(), sizeof(SGpuClosestTreeNode), false, &pImpl->pClosNodesBuf, &pImpl->pClosNodesSRV) ||
		!pImpl->CreateStructuredSRV(closestPolys.data(), closestPolys.size(), sizeof(SGpuClosestPoly), false, &pImpl->pClosPolysBuf, &pImpl->pClosPolysSRV) ||
		!pImpl->CreateStructuredSRV(closestVerts.data(), closestVerts.size(), sizeof(SGpuVec4), false, &pImpl->pClosVertsBuf, &pImpl->pClosVertsSRV) ||
		!pImpl->CreateStructuredSRV(NULL, 0, sizeof(SGpuSolidWorld), false, &pImpl->pSolidWorldsBuf, &pImpl->pSolidWorldsSRV) ||
		!pImpl->CreateStructuredSRV(NULL, 0, sizeof(SGpuSolidBSPNode), false, &pImpl->pSolidNodesBuf, &pImpl->pSolidNodesSRV))
	{
		outStatusMsg = "GPU LightBaker failed to upload scene BVH buffers; falling back to CPU";
		Shutdown();
		return false;
	}

	pImpl->hasClosestTree = !closestNodes.empty();
	memcpy(pImpl->closestMin, closestMin, sizeof(float) * 3);
	memcpy(pImpl->closestMax, closestMax, sizeof(float) * 3);

	char msgBuf[512];
	const uint32_t vramMB = (uint32_t)(bestVRAM / (1024ull * 1024ull));
	_snprintf_s(msgBuf, sizeof(msgBuf), _TRUNCATE,
		"GPU LightBaker enabled: %s (%u MB VRAM, cs_5_0, %u BVH tris, %u BVH nodes)",
		bestName, vramMB, (uint32_t)sceneTris.size(), (uint32_t)sceneNodes.size());
	m_sAdapterDesc = bestName;
	outStatusMsg = msgBuf;
	m_bReady = true;
	return true;
}

bool CGPULightBaker::UpdateLights(const std::vector<SGpuLight> &lights)
{
	if (!m_bReady || !m_pImpl)
	{
		m_sLastError = "UpdateLights: baker not ready";
		return false;
	}
	m_pImpl->currentLightsCount = (uint32_t)lights.size();
	if (!m_pImpl->UploadDynamicArray("UploadLights", lights, &m_pImpl->pLightsBuf, &m_pImpl->pLightsSRV, &m_pImpl->lightsCap))
	{
		m_sLastError = m_pImpl->lastError;
		return false;
	}
	return true;
}

bool CGPULightBaker::UploadSolidBSP(
	const std::vector<SGpuSolidWorld> &solidWorlds,
	const std::vector<SGpuSolidBSPNode> &solidNodes)
{
	if (!m_bReady || !m_pImpl)
	{
		m_sLastError = "UploadSolidBSP: baker not ready";
		return false;
	}
	if ((uint64_t)solidWorlds.size() * sizeof(SGpuSolidWorld) > (uint64_t)UINT32_MAX ||
		(uint64_t)solidNodes.size() * sizeof(SGpuSolidBSPNode) > (uint64_t)UINT32_MAX)
	{
		m_sLastError = "UploadSolidBSP: buffer size exceeds uint32 limits";
		return false;
	}

	ID3D11ShaderResourceView *pNewWorldsSRV = NULL;
	ID3D11Buffer *pNewWorldsBuf = NULL;
	ID3D11ShaderResourceView *pNewNodesSRV = NULL;
	ID3D11Buffer *pNewNodesBuf = NULL;

	if (!m_pImpl->CreateStructuredSRV(solidWorlds.data(), solidWorlds.size(), sizeof(SGpuSolidWorld), false, &pNewWorldsBuf, &pNewWorldsSRV) ||
		!m_pImpl->CreateStructuredSRV(solidNodes.data(), solidNodes.size(), sizeof(SGpuSolidBSPNode), false, &pNewNodesBuf, &pNewNodesSRV))
	{
		SafeRelease(pNewWorldsSRV);
		SafeRelease(pNewWorldsBuf);
		SafeRelease(pNewNodesSRV);
		SafeRelease(pNewNodesBuf);
		m_sLastError = "UploadSolidBSP: failed to upload solid BSP buffers";
		return false;
	}

	SafeRelease(m_pImpl->pSolidWorldsSRV);
	SafeRelease(m_pImpl->pSolidWorldsBuf);
	SafeRelease(m_pImpl->pSolidNodesSRV);
	SafeRelease(m_pImpl->pSolidNodesBuf);
	m_pImpl->pSolidWorldsBuf = pNewWorldsBuf;
	m_pImpl->pSolidWorldsSRV = pNewWorldsSRV;
	m_pImpl->pSolidNodesBuf = pNewNodesBuf;
	m_pImpl->pSolidNodesSRV = pNewNodesSRV;
	m_pImpl->numSolidWorlds = (uint32_t)solidWorlds.size();
	m_pImpl->hasSolidBSP = true;
	return true;
}

bool CGPULightBaker::HasSolidBSP() const
{
	return m_bReady && m_pImpl && m_pImpl->hasSolidBSP;
}

bool CGPULightBaker::ResolveGridSamples(
	const float lookupStart[3],
	const float blockSize[3],
	const uint32_t lookupSize[3],
	float *pOutPosXYZ,
	uint8_t *pOutStates)
{
	if (!m_bReady || !m_pImpl || !m_pImpl->pCSGridResolve || !m_pImpl->hasSolidBSP)
	{
		m_sLastError = "ResolveGridSamples: GPU resolver not ready";
		return false;
	}

	if (lookupSize[0] == 0 || lookupSize[1] == 0 || lookupSize[2] == 0)
		return true;

	const uint64_t xy64 = (uint64_t)lookupSize[0] * (uint64_t)lookupSize[1];
	const uint64_t totalPoints64 = xy64 * (uint64_t)lookupSize[2];
	const uint64_t maxSafeGridPoints = (uint64_t)(UINT32_MAX / 16u);
	if (xy64 > maxSafeGridPoints || totalPoints64 > maxSafeGridPoints)
	{
		m_sLastError = "ResolveGridSamples: grid dimensions exceed uint32 limits";
		return false;
	}
	const uint32_t totalPoints = (uint32_t)totalPoints64;
	if (!pOutPosXYZ || !pOutStates)
		return false;

	const uint32_t k_nMaxResolveChunk = 131072;
	if (!m_pImpl->EnsureOutputBuffers((std::min)(k_nMaxResolveChunk, totalPoints)))
	{
		m_sLastError = m_pImpl->lastError;
		return false;
	}

	ID3D11DeviceContext *pCtx = m_pImpl->pCtx;
	ID3D11ShaderResourceView *srvs[5] = {
		m_pImpl->pClosNodesSRV,
		m_pImpl->pClosPolysSRV,
		m_pImpl->pSolidWorldsSRV,
		m_pImpl->pSolidNodesSRV,
		m_pImpl->pClosVertsSRV
	};
	pCtx->CSSetShaderResources(6, 5, srvs);
	pCtx->CSSetUnorderedAccessViews(0, 1, &m_pImpl->pOutUAV, NULL);
	pCtx->CSSetConstantBuffers(0, 1, &m_pImpl->pCBGrid);
	pCtx->CSSetShader(m_pImpl->pCSGridResolve, NULL, 0);

	LARGE_INTEGER qf;
	QueryPerformanceFrequency(&qf);
	uint32_t curChunk = (std::min)((uint32_t)32768, totalPoints);

	for (uint32_t offset = 0; offset < totalPoints; )
	{
		const uint32_t chunkCount = (std::min)(curChunk, totalPoints - offset);

		D3D11_MAPPED_SUBRESOURCE cbMap = {};
		HRESULT hr = pCtx->Map(m_pImpl->pCBGrid, 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap);
		if (FAILED(hr))
		{
			m_pImpl->RecordFail("MapCBGridResolve", hr, offset, chunkCount);
			m_sLastError = m_pImpl->lastError;
			return false;
		}

		CBGridParams *pCB = (CBGridParams*)cbMap.pData;
		memcpy(pCB->g_LookupStart, lookupStart, sizeof(float) * 3);
		pCB->g_SizeX = lookupSize[0];
		memcpy(pCB->g_BlockSize, blockSize, sizeof(float) * 3);
		pCB->g_SizeY = lookupSize[1];
		memset(pCB->g_AmbientLight, 0, sizeof(float) * 3);
		pCB->g_SizeZ = lookupSize[2];
		memcpy(pCB->g_ClosestMin, m_pImpl->closestMin, sizeof(float) * 3);
		pCB->g_TotalPoints = totalPoints;
		memcpy(pCB->g_ClosestMax, m_pImpl->closestMax, sizeof(float) * 3);
		pCB->g_NumLights = 0;
		pCB->g_PointOffset = offset;
		pCB->g_PointCount = chunkCount;
		pCB->g_bClipLight = 0;
		pCB->g_bAmbient = 0;
		pCB->g_bVolumetricAmbient = 0;
		pCB->g_HasClosestTree = m_pImpl->hasClosestTree ? 1u : 0u;
		pCB->g_BricksX = 0;
		pCB->g_BricksY = 0;
		pCB->g_UseSamplePositions = 0;
		pCB->g_NumSolidWorlds = m_pImpl->numSolidWorlds;
		pCB->g_GridPad[0] = pCB->g_GridPad[1] = 0;
		pCtx->Unmap(m_pImpl->pCBGrid, 0);

		const uint32_t groups = (chunkCount + 63) / 64;
		LARGE_INTEGER q0, q2;
		QueryPerformanceCounter(&q0);
		pCtx->Dispatch(groups, 1, 1);
		pCtx->Flush();

		D3D11_BOX srcBox = {};
		srcBox.left = 0;
		srcBox.right = chunkCount * sizeof(SGpuVec4);
		srcBox.top = 0; srcBox.bottom = 1;
		srcBox.front = 0; srcBox.back = 1;
		pCtx->CopySubresourceRegion(m_pImpl->pOutStageBuf, 0, 0, 0, 0, m_pImpl->pOutUAVBuf, 0, &srcBox);

		D3D11_MAPPED_SUBRESOURCE outMap = {};
		hr = pCtx->Map(m_pImpl->pOutStageBuf, 0, D3D11_MAP_READ, 0, &outMap);
		QueryPerformanceCounter(&q2);
		if (FAILED(hr))
		{
			m_pImpl->RecordFail("MapGridResolveOut", hr, offset, totalPoints);
			m_sLastError = m_pImpl->lastError;
			return false;
		}

		const SGpuVec4 *pSrc = (const SGpuVec4*)outMap.pData;
		float *pDstPos = pOutPosXYZ + (size_t)offset * 3;
		uint8_t *pDstState = pOutStates + offset;
		for (uint32_t i = 0; i < chunkCount; ++i)
		{
			pDstPos[i * 3 + 0] = pSrc[i].x;
			pDstPos[i * 3 + 1] = pSrc[i].y;
			pDstPos[i * 3 + 2] = pSrc[i].z;
			pDstState[i] = (uint8_t)(pSrc[i].w + 0.5f);
		}
		pCtx->Unmap(m_pImpl->pOutStageBuf, 0);
		offset += chunkCount;

		const double chunkMs = (double)(q2.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart;
		if (chunkMs > 250.0 && curChunk > 256)
			curChunk /= 2;
		else if (chunkMs < 40.0 && curChunk < k_nMaxResolveChunk)
			curChunk = (std::min)(curChunk * 2, k_nMaxResolveChunk);
	}

	ID3D11UnorderedAccessView *nullUAV[1] = { NULL };
	ID3D11ShaderResourceView *nullSRVs[5] = {};
	pCtx->CSSetUnorderedAccessViews(0, 1, nullUAV, NULL);
	pCtx->CSSetShaderResources(6, 5, nullSRVs);
	return true;
}

bool CGPULightBaker::ComputeLightGrid(
	const float lookupStart[3],
	const float blockSize[3],
	const uint32_t lookupSize[3],
	const float ambientLight[3],
	bool bClipLight,
	bool bAmbient,
	bool bVolumetricAmbient,
	const std::vector<SGpuLight> &gridLights,
	float *pOutRGBFloats,
	const float *pSamplePositionsXYZ)
{
	if (!m_bReady || !m_pImpl)
		return false;

	if (lookupSize[0] == 0 || lookupSize[1] == 0 || lookupSize[2] == 0)
		return true;

	const uint64_t xy64 = (uint64_t)lookupSize[0] * (uint64_t)lookupSize[1];
	const uint64_t totalPoints64 = xy64 * (uint64_t)lookupSize[2];
	const uint64_t maxSafeGridPoints = (uint64_t)(UINT32_MAX / 3u) - 1u;
	if (xy64 > maxSafeGridPoints || totalPoints64 > maxSafeGridPoints)
	{
		m_sLastError = "ComputeLightGrid: grid dimensions exceed uint32 limits";
		return false;
	}
	const uint32_t totalPoints = (uint32_t)totalPoints64;

	if (!bAmbient && gridLights.empty())
	{
		memset(pOutRGBFloats, 0, (size_t)totalPoints * 3 * sizeof(float));
		return true;
	}

	if (!UpdateLights(gridLights))
		return false;

	const uint32_t bricksX = (lookupSize[0] + k_nGridBrickSz - 1) / k_nGridBrickSz;
	const uint32_t bricksY = (lookupSize[1] + k_nGridBrickSz - 1) / k_nGridBrickSz;
	const uint32_t bricksZ = (lookupSize[2] + k_nGridBrickSz - 1) / k_nGridBrickSz;
	const uint32_t totalBricks = bricksX * bricksY * bricksZ;

	std::vector<SGpuGridBrick> bricks(totalBricks);
	std::vector<uint32_t> brickLights;
	if (!gridLights.empty())
	{
		struct SBrickBounds
		{
			float minX, minY, minZ;
			float maxX, maxY, maxZ;
		};
		std::vector<SBrickBounds> brickBounds(totalBricks);

		for (uint32_t bz = 0; bz < bricksZ; ++bz)
		{
			const uint32_t z0 = bz * k_nGridBrickSz;
			const uint32_t z1 = (std::min)(z0 + k_nGridBrickSz - 1, lookupSize[2] - 1);
			const float bMinZ = lookupStart[2] + z0 * blockSize[2];
			const float bMaxZ = lookupStart[2] + z1 * blockSize[2];

			for (uint32_t by = 0; by < bricksY; ++by)
			{
				const uint32_t y0 = by * k_nGridBrickSz;
				const uint32_t y1 = (std::min)(y0 + k_nGridBrickSz - 1, lookupSize[1] - 1);
				const float bMinY = lookupStart[1] + y0 * blockSize[1];
				const float bMaxY = lookupStart[1] + y1 * blockSize[1];

				const uint32_t rowBrickBase = (bz * bricksY + by) * bricksX;
				for (uint32_t bx = 0; bx < bricksX; ++bx)
				{
					const uint32_t x0 = bx * k_nGridBrickSz;
					const uint32_t x1 = (std::min)(x0 + k_nGridBrickSz - 1, lookupSize[0] - 1);
					SBrickBounds &bb = brickBounds[rowBrickBase + bx];
					bb.minX = lookupStart[0] + x0 * blockSize[0];
					bb.maxX = lookupStart[0] + x1 * blockSize[0];
					bb.minY = bMinY;
					bb.maxY = bMaxY;
					bb.minZ = bMinZ;
					bb.maxZ = bMaxZ;
				}
			}
		}

		if (pSamplePositionsXYZ)
		{
			const float *pSP = pSamplePositionsXYZ;
			for (uint32_t pz = 0; pz < lookupSize[2]; ++pz)
			{
				const uint32_t bzBase = (pz / k_nGridBrickSz) * bricksY;
				for (uint32_t py = 0; py < lookupSize[1]; ++py)
				{
					const uint32_t brickRowBase = (bzBase + (py / k_nGridBrickSz)) * bricksX;
					for (uint32_t px = 0; px < lookupSize[0]; ++px, pSP += 3)
					{
						SBrickBounds &bb = brickBounds[brickRowBase + (px / k_nGridBrickSz)];
						if (pSP[0] < bb.minX) bb.minX = pSP[0];
						if (pSP[0] > bb.maxX) bb.maxX = pSP[0];
						if (pSP[1] < bb.minY) bb.minY = pSP[1];
						if (pSP[1] > bb.maxY) bb.maxY = pSP[1];
						if (pSP[2] < bb.minZ) bb.minZ = pSP[2];
						if (pSP[2] > bb.maxZ) bb.maxZ = pSP[2];
					}
				}
			}
		}

		brickLights.reserve(totalBricks * 4);
		for (uint32_t bIdx = 0; bIdx < totalBricks; ++bIdx)
		{
			const SBrickBounds &bb = brickBounds[bIdx];
			bricks[bIdx].lightStart = (uint32_t)brickLights.size();

			for (uint32_t li = 0; li < (uint32_t)gridLights.size(); ++li)
			{
				const SGpuLight &l = gridLights[li];
				if (DistPointToAABBSqr(l.posX, l.posY, l.posZ,
					bb.minX, bb.minY, bb.minZ, bb.maxX, bb.maxY, bb.maxZ) <= l.maxDistSqr)
				{
					brickLights.push_back(li);
				}
			}

			bricks[bIdx].lightCount = (uint32_t)brickLights.size() - bricks[bIdx].lightStart;
		}
	}

	if (!m_pImpl->UploadDynamicArray("UploadBricks", bricks, &m_pImpl->pBrickBuf, &m_pImpl->pBrickSRV, &m_pImpl->brickCap) ||
		!m_pImpl->UploadDynamicArray("UploadBrickLights", brickLights, &m_pImpl->pBrickLightBuf, &m_pImpl->pBrickLightSRV, &m_pImpl->brickLightCap))
	{
		m_sLastError = m_pImpl->lastError;
		return false;
	}

	const uint32_t k_nMaxGridChunk = 131072;
	std::vector<SGpuVec4> chunkSamples;
	if (pSamplePositionsXYZ)
		chunkSamples.resize((std::min)(k_nMaxGridChunk, totalPoints));
	if (!m_pImpl->UploadDynamicArray("InitGridSamples", chunkSamples, &m_pImpl->pGridSamplesBuf, &m_pImpl->pGridSamplesSRV, &m_pImpl->gridSamplesCap) ||
		!m_pImpl->EnsureOutputBuffers((std::min)(k_nMaxGridChunk, totalPoints)))
	{
		m_sLastError = m_pImpl->lastError;
		return false;
	}

	ID3D11DeviceContext *pCtx = m_pImpl->pCtx;

	ID3D11ShaderResourceView *srvs[12] = {
		m_pImpl->pSceneNodesSRV,
		m_pImpl->pSceneTrisSRV,
		m_pImpl->pLightsSRV,
		m_pImpl->pAmbNodesSRV,
		m_pImpl->pAmbPolysSRV,
		m_pImpl->pAmbVertsSRV,
		m_pImpl->pClosNodesSRV,
		m_pImpl->pClosPolysSRV,
		m_pImpl->pBrickSRV,
		m_pImpl->pBrickLightSRV,
		m_pImpl->pClosVertsSRV,
		m_pImpl->pGridSamplesSRV
	};
	pCtx->CSSetShaderResources(0, 12, srvs);
	pCtx->CSSetUnorderedAccessViews(0, 1, &m_pImpl->pOutUAV, NULL);
	pCtx->CSSetConstantBuffers(0, 1, &m_pImpl->pCBGrid);

	LARGE_INTEGER qf;
	QueryPerformanceFrequency(&qf);
	uint32_t curChunk = (std::min)((uint32_t)32768, totalPoints);

	for (uint32_t offset = 0; offset < totalPoints; )
	{
		const uint32_t chunkCount = (std::min)(curChunk, totalPoints - offset);

		if (pSamplePositionsXYZ)
		{
			chunkSamples.resize(chunkCount);
			for (uint32_t i = 0; i < chunkCount; ++i)
			{
				const float *pSP = pSamplePositionsXYZ + ((size_t)offset + i) * 3;
				chunkSamples[i].x = pSP[0];
				chunkSamples[i].y = pSP[1];
				chunkSamples[i].z = pSP[2];
				chunkSamples[i].w = 0.0f;
			}
			if (!m_pImpl->UploadDynamicArray("UploadGridSamples", chunkSamples,
				&m_pImpl->pGridSamplesBuf, &m_pImpl->pGridSamplesSRV, &m_pImpl->gridSamplesCap))
			{
				m_sLastError = m_pImpl->lastError;
				return false;
			}
			pCtx->CSSetShaderResources(11, 1, &m_pImpl->pGridSamplesSRV);
		}

		D3D11_MAPPED_SUBRESOURCE cbMap = {};
		HRESULT hr = pCtx->Map(m_pImpl->pCBGrid, 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap);
		if (FAILED(hr))
		{
			m_pImpl->RecordFail("MapCBGrid", hr, offset, chunkCount);
			m_sLastError = m_pImpl->lastError;
			return false;
		}

		CBGridParams *pCB = (CBGridParams*)cbMap.pData;
		memcpy(pCB->g_LookupStart, lookupStart, sizeof(float) * 3);
		pCB->g_SizeX = lookupSize[0];
		memcpy(pCB->g_BlockSize, blockSize, sizeof(float) * 3);
		pCB->g_SizeY = lookupSize[1];
		memcpy(pCB->g_AmbientLight, ambientLight, sizeof(float) * 3);
		pCB->g_SizeZ = lookupSize[2];
		memcpy(pCB->g_ClosestMin, m_pImpl->closestMin, sizeof(float) * 3);
		pCB->g_TotalPoints = totalPoints;
		memcpy(pCB->g_ClosestMax, m_pImpl->closestMax, sizeof(float) * 3);
		pCB->g_NumLights = (uint32_t)gridLights.size();
		pCB->g_PointOffset = offset;
		pCB->g_PointCount = chunkCount;
		pCB->g_bClipLight = bClipLight ? 1u : 0u;
		pCB->g_bAmbient = bAmbient ? 1u : 0u;
		pCB->g_bVolumetricAmbient = bVolumetricAmbient ? 1u : 0u;
		pCB->g_HasClosestTree = m_pImpl->hasClosestTree ? 1u : 0u;
		pCB->g_BricksX = bricksX;
		pCB->g_BricksY = bricksY;
		pCB->g_UseSamplePositions = (pSamplePositionsXYZ != NULL) ? 1u : 0u;
		pCB->g_NumSolidWorlds = 0;
		pCB->g_GridPad[0] = pCB->g_GridPad[1] = 0;
		pCtx->Unmap(m_pImpl->pCBGrid, 0);

		const uint32_t groups = (chunkCount + 63) / 64;
		LARGE_INTEGER q0, q2;
		QueryPerformanceCounter(&q0);
		if (bAmbient)
		{
			pCtx->CSSetShader(m_pImpl->pCSGridAmb, NULL, 0);
			pCtx->Dispatch(groups, 1, 1);
			pCtx->Flush();
		}
		if (!gridLights.empty() || !bAmbient)
		{
			pCtx->CSSetShader(m_pImpl->pCSGridLights, NULL, 0);
			pCtx->Dispatch(groups, 1, 1);
			pCtx->Flush();
		}

		D3D11_BOX srcBox = {};
		srcBox.left = 0;
		srcBox.right = chunkCount * sizeof(SGpuVec4);
		srcBox.top = 0; srcBox.bottom = 1;
		srcBox.front = 0; srcBox.back = 1;
		pCtx->CopySubresourceRegion(m_pImpl->pOutStageBuf, 0, 0, 0, 0, m_pImpl->pOutUAVBuf, 0, &srcBox);

		D3D11_MAPPED_SUBRESOURCE outMap = {};
		hr = pCtx->Map(m_pImpl->pOutStageBuf, 0, D3D11_MAP_READ, 0, &outMap);
		QueryPerformanceCounter(&q2);
		if (FAILED(hr))
		{
			m_pImpl->RecordFail("MapGridOut", hr, offset, totalPoints);
			m_sLastError = m_pImpl->lastError;
			return false;
		}

		const SGpuVec4 *pSrc = (const SGpuVec4*)outMap.pData;
		float *pDst = pOutRGBFloats + (size_t)offset * 3;
		for (uint32_t i = 0; i < chunkCount; ++i)
		{
			pDst[i * 3 + 0] = pSrc[i].x;
			pDst[i * 3 + 1] = pSrc[i].y;
			pDst[i * 3 + 2] = pSrc[i].z;
		}
		pCtx->Unmap(m_pImpl->pOutStageBuf, 0);
		offset += chunkCount;
		const double chunkMs = (double)(q2.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart;
		if (chunkMs > 250.0 && curChunk > 256)
			curChunk /= 2;
		else if (chunkMs < 40.0 && curChunk < k_nMaxGridChunk)
			curChunk *= 2;
	}

	ID3D11UnorderedAccessView *nullUAV[1] = { NULL };
	ID3D11ShaderResourceView *nullSRVs[12] = {};
	pCtx->CSSetUnorderedAccessViews(0, 1, nullUAV, NULL);
	pCtx->CSSetShaderResources(0, 12, nullSRVs);
	return true;
}

bool CGPULightBaker::ComputeLightmapBatch(
	const float sunDir[3],
	float sunRayLength,
	const float sunColor[3],
	float sunBrightScale,
	float sampleExtrude,
	const std::vector<SGpuVec4> &filterSamples,
	const std::vector<SGpuPolyJob> &jobs,
	const std::vector<uint32_t> &polyLightIndices,
	const std::vector<SGpuEdgePoly> &edgePolys,
	const std::vector<SGpuVec4> &edgePlanes,
	uint32_t totalCells,
	std::vector<SGpuVec4> &outCellColors,
	bool bSuperSample)
{
	if (!m_bReady || !m_pImpl || jobs.empty() || totalCells == 0)
		return true;

	const uint32_t outElemCount = bSuperSample ? (totalCells * 4u) : totalCells;

	std::vector<SGpuVec4> defaultFilter;
	const std::vector<SGpuVec4> *pUseFilter = &filterSamples;
	if (filterSamples.empty())
	{
		SGpuVec4 s = { 0.0f, 0.0f, 1.0f, 0.0f };
		defaultFilter.push_back(s);
		pUseFilter = &defaultFilter;
	}

	if (!m_pImpl->UploadDynamicArray("UploadJobs", jobs, &m_pImpl->pJobsBuf, &m_pImpl->pJobsSRV, &m_pImpl->jobsCap) ||
		!m_pImpl->UploadDynamicArray("UploadPolyLights", polyLightIndices, &m_pImpl->pPolyLightBuf, &m_pImpl->pPolyLightSRV, &m_pImpl->polyLightCap) ||
		!m_pImpl->UploadDynamicArray("UploadEdgePolys", edgePolys, &m_pImpl->pEdgePolyBuf, &m_pImpl->pEdgePolySRV, &m_pImpl->edgePolyCap) ||
		!m_pImpl->UploadDynamicArray("UploadEdgePlanes", edgePlanes, &m_pImpl->pEdgePlaneBuf, &m_pImpl->pEdgePlaneSRV, &m_pImpl->edgePlaneCap) ||
		!m_pImpl->UploadDynamicArray("UploadFilter", *pUseFilter, &m_pImpl->pFilterBuf, &m_pImpl->pFilterSRV, &m_pImpl->filterCap) ||
		!m_pImpl->EnsureOutputBuffers(outElemCount))
	{
		m_sLastError = m_pImpl->lastError;
		return false;
	}

	ID3D11DeviceContext *pCtx = m_pImpl->pCtx;

	ID3D11ShaderResourceView *srvs[10] = {
		m_pImpl->pSceneNodesSRV,
		m_pImpl->pSceneTrisSRV,
		m_pImpl->pLightsSRV,
		m_pImpl->pJobsSRV,
		m_pImpl->pPolyLightSRV,
		m_pImpl->pEdgePolySRV,
		m_pImpl->pEdgePlaneSRV,
		m_pImpl->pFilterSRV,
		m_pImpl->pSolidWorldsSRV,
		m_pImpl->pSolidNodesSRV
	};
	pCtx->CSSetShaderResources(0, 10, srvs);
	pCtx->CSSetUnorderedAccessViews(0, 1, &m_pImpl->pOutUAV, NULL);
	pCtx->CSSetConstantBuffers(0, 1, &m_pImpl->pCBPoly);

	bool anySun = false;
	for (size_t i = 0; i < jobs.size(); ++i)
	{
		if (jobs[i].applySun != 0)
		{
			anySun = true;
			break;
		}
	}

	const uint32_t numFilters = (uint32_t)pUseFilter->size();
	const uint32_t maxCellsPerDispatch = (std::max)(1024u, 65536u / numFilters);

	for (uint32_t cellStart = 0; cellStart < totalCells; cellStart += maxCellsPerDispatch)
	{
		const uint32_t cellCount = (std::min)(maxCellsPerDispatch, totalCells - cellStart);

		D3D11_MAPPED_SUBRESOURCE cbMap = {};
		HRESULT hr = pCtx->Map(m_pImpl->pCBPoly, 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap);
		if (FAILED(hr))
		{
			m_pImpl->RecordFail("MapCBPoly", hr, cellStart, cellCount);
			m_sLastError = m_pImpl->lastError;
			return false;
		}

		CBPolyParams *pCB = (CBPolyParams*)cbMap.pData;
		memcpy(pCB->g_SunDir, sunDir, sizeof(float) * 3);
		pCB->g_SunRayLength = sunRayLength;
		memcpy(pCB->g_SunColor, sunColor, sizeof(float) * 3);
		pCB->g_SunBrightScale = sunBrightScale;
		pCB->g_LMSampleExtrude = sampleExtrude;
		pCB->g_NumFilterSamples = numFilters;
		pCB->g_CellStart = cellStart;
		pCB->g_CellCount = cellCount;
		pCB->g_NumPolyJobs = (uint32_t)jobs.size();
		pCB->g_SuperSample = bSuperSample ? 1u : 0u;
		pCB->g_NumSolidWorlds = m_pImpl->hasSolidBSP ? m_pImpl->numSolidWorlds : 0u;
		pCB->g_Pad2 = 0;
		pCtx->Unmap(m_pImpl->pCBPoly, 0);

		const uint32_t groups = (cellCount + 63) / 64;
		pCtx->CSSetShader(m_pImpl->pCSLMLights, NULL, 0);
		pCtx->Dispatch(groups, 1, 1);
		pCtx->Flush();

		if (anySun)
		{
			pCtx->CSSetShader(m_pImpl->pCSLMSun, NULL, 0);
			pCtx->Dispatch(groups, 1, 1);
			pCtx->Flush();
		}
	}

	D3D11_BOX srcBox = {};
	srcBox.left = 0;
	srcBox.right = outElemCount * sizeof(SGpuVec4);
	srcBox.top = 0; srcBox.bottom = 1;
	srcBox.front = 0; srcBox.back = 1;
	pCtx->CopySubresourceRegion(m_pImpl->pOutStageBuf, 0, 0, 0, 0, m_pImpl->pOutUAVBuf, 0, &srcBox);

	D3D11_MAPPED_SUBRESOURCE outMap = {};
	HRESULT hr = pCtx->Map(m_pImpl->pOutStageBuf, 0, D3D11_MAP_READ, 0, &outMap);
	if (FAILED(hr))
	{
		m_pImpl->RecordFail("MapPolyOut", hr, outElemCount, jobs.size());
		m_sLastError = m_pImpl->lastError;
		return false;
	}

	outCellColors.resize(outElemCount);
	memcpy(outCellColors.data(), outMap.pData, outElemCount * sizeof(SGpuVec4));
	pCtx->Unmap(m_pImpl->pOutStageBuf, 0);

	ID3D11UnorderedAccessView *nullUAV[1] = { NULL };
	ID3D11ShaderResourceView *nullSRVs[10] = {};
	pCtx->CSSetUnorderedAccessViews(0, 1, nullUAV, NULL);
	pCtx->CSSetShaderResources(0, 10, nullSRVs);
	return true;
}
