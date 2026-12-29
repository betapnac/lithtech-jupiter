#ifndef __DAT_MODEL_H__
#define __DAT_MODEL_H__

#include <stdint.h>
#include <string>
#include <vector>
#include "ltvector.h"

// Must match tools/PreProcessor/Packer_PC/PCRenderShaders.h
enum EPCShaderType
{
	ePCShader_None = 0,
	ePCShader_Gouraud = 1,
	ePCShader_Lightmap = 2,
	ePCShader_Lightmap_Texture = 4,
	ePCShader_Skypan = 5,
	ePCShader_SkyPortal = 6,
	ePCShader_Occluder = 7,
	ePCShader_DualTexture = 8,
	ePCShader_Lightmap_DualTexture = 9,
	ePCShader_Splitter = 10,
	ePCShader_Unknown = 11
};

struct SDatVertex
{
	float x, y, z;
	uint32_t color;
	float u0, v0;
	float u1, v1;
};

#define DAT_VERTEX_FVF (D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX2)

struct SDatSection
{
	std::string tex0;
	std::string tex1;
	std::string texEffect;
	uint8_t shader;
	uint32_t startIndex;
	uint32_t triCount;
	uint32_t startVertex;
	uint32_t vertexCount;
	uint32_t lmWidth;
	uint32_t lmHeight;
	std::vector<uint8_t> lmRGB; // Decompressed 24-bit RGB (3 * lmWidth * lmHeight)

	SDatSection()
		: shader(0)
		, startIndex(0)
		, triCount(0)
		, startVertex(0)
		, vertexCount(0)
		, lmWidth(0)
		, lmHeight(0)
	{
	}
};

struct SDatRenderBlock
{
	LTVector center;
	LTVector halfDims;
	LTVector boundsMin;
	LTVector boundsMax;
	std::vector<SDatSection> sections;
	std::vector<SDatVertex> vertices;
	std::vector<uint16_t> indices;
	bool hasSkyPortals;

	SDatRenderBlock()
		: center(0.0f, 0.0f, 0.0f)
		, halfDims(0.0f, 0.0f, 0.0f)
		, boundsMin(0.0f, 0.0f, 0.0f)
		, boundsMax(0.0f, 0.0f, 0.0f)
		, hasSkyPortals(false)
	{
	}
};

struct SDatWorldModel
{
	std::string name;
	std::vector<SDatRenderBlock> blocks;
	LTVector boundsMin;
	LTVector boundsMax;
	LTVector center;
	bool visible;
	bool isSky;
	bool translucent;
	bool additive;
	bool fogDisable;

	SDatWorldModel()
		: boundsMin(0.0f, 0.0f, 0.0f)
		, boundsMax(0.0f, 0.0f, 0.0f)
		, center(0.0f, 0.0f, 0.0f)
		, visible(true)
		, isSky(false)
		, translucent(false)
		, additive(false)
		, fogDisable(false)
	{
	}
};

struct SDatViewpoint
{
	std::string name;
	std::string className;
	LTVector pos;
	float yaw;
	float pitch;

	SDatViewpoint()
		: pos(0.0f, 0.0f, 0.0f)
		, yaw(0.0f)
		, pitch(0.0f)
	{
	}
};

struct SDatPolyGridModifier
{
	std::string name;
	LTVector pos;
	LTVector dims;
	float accelAmount;
	uint32_t numAccelPoints;
	bool startEnabled;

	SDatPolyGridModifier()
		: pos(0.0f, 0.0f, 0.0f)
		, dims(0.0f, 0.0f, 0.0f)
		, accelAmount(15.0f)
		, numAccelPoints(10)
		, startEnabled(true)
	{
	}
};

struct SDatPolyGrid
{
	std::string name;
	LTVector pos;
	LTVector euler;
	LTVector dims;
	LTVector color1;
	LTVector color2;
	std::string spriteSurfaceName;
	std::string envMapName;
	std::string dampenImage;

	float xScaleMin;
	float xScaleMax;
	float yScaleMin;
	float yScaleMax;
	float xScaleDuration;
	float yScaleDuration;
	float xPan;
	float yPan;

