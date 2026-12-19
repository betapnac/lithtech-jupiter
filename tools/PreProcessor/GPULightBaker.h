//------------------------------------------------------------------
//
//  FILE      : GPULightBaker.h
//
//  PURPOSE   : Direct3D 11 Compute Shader raytracer and shared
//              spatial BVH structures for fast LightGrid & LightMap
//              baking in PreProcessor (with automatic CPU fallback).
//
//------------------------------------------------------------------

#ifndef __GPU_LIGHT_BAKER_H__
#define __GPU_LIGHT_BAKER_H__

#include <stdint.h>
#include <string>
#include <vector>

struct SGpuBVHTri
{
	float v0x, v0y, v0z;
	uint32_t skyFlag;
	float e1x, e1y, e1z;
	uint32_t alphaTriIdx; // 0xFFFFFFFFu = opaque, else index into alphaTris
	float e2x, e2y, e2z;
	uint32_t pad2;
};

struct SGpuAlphaTriInfo
{
	float u0, v0;
	float du1, dv1;
	float du2, dv2;
	uint32_t texIdx;
	uint32_t pad0;
};

struct SGpuAlphaTexDesc
{
	uint32_t width;
	uint32_t height;
	uint32_t dataOffset; // Offset in uint8 texels into packed uint32 pixel buffer
	uint32_t alphaRef;   // 1..256 (opaque iff (alpha + 1e-4f) >= (float)alphaRef)
};

struct SGpuBVHNode
{
	float minX, minY, minZ;
	uint32_t leftOrFirst;
	float maxX, maxY, maxZ;
	uint32_t triCount; // 0 = internal node (right = leftOrFirst + 1), > 0 = leaf
};

struct SGpuLight
{
	float posX, posY, posZ, maxDistSqr;
	float dirX, dirY, dirZ, maxDist;
	float colorR, colorG, colorB, cosFOV;
	uint32_t attType; // 0 = Quartic, 1 = Linear, 2 = D3D
	uint32_t bClip;
	uint32_t bDirectional;
	uint32_t pad0;
	float attA, attB, attC, objBrightScale;
};

struct SGpuAmbientPoly
{
	float cx, cy, cz, radius;
	float nx, ny, nz, dist;
	float area, ambR, ambG, ambB;
	uint32_t firstVert, numVerts, pad0, pad1;
};

struct SGpuVec4
{
	float x, y, z, w;
};

struct SGpuClosestTreeNode
{
	float minX, minY, minZ;
	uint32_t firstPoly;
	float maxX, maxY, maxZ;
	uint32_t polyCount;
	uint32_t leftNode;
	uint32_t pad0, pad1, pad2;
};

struct SGpuClosestPoly
{
	float minX, minY, minZ, radius;
	float maxX, maxY, maxZ;
	uint32_t firstVert;
	float cx, cy, cz;
	uint32_t numVerts;
	float ambR, ambG, ambB;
	uint32_t pad;
	float normX, normY, normZ, planeDist;
};

static const uint32_t k_nGpuBspIn  = 0xFFFFFFFEu;
static const uint32_t k_nGpuBspOut = 0xFFFFFFFFu;

struct SGpuSolidWorld
{
	float minX, minY, minZ;
	uint32_t rootNode;
	float maxX, maxY, maxZ;
	uint32_t bCheckAABB;
};

struct SGpuSolidBSPNode
{
	float nx, ny, nz, dist;
	uint32_t frontChild;
	uint32_t backChild;
	uint32_t pad0, pad1;
};

struct SGpuPolyJob
{
	float rowStartX, rowStartY, rowStartZ;
	uint32_t lmWidth;
	float uVecX, uVecY, uVecZ;
	uint32_t lmHeight;
	float vVecX, vVecY, vVecZ;
	uint32_t gridW;
	float normX, normY, normZ;
	uint32_t gridH;
	float planeDist;
	float lightPenScale;
	uint32_t applySun;
	uint32_t clipLight;
	uint32_t lightStart;
	uint32_t lightCount;
	uint32_t edgePolyStart;
	uint32_t edgePolyCount;
	uint32_t cellOffset;
	uint32_t pad0, pad1, pad2;
};

struct SGpuEdgePoly
{
	float minX, minY, minZ;
	uint32_t firstPlane;
	float maxX, maxY, maxZ;
	uint32_t numPlanes;
};

// Shared flat BVH over volumetric ambient source polygons (used by CPU and GPU).
class CAmbientPolyBVH
{
public:
	void Clear();
	void Build(std::vector<SGpuAmbientPoly> &polys, std::vector<SGpuVec4> &verts);

	bool IsBuilt() const { return !m_Nodes.empty(); }

	// Accumulates exact volumetric ambient contribution matching CalcGridPointAmbient.
	void CalcVolumetricAmbient(
		float px, float py, float pz,
		float ambientVolume,
		float &outTotalArea,
		float &outAmbR, float &outAmbG, float &outAmbB) const;

	const std::vector<SGpuBVHNode> &GetNodes() const { return m_Nodes; }
	const std::vector<SGpuAmbientPoly> &GetPolys() const { return m_Polys; }
	const std::vector<SGpuVec4> &GetVerts() const { return m_Verts; }

private:
	std::vector<SGpuBVHNode> m_Nodes;
	std::vector<SGpuAmbientPoly> m_Polys;
	std::vector<SGpuVec4> m_Verts;
};

class CGPULightBaker
{
public:
	CGPULightBaker();
	~CGPULightBaker();

	bool Init(
		std::vector<SGpuBVHTri> &sceneTris,
		const CAmbientPolyBVH &ambientBVH,
		const float closestMin[3],
		const float closestMax[3],
		const std::vector<SGpuClosestTreeNode> &closestNodes,
		const std::vector<SGpuClosestPoly> &closestPolys,
		const std::vector<SGpuVec4> &closestVerts,
		std::string &outStatusMsg,
		const std::vector<SGpuAlphaTriInfo> *pAlphaTris = NULL,
		const std::vector<SGpuAlphaTexDesc> *pAlphaTexDescs = NULL,
		const std::vector<uint32_t> *pAlphaPixels = NULL);

	void Shutdown();

	bool IsReady() const { return m_bReady; }
	const std::string &GetAdapterDescription() const { return m_sAdapterDesc; }
	const std::string &GetLastError() const { return m_sLastError; }

	bool UpdateLights(const std::vector<SGpuLight> &lights);

	bool UploadSolidBSP(
		const std::vector<SGpuSolidWorld> &solidWorlds,
		const std::vector<SGpuSolidBSPNode> &solidNodes);
	bool HasSolidBSP() const;

	bool ResolveGridSamples(
		const float lookupStart[3],
		const float blockSize[3],
		const uint32_t lookupSize[3],
		float *pOutPosXYZ,
		uint8_t *pOutStates);

	bool ComputeLightGrid(
		const float lookupStart[3],
		const float blockSize[3],
		const uint32_t lookupSize[3],
		const float ambientLight[3],
		bool bClipLight,
		bool bAmbient,
		bool bVolumetricAmbient,
		const std::vector<SGpuLight> &gridLights,
		float *pOutRGBFloats,
		const float *pSamplePositionsXYZ = NULL);

	bool ComputeLightmapBatch(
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
		bool bSuperSample = false);

private:
	struct Impl;
	Impl *m_pImpl;
	bool m_bReady;
	std::string m_sAdapterDesc;
	std::string m_sLastError;
};

#endif // __GPU_LIGHT_BAKER_H__
