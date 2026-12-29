#include "bdefs.h"
#include "DatModel.h"

#include "geomroutines.h"
#include "lightmap_compress.h"
#include "lightmapdefs.h"
#include "ltproperty.h"

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace
{
	static const uint32_t k_ExpectedDatVersion = 85u;

	struct SRawDiskVertex
	{
		float px, py, pz;
		float u0, v0;
		float u1, v1;
		uint32_t color;
		float nx, ny, nz;
		float tx, ty, tz;
		float bx, by, bz;
	};
	static_assert(sizeof(SRawDiskVertex) == 68, "PC render vertex size must be 68 bytes");

	class CBinReader
	{
	public:
		CBinReader(const uint8_t *pData, size_t nSize)
			: m_pData(pData)
			, m_nSize(nSize)
			, m_nPos(0)
		{
		}

		size_t Tell() const { return m_nPos; }
		size_t Size() const { return m_nSize; }
		size_t Remaining() const { return (m_nPos <= m_nSize) ? (m_nSize - m_nPos) : 0u; }

		bool Seek(size_t pos)
		{
			if (pos > m_nSize)
				return false;
			m_nPos = pos;
			return true;
		}

		bool Skip(size_t bytes)
		{
			if (bytes > Remaining())
				return false;
			m_nPos += bytes;
			return true;
		}

		template <typename T>
		bool Read(T &outVal)
		{
			if (sizeof(T) > Remaining())
				return false;
			memcpy(&outVal, m_pData + m_nPos, sizeof(T));
			m_nPos += sizeof(T);
			return true;
		}

		bool ReadBytes(void *pOut, size_t nBytes)
		{
			if (nBytes > Remaining())
				return false;
			if (nBytes > 0)
				memcpy(pOut, m_pData + m_nPos, nBytes);
			m_nPos += nBytes;
			return true;
		}

		bool ReadLTString(std::string &outStr)
		{
			uint16_t nLen = 0;
			if (!Read(nLen))
				return false;
			if (nLen > Remaining())
				return false;
			outStr.assign(reinterpret_cast<const char*>(m_pData + m_nPos), nLen);
			m_nPos += nLen;
			return true;
		}

		const uint8_t *Ptr() const { return m_pData + m_nPos; }

	private:
		const uint8_t *m_pData;
		size_t m_nSize;
		size_t m_nPos;
	};

	std::string ToUpperStr(const std::string &s)
	{
		std::string r = s;
		for (size_t i = 0; i < r.size(); ++i)
			r[i] = static_cast<char>(toupper(static_cast<unsigned char>(r[i])));
		return r;
	}

	struct SWorldModelObjMeta
	{
		std::string classUpper;
		bool hasVisible;
		bool visible;
		bool startHidden;
		bool hasAlpha;
		float alpha;
		bool isSky;
		bool translucent;
		bool additive;
		bool fogDisable;

		SWorldModelObjMeta()
			: hasVisible(false)
			, visible(true)
			, startHidden(false)
			, hasAlpha(false)
			, alpha(1.0f)
			, isSky(false)
			, translucent(false)
			, additive(false)
			, fogDisable(false)
		{
		}
	};

	bool IsHiddenWorldModelClass(const std::string &classUpper)
	{
		if (classUpper.empty())
			return false;
		if (classUpper == "CNULLOBJECT" ||
			classUpper == "TRIGGER" ||
			classUpper == "PORTAL" ||
			classUpper == "PORTALTRIGGER" ||
			classUpper == "ELECTRIXBOX")
		{
			return true;
		}
		if (classUpper.find("ZONE") != std::string::npos ||
			classUpper.find("VOLUME") != std::string::npos ||
			classUpper.find("OCCLUDER") != std::string::npos ||
			classUpper.find("TRIGGER") != std::string::npos)
		{
			return true;
		}
		return false;
	}

	bool WorldModelHasRenderableTexture(const SDatWorldModel &wm)
	{
		for (size_t bi = 0; bi < wm.blocks.size(); ++bi)
		{
			const SDatRenderBlock &blk = wm.blocks[bi];
			for (size_t si = 0; si < blk.sections.size(); ++si)
			{
				const SDatSection &sec = blk.sections[si];
				if (sec.triCount == 0)
					continue;
				if (sec.shader == ePCShader_None ||
					sec.shader == ePCShader_Lightmap ||
					sec.shader == ePCShader_SkyPortal ||
					sec.shader == ePCShader_Occluder ||
					sec.shader == ePCShader_Splitter)
				{
					continue;
				}
				if (!sec.tex0.empty() && _stricmp(sec.tex0.c_str(), "LightAnim_BASE") != 0)
					return true;
			}
		}
		return false;
	}

	void ParseWorldInfoStringSettings(const std::string &info, SDatWorld &world)
	{
		if (info.empty())
			return;

		std::string lower = info;
		for (size_t i = 0; i < lower.size(); ++i)
			lower[i] = static_cast<char>(tolower(static_cast<unsigned char>(lower[i])));

		auto findTokenVal = [&](const char *key, std::string &outVal) -> bool
		{
			size_t pos = lower.find(key);
			while (pos != std::string::npos)
			{
				const bool boundaryOk = (pos == 0 || !isalnum(static_cast<unsigned char>(lower[pos - 1])));
				const size_t after = pos + strlen(key);
				if (boundaryOk && after < lower.size() && (isspace(static_cast<unsigned char>(lower[after])) || lower[after] == '='))
				{
					size_t valStart = after;
					while (valStart < info.size() && (isspace(static_cast<unsigned char>(info[valStart])) || info[valStart] == '='))
						++valStart;
					size_t valEnd = info.find(';', valStart);
					if (valEnd == std::string::npos)
						valEnd = info.size();
					outVal = info.substr(valStart, valEnd - valStart);
					return !outVal.empty();
				}
				pos = lower.find(key, pos + 1);
			}
			return false;
		};

		std::string val;
		if (findTokenVal("fogenable", val))
			world.fogEnabled = (atoi(val.c_str()) != 0 || tolower(static_cast<unsigned char>(val[0])) == 't');
		if (findTokenVal("fognearz", val))
			world.fogNearZ = (float)atof(val.c_str());
		if (findTokenVal("fogfarz", val))
			world.fogFarZ = (float)atof(val.c_str());
		if (findTokenVal("farz", val))
		{
			const float fz = (float)atof(val.c_str());
			if (fz > 100.0f)
				world.farZ = fz;
		}
		if (findTokenVal("fogcolor", val))
		{
			float r = 127.0f, g = 127.0f, b = 127.0f;
			if (sscanf(val.c_str(), "%f %f %f", &r, &g, &b) == 3)
			{
				const uint32_t ir = (uint32_t)LTCLAMP((int)r, 0, 255);
				const uint32_t ig = (uint32_t)LTCLAMP((int)g, 0, 255);
				const uint32_t ib = (uint32_t)LTCLAMP((int)b, 0, 255);
				world.fogColor = (ir << 16) | (ig << 8) | ib;
			}
		}
	}

	int32_t DecodeLongIntOrFloat(int32_t raw)
	{
		if (raw == 0)
			return 0;
		if (raw > -100000 && raw < 100000)
			return raw;
		float f = 0.0f;
		memcpy(&f, &raw, sizeof(f));
		if (std::isfinite(f) && fabsf(f) <= 100000.0f)
			return (int32_t)lroundf(f);
		return raw;
	}

	void EulerToYawPitch(const LTVector &eulerAngles, float &outYaw, float &outPitch)
	{
		LTMatrix mat;
		gr_SetupMatrixEuler(eulerAngles, mat.m);
		LTVector vRight, vUp, vForward;
		mat.GetBasisVectors(&vRight, &vUp, &vForward);
		vForward.Norm();
		outYaw = atan2f(vForward.x, vForward.z);
		const float clampedY = LTCLAMP(vForward.y, -0.999f, 0.999f);
		outPitch = asinf(clampedY);
	}

	bool ParseObjectsSection(
		CBinReader &r,
		SDatWorld &world,
		std::unordered_map<std::string, SWorldModelObjMeta> &outWMMeta)
	{
		uint32_t nObjects = 0;
		if (!r.Read(nObjects))
			return false;

		std::vector<SDatViewpoint> cameras;
		std::vector<SDatViewpoint> spawns;
		std::vector<std::string> skyPointers;
		std::unordered_map<std::string, SDatPolyGridModifier> pgModifiers;

		for (uint32_t oi = 0; oi < nObjects; ++oi)
		{
			uint16_t objDataLen = 0;
			if (!r.Read(objDataLen))
				return false;
			if (objDataLen > r.Remaining())
				return false;

			CBinReader rec(r.Ptr(), objDataLen);
			r.Skip(objDataLen);

			std::string className;
			uint32_t nProps = 0;
			if (!rec.ReadLTString(className) || !rec.Read(nProps))
				continue;

			const std::string classUpper = ToUpperStr(className);
			const bool isWorldProps = (classUpper == "WORLDPROPERTIES");
			const bool isDemoSky = (classUpper == "DEMOSKYWORLDMODEL");
			const bool isSkyPointer = (classUpper == "SKYPOINTER");
			const bool isCamera = (classUpper == "DEFAULTCAMERA" || classUpper == "CAMERA");
			const bool isSpawn = (classUpper == "GAMESTARTPOINT" || classUpper == "PLAYERSTARTPOINT");
			const bool isPolyGrid = (classUpper == "POLYGRID");
			const bool isPolyGridMod = (classUpper == "POLYGRIDMODIFIER");
			const bool canBeWorldModel = !isWorldProps && !isPolyGrid && !isPolyGridMod && !isSkyPointer && !isCamera && !isSpawn;

			std::string objName;
			std::string skyTargetName;
			LTVector objPos(0.0f, 0.0f, 0.0f);
			LTVector objEuler(0.0f, 0.0f, 0.0f);
			bool hasPos = false;
			SWorldModelObjMeta wmMeta;
			wmMeta.classUpper = classUpper;
			wmMeta.isSky = isDemoSky;
			SDatPolyGrid pg;
			SDatPolyGridModifier pgMod;

			for (uint32_t pi = 0; pi < nProps; ++pi)
			{
				std::string propName;
				uint8_t propType = 0;
				uint32_t propFlags = 0;
				uint16_t propDataLen = 0;
				if (!rec.ReadLTString(propName) || !rec.Read(propType) || !rec.Read(propFlags) || !rec.Read(propDataLen))
					break;
				if (propDataLen > rec.Remaining())
					break;

				CBinReader pval(rec.Ptr(), propDataLen);
				rec.Skip(propDataLen);

				const std::string pUpper = ToUpperStr(propName);

				if (propType == LT_PT_STRING)
				{
					std::string strVal;
					if (pval.ReadLTString(strVal))
					{
						if (pUpper == "NAME")
							objName = strVal;
						else if (isSkyPointer && pUpper == "SKYOBJECTNAME")
							skyTargetName = strVal;
						else if (canBeWorldModel && pUpper == "BLENDMODE")
						{
							const std::string bm = ToUpperStr(strVal);
							if (bm == "TRANSLUCENT")
								wmMeta.translucent = true;
							else if (bm == "ADDITIVE")
							{
								wmMeta.translucent = true;
								wmMeta.additive = true;
							}
						}
						else if (isPolyGrid)
						{
							if (pUpper == "SPRITESURFACENAME") pg.spriteSurfaceName = strVal;
							else if (pUpper == "ENVMAPNAME") pg.envMapName = strVal;
							else if (pUpper == "DAMPENIMAGE") pg.dampenImage = strVal;
							else if (pUpper == "MODIFIER1") pg.modifierNames[0] = strVal;
							else if (pUpper == "MODIFIER2") pg.modifierNames[1] = strVal;
							else if (pUpper == "MODIFIER3") pg.modifierNames[2] = strVal;
							else if (pUpper == "MODIFIER4") pg.modifierNames[3] = strVal;
						}
					}
				}
				else if (propType == LT_PT_VECTOR || propType == LT_PT_COLOR)
				{
					float x = 0.0f, y = 0.0f, z = 0.0f;
					if (pval.Read(x) && pval.Read(y) && pval.Read(z))
					{
						if (pUpper == "POS")
						{
							objPos.Init(x, y, z);
							hasPos = true;
						}
						else if (isWorldProps && pUpper == "FOGCOLOR")
						{
							const uint32_t ir = (uint32_t)LTCLAMP((int)x, 0, 255);
							const uint32_t ig = (uint32_t)LTCLAMP((int)y, 0, 255);
							const uint32_t ib = (uint32_t)LTCLAMP((int)z, 0, 255);
							world.fogColor = (ir << 16) | (ig << 8) | ib;
						}
						else if (isPolyGrid)
						{
							if (pUpper == "DIMS") pg.dims.Init(x, y, z);
							else if (pUpper == "COLOR1") pg.color1.Init(x, y, z);
							else if (pUpper == "COLOR2") pg.color2.Init(x, y, z);
						}
						else if (isPolyGridMod && pUpper == "DIMS")
						{
							pgMod.dims.Init(x, y, z);
						}
					}
				}
				else if (propType == LT_PT_REAL)
				{
					float f = 0.0f;
					if (pval.Read(f))
					{
						if (isWorldProps)
						{
							if (pUpper == "FARZ" && f > 100.0f) world.farZ = f;
							else if (pUpper == "FOGNEARZ") world.fogNearZ = f;
							else if (pUpper == "FOGFARZ") world.fogFarZ = f;
							else if (pUpper == "SKYFOGNEARZ") world.skyFogNearZ = f;
							else if (pUpper == "SKYFOGFARZ") world.skyFogFarZ = f;
						}
						else if (isPolyGrid)
						{
							if (pUpper == "XSCALEMIN") pg.xScaleMin = f;
							else if (pUpper == "XSCALEMAX") pg.xScaleMax = f;
							else if (pUpper == "YSCALEMIN") pg.yScaleMin = f;
							else if (pUpper == "YSCALEMAX") pg.yScaleMax = f;
							else if (pUpper == "XSCALEDURATION") pg.xScaleDuration = f;
							else if (pUpper == "YSCALEDURATION") pg.yScaleDuration = f;
							else if (pUpper == "XPAN") pg.xPan = f;
							else if (pUpper == "YPAN") pg.yPan = f;
							else if (pUpper == "ALPHA") pg.alpha = f;
							else if (pUpper == "BASEREFLECTION") pg.baseReflection = f;
							else if (pUpper == "VOLUMEIOR") pg.volumeIOR = f;
							else if (pUpper == "TIMESCALE") pg.timeScale = f;
							else if (pUpper == "DAMPENSCALE") pg.dampenScale = f;
							else if (pUpper == "SPRINGCOEFF") pg.springCoeff = f;
							else if (pUpper == "MODELDISPLACE") pg.modelDisplace = f;
							else if (pUpper == "MINFRAMERATE") pg.minFrameRate = f;
						}
						else if (isPolyGridMod)
						{
							if (pUpper == "ACCELAMOUNT") pgMod.accelAmount = f;
						}
						else if (canBeWorldModel && pUpper == "ALPHA")
						{
							wmMeta.hasAlpha = true;
							wmMeta.alpha = f;
						}
					}
				}
				else if (propType == LT_PT_LONGINT || propType == LT_PT_FLAGS)
				{
					int32_t raw = 0;
					if (pval.Read(raw))
					{
						const int32_t iv = DecodeLongIntOrFloat(raw);
						if (isPolyGrid)
						{
							if (pUpper == "NUMPOLIESX" && iv >= 2) pg.numPoliesX = (uint32_t)iv;
							else if (pUpper == "NUMPOLIESY" && iv >= 2) pg.numPoliesY = (uint32_t)iv;
							else if (pUpper == "SURFACETYPE" && iv >= 0) pg.surfaceType = (uint8_t)iv;
							else if (pUpper == "RING1RATE") pg.ringRates[0] = (uint8_t)LTCLAMP(iv, 0, 255);
							else if (pUpper == "RING2RATE") pg.ringRates[1] = (uint8_t)LTCLAMP(iv, 0, 255);
							else if (pUpper == "RING3RATE") pg.ringRates[2] = (uint8_t)LTCLAMP(iv, 0, 255);
							else if (pUpper == "RING4RATE") pg.ringRates[3] = (uint8_t)LTCLAMP(iv, 0, 255);
							else if (pUpper == "NUMSTARTUPFRAMES" && iv >= 0) pg.numStartupFrames = (uint32_t)iv;
						}
						else if (isPolyGridMod)
						{
							if (pUpper == "NUMACCELPOINTS" && iv >= 0) pgMod.numAccelPoints = (uint32_t)iv;
						}
					}
				}
				else if (propType == LT_PT_BOOL)
				{
					uint8_t b = 0;
					if (pval.Read(b))
					{
						if (isWorldProps)
						{
							if (pUpper == "FOGENABLE") world.fogEnabled = (b != 0);
							else if (pUpper == "SKYFOGENABLE") world.skyFogEnabled = (b != 0);
						}
						else if (isPolyGrid)
						{
							if (pUpper == "ADDITIVE") pg.additive = (b != 0);
							else if (pUpper == "MULTIPLY") pg.multiply = (b != 0);
							else if (pUpper == "FRESNEL") pg.fresnel = (b != 0);
							else if (pUpper == "RENDEREARLY") pg.renderEarly = (b != 0);
							else if (pUpper == "BACKFACECULL") pg.backfaceCull = (b != 0);
							else if (pUpper == "NORMALMAPSPRITE") pg.normalMapSprite = (b != 0);
						}
						else if (isPolyGridMod)
						{
							if (pUpper == "STARTENABLED") pgMod.startEnabled = (b != 0);
						}
						else if (canBeWorldModel)
						{
							if (pUpper == "VISIBLE") { wmMeta.hasVisible = true; wmMeta.visible = (b != 0); }
							else if (pUpper == "STARTHIDDEN") wmMeta.startHidden = (b != 0);
							else if (pUpper == "TRANSLUCENT") wmMeta.translucent = (b != 0);
							else if (pUpper == "FOGDISABLE") wmMeta.fogDisable = (b != 0);
						}
					}
				}
				else if (propType == LT_PT_ROTATION)
				{
					float rx = 0.0f, ry = 0.0f, rz = 0.0f, rw = 0.0f;
					if (pval.Read(rx) && pval.Read(ry) && pval.Read(rz))
					{
						pval.Read(rw);
						objEuler.Init(rx, ry, rz);
					}
				}
			}

			if (canBeWorldModel && !objName.empty())
			{
				if (wmMeta.startHidden || (wmMeta.hasAlpha && wmMeta.alpha <= 0.001f) || IsHiddenWorldModelClass(classUpper))
					wmMeta.visible = false;
				outWMMeta[ToUpperStr(objName)] = wmMeta;
			}
			else if (isPolyGrid && hasPos)
			{
				pg.name = objName.empty() ? "PolyGrid" : objName;
				pg.pos = objPos;
				pg.euler = objEuler;
				world.polyGrids.push_back(pg);
			}
			else if (isPolyGridMod && !objName.empty() && hasPos)
			{
				pgMod.name = objName;
				pgMod.pos = objPos;
				pgModifiers[ToUpperStr(objName)] = pgMod;
			}
			else if (isSkyPointer && !skyTargetName.empty())
			{
				skyPointers.push_back(ToUpperStr(skyTargetName));
			}
			else if ((isCamera || isSpawn) && hasPos)
			{
				SDatViewpoint vp;
				vp.name = objName.empty() ? className : objName;
				vp.className = className;
				vp.pos = objPos;
				if (isSpawn)
					vp.pos.y += 56.0f; // Eye height above spawn floor
				EulerToYawPitch(objEuler, vp.yaw, vp.pitch);
				if (isCamera)
					cameras.push_back(vp);
				else
					spawns.push_back(vp);
			}
		}

		for (size_t i = 0; i < world.polyGrids.size(); ++i)
		{
			SDatPolyGrid &pg = world.polyGrids[i];
			for (int m = 0; m < 4; ++m)
			{
				if (pg.modifierNames[m].empty())
					continue;
				auto it = pgModifiers.find(ToUpperStr(pg.modifierNames[m]));
				if (it != pgModifiers.end())
					pg.modifiers.push_back(it->second);
			}
		}

		for (size_t i = 0; i < skyPointers.size(); ++i)
		{
			auto it = outWMMeta.find(skyPointers[i]);
			if (it != outWMMeta.end())
				it->second.isSky = true;
		}

		world.viewpoints.insert(world.viewpoints.end(), cameras.begin(), cameras.end());
		world.viewpoints.insert(world.viewpoints.end(), spawns.begin(), spawns.end());
		return true;
	}

	bool ParseRenderTree(
		CBinReader &r,
		std::vector<SDatRenderBlock> &outBlocks,
		SDatWorld &stats,
		std::string &outError)
	{
		uint32_t nNodes = 0;
		if (!r.Read(nNodes) || nNodes > 2000000u)
		{
			outError = "RenderTree node count is invalid or corrupt.";
			return false;
		}

		outBlocks.clear();
		outBlocks.resize(nNodes);

		std::vector<uint8_t> compressedLM;
		std::vector<uint8_t> decompScratch(LIGHTMAP_MAX_TOTAL_PIXELS * 3u);

		for (uint32_t ni = 0; ni < nNodes; ++ni)
		{
			SDatRenderBlock &blk = outBlocks[ni];
			uint32_t nSections = 0;
			if (!r.Read(blk.center.x) || !r.Read(blk.center.y) || !r.Read(blk.center.z) ||
				!r.Read(blk.halfDims.x) || !r.Read(blk.halfDims.y) || !r.Read(blk.halfDims.z) ||
				!r.Read(nSections))
			{
				outError = "Unexpected EOF reading render block header.";
				return false;
			}

			blk.boundsMin = blk.center - blk.halfDims;
			blk.boundsMax = blk.center + blk.halfDims;

			if (nSections > 200000u)
			{
				outError = "Render block section count is corrupt.";
				return false;
			}

			blk.sections.resize(nSections);
			uint32_t nIndexOffset = 0;

			for (uint32_t si = 0; si < nSections; ++si)
			{
				SDatSection &sec = blk.sections[si];
				if (!r.ReadLTString(sec.tex0) || !r.ReadLTString(sec.tex1))
				{
					outError = "Unexpected EOF reading section texture names.";
					return false;
				}
				if (!r.Read(sec.shader) || !r.Read(sec.triCount))
				{
					outError = "Unexpected EOF reading section shader.";
					return false;
				}
				if (!r.ReadLTString(sec.texEffect))
				{
					outError = "Unexpected EOF reading section texture effect.";
					return false;
				}

				sec.startIndex = nIndexOffset;
				nIndexOffset += sec.triCount * 3u;

				uint32_t lmDataSize = 0;
				if (!r.Read(sec.lmWidth) || !r.Read(sec.lmHeight) || !r.Read(lmDataSize))
				{
					outError = "Unexpected EOF reading section lightmap header.";
					return false;
				}

				if (lmDataSize > 0)
				{
					if (lmDataSize > r.Remaining())
					{
						outError = "Lightmap payload exceeds file bounds.";
						return false;
					}
					compressedLM.resize(lmDataSize);
					if (!r.ReadBytes(compressedLM.data(), lmDataSize))
						return false;

					if (sec.lmWidth > 0 && sec.lmHeight > 0 &&
						sec.lmWidth <= LIGHTMAP_MAX_PIXELS_I && sec.lmHeight <= LIGHTMAP_MAX_PIXELS_I)
					{
						if (DecompressLMData(compressedLM.data(), lmDataSize, decompScratch.data()))
						{
							const size_t rgbBytes = (size_t)sec.lmWidth * (size_t)sec.lmHeight * 3u;
							sec.lmRGB.assign(decompScratch.begin(), decompScratch.begin() + rgbBytes);
							++stats.totalLightmaps;
						}
					}
				}
			}

			// Vertices
			uint32_t nVerts = 0;
			if (!r.Read(nVerts) || nVerts > 500000u)
			{
				outError = "Unexpected vertex count in render block.";
				return false;
			}
			if (nVerts > 0)
			{
				if ((size_t)nVerts * sizeof(SRawDiskVertex) > r.Remaining())
				{
					outError = "Vertex buffer exceeds file bounds.";
					return false;
				}
				const SRawDiskVertex *pSrcVerts = reinterpret_cast<const SRawDiskVertex*>(r.Ptr());
				r.Skip((size_t)nVerts * sizeof(SRawDiskVertex));

				blk.vertices.resize(nVerts);
				for (uint32_t vi = 0; vi < nVerts; ++vi)
				{
					SDatVertex &dv = blk.vertices[vi];
					const SRawDiskVertex &sv = pSrcVerts[vi];
					dv.x = sv.px;
					dv.y = sv.py;
					dv.z = sv.pz;
					// CPCRenderVert stores RGBA_MAKE; D3D9 D3DFVF_DIFFUSE uses D3DCOLOR (A<<24 | R<<16 | G<<8 | B), same bit layout.
					dv.color = sv.color;
					dv.u0 = sv.u0;
					dv.v0 = sv.v0;
					dv.u1 = sv.u1;
					dv.v1 = sv.v1;
				}
			}

			// Triangles + compute per-section vertex spans
			uint32_t nTris = 0;
			if (!r.Read(nTris) || nTris > 500000u)
			{
				outError = "Unexpected triangle count in render block.";
				return false;
			}
			if (nTris > 0)
			{
				if ((size_t)nTris * 16u > r.Remaining())
				{
					outError = "Index buffer exceeds file bounds.";
					return false;
				}
				blk.indices.resize((size_t)nTris * 3u);

				size_t secIdx = 0;
				uint32_t secLeft = (secIdx < blk.sections.size()) ? blk.sections[secIdx].triCount : 0;
				uint32_t minV = nVerts;
				uint32_t maxV = 0;

				for (uint32_t ti = 0; ti < nTris; ++ti)
				{
					uint32_t i0 = 0, i1 = 0, i2 = 0, polyIdx = 0;
					r.Read(i0);
					r.Read(i1);
					r.Read(i2);
					r.Read(polyIdx);

					if (i0 >= nVerts || i1 >= nVerts || i2 >= nVerts)
					{
						outError = "Out-of-range triangle vertex index.";
						return false;
					}

					blk.indices[ti * 3 + 0] = (uint16_t)i0;
					blk.indices[ti * 3 + 1] = (uint16_t)i1;
					blk.indices[ti * 3 + 2] = (uint16_t)i2;

					minV = (std::min)(minV, (std::min)(i0, (std::min)(i1, i2)));
					maxV = (std::max)(maxV, (std::max)(i0, (std::max)(i1, i2)));

					while (secLeft == 0 && secIdx + 1 < blk.sections.size())
					{
						++secIdx;
						secLeft = blk.sections[secIdx].triCount;
					}
					if (secLeft > 0)
					{
						--secLeft;
						if (secLeft == 0 && secIdx < blk.sections.size())
						{
							blk.sections[secIdx].startVertex = minV;
							blk.sections[secIdx].vertexCount = (maxV >= minV) ? ((maxV - minV) + 1u) : 0u;
							++secIdx;
							minV = nVerts;
							maxV = 0;
							if (secIdx < blk.sections.size())
								secLeft = blk.sections[secIdx].triCount;
						}
					}
				}
			}

			stats.totalVertices += nVerts;
			stats.totalTriangles += nTris;
			stats.totalSections += nSections;

			// Sky portals
			uint32_t nSkyPortals = 0;
			if (!r.Read(nSkyPortals))
				return false;
			blk.hasSkyPortals = (nSkyPortals > 0);
			if (blk.hasSkyPortals)
				stats.hasAnySkyPortals = true;
			for (uint32_t spi = 0; spi < nSkyPortals; ++spi)
			{
				uint8_t vc = 0;
				if (!r.Read(vc) || !r.Skip((size_t)vc * 12u + 16u))
					return false;
			}

			// Occluders
			uint32_t nOccluders = 0;
			if (!r.Read(nOccluders))
				return false;
			for (uint32_t oci = 0; oci < nOccluders; ++oci)
			{
				uint8_t vc = 0;
				if (!r.Read(vc) || !r.Skip((size_t)vc * 12u + 20u))
					return false;
			}

			// LightGroups (base viewer skips dynamic lightgroup sub-maps)
			uint32_t nLightGroups = 0;
			if (!r.Read(nLightGroups))
				return false;
			for (uint32_t lgi = 0; lgi < nLightGroups; ++lgi)
			{
				std::string lgName;
				if (!r.ReadLTString(lgName) || !r.Skip(12u))
					return false;
				uint32_t nIntensityBytes = 0;
				if (!r.Read(nIntensityBytes) || !r.Skip(nIntensityBytes))
					return false;
				uint32_t nSectionLMs = 0;
				if (!r.Read(nSectionLMs))
					return false;
				for (uint32_t slm = 0; slm < nSectionLMs; ++slm)
				{
					uint32_t nSubLMs = 0;
					if (!r.Read(nSubLMs))
						return false;
					for (uint32_t sub = 0; sub < nSubLMs; ++sub)
					{
						uint32_t subDataSize = 0;
						if (!r.Skip(16u) || !r.Read(subDataSize) || !r.Skip(subDataSize))
							return false;
					}
				}
			}

			// Child flags + 2 child indices
			if (!r.Skip(1u + 8u))
				return false;
		}

		return true;
	}
}