	float alpha;
	bool additive;
	bool multiply;
	bool fresnel;
	bool renderEarly;
	bool backfaceCull;
	bool normalMapSprite;

	uint32_t numPoliesX;
	uint32_t numPoliesY;
	uint8_t surfaceType; // 0 = plasma normal, 1 = 4-ring plasma, 2 = wave prop
	float baseReflection;
	float volumeIOR;

	uint8_t ringRates[4];
	float timeScale;
	float dampenScale;
	float springCoeff;
	float modelDisplace;
	float minFrameRate;
	uint32_t numStartupFrames;

	std::string modifierNames[4];
	std::vector<SDatPolyGridModifier> modifiers;

	SDatPolyGrid()
		: pos(0.0f, 0.0f, 0.0f)
		, euler(0.0f, 0.0f, 0.0f)
		, dims(32.0f, 32.0f, 32.0f)
		, color1(255.0f, 255.0f, 255.0f)
		, color2(255.0f, 255.0f, 255.0f)
		, xScaleMin(15.0f)
		, xScaleMax(15.0f)
		, yScaleMin(15.0f)
		, yScaleMax(15.0f)
		, xScaleDuration(10.0f)
		, yScaleDuration(10.0f)
		, xPan(10.0f)
		, yPan(10.0f)
		, alpha(0.7f)
		, additive(false)
		, multiply(false)
		, fresnel(true)
		, renderEarly(false)
		, backfaceCull(true)
		, normalMapSprite(false)
		, numPoliesX(16)
		, numPoliesY(16)
		, surfaceType(1)
		, baseReflection(0.5f)
		, volumeIOR(1.33f)
		, timeScale(1.0f)
		, dampenScale(0.99f)
		, springCoeff(40.0f)
		, modelDisplace(10.0f)
		, minFrameRate(10.0f)
		, numStartupFrames(0)
	{
		ringRates[0] = 50;
		ringRates[1] = 10;
		ringRates[2] = 30;
		ringRates[3] = 20;
	}
};

struct SDatWorld
{
	std::string datPath;
	std::string worldInfoString;
	LTVector extentsMin;
	LTVector extentsMax;
	LTVector worldOffset;

	bool fogEnabled;
	bool skyFogEnabled;
	uint32_t fogColor;
	float fogNearZ;
	float fogFarZ;
	float skyFogNearZ;
	float skyFogFarZ;
	float farZ;

	std::vector<SDatRenderBlock> mainBlocks;
	std::vector<SDatWorldModel> worldModels;
	std::vector<SDatPolyGrid> polyGrids;
	std::vector<SDatViewpoint> viewpoints;

	uint32_t totalVertices;
	uint32_t totalTriangles;
	uint32_t totalSections;
	uint32_t totalLightmaps;
	bool hasAnySkyPortals;

	SDatWorld()
		: extentsMin(0.0f, 0.0f, 0.0f)
		, extentsMax(0.0f, 0.0f, 0.0f)
		, worldOffset(0.0f, 0.0f, 0.0f)
		, fogEnabled(false)
		, skyFogEnabled(false)
		, fogColor(0x00404854u)
		, fogNearZ(100.0f)
		, fogFarZ(12000.0f)
		, skyFogNearZ(100.0f)
		, skyFogFarZ(2000.0f)
		, farZ(50000.0f)
		, totalVertices(0)
		, totalTriangles(0)
		, totalSections(0)
		, totalLightmaps(0)
		, hasAnySkyPortals(false)
	{
	}
};

struct SDatPolyGridEnvPatch
{
	int32_t polyGridIndex;
	std::string envMapName;

	SDatPolyGridEnvPatch()
		: polyGridIndex(-1)
	{
	}

	SDatPolyGridEnvPatch(int32_t idx, const std::string &env)
		: polyGridIndex(idx)
		, envMapName(env)
	{
	}
};

bool LoadDatWorld(const char *pszPath, SDatWorld &outWorld, std::string &outError);
bool PatchDatPolyGridEnvMaps(
	const char *pszDatPath,
	const std::vector<SDatPolyGridEnvPatch> &patches,
	bool createBackupOnce,
	std::string &outError);

#endif // __DAT_MODEL_H__