bool LoadDatWorld(const char *pszPath, SDatWorld &outWorld, std::string &outError)
{
	outWorld = SDatWorld();
	outError.clear();

	if (!pszPath || !pszPath[0])
	{
		outError = "No .dat file path specified.";
		return false;
	}

	FILE *fp = fopen(pszPath, "rb");
	if (!fp)
	{
		outError = std::string("Cannot open file: ") + pszPath;
		return false;
	}

	fseek(fp, 0, SEEK_END);
	const long fileLenLong = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (fileLenLong <= 64)
	{
		fclose(fp);
		outError = "File is too small to be a valid LithTech .dat file.";
		return false;
	}

	std::vector<uint8_t> buf((size_t)fileLenLong);
	const size_t nRead = fread(buf.data(), 1, buf.size(), fp);
	fclose(fp);
	if (nRead != buf.size())
	{
		outError = "Failed reading .dat file contents.";
		return false;
	}

	outWorld.datPath = pszPath;
	CBinReader r(buf.data(), buf.size());

	uint32_t version = 0;
	uint32_t objPos = 0, blindPos = 0, lgPos = 0, physPos = 0, partPos = 0, renderPos = 0;
	if (!r.Read(version) ||
		!r.Read(objPos) || !r.Read(blindPos) || !r.Read(lgPos) ||
		!r.Read(physPos) || !r.Read(partPos) || !r.Read(renderPos))
	{
		outError = "Truncated .dat file header.";
		return false;
	}

	if (version != k_ExpectedDatVersion)
	{
		char msg[256];
		sprintf(msg,
			"Unsupported .dat version %u (expected standard compiled LithTech Jupiter version 85).\r\n"
			"DatViewer previews uncompressed v85 .dat maps compiled by WorldPacker/WinPacker.",
			(unsigned)version);
		outError = msg;
		return false;
	}

	// Skip 8 uint32 header padding fields
	if (!r.Skip(8u * sizeof(uint32_t)))
	{
		outError = "Truncated .dat header padding.";
		return false;
	}

	// World info string (32-bit length + chars)
	uint32_t infoLen = 0;
	if (!r.Read(infoLen) || infoLen > r.Remaining())
	{
		outError = "Invalid world info string length.";
		return false;
	}
	if (infoLen > 0)
	{
		outWorld.worldInfoString.assign(reinterpret_cast<const char*>(r.Ptr()), infoLen);
		r.Skip(infoLen);
	}

	if (!r.Read(outWorld.extentsMin.x) || !r.Read(outWorld.extentsMin.y) || !r.Read(outWorld.extentsMin.z) ||
		!r.Read(outWorld.extentsMax.x) || !r.Read(outWorld.extentsMax.y) || !r.Read(outWorld.extentsMax.z) ||
		!r.Read(outWorld.worldOffset.x) || !r.Read(outWorld.worldOffset.y) || !r.Read(outWorld.worldOffset.z))
	{
		outError = "Truncated world extents/offset.";
		return false;
	}

	ParseWorldInfoStringSettings(outWorld.worldInfoString, outWorld);

	std::unordered_map<std::string, SWorldModelObjMeta> wmMetaMap;
	if (objPos > 0 && r.Seek(objPos))
	{
		ParseObjectsSection(r, outWorld, wmMetaMap);
	}

	if (renderPos == 0 || !r.Seek(renderPos))
	{
		outError = "Invalid render data offset in .dat header.";
		return false;
	}

	if (!ParseRenderTree(r, outWorld.mainBlocks, outWorld, outError))
		return false;

	uint32_t nWorldModels = 0;
	if (!r.Read(nWorldModels) || nWorldModels > 100000u)
	{
		outError = "Invalid WorldModel count in render data.";
		return false;
	}

	outWorld.worldModels.resize(nWorldModels);
	for (uint32_t wi = 0; wi < nWorldModels; ++wi)
	{
		SDatWorldModel &wm = outWorld.worldModels[wi];
		if (!r.ReadLTString(wm.name))
		{
			outError = "Unexpected EOF reading WorldModel name.";
			return false;
		}
		if (!ParseRenderTree(r, wm.blocks, outWorld, outError))
			return false;

		uint32_t dummyChildCount = 0;
		if (!r.Read(dummyChildCount))
		{
			outError = "Unexpected EOF after WorldModel render tree.";
			return false;
		}

		if (!wm.blocks.empty())
		{
			wm.boundsMin = wm.blocks[0].boundsMin;
			wm.boundsMax = wm.blocks[0].boundsMax;
			for (size_t bi = 1; bi < wm.blocks.size(); ++bi)
			{
				VEC_MIN(wm.boundsMin, wm.boundsMin, wm.blocks[bi].boundsMin);
				VEC_MAX(wm.boundsMax, wm.boundsMax, wm.blocks[bi].boundsMax);
			}
			wm.center = (wm.boundsMin + wm.boundsMax) * 0.5f;
		}

		const std::string nameUpper = ToUpperStr(wm.name);
		auto it = wmMetaMap.find(nameUpper);
		if (it != wmMetaMap.end())
		{
			wm.visible = it->second.visible;
			wm.isSky = it->second.isSky;
			wm.translucent = it->second.translucent;
			wm.additive = it->second.additive;
			wm.fogDisable = it->second.fogDisable;
		}
		if (nameUpper.find("DEMOSKY") != std::string::npos || nameUpper.find("SKYBOX") != std::string::npos)
		{
			wm.isSky = true;
		}
		if (nameUpper.find("CNULLOBJECT") != std::string::npos)
		{
			wm.visible = false;
		}
		if (!wm.isSky && !WorldModelHasRenderableTexture(wm))
		{
			wm.visible = false;
		}
	}

	// Ensure at least one fallback camera viewpoint near center/slightly elevated
	SDatViewpoint centerVp;
	centerVp.name = "Map Center";
	centerVp.className = "Fallback";
	if (!outWorld.mainBlocks.empty())
	{
		centerVp.pos = outWorld.mainBlocks[0].center;
		centerVp.pos.y += outWorld.mainBlocks[0].halfDims.y * 0.25f;
	}
	else
	{
		centerVp.pos = (outWorld.extentsMin + outWorld.extentsMax) * 0.5f;
	}
	outWorld.viewpoints.push_back(centerVp);

	return true;
}

namespace
{
	void AppendBytes(std::vector<uint8_t> &dst, const void *pSrc, size_t nBytes)
	{
		if (nBytes == 0)
			return;
		const uint8_t *p = reinterpret_cast<const uint8_t*>(pSrc);
		dst.insert(dst.end(), p, p + nBytes);
	}

	template <typename T>
	void AppendPod(std::vector<uint8_t> &dst, const T &val)
	{
		AppendBytes(dst, &val, sizeof(T));
	}

	void AppendLTString(std::vector<uint8_t> &dst, const std::string &s)
	{
		const uint16_t len = (uint16_t)(std::min<size_t>)(s.size(), 65535u);
		AppendPod(dst, len);
		if (len > 0)
			AppendBytes(dst, s.data(), len);
	}
}

bool PatchDatPolyGridEnvMaps(
	const char *pszDatPath,
	const std::vector<SDatPolyGridEnvPatch> &patches,
	bool createBackupOnce,
	std::string &outError)
{
	outError.clear();
	if (!pszDatPath || !pszDatPath[0])
	{
		outError = "No .dat file path specified for patching.";
		return false;
	}

	std::unordered_map<int32_t, std::string> patchMap;
	for (size_t i = 0; i < patches.size(); ++i)
	{
		if (patches[i].polyGridIndex >= 0)
			patchMap[patches[i].polyGridIndex] = patches[i].envMapName;
	}
	if (patchMap.empty())
	{
		outError = "No valid PolyGrid patch entries provided.";
		return false;
	}

	FILE *fp = fopen(pszDatPath, "rb");
	if (!fp)
	{
		outError = std::string("Cannot open .dat file for reading: ") + pszDatPath;
		return false;
	}
	fseek(fp, 0, SEEK_END);
	const long fileLenLong = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (fileLenLong <= 64)
	{
		fclose(fp);
		outError = "Invalid or truncated .dat file.";
		return false;
	}

	std::vector<uint8_t> buf((size_t)fileLenLong);
	const size_t nRead = fread(buf.data(), 1, buf.size(), fp);
	fclose(fp);
	if (nRead != buf.size())
	{
		outError = "Failed reading .dat file contents.";
		return false;
	}

	CBinReader r(buf.data(), buf.size());
	uint32_t version = 0;
	uint32_t offsets[6] = { 0 }; // objPos, blindPos, lgPos, physPos, partPos, renderPos
	if (!r.Read(version))
	{
		outError = "Truncated .dat header.";
		return false;
	}
	for (int i = 0; i < 6; ++i)
	{
		if (!r.Read(offsets[i]))
		{
			outError = "Truncated .dat header offsets.";
			return false;
		}
	}
	if (version != k_ExpectedDatVersion)
	{
		outError = "Only compiled v85 .dat files can be patched.";
		return false;
	}

	const uint32_t objPos = offsets[0];
	if (objPos == 0 || objPos >= buf.size() || !r.Seek(objPos))
	{
		outError = "Invalid Object section offset in .dat header.";
		return false;
	}

	uint32_t nObjects = 0;
	if (!r.Read(nObjects))
	{
		outError = "Truncated Object count in .dat.";
		return false;
	}

	std::vector<uint8_t> newObjects;
	newObjects.reserve((buf.size() > objPos) ? (std::min<size_t>)(buf.size() - objPos + 4096u, 8u * 1024u * 1024u) : 4096u);
	AppendPod(newObjects, nObjects);

	int32_t curPolyGridIdx = 0;
	size_t appliedCount = 0;

	for (uint32_t oi = 0; oi < nObjects; ++oi)
	{
		uint16_t objDataLen = 0;
		if (!r.Read(objDataLen) || objDataLen > r.Remaining())
		{
			outError = "Corrupted object entry in .dat Objects section.";
			return false;
		}
		const uint8_t *pObjBody = r.Ptr();
		r.Skip(objDataLen);

		CBinReader probe(pObjBody, objDataLen);
		std::string className;
		uint32_t nProps = 0;
		bool isPatchedTarget = false;
		std::string targetEnvName;

		if (probe.ReadLTString(className) && probe.Read(nProps) && ToUpperStr(className) == "POLYGRID")
		{
			bool hasPos = false;
			for (uint32_t pi = 0; pi < nProps; ++pi)
			{
				std::string propName;
				uint8_t propType = 0;
				uint32_t propFlags = 0;
				uint16_t propDataLen = 0;
				if (!probe.ReadLTString(propName) || !probe.Read(propType) || !probe.Read(propFlags) || !probe.Read(propDataLen) || propDataLen > probe.Remaining())
					break;
				if (propType == LT_PT_VECTOR && propDataLen >= 12 && ToUpperStr(propName) == "POS")
					hasPos = true;
				probe.Skip(propDataLen);
			}

			if (hasPos)
			{
				auto it = patchMap.find(curPolyGridIdx);
				++curPolyGridIdx;
				if (it != patchMap.end())
				{
					isPatchedTarget = true;
					targetEnvName = it->second;
				}
			}
		}

		if (!isPatchedTarget)
		{
			AppendPod(newObjects, objDataLen);
			AppendBytes(newObjects, pObjBody, objDataLen);
			continue;
		}

		if (targetEnvName.size() > 60000u)
		{
			outError = "EnvMapName path is too long for .dat property.";
			return false;
		}

		CBinReader rec(pObjBody, objDataLen);
		std::string clsName2;
		uint32_t origProps = 0;
		rec.ReadLTString(clsName2);
		rec.Read(origProps);

		std::vector<uint8_t> newObjBody;
		newObjBody.reserve(objDataLen + targetEnvName.size() + 32u);
		AppendLTString(newObjBody, clsName2);
		const size_t nPropsByteOff = newObjBody.size();
		AppendPod(newObjBody, origProps);

		bool replacedExisting = false;
		uint32_t writtenProps = 0;
		for (uint32_t pi = 0; pi < origProps; ++pi)
		{
			std::string propName;
			uint8_t propType = 0;
			uint32_t propFlags = 0;
			uint16_t propDataLen = 0;
			if (!rec.ReadLTString(propName) || !rec.Read(propType) || !rec.Read(propFlags) || !rec.Read(propDataLen) || propDataLen > rec.Remaining())
			{
				outError = "Corrupted PolyGrid property while patching .dat.";
				return false;
			}
			const uint8_t *pPropVal = rec.Ptr();
			rec.Skip(propDataLen);

			AppendLTString(newObjBody, propName);
			AppendPod(newObjBody, propType);
			AppendPod(newObjBody, propFlags);

			if (propType == LT_PT_STRING && ToUpperStr(propName) == "ENVMAPNAME")
			{
				const uint16_t newStrLen = (uint16_t)targetEnvName.size();
				const uint16_t newPropLen = (uint16_t)(sizeof(uint16_t) + newStrLen);
				AppendPod(newObjBody, newPropLen);
				AppendPod(newObjBody, newStrLen);
				AppendBytes(newObjBody, targetEnvName.data(), newStrLen);
				replacedExisting = true;
			}
			else
			{
				AppendPod(newObjBody, propDataLen);
				AppendBytes(newObjBody, pPropVal, propDataLen);
			}
			++writtenProps;
		}

		if (!replacedExisting)
		{
			AppendLTString(newObjBody, "EnvMapName");
			const uint8_t strType = (uint8_t)LT_PT_STRING;
			const uint32_t zeroFlags = 0u;
			const uint16_t newStrLen = (uint16_t)targetEnvName.size();
			const uint16_t newPropLen = (uint16_t)(sizeof(uint16_t) + newStrLen);
			AppendPod(newObjBody, strType);
			AppendPod(newObjBody, zeroFlags);
			AppendPod(newObjBody, newPropLen);
			AppendPod(newObjBody, newStrLen);
			AppendBytes(newObjBody, targetEnvName.data(), newStrLen);
			++writtenProps;
		}

		memcpy(newObjBody.data() + nPropsByteOff, &writtenProps, sizeof(uint32_t));
		if (newObjBody.size() > 65535u)
		{
			outError = "Patched PolyGrid object exceeds 64KB .dat object record limit.";
			return false;
		}
		const uint16_t newObjLen = (uint16_t)newObjBody.size();
		AppendPod(newObjects, newObjLen);
		AppendBytes(newObjects, newObjBody.data(), newObjBody.size());
		++appliedCount;
	}

	if (appliedCount == 0)
	{
		outError = "No matching PolyGrid objects found inside .dat Objects section.";
		return false;
	}

	const size_t oldObjEnd = r.Tell();
	if (oldObjEnd > buf.size())
	{
		outError = "Objects section exceeded .dat file size.";
		return false;
	}

	const size_t oldObjSize = oldObjEnd - objPos;
	const int64_t delta = (int64_t)newObjects.size() - (int64_t)oldObjSize;
	const int64_t totalNewSize64 = (int64_t)buf.size() + delta;
	if (totalNewSize64 <= 64 || totalNewSize64 > (int64_t)0xFFFFFFFFu)
	{
		outError = "Patched .dat file size is out of valid 32-bit range.";
		return false;
	}

	for (int i = 1; i < 6; ++i)
	{
		if (offsets[i] != 0)
		{
			if ((size_t)offsets[i] < oldObjEnd || (size_t)offsets[i] > buf.size())
			{
				outError = "Unexpected section layout in .dat header; aborting patch safely.";
				return false;
			}
			const int64_t adjusted = (int64_t)offsets[i] + delta;
			if (adjusted < 0 || adjusted > (int64_t)0xFFFFFFFFu)
			{
				outError = "Adjusted .dat header offset overflow.";
				return false;
			}
			offsets[i] = (uint32_t)adjusted;
		}
	}

	if (createBackupOnce)
	{
		const std::string bakPath = std::string(pszDatPath) + ".bak";
		if (GetFileAttributesA(bakPath.c_str()) == INVALID_FILE_ATTRIBUTES)
		{
			if (!CopyFileA(pszDatPath, bakPath.c_str(), TRUE))
			{
				outError = "Failed creating backup file (.dat.bak) before patching.";
				return false;
			}
		}
	}

	std::vector<uint8_t> headerPrefix(buf.begin(), buf.begin() + objPos);
	for (int i = 1; i < 6; ++i)
	{
		memcpy(headerPrefix.data() + sizeof(uint32_t) + (size_t)i * sizeof(uint32_t), &offsets[i], sizeof(uint32_t));
	}

	const std::string tmpPath = std::string(pszDatPath) + ".tmp_patch";
	FILE *outFp = fopen(tmpPath.c_str(), "wb");
	if (!outFp)
	{
		outError = std::string("Cannot open temp file for writing patched .dat: ") + tmpPath;
		return false;
	}

	const size_t tailSize = buf.size() - oldObjEnd;
	const bool writeOk =
		(fwrite(headerPrefix.data(), 1, headerPrefix.size(), outFp) == headerPrefix.size()) &&
		(fwrite(newObjects.data(), 1, newObjects.size(), outFp) == newObjects.size()) &&
		(tailSize == 0 || fwrite(buf.data() + oldObjEnd, 1, tailSize, outFp) == tailSize) &&
		(fflush(outFp) == 0);
	fclose(outFp);

	if (!writeOk)
	{
		DeleteFileA(tmpPath.c_str());
		outError = "Disk write failed while writing patched .dat.";
		return false;
	}

	if (!MoveFileExA(tmpPath.c_str(), pszDatPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		DeleteFileA(tmpPath.c_str());
		outError = std::string("Failed replacing target .dat file (is it read-only or locked?): ") + pszDatPath;
		return false;
	}

	return true;
}
