#include "bdefs.h"
#include "DatRenderer.h"
#include "geomroutines.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
	const float k_DegToRad = 3.14159265358979323846f / 180.0f;
	const float k_TwoPi = 6.28318530717958647692f;

	enum EPolyGridSurfaceType
	{
		ePGSurface_PlasmaNormal = 0,
		ePGSurface_PlasmaFourRing = 1,
		ePGSurface_WaveProp = 2
	};

	struct SPolyGridVertex
	{
		float x, y, z;
		float nx, ny, nz;
		uint32_t color;
		float u0, v0;
	};
	const DWORD k_PolyGridFVF = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX1;

	static uint32_t ClosestPowerOf2(uint32_t v)
	{
		if (v <= 2u) return 2u;
		uint32_t bit = 1u << 16;
		while (bit > 0)
		{
			if (bit & v)
			{
				const uint32_t d1 = v - bit;
				if (d1 == 0 || bit >= 256u) return bit;
				const uint32_t d2 = (bit << 1) - v;
				return (d2 < d1) ? (bit << 1) : bit;
			}
			bit >>= 1;
		}
		return 2u;
	}

	static void BuildSinTable256(int8_t outSin[256])
	{
		static bool s_initted = false;
		static int8_t s_table[256];
		if (!s_initted)
		{
			const float scale = (k_TwoPi / 255.0f) * 3.0f;
			for (int i = 0; i < 256; ++i)
				s_table[i] = static_cast<int8_t>(sinf((float)i * scale) * 127.0f);
			s_initted = true;
		}
		memcpy(outSin, s_table, 256);
	}

	// Exact match for CFresnelTable::GenerateTable in runtime/render_a/src/sys/d3d/drawpolygrid.cpp
	static void BuildFresnelLUT(float volumeIOR, float baseReflection, uint32_t outLUT[1024])
	{
		const float clampedIOR = (std::max)(1.0003f, volumeIOR);
		const float iorRatio = clampedIOR / 1.0003f;
		const float iorRatioSqr = iorRatio * iorRatio;
		float cosA = 0.0f;
		const float cosInc = 1.0f / 1024.0f;
		for (int i = 0; i < 1024; ++i)
		{
			const float g = iorRatioSqr + cosA * cosA - 1.0f;
			const float gMc = g - cosA;
			const float gPc = g + cosA;
			float val = 1.0f;
			if (fabsf(gPc) > 1e-6f)
			{
				const float term1 = (gMc * gMc) / (2.0f * gPc * gPc);
				const float num2 = cosA * gPc - 1.0f;
				const float den2 = cosA * gMc + 1.0f;
				const float term2 = (fabsf(den2) > 1e-6f) ? (1.0f + (num2 * num2) / (den2 * den2)) : 1.0f;
				val = term1 * term2;
			}
			val = (std::max)(0.0f, (std::min)(1.0f, val + baseReflection));
			outLUT[i] = static_cast<uint32_t>(val * 255.0f) << 24;
			cosA += cosInc;
		}
	}

	struct SHudVertex
	{
		float x, y, z, rhw;
		uint32_t color;
		float u, v;
	};
	const DWORD k_HudFVF = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

	void MakeIdentityMatrix(D3DMATRIX &m)
	{
		memset(&m, 0, sizeof(m));
		m._11 = m._22 = m._33 = m._44 = 1.0f;
	}

	void MultiplyMatrices(const D3DMATRIX &a, const D3DMATRIX &b, D3DMATRIX &out)
	{
		D3DMATRIX res;
		for (int i = 0; i < 4; ++i)
		{
			for (int j = 0; j < 4; ++j)
			{
				res.m[i][j] =
					a.m[i][0] * b.m[0][j] +
					a.m[i][1] * b.m[1][j] +
					a.m[i][2] * b.m[2][j] +
					a.m[i][3] * b.m[3][j];
			}
		}
		out = res;
	}

	void BuildViewMatrixLH(
		const LTVector &pos,
		const LTVector &right,
		const LTVector &up,
		const LTVector &forward,
		D3DMATRIX &outView)
	{
		MakeIdentityMatrix(outView);
		outView._11 = right.x;   outView._12 = up.x;   outView._13 = forward.x;
		outView._21 = right.y;   outView._22 = up.y;   outView._23 = forward.y;
		outView._31 = right.z;   outView._32 = up.z;   outView._33 = forward.z;
		outView._41 = -pos.Dot(right);
		outView._42 = -pos.Dot(up);
		outView._43 = -pos.Dot(forward);
	}

	void BuildProjMatrixLH(float fovYDeg, float aspect, float nearZ, float farZ, D3DMATRIX &outProj)
	{
		memset(&outProj, 0, sizeof(outProj));
		const float clampedFov = (std::max)(10.0f, (std::min)(160.0f, fovYDeg));
		const float f = 1.0f / tanf(0.5f * clampedFov * k_DegToRad);
		const float q = farZ / (farZ - nearZ);
		outProj._11 = f / ((aspect > 0.001f) ? aspect : 1.0f);
		outProj._22 = f;
		outProj._33 = q;
		outProj._34 = 1.0f;
		outProj._43 = -q * nearZ;
	}
}

void SDatCameraState::GetBasis(LTVector &outRight, LTVector &outUp, LTVector &outForward) const
{
	const float cy = cosf(yaw);
	const float sy = sinf(yaw);
	const float cp = cosf(pitch);
	const float sp = sinf(pitch);

	outForward.Init(cp * sy, sp, cp * cy);
	outForward.Norm();

	// LTVector::Cross(b) computes (b x a), so forward.Cross(worldUp) gives +Right (standard LH frame, det = +1).
	const LTVector worldUp(0.0f, 1.0f, 0.0f);
	outRight = outForward.Cross(worldUp);
	if (outRight.MagSqr() < 1e-6f)
		outRight.Init(1.0f, 0.0f, 0.0f);
	else
		outRight.Norm();

	// right.Cross(forward) gives standard +Up via LTVector::Cross.
	outUp = outRight.Cross(outForward);
	outUp.Norm();
}

CDatRenderer::CDatRenderer()
	: m_hWnd(NULL)
	, m_pD3D(NULL)
	, m_pDevice(NULL)
	, m_pWorld(NULL)
	, m_pFontTex(NULL)
	, m_nLastDrawnTris(0)
{
	memset(&m_PP, 0, sizeof(m_PP));
	memset(m_Glyphs, 0, sizeof(m_Glyphs));
}

CDatRenderer::~CDatRenderer()
{
	Term();
}

bool CDatRenderer::Init(HWND hWnd)
{
	Term();
	m_hWnd = hWnd;
	m_pD3D = Direct3DCreate9(D3D_SDK_VERSION);
	if (!m_pD3D)
		return false;

	if (!CreateDevice(hWnd))
	{
		m_pD3D->Release();
		m_pD3D = NULL;
		return false;
	}

	BuildFontAtlas();
	return true;
}

bool CDatRenderer::CreateDevice(HWND hWnd)
{
	RECT rc;
	GetClientRect(hWnd, &rc);
	const UINT w = (UINT)((std::max)(1L, rc.right - rc.left));
	const UINT h = (UINT)((std::max)(1L, rc.bottom - rc.top));

	memset(&m_PP, 0, sizeof(m_PP));
	m_PP.Windowed = TRUE;
	m_PP.SwapEffect = D3DSWAPEFFECT_DISCARD;
	m_PP.BackBufferWidth = w;
	m_PP.BackBufferHeight = h;
	m_PP.BackBufferFormat = D3DFMT_X8R8G8B8;
	m_PP.EnableAutoDepthStencil = TRUE;
	m_PP.AutoDepthStencilFormat = D3DFMT_D24S8;
	m_PP.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

	DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_PUREDEVICE;
	D3DCAPS9 caps;
	if (SUCCEEDED(m_pD3D->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps)))
	{
		if ((caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) == 0)
			flags = D3DCREATE_SOFTWARE_VERTEXPROCESSING;
	}

	HRESULT hr = m_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, flags, &m_PP, &m_pDevice);
	if (FAILED(hr))
	{
		hr = m_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &m_PP, &m_pDevice);
	}
	if (FAILED(hr) || !m_pDevice)
	{
		m_PP.AutoDepthStencilFormat = D3DFMT_D16;
		hr = m_pDevice ? S_OK : m_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &m_PP, &m_pDevice);
	}

	return SUCCEEDED(hr) && m_pDevice != NULL;
}

void CDatRenderer::Term()
{
	ReleaseWorld();
	ReleaseFontAtlas();
	m_TexCache.Term();

	if (m_pDevice)
	{
		m_pDevice->Release();
		m_pDevice = NULL;
	}
	if (m_pD3D)
	{
		m_pD3D->Release();
		m_pD3D = NULL;
	}
	m_hWnd = NULL;
}

bool CDatRenderer::Resize(uint32_t width, uint32_t height)
{
	if (!m_pDevice || width == 0 || height == 0)
		return true;
	if (m_PP.BackBufferWidth == width && m_PP.BackBufferHeight == height)
		return true;

	m_PP.BackBufferWidth = width;
	m_PP.BackBufferHeight = height;

	const HRESULT hr = m_pDevice->Reset(&m_PP);
	return SUCCEEDED(hr);
}

void CDatRenderer::ReleaseBlockList(std::vector<SGpuBlock> &blocks)
{
	for (size_t i = 0; i < blocks.size(); ++i)
	{
		SGpuBlock &b = blocks[i];
		for (size_t s = 0; s < b.sections.size(); ++s)
		{
			if (b.sections[s].lmTex)
			{
				b.sections[s].lmTex->Release();
				b.sections[s].lmTex = NULL;
			}
		}
		if (b.pVB) { b.pVB->Release(); b.pVB = NULL; }
		if (b.pIB) { b.pIB->Release(); b.pIB = NULL; }
	}
	blocks.clear();
}

void CDatRenderer::ReleaseWorld()
{
	ReleaseBlockList(m_MainBlocks);
	for (size_t i = 0; i < m_WorldModels.size(); ++i)
		ReleaseBlockList(m_WorldModels[i].blocks);
	m_WorldModels.clear();
	m_PolyGrids.clear();
	m_pWorld = NULL;
}

bool CDatRenderer::UploadBlockList(const std::vector<SDatRenderBlock> &srcBlocks, std::vector<SGpuBlock> &outBlocks)
{
	outBlocks.resize(srcBlocks.size());
	for (size_t bi = 0; bi < srcBlocks.size(); ++bi)
	{
		const SDatRenderBlock &src = srcBlocks[bi];
		SGpuBlock &dst = outBlocks[bi];
		dst.boundsMin = src.boundsMin;
		dst.boundsMax = src.boundsMax;
		dst.vertexCount = (uint32_t)src.vertices.size();
		dst.triCount = (uint32_t)(src.indices.size() / 3u);

		if (dst.vertexCount > 0 && dst.triCount > 0)
		{
			const UINT vbBytes = dst.vertexCount * sizeof(SDatVertex);
			if (SUCCEEDED(m_pDevice->CreateVertexBuffer(vbBytes, 0, DAT_VERTEX_FVF, D3DPOOL_MANAGED, &dst.pVB, NULL)) && dst.pVB)
			{
				void *pData = NULL;
				if (SUCCEEDED(dst.pVB->Lock(0, vbBytes, &pData, 0)))
				{
					memcpy(pData, src.vertices.data(), vbBytes);
					dst.pVB->Unlock();
				}
			}

			const UINT ibBytes = (UINT)(src.indices.size() * sizeof(uint16_t));
			if (SUCCEEDED(m_pDevice->CreateIndexBuffer(ibBytes, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &dst.pIB, NULL)) && dst.pIB)
			{
				void *pData = NULL;
				if (SUCCEEDED(dst.pIB->Lock(0, ibBytes, &pData, 0)))
				{
					memcpy(pData, src.indices.data(), ibBytes);
					dst.pIB->Unlock();
				}
			}
		}

		dst.sections.resize(src.sections.size());
		for (size_t si = 0; si < src.sections.size(); ++si)
		{
			const SDatSection &ss = src.sections[si];
			SGpuSection &ds = dst.sections[si];
			ds.shader = ss.shader;
			ds.startIndex = ss.startIndex;
			ds.triCount = ss.triCount;
			ds.startVertex = ss.startVertex;
			ds.vertexCount = ss.vertexCount;
			ds.tex0 = (!ss.tex0.empty() && ss.shader != ePCShader_Lightmap) ? m_TexCache.AcquireTexture(ss.tex0.c_str()) : NULL;
			ds.tex1 = (!ss.tex1.empty() && ss.shader != ePCShader_Lightmap) ? m_TexCache.AcquireTexture(ss.tex1.c_str()) : NULL;
			ds.lmTex = NULL;
			if (ss.shader == ePCShader_Lightmap && !ss.lmRGB.empty())
			{
				ds.lmTex = m_TexCache.CreateLightmapTexture(ss.lmWidth, ss.lmHeight, ss.lmRGB.data());
			}
		}
	}
	return true;
}

bool CDatRenderer::UploadWorld(const SDatWorld *pWorld, const char *pszProjectDir, const char *pszDatDir)
{
	ReleaseWorld();
	m_pWorld = pWorld;
	if (!m_pDevice || !pWorld)
		return false;

	m_TexCache.Init(m_pDevice, pszProjectDir, pszDatDir);

	UploadBlockList(pWorld->mainBlocks, m_MainBlocks);

	m_WorldModels.resize(pWorld->worldModels.size());
	for (size_t wi = 0; wi < pWorld->worldModels.size(); ++wi)
	{
		const SDatWorldModel &swm = pWorld->worldModels[wi];
		SGpuWorldModel &dwm = m_WorldModels[wi];
		dwm.name = swm.name;
		dwm.boundsMin = swm.boundsMin;
		dwm.boundsMax = swm.boundsMax;
		dwm.center = swm.center;
		dwm.visible = swm.visible;
		dwm.isSky = swm.isSky;
		dwm.translucent = swm.translucent;
		dwm.additive = swm.additive;
		dwm.fogDisable = swm.fogDisable;
		UploadBlockList(swm.blocks, dwm.blocks);
	}

	UploadPolyGrids(pWorld->polyGrids);

	return true;
}

void CDatRenderer::UploadPolyGrids(const std::vector<SDatPolyGrid> &srcGrids)
{
	m_PolyGrids.clear();
	m_PolyGrids.resize(srcGrids.size());

	int8_t sinTable[256];
	BuildSinTable256(sinTable);

	for (size_t gi = 0; gi < srcGrids.size(); ++gi)
	{
		const SDatPolyGrid &src = srcGrids[gi];
		SGpuPolyGrid &dst = m_PolyGrids[gi];
		dst.desc = src;

		uint32_t w = (std::max)(2u, (std::min)(256u, src.numPoliesX));
		uint32_t h = (std::max)(2u, (std::min)(256u, src.numPoliesY));
		if (src.surfaceType == ePGSurface_PlasmaFourRing)
		{
			w = (std::max)(2u, (std::min)(256u, ClosestPowerOf2(w)));
			h = (std::max)(2u, (std::min)(256u, ClosestPowerOf2(h)));
		}
		dst.width = w;
		dst.height = h;
		dst.curXScale = src.xScaleMin;
		dst.curYScale = src.yScaleMin;
		dst.curXPan = 0.0f;
		dst.curYPan = 0.0f;
		dst.scalingXUp = true;
		dst.scalingYUp = true;
		dst.plasmaCount = 0.0f;
		dst.prevFrameTime = (src.minFrameRate > 0.01f) ? (1.0f / src.minFrameRate) : 0.05f;

		if (!src.spriteSurfaceName.empty())
			dst.baseTex = m_TexCache.AcquireTexture(src.spriteSurfaceName.c_str());
		if (!src.envMapName.empty())
			dst.envMapTex = m_TexCache.AcquireTexture(src.envMapName.c_str());

		// Optional PCX dampen / cutout heightmap
		if (!src.dampenImage.empty())
		{
			std::vector<uint8_t> rawGray;
			uint32_t rawW = 0, rawH = 0;
			if (m_TexCache.LoadBitmapHeightmap(src.dampenImage.c_str(), rawGray, rawW, rawH) && rawW > 0 && rawH > 0)
			{
				dst.dampenBuffer.resize((size_t)w * h);
				const float xSize = (float)rawW / (float)w;
				const float ySize = (float)rawH / (float)h;
				const float sampleArea = xSize * ySize;
				for (uint32_t py = 0; py < h; ++py)
				{
					const float fYMin = (float)(h - 1u - py) * ySize;
					const float fYMax = fYMin + ySize;
					const uint32_t iyMin = (uint32_t)fYMin;
					const uint32_t iyMax = (std::min)((uint32_t)fYMax, rawH - 1u);
					for (uint32_t px = 0; px < w; ++px)
					{
						const float fXMin = (float)px * xSize;
						const float fXMax = fXMin + xSize;
						const uint32_t ixMin = (uint32_t)fXMin;
						const uint32_t ixMax = (std::min)((uint32_t)fXMax, rawW - 1u);
						float val = 0.0f;
						for (uint32_t iy = iyMin; iy <= iyMax; ++iy)
						{
							const float iy0 = (std::max)(fYMin, (float)iy);
							const float iy1 = (std::min)(fYMax, (float)iy + 1.0f);
							for (uint32_t ix = ixMin; ix <= ixMax; ++ix)
							{
								const float ix0 = (std::max)(fXMin, (float)ix);
								const float ix1 = (std::min)(fXMax, (float)ix + 1.0f);
								const float wt = (ix1 - ix0) * (iy1 - iy0) / sampleArea;
								val += wt * (float)rawGray[(size_t)iy * rawW + ix];
							}
						}
						dst.dampenBuffer[(size_t)py * w + px] = static_cast<uint8_t>((std::max)(0.0f, (std::min)(255.0f, val)));
					}
				}
			}
		}

		bool hasCutout = false;
		dst.validVerts.assign((size_t)w * h, 1u);
		if (!dst.dampenBuffer.empty())
		{
			for (size_t i = 0; i < dst.dampenBuffer.size(); ++i)
			{
				if (dst.dampenBuffer[i] == 0)
				{
					dst.validVerts[i] = 0u;
					hasCutout = true;
				}
			}
		}

		// Build index list matching runtime/client/src/polygrid.cpp
		dst.indices.clear();
		if (hasCutout)
		{
			const uint16_t kInvalid = 0xFFFFu;
			std::vector<uint16_t> idxMap((size_t)w * h, kInvalid);
			uint16_t nextIdx = 0;
			for (size_t i = 0; i < dst.validVerts.size(); ++i)
			{
				if (dst.validVerts[i])
					idxMap[i] = nextIdx++;
			}
			dst.vertCount = nextIdx;
			for (uint32_t py = 0; py < h - 1u; ++py)
			{
				for (uint32_t px = 0; px < w - 1u; ++px)
				{
					const size_t ul = (size_t)py * w + px;
					const uint16_t c[4] = { idxMap[ul], idxMap[ul + 1u], idxMap[ul + w + 1u], idxMap[ul + w] };
					int touching = 0;
					for (int k = 0; k < 4; ++k) if (c[k] != kInvalid) ++touching;
					if (touching == 4)
					{
						dst.indices.push_back(c[2]); dst.indices.push_back(c[1]); dst.indices.push_back(c[0]);
						dst.indices.push_back(c[0]); dst.indices.push_back(c[3]); dst.indices.push_back(c[2]);
					}
					else if (touching == 3)
					{
						for (int k = 3; k >= 0; --k)
						{
							if (c[k] != kInvalid)
								dst.indices.push_back(c[k]);
						}
					}
				}
			}
		}
		else
		{
			dst.vertCount = w * h;
			dst.indices.reserve((size_t)(w - 1u) * (h - 1u) * 6u);
			for (uint32_t py = 0; py < h - 1u; ++py)
			{
				uint32_t ul = py * w;
				for (uint32_t px = 0; px < w - 1u; ++px)
				{
					dst.indices.push_back((uint16_t)(ul + w + 1u));
					dst.indices.push_back((uint16_t)(ul + 1u));
					dst.indices.push_back((uint16_t)ul);

					dst.indices.push_back((uint16_t)(ul + w));
					dst.indices.push_back((uint16_t)(ul + w + 1u));
					dst.indices.push_back((uint16_t)ul);
					++ul;
				}
			}
		}
		dst.triCount = (uint32_t)(dst.indices.size() / 3u);

		// Color ramp (Color1 at index 0 -> Color2 at index 255)
		const float r1 = src.color1.x, g1 = src.color1.y, b1 = src.color1.z;
		const float r2 = src.color2.x, g2 = src.color2.y, b2 = src.color2.z;
		for (int c = 0; c < 256; ++c)
		{
			const float t = (float)c / 256.0f;
			const uint32_t cr = (uint32_t)LTCLAMP((int)(r1 + (r2 - r1) * t + 0.5f), 0, 255);
			const uint32_t cg = (uint32_t)LTCLAMP((int)(g1 + (g2 - g1) * t + 0.5f), 0, 255);
			const uint32_t cb = (uint32_t)LTCLAMP((int)(b1 + (b2 - b1) * t + 0.5f), 0, 255);
			dst.colorTable[c] = (cr << 16) | (cg << 8) | cb;
		}
		BuildFresnelLUT(src.volumeIOR, src.baseReflection, dst.fresnelLUT);

		// Conservative world-space AABB accounting for any rotation
		const float rad = src.dims.Mag();
		dst.boundsMin = src.pos - LTVector(rad, rad, rad);
		dst.boundsMax = src.pos + LTVector(rad, rad, rad);

		dst.data.assign((size_t)w * h, 0);

		// Resolve PolyGridModifiers into grid coordinates (matching PolyGrid::SetupModifiers)
		LTMatrix rotMat;
		gr_SetupMatrixEuler(src.euler, rotMat.m);
		LTVector basisR, basisU, basisF;
		rotMat.GetBasisVectors(&basisR, &basisU, &basisF);

		for (size_t mi = 0; mi < src.modifiers.size(); ++mi)
		{
			const SDatPolyGridModifier &m = src.modifiers[mi];
			if (src.dims.x <= 0.01f || src.dims.z <= 0.01f)
				continue;
			const LTVector delta = m.pos - src.pos;
			const float fx = basisR.Dot(delta) + src.dims.x;
			const float fy = basisF.Dot(delta) + src.dims.z;

			const int32_t xMin = (std::max)(1, (int32_t)floorf((fx - m.dims.x) * (float)w / (src.dims.x * 2.0f)));
			const int32_t yMin = (std::max)(1, (int32_t)floorf((fy - m.dims.z) * (float)h / (src.dims.z * 2.0f)));
			const int32_t xMax = (std::min)((int32_t)w - 1, (int32_t)ceilf((fx + m.dims.x) * (float)w / (src.dims.x * 2.0f)));
			const int32_t yMax = (std::min)((int32_t)h - 1, (int32_t)ceilf((fy + m.dims.z) * (float)h / (src.dims.z * 2.0f)));

			if (xMin < xMax && yMin < yMax)
			{
				SGpuPolyGridModState st;
				st.active = m.startEnabled;
				st.accelAmount = m.accelAmount;
				st.numAccelPoints = m.numAccelPoints;
				st.xMin = (uint32_t)xMin;
				st.yMin = (uint32_t)yMin;
				st.xMax = (uint32_t)xMax;
				st.yMax = (uint32_t)yMax;
				st.prevImpactX = st.xMin;
				st.prevImpactY = st.yMin;
				st.prevImpactAmountLeft = 1.0f;
				dst.modifiers.push_back(st);
			}
		}

		if (src.surfaceType == ePGSurface_WaveProp)
		{
			dst.waveBuf[0].assign((size_t)w * h, 0.0f);
			dst.waveBuf[1].assign((size_t)w * h, 0.0f);
			dst.currWaveBuf = 0;

			if (src.numStartupFrames > 0 && src.minFrameRate > 0.01f)
			{
				const float tickDt = 1.0f / src.minFrameRate;
				const uint32_t nFrames = (std::min)(src.numStartupFrames, 1200u);
				for (uint32_t f = 0; f < nFrames; ++f)
					StepPolyGrid(dst, tickDt);
			}
		}
		else
		{
			dst.distanceGrid.resize((size_t)w * h);
			const int halfW = (int)(w >> 1);
			const int halfH = (int)(h >> 1);
			const float maxDistSqr = (std::max)(1.0f, (float)(halfW * halfW + halfH * halfH));
			for (uint32_t py = 0; py < h; ++py)
			{
				for (uint32_t px = 0; px < w; ++px)
				{
					const float dx = (float)((int)px - halfW);
					const float dy = (float)((int)py - halfH);
					const float t = (dx * dx + dy * dy) / maxDistSqr;
					dst.distanceGrid[(size_t)py * w + px] = static_cast<uint8_t>((std::min)(255.0f, t * 255.0f));
				}
			}
			StepPolyGrid(dst, 0.05f);
		}
	}
}

void CDatRenderer::StepPolyGrid(SGpuPolyGrid &pg, float dt)
{
	if (pg.width < 2 || pg.height < 2)
		return;

	const SDatPolyGrid &src = pg.desc;
	const uint32_t w = pg.width;
	const uint32_t h = pg.height;
	const size_t total = (size_t)w * h;

	// Surface panning and scale oscillation
	if (!src.spriteSurfaceName.empty())
	{
		if (src.xScaleDuration > 0.0f)
		{
			const float delta = dt * (src.xScaleMax - src.xScaleMin) / src.xScaleDuration;
			if (pg.scalingXUp)
			{
				pg.curXScale += delta;
				if (pg.curXScale >= src.xScaleMax) { pg.curXScale = src.xScaleMax; pg.scalingXUp = false; }
			}
			else
			{
				pg.curXScale -= delta;
				if (pg.curXScale <= src.xScaleMin) { pg.curXScale = src.xScaleMin; pg.scalingXUp = true; }
			}
		}
		if (src.yScaleDuration > 0.0f)
		{
			const float delta = dt * (src.yScaleMax - src.yScaleMin) / src.yScaleDuration;
			if (pg.scalingYUp)
			{
				pg.curYScale += delta;
				if (pg.curYScale >= src.yScaleMax) { pg.curYScale = src.yScaleMax; pg.scalingYUp = false; }
			}
			else
			{
				pg.curYScale -= delta;
				if (pg.curYScale <= src.yScaleMin) { pg.curYScale = src.yScaleMin; pg.scalingYUp = true; }
			}
		}
		pg.curXPan = fmodf(pg.curXPan + src.xPan * dt, 1000.0f);
		pg.curYPan = fmodf(pg.curYPan + src.yPan * dt, 1000.0f);
	}

	int8_t sinTable[256];
	BuildSinTable256(sinTable);

	if (src.surfaceType == ePGSurface_PlasmaFourRing)
	{
		static const int k_Offsets[4][2] = { { 6, 10 }, { 13, 3 }, { 17, 1 }, { 31, 22 } };
		uint8_t counts[4];
		for (int i = 0; i < 4; ++i)
		{
			pg.ringCounts[i] += (float)src.ringRates[i] * dt;
			counts[i] = static_cast<uint8_t>((int)pg.ringCounts[i]);
		}
		const uint32_t xMask = w - 1u;
		const uint32_t yMask = h - 1u;
		const uint8_t *damp = pg.dampenBuffer.empty() ? NULL : pg.dampenBuffer.data();
		for (uint32_t y = 0; y < h; ++y)
		{
			const uint32_t yOff[4] = {
				(((y + k_Offsets[0][1]) & yMask) * w),
				(((y + k_Offsets[1][1]) & yMask) * w),
				(((y + k_Offsets[2][1]) & yMask) * w),
				(((y + k_Offsets[3][1]) & yMask) * w)
			};
			for (uint32_t x = 0; x < w; ++x)
			{
				const uint8_t v0 = pg.distanceGrid[yOff[0] + ((x + k_Offsets[0][0]) & xMask)];
				const uint8_t v1 = pg.distanceGrid[yOff[1] + ((x + k_Offsets[1][0]) & xMask)];
				const uint8_t v2 = pg.distanceGrid[yOff[2] + ((x + k_Offsets[2][0]) & xMask)];
				const uint8_t v3 = pg.distanceGrid[yOff[3] + ((x + k_Offsets[3][0]) & xMask)];
				const int32_t s = ((int32_t)sinTable[(uint8_t)(v0 + counts[0])] +
					sinTable[(uint8_t)(v1 + counts[1])] +
					sinTable[(uint8_t)(v2 + counts[2])] +
					sinTable[(uint8_t)(v3 + counts[3])]) >> 2;
				const size_t idx = (size_t)y * w + x;
				pg.data[idx] = damp ? static_cast<int8_t>((damp[idx] * s) >> 8) : static_cast<int8_t>(s);
			}
		}
		return;
	}

	if (src.surfaceType == ePGSurface_WaveProp)
	{
		float frameDt = dt * src.timeScale;
		if (src.minFrameRate > 0.01f)
		{
			const float maxDt = 1.0f / src.minFrameRate;
			if (frameDt > maxDt)
				frameDt = maxDt;
		}
		if (frameDt < 1e-4f)
			return;

		const uint32_t currIdx = pg.currWaveBuf;
		const uint32_t prevIdx = (pg.currWaveBuf + 1u) & 1u;
		float *currBuf = pg.waveBuf[currIdx].data();
		float *prevBuf = pg.waveBuf[prevIdx].data();

		for (size_t mi = 0; mi < pg.modifiers.size(); ++mi)
		{
			SGpuPolyGridModState &mod = pg.modifiers[mi];
			if (!mod.active || mod.accelAmount == 0.0f)
				continue;
			const uint32_t mw = (mod.xMax > mod.xMin) ? (mod.xMax - mod.xMin) : 0u;
			const uint32_t mh = (mod.yMax > mod.yMin) ? (mod.yMax - mod.yMin) : 0u;
			if (mw == 0 || mh == 0)
				continue;

			float modEnergy = (float)mod.numAccelPoints * frameDt;
			while (modEnergy > 0.01f)
			{
				const float useEnergy = (std::min)(modEnergy, mod.prevImpactAmountLeft);
				modEnergy -= useEnergy;
				mod.prevImpactAmountLeft -= useEnergy;

				const float accel = mod.accelAmount * useEnergy;
				if (mod.prevImpactX < w && mod.prevImpactY < h)
				{
					const size_t cell = (size_t)mod.prevImpactY * w + mod.prevImpactX;
					prevBuf[cell] -= accel;
					currBuf[cell] -= accel;
				}
				if (mod.prevImpactAmountLeft < 0.01f)
				{
					mod.prevImpactAmountLeft = 1.0f;
					mod.prevImpactX = mod.xMin + (uint32_t)(rand() % mw);
					mod.prevImpactY = mod.yMin + (uint32_t)(rand() % mh);
				}
			}
		}

		const float dampen = powf((std::max)(0.0f, (std::min)(1.0f, src.dampenScale)), frameDt);
		float accelCoeff = (src.springCoeff * 0.05f) * frameDt * frameDt;
		if (accelCoeff > 0.18f)
			accelCoeff = 0.18f;
		float velocCoeff = (pg.prevFrameTime > 1e-5f) ? (frameDt / pg.prevFrameTime) : 1.0f;
		if (velocCoeff > 2.0f)
			velocCoeff = 2.0f;

		for (uint32_t y = 1; y < h - 1u; ++y)
		{
			for (uint32_t x = 1; x < w - 1u; ++x)
			{
				const size_t c = (size_t)y * w + x;
				const float pCenter = prevBuf[c];
				const float force =
					prevBuf[c - w - 1u] + prevBuf[c - w] + prevBuf[c - w + 1u] +
					prevBuf[c - 1u] - pCenter * 8.0f + prevBuf[c + 1u] +
					prevBuf[c + w - 1u] + prevBuf[c + w] + prevBuf[c + w + 1u];

				float nextVal = (pCenter + (pCenter - currBuf[c]) * velocCoeff + force * accelCoeff) * dampen;
				if (nextVal < -127.0f) nextVal = -127.0f;
				else if (nextVal > 127.0f) nextVal = 127.0f;
				currBuf[c] = nextVal;
			}
		}

		const uint8_t *damp = pg.dampenBuffer.empty() ? NULL : pg.dampenBuffer.data();
		for (size_t i = 0; i < total; ++i)
		{
			const int32_t iv = (int32_t)currBuf[i];
			pg.data[i] = damp
				? static_cast<int8_t>(LTCLAMP((iv * (int32_t)damp[i]) >> 8, -127, 127))
				: static_cast<int8_t>(LTCLAMP(iv, -127, 127));
		}

		pg.currWaveBuf = prevIdx;
		pg.prevFrameTime = frameDt;
		return;
	}

	// Default: single-ring plasma
	pg.plasmaCount += 50.0f * dt;
	const uint8_t count = static_cast<uint8_t>((int)pg.plasmaCount);
	const uint8_t *damp = pg.dampenBuffer.empty() ? NULL : pg.dampenBuffer.data();
	for (size_t i = 0; i < total; ++i)
	{
		const int32_t s = sinTable[(uint8_t)(pg.distanceGrid[i] + count)];
		pg.data[i] = damp ? static_cast<int8_t>((damp[i] * s) >> 8) : static_cast<int8_t>(s);
	}
}

void CDatRenderer::Update(float dt)
{
	if (!m_pWorld || dt <= 0.0f)
		return;
	for (size_t gi = 0; gi < m_PolyGrids.size(); ++gi)
		StepPolyGrid(m_PolyGrids[gi], dt);
}

void CDatRenderer::ReloadTextures(const char *pszProjectDir, const char *pszDatDir)
{
	if (!m_pWorld)
		return;
	UploadWorld(m_pWorld, pszProjectDir, pszDatDir);
}

void CDatRenderer::BuildFontAtlas()
{
	ReleaseFontAtlas();
	if (!m_pDevice)
		return;

	const int atlasW = 512;
	const int atlasH = 128;
	const int cols = 16;
	const int rows = 6;
	const int cellW = atlasW / cols; // 32
	const int cellH = atlasH / rows; // 21

	BITMAPINFO bmi;
	memset(&bmi, 0, sizeof(bmi));
	bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bmi.bmiHeader.biWidth = atlasW;
	bmi.bmiHeader.biHeight = -atlasH;
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;

	void *pBits = NULL;
	HDC hScreenDC = GetDC(NULL);
	HDC hMemDC = CreateCompatibleDC(hScreenDC);
	HBITMAP hBmp = CreateDIBSection(hMemDC, &bmi, DIB_RGB_COLORS, &pBits, NULL, 0);
	ReleaseDC(NULL, hScreenDC);

	if (!hBmp || !pBits)
	{
		if (hMemDC) DeleteDC(hMemDC);
		if (hBmp) DeleteObject(hBmp);
		return;
	}

	HGDIOBJ oldBmp = SelectObject(hMemDC, hBmp);
	memset(pBits, 0, (size_t)atlasW * (size_t)atlasH * 4u);

	HFONT hFont = CreateFontA(
		-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
		ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
	HGDIOBJ oldFont = SelectObject(hMemDC, hFont);
	SetBkMode(hMemDC, TRANSPARENT);
	SetTextColor(hMemDC, RGB(255, 255, 255));

	SIZE charSz = { 8, 16 };
	GetTextExtentPoint32A(hMemDC, "M", 1, &charSz);

	for (int code = 32; code < 127; ++code)
	{
		const int idx = code - 32;
		const int col = idx % cols;
		const int row = idx / cols;
		const int px = col * cellW;
		const int py = row * cellH;
		char ch = static_cast<char>(code);
		TextOutA(hMemDC, px + 1, py + 1, &ch, 1);

		m_Glyphs[idx].u0 = (float)(px + 1) / (float)atlasW;
		m_Glyphs[idx].v0 = (float)(py + 1) / (float)atlasH;
		m_Glyphs[idx].u1 = (float)(px + 1 + charSz.cx) / (float)atlasW;
		m_Glyphs[idx].v1 = (float)(py + 1 + charSz.cy) / (float)atlasH;
		m_Glyphs[idx].advanceX = (float)charSz.cx;
		m_Glyphs[idx].cellW = (float)charSz.cx;
		m_Glyphs[idx].cellH = (float)charSz.cy;
	}

	IDirect3DTexture9 *pTex = NULL;
	if (SUCCEEDED(m_pDevice->CreateTexture(atlasW, atlasH, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &pTex, NULL)) && pTex)
	{
		D3DLOCKED_RECT lr;
		if (SUCCEEDED(pTex->LockRect(0, &lr, NULL, 0)))
		{
			const uint32_t *pSrc = reinterpret_cast<const uint32_t*>(pBits);
			for (int y = 0; y < atlasH; ++y)
			{
				uint32_t *pDst = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(lr.pBits) + y * lr.Pitch);
				for (int x = 0; x < atlasW; ++x)
				{
					const uint32_t c = pSrc[y * atlasW + x];
					const uint32_t lum = (c >> 8) & 0xFFu;
					pDst[x] = (lum << 24) | 0x00FFFFFFu;
				}
			}
			pTex->UnlockRect(0);
		}
		m_pFontTex = pTex;
	}

	SelectObject(hMemDC, oldFont);
	DeleteObject(hFont);
	SelectObject(hMemDC, oldBmp);
	DeleteObject(hBmp);
	DeleteDC(hMemDC);
}

void CDatRenderer::ReleaseFontAtlas()
{
	if (m_pFontTex)
	{
		m_pFontTex->Release();
		m_pFontTex = NULL;
	}
}

void CDatRenderer::SetCameraMatrices(
	const LTVector &pos,
	const LTVector &right,
	const LTVector &up,
	const LTVector &forward,
	float fovDeg,
	float farZ,
	float aspectOverride,
	float nearZ)
{
	D3DMATRIX matWorld, matView, matProj;
	MakeIdentityMatrix(matWorld);
	BuildViewMatrixLH(pos, right, up, forward, matView);
	const float aspect = (aspectOverride > 0.001f)
		? aspectOverride
		: ((m_PP.BackBufferHeight > 0)
			? ((float)m_PP.BackBufferWidth / (float)m_PP.BackBufferHeight)
			: (16.0f / 9.0f));
	BuildProjMatrixLH(fovDeg, aspect, nearZ, (std::max)(farZ, 1000.0f), matProj);

	m_pDevice->SetTransform(D3DTS_WORLD, &matWorld);
	m_pDevice->SetTransform(D3DTS_VIEW, &matView);
	m_pDevice->SetTransform(D3DTS_PROJECTION, &matProj);
}

void CDatRenderer::ExtractFrustum(const D3DMATRIX &vp, SFrustumPlane outPlanes[6]) const
{
	// Left
	outPlanes[0] = { vp._14 + vp._11, vp._24 + vp._21, vp._34 + vp._31, vp._44 + vp._41 };
	// Right
	outPlanes[1] = { vp._14 - vp._11, vp._24 - vp._21, vp._34 - vp._31, vp._44 - vp._41 };
	// Bottom
	outPlanes[2] = { vp._14 + vp._12, vp._24 + vp._22, vp._34 + vp._32, vp._44 + vp._42 };
	// Top
	outPlanes[3] = { vp._14 - vp._12, vp._24 - vp._22, vp._34 - vp._32, vp._44 - vp._42 };
	// Near
	outPlanes[4] = { vp._13, vp._23, vp._33, vp._43 };
	// Far
	outPlanes[5] = { vp._14 - vp._13, vp._24 - vp._23, vp._34 - vp._33, vp._44 - vp._43 };
}

bool CDatRenderer::IsAABBVisible(const SFrustumPlane planes[6], const LTVector &mn, const LTVector &mx) const
{
	for (int i = 0; i < 6; ++i)
	{
		const SFrustumPlane &p = planes[i];
		const float px = (p.a >= 0.0f) ? mx.x : mn.x;
		const float py = (p.b >= 0.0f) ? mx.y : mn.y;
		const float pz = (p.c >= 0.0f) ? mx.z : mn.z;
		if (p.a * px + p.b * py + p.c * pz + p.d < 0.0f)
			return false;
	}
	return true;
}

void CDatRenderer::DrawBlocksTexturedLightmap(
	const std::vector<SGpuBlock*> &blocks,
	const SDatRenderOptions &opts,
	bool forceBlend,
	bool additiveBlend)
{
	IDirect3DTexture9 *pWhite = m_TexCache.GetWhiteTexture();
	const DWORD modulateOp = opts.saturate2x ? D3DTOP_MODULATE2X : D3DTOP_MODULATE;

	// Pass 1: Lightmap base pass + Gouraud pass
	m_pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
	m_pDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	if (forceBlend)
	{
		m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		m_pDevice->SetRenderState(D3DRS_DESTBLEND, additiveBlend ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
	}
	else
	{
		m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	}

	// Pass 1A: ePCShader_Lightmap (baked RGB lightmap pages; skipped for blended WorldModels which draw textured single-pass)
	if (!forceBlend)
	{
		m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		m_pDevice->SetRenderState(D3DRS_COLORVERTEX, FALSE);
		m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		m_pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
		m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
		m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
		m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
		m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
		m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

		for (size_t bi = 0; bi < blocks.size(); ++bi)
		{
			const SGpuBlock *blk = blocks[bi];
			if (!blk->pVB || !blk->pIB) continue;
			bool bound = false;
			for (size_t si = 0; si < blk->sections.size(); ++si)
			{
				const SGpuSection &sec = blk->sections[si];
				if (sec.shader != ePCShader_Lightmap || sec.triCount == 0)
					continue;
				if (!bound)
				{
					m_pDevice->SetStreamSource(0, blk->pVB, 0, sizeof(SDatVertex));
					m_pDevice->SetIndices(blk->pIB);
					m_pDevice->SetFVF(DAT_VERTEX_FVF);
					bound = true;
				}
				m_pDevice->SetTexture(0, sec.lmTex ? sec.lmTex : pWhite);
				m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
				m_nLastDrawnTris += sec.triCount;
			}
		}
	}

	// Pass 1B: ePCShader_Gouraud & ePCShader_DualTexture (and textured lightmap sections when forceBlend is active)
	m_pDevice->SetRenderState(D3DRS_COLORVERTEX, TRUE);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);

	for (size_t bi = 0; bi < blocks.size(); ++bi)
	{
		const SGpuBlock *blk = blocks[bi];
		if (!blk->pVB || !blk->pIB) continue;
		bool bound = false;
		for (size_t si = 0; si < blk->sections.size(); ++si)
		{
			const SGpuSection &sec = blk->sections[si];
			const bool isSinglePassMatch = (sec.shader == ePCShader_Gouraud || sec.shader == ePCShader_DualTexture) ||
				(forceBlend && (sec.shader == ePCShader_Lightmap_Texture || sec.shader == ePCShader_Lightmap_DualTexture));
			if (!isSinglePassMatch || sec.triCount == 0)
				continue;
			if (!bound)
			{
				m_pDevice->SetStreamSource(0, blk->pVB, 0, sizeof(SDatVertex));
				m_pDevice->SetIndices(blk->pIB);
				m_pDevice->SetFVF(DAT_VERTEX_FVF);
				bound = true;
			}

			const SDatTexture *t0 = sec.tex0;
			const SDatTexture *t1 = (sec.shader == ePCShader_DualTexture || sec.shader == ePCShader_Lightmap_DualTexture) ? sec.tex1 : NULL;
			m_pDevice->SetTexture(0, (t0 && t0->pD3DTex) ? t0->pD3DTex : pWhite);

			if (opts.enableAlphaTest && t0 && t0->alphaRef > 0)
			{
				m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
				m_pDevice->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
				m_pDevice->SetRenderState(D3DRS_ALPHAREF, t0->alphaRef);
			}
			else
			{
				m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			}

			if (t1 && t1->pD3DTex)
			{
				m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);

				m_pDevice->SetTexture(1, t1->pD3DTex);
				m_pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, t1->fullbright ? D3DTOP_MODULATEALPHA_ADDCOLOR : D3DTOP_BLENDCURRENTALPHA);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);

				m_pDevice->SetTextureStageState(2, D3DTSS_COLORARG1, D3DTA_CURRENT);
				m_pDevice->SetTextureStageState(2, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(2, D3DTSS_COLOROP, modulateOp);
				m_pDevice->SetTextureStageState(2, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
			}
			else
			{
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, modulateOp);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
				m_pDevice->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
			}

			m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
			m_nLastDrawnTris += sec.triCount;

			if (t0 && t0->fullbright && !forceBlend)
			{
				m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
				m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
				m_pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
				m_pDevice->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
				m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
				m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			}
		}
	}

	m_pDevice->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);

	// Pass 2: ePCShader_Lightmap_Texture & ePCShader_Lightmap_DualTexture (DESTCOLOR*SRCCOLOR over Lightmap)
	if (!forceBlend)
	{
		DWORD oldZWrite = TRUE;
		DWORD oldFogColor = 0;
		m_pDevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWrite);
		m_pDevice->GetRenderState(D3DRS_FOGCOLOR, &oldFogColor);

		m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		m_pDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_EQUAL);
		m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		m_pDevice->SetRenderState(D3DRS_COLORVERTEX, FALSE);
		m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_DESTCOLOR);
		m_pDevice->SetRenderState(D3DRS_DESTBLEND, opts.saturate2x ? D3DBLEND_SRCCOLOR : D3DBLEND_ZERO);
		m_pDevice->SetRenderState(D3DRS_FOGCOLOR, opts.saturate2x ? 0x00808080u : 0x00FFFFFFu);

		m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
		m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
		m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
		m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);

		for (size_t bi = 0; bi < blocks.size(); ++bi)
		{
			const SGpuBlock *blk = blocks[bi];
			if (!blk->pVB || !blk->pIB) continue;
			bool bound = false;
			for (size_t si = 0; si < blk->sections.size(); ++si)
			{
				const SGpuSection &sec = blk->sections[si];
				if ((sec.shader != ePCShader_Lightmap_Texture && sec.shader != ePCShader_Lightmap_DualTexture) || sec.triCount == 0)
					continue;
				if (!bound)
				{
					m_pDevice->SetStreamSource(0, blk->pVB, 0, sizeof(SDatVertex));
					m_pDevice->SetIndices(blk->pIB);
					m_pDevice->SetFVF(DAT_VERTEX_FVF);
					bound = true;
				}

				const SDatTexture *t0 = sec.tex0;
				const SDatTexture *t1 = (sec.shader == ePCShader_Lightmap_DualTexture) ? sec.tex1 : NULL;
				m_pDevice->SetTexture(0, (t0 && t0->pD3DTex) ? t0->pD3DTex : pWhite);

				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);

				if (t1 && t1->pD3DTex)
				{
					m_pDevice->SetTexture(1, t1->pD3DTex);
					m_pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
					m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
					m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
					m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, t1->fullbright ? D3DTOP_MODULATEALPHA_ADDCOLOR : D3DTOP_BLENDCURRENTALPHA);
					m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
				}
				else
				{
					m_pDevice->SetTexture(1, NULL);
					m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
					m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
				}

				m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
				m_nLastDrawnTris += sec.triCount;

				if (t0 && t0->fullbright)
				{
					m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
					m_pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
					m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
					m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_DESTCOLOR);
					m_pDevice->SetRenderState(D3DRS_DESTBLEND, opts.saturate2x ? D3DBLEND_SRCCOLOR : D3DBLEND_ZERO);
				}
			}
		}

		m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWrite);
		m_pDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
		m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		m_pDevice->SetRenderState(D3DRS_FOGCOLOR, oldFogColor);
	}

	m_pDevice->SetTexture(0, NULL);
	m_pDevice->SetTexture(1, NULL);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSW, D3DTADDRESS_WRAP);
	m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

void CDatRenderer::DrawBlocksLightmapOnly(const std::vector<SGpuBlock*> &blocks, const SDatRenderOptions &opts)
{
	IDirect3DTexture9 *pWhite = m_TexCache.GetWhiteTexture();
	m_pDevice->SetRenderState(D3DRS_FILLMODE, opts.wireframe ? D3DFILL_WIREFRAME : D3DFILL_SOLID);
	m_pDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

	// 1) ePCShader_Lightmap -> show baked lightmap pages directly
	m_pDevice->SetRenderState(D3DRS_COLORVERTEX, FALSE);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	m_pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

	for (size_t bi = 0; bi < blocks.size(); ++bi)
	{
		const SGpuBlock *blk = blocks[bi];
		if (!blk->pVB || !blk->pIB) continue;
		bool bound = false;
		for (size_t si = 0; si < blk->sections.size(); ++si)
		{
			const SGpuSection &sec = blk->sections[si];
			if (sec.shader != ePCShader_Lightmap || sec.triCount == 0)
				continue;
			if (!bound)
			{
				m_pDevice->SetStreamSource(0, blk->pVB, 0, sizeof(SDatVertex));
				m_pDevice->SetIndices(blk->pIB);
				m_pDevice->SetFVF(DAT_VERTEX_FVF);
				bound = true;
			}
			m_pDevice->SetTexture(0, sec.lmTex ? sec.lmTex : pWhite);
			m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
			m_nLastDrawnTris += sec.triCount;
		}
	}

	// 2) ePCShader_Gouraud -> show baked vertex colors without texture
	m_pDevice->SetRenderState(D3DRS_COLORVERTEX, TRUE);
	m_pDevice->SetTexture(0, NULL);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, opts.saturate2x ? D3DTOP_ADD : D3DTOP_SELECTARG1);

	for (size_t bi = 0; bi < blocks.size(); ++bi)
	{
		const SGpuBlock *blk = blocks[bi];
		if (!blk->pVB || !blk->pIB) continue;
		bool bound = false;
		for (size_t si = 0; si < blk->sections.size(); ++si)
		{
			const SGpuSection &sec = blk->sections[si];
			if ((sec.shader != ePCShader_Gouraud && sec.shader != ePCShader_DualTexture) || sec.triCount == 0)
				continue;
			if (!bound)
			{
				m_pDevice->SetStreamSource(0, blk->pVB, 0, sizeof(SDatVertex));
				m_pDevice->SetIndices(blk->pIB);
				m_pDevice->SetFVF(DAT_VERTEX_FVF);
				bound = true;
			}
			m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
			m_nLastDrawnTris += sec.triCount;
		}
	}
}

void CDatRenderer::DrawBlocksUnlitOrWire(const std::vector<SGpuBlock*> &blocks, const SDatRenderOptions &opts, bool wireframe)
{
	IDirect3DTexture9 *pWhite = m_TexCache.GetWhiteTexture();
	m_pDevice->SetRenderState(D3DRS_FILLMODE, wireframe ? D3DFILL_WIREFRAME : D3DFILL_SOLID);
	m_pDevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_COLORVERTEX, FALSE);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);

	for (size_t bi = 0; bi < blocks.size(); ++bi)
	{
		const SGpuBlock *blk = blocks[bi];
		if (!blk->pVB || !blk->pIB) continue;
		bool bound = false;
		for (size_t si = 0; si < blk->sections.size(); ++si)
		{
			const SGpuSection &sec = blk->sections[si];
			if (sec.shader == ePCShader_Lightmap || sec.triCount == 0)
				continue;
			if (!wireframe && (sec.shader == ePCShader_None || sec.shader == ePCShader_SkyPortal || sec.shader == ePCShader_Occluder || sec.shader == ePCShader_Splitter))
				continue;
			if (!bound)
			{
				m_pDevice->SetStreamSource(0, blk->pVB, 0, sizeof(SDatVertex));
				m_pDevice->SetIndices(blk->pIB);
				m_pDevice->SetFVF(DAT_VERTEX_FVF);
				bound = true;
			}

			const SDatTexture *t0 = sec.tex0;
			const SDatTexture *t1 = (sec.shader == ePCShader_DualTexture || sec.shader == ePCShader_Lightmap_DualTexture) ? sec.tex1 : NULL;
			m_pDevice->SetTexture(0, (t0 && t0->pD3DTex) ? t0->pD3DTex : pWhite);

			if (!wireframe && opts.enableAlphaTest && t0 && t0->alphaRef > 0)
			{
				m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
				m_pDevice->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
				m_pDevice->SetRenderState(D3DRS_ALPHAREF, t0->alphaRef);
			}
			else
			{
				m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			}

			m_pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
			m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
			m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
			m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);

			if (t1 && t1->pD3DTex)
			{
				m_pDevice->SetTexture(1, t1->pD3DTex);
				m_pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, t1->fullbright ? D3DTOP_MODULATEALPHA_ADDCOLOR : D3DTOP_BLENDCURRENTALPHA);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
			}
			else
			{
				m_pDevice->SetTexture(1, NULL);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
			}

			m_pDevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, sec.startVertex, sec.vertexCount, sec.startIndex, sec.triCount);
			m_nLastDrawnTris += sec.triCount;
		}
	}

	m_pDevice->SetTexture(0, NULL);
	m_pDevice->SetTexture(1, NULL);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSW, D3DTADDRESS_WRAP);
	m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
}

bool CDatRenderer::GetPolyGridInfo(size_t idx, SDatPolyGrid &outDesc) const
{
	if (idx >= m_PolyGrids.size())
		return false;
	outDesc = m_PolyGrids[idx].desc;
	return true;
}

void CDatRenderer::RenderWorldScene(
	const LTVector &camPos,
	const LTVector &right,
	const LTVector &up,
	const LTVector &forward,
	float fovDeg,
	float aspectOverride,
	float nearZ,
	const SDatRenderOptions &opts,
	bool includePolyGrids)
{
	if (!m_pDevice || !m_pWorld)
		return;

	m_pDevice->SetRenderState(D3DRS_LIGHTING, FALSE);
	m_pDevice->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
	m_pDevice->SetRenderState(D3DRS_CLIPPING, TRUE);
	m_pDevice->SetRenderState(D3DRS_CULLMODE, opts.backfaceCull ? D3DCULL_CCW : D3DCULL_NONE);

	for (DWORD s = 0; s < 2; ++s)
	{
		m_pDevice->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
		m_pDevice->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
		m_pDevice->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
	}

	const bool useFog = opts.enableFog && m_pWorld->fogEnabled && !opts.wireframe && (opts.viewMode != eView_LightmapOnly);
	m_pDevice->SetRenderState(D3DRS_FOGENABLE, FALSE);

	// 1. Skybox pass (DemoSkyWorldModel and SkyPointer WorldModels rendered per-layer so multi-pass lightmaps never cross-blend)
	if (opts.showSkybox && !opts.wireframe)
	{
		std::vector<SGpuWorldModel*> opaqueSkyWMs;
		std::vector<SGpuWorldModel*> translucentSkyWMs;
		for (size_t wi = 0; wi < m_WorldModels.size(); ++wi)
		{
			SGpuWorldModel &wm = m_WorldModels[wi];
			if (!wm.isSky || !wm.visible || wm.blocks.empty())
				continue;
			if (wm.translucent)
				translucentSkyWMs.push_back(&wm);
			else
				opaqueSkyWMs.push_back(&wm);
		}

		bool dirtySkyZ = false;
		std::vector<SGpuBlock*> wmBlocks;
		for (size_t si = 0; si < opaqueSkyWMs.size(); ++si)
		{
			SGpuWorldModel *pWM = opaqueSkyWMs[si];
			wmBlocks.clear();
			wmBlocks.reserve(pWM->blocks.size());
			for (size_t bi = 0; bi < pWM->blocks.size(); ++bi)
			{
				if (pWM->blocks[bi].triCount > 0)
					wmBlocks.push_back(&pWM->blocks[bi]);
			}
			if (wmBlocks.empty())
				continue;

			if (dirtySkyZ)
				m_pDevice->Clear(0, NULL, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);

			SetCameraMatrices(pWM->center, right, up, forward, fovDeg, 20000.0f, aspectOverride, 4.0f);
			m_pDevice->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);

			if (opts.viewMode == eView_LightmapOnly)
				DrawBlocksLightmapOnly(wmBlocks, opts);
			else if (opts.viewMode == eView_TexturedUnlit)
				DrawBlocksUnlitOrWire(wmBlocks, opts, false);
			else
				DrawBlocksTexturedLightmap(wmBlocks, opts, false, false);

			dirtySkyZ = true;
		}

		if (dirtySkyZ)
			m_pDevice->Clear(0, NULL, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);

		if (!translucentSkyWMs.empty() && opts.viewMode != eView_LightmapOnly)
		{
			m_pDevice->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			for (size_t si = 0; si < translucentSkyWMs.size(); ++si)
			{
				SGpuWorldModel *pWM = translucentSkyWMs[si];
				wmBlocks.clear();
				wmBlocks.reserve(pWM->blocks.size());
				for (size_t bi = 0; bi < pWM->blocks.size(); ++bi)
				{
					if (pWM->blocks[bi].triCount > 0)
						wmBlocks.push_back(&pWM->blocks[bi]);
				}
				if (wmBlocks.empty())
					continue;

				SetCameraMatrices(pWM->center, right, up, forward, fovDeg, 20000.0f, aspectOverride, 4.0f);
				if (opts.viewMode == eView_TexturedUnlit)
					DrawBlocksUnlitOrWire(wmBlocks, opts, false);
				else
					DrawBlocksTexturedLightmap(wmBlocks, opts, true, pWM->additive);
			}
		}
	}

	// 2. Main World camera & frustum
	SetCameraMatrices(camPos, right, up, forward, fovDeg, m_pWorld->farZ, aspectOverride, nearZ);
	m_pDevice->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
	m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);

	if (useFog)
	{
		const float nearF = m_pWorld->fogNearZ;
		const float farF = (std::max)(nearF + 10.0f, m_pWorld->fogFarZ);
		m_pDevice->SetRenderState(D3DRS_FOGENABLE, TRUE);
		m_pDevice->SetRenderState(D3DRS_FOGCOLOR, m_pWorld->fogColor & 0x00FFFFFFu);
		m_pDevice->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_LINEAR);
		m_pDevice->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_NONE);
		m_pDevice->SetRenderState(D3DRS_FOGSTART, *reinterpret_cast<const DWORD*>(&nearF));
		m_pDevice->SetRenderState(D3DRS_FOGEND, *reinterpret_cast<const DWORD*>(&farF));
	}

	D3DMATRIX matView, matProj, matVP;
	m_pDevice->GetTransform(D3DTS_VIEW, &matView);
	m_pDevice->GetTransform(D3DTS_PROJECTION, &matProj);
	MultiplyMatrices(matView, matProj, matVP);
	SFrustumPlane planes[6];
	ExtractFrustum(matVP, planes);

	std::vector<SGpuBlock*> opaqueBlocks;
	std::vector<SGpuBlock*> translucentBlocks;
	std::vector<SGpuBlock*> additiveBlocks;
	opaqueBlocks.reserve(m_MainBlocks.size() + 32);

	for (size_t bi = 0; bi < m_MainBlocks.size(); ++bi)
	{
		SGpuBlock &b = m_MainBlocks[bi];
		if (b.triCount == 0) continue;
		if (opts.frustumCull && !IsAABBVisible(planes, b.boundsMin, b.boundsMax))
			continue;
		opaqueBlocks.push_back(&b);
	}

	if (opts.showWorldModels)
	{
		for (size_t wi = 0; wi < m_WorldModels.size(); ++wi)
		{
			SGpuWorldModel &wm = m_WorldModels[wi];
			if (wm.isSky)
				continue;
			if (!wm.visible && !opts.showHiddenWorldModels)
				continue;
			if (opts.frustumCull && !IsAABBVisible(planes, wm.boundsMin, wm.boundsMax))
				continue;
			for (size_t bi = 0; bi < wm.blocks.size(); ++bi)
			{
				SGpuBlock &b = wm.blocks[bi];
				if (b.triCount == 0) continue;
				if (wm.translucent)
				{
					if (wm.additive)
						additiveBlocks.push_back(&b);
					else
						translucentBlocks.push_back(&b);
				}
				else
				{
					opaqueBlocks.push_back(&b);
				}
			}
		}
	}

	if (opts.wireframe)
	{
		DrawBlocksUnlitOrWire(opaqueBlocks, opts, true);
		if (!translucentBlocks.empty()) DrawBlocksUnlitOrWire(translucentBlocks, opts, true);
		if (!additiveBlocks.empty()) DrawBlocksUnlitOrWire(additiveBlocks, opts, true);
		if (includePolyGrids && opts.showPolyGrids)
		{
			DrawPolyGrids(camPos, right, up, forward, opts, planes, true);
			DrawPolyGrids(camPos, right, up, forward, opts, planes, false);
		}
	}
	else if (opts.viewMode == eView_LightmapOnly)
	{
		DrawBlocksLightmapOnly(opaqueBlocks, opts);
	}
	else if (opts.viewMode == eView_TexturedUnlit)
	{
		DrawBlocksUnlitOrWire(opaqueBlocks, opts, false);
		if (includePolyGrids && opts.showPolyGrids)
		{
			DrawPolyGrids(camPos, right, up, forward, opts, planes, true);
			DrawPolyGrids(camPos, right, up, forward, opts, planes, false);
		}
	}
	else
	{
		DrawBlocksTexturedLightmap(opaqueBlocks, opts, false, false);

		if (includePolyGrids && opts.showPolyGrids)
			DrawPolyGrids(camPos, right, up, forward, opts, planes, true);

		if (!translucentBlocks.empty())
		{
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			DrawBlocksTexturedLightmap(translucentBlocks, opts, true, false);
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
		}
		if (!additiveBlocks.empty())
		{
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			DrawBlocksTexturedLightmap(additiveBlocks, opts, true, true);
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
		}

		if (includePolyGrids && opts.showPolyGrids)
			DrawPolyGrids(camPos, right, up, forward, opts, planes, false);
	}

	m_pDevice->SetRenderState(D3DRS_FOGENABLE, FALSE);
}

void CDatRenderer::Render(
	const SDatCameraState &cam,
	const SDatRenderOptions &opts,
	float fps,
	float flySpeed,
	const char *pszViewpointLabel)
{
	if (!m_pDevice)
		return;

	const HRESULT coop = m_pDevice->TestCooperativeLevel();
	if (coop == D3DERR_DEVICELOST)
		return;
	if (coop == D3DERR_DEVICENOTRESET)
	{
		if (FAILED(m_pDevice->Reset(&m_PP)))
			return;
	}

	m_nLastDrawnTris = 0;

	const uint32_t clearColor = (m_pWorld && opts.enableFog && m_pWorld->fogEnabled)
		? (0xFF000000u | (m_pWorld->fogColor & 0x00FFFFFFu))
		: 0xFF181C24u;
	m_pDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, clearColor, 1.0f, 0);

	if (FAILED(m_pDevice->BeginScene()))
		return;

	if (m_pWorld)
	{
		LTVector right, up, forward;
		cam.GetBasis(right, up, forward);
		RenderWorldScene(cam.pos, right, up, forward, opts.fovDegrees, 0.0f, 4.0f, opts, true);
	}

	if (opts.showHUD)
	{
		DrawHud(cam, opts, fps, flySpeed, pszViewpointLabel);
	}

	m_pDevice->EndScene();
	m_pDevice->Present(NULL, NULL, NULL, NULL);
}

void CDatRenderer::DrawHudRect(float x, float y, float w, float h, uint32_t color)
{
	const SHudVertex verts[4] =
	{
		{ x,     y,     0.0f, 1.0f, color, 0.0f, 0.0f },
		{ x + w, y,     0.0f, 1.0f, color, 0.0f, 0.0f },
		{ x,     y + h, 0.0f, 1.0f, color, 0.0f, 0.0f },
		{ x + w, y + h, 0.0f, 1.0f, color, 0.0f, 0.0f }
	};
	m_pDevice->SetTexture(0, NULL);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
	m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
	m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
	m_pDevice->SetFVF(k_HudFVF);
	m_pDevice->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(SHudVertex));
}

void CDatRenderer::DrawHudText(float x, float y, uint32_t color, const char *pszText)
{
	if (!m_pFontTex || !pszText || !pszText[0])
		return;

	static std::vector<SHudVertex> verts;
	verts.clear();
	float curX = x;
	for (const unsigned char *p = reinterpret_cast<const unsigned char*>(pszText); *p; ++p)
	{
		const unsigned char c = *p;
		if (c < 32 || c >= 127)
		{
			curX += 8.0f;
			continue;
		}
		const SHudGlyph &g = m_Glyphs[c - 32];
		const float x0 = curX - 0.5f;
		const float y0 = y - 0.5f;
		const float x1 = x0 + g.cellW;
		const float y1 = y0 + g.cellH;

		const SHudVertex q[6] =
		{
			{ x0, y0, 0.0f, 1.0f, color, g.u0, g.v0 },
			{ x1, y0, 0.0f, 1.0f, color, g.u1, g.v0 },
			{ x0, y1, 0.0f, 1.0f, color, g.u0, g.v1 },
			{ x1, y0, 0.0f, 1.0f, color, g.u1, g.v0 },
			{ x1, y1, 0.0f, 1.0f, color, g.u1, g.v1 },
			{ x0, y1, 0.0f, 1.0f, color, g.u0, g.v1 }
		};
		verts.insert(verts.end(), q, q + 6);
		curX += g.advanceX;
	}

	if (verts.empty())
		return;

	m_pDevice->SetTexture(0, m_pFontTex);
	m_pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
	m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
	m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
	m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
	m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
	m_pDevice->SetFVF(k_HudFVF);
	m_pDevice->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)(verts.size() / 3u), verts.data(), sizeof(SHudVertex));
}

void CDatRenderer::DrawHud(
	const SDatCameraState &cam,
	const SDatRenderOptions &opts,
	float fps,
	float flySpeed,
	const char *pszViewpointLabel)
{
	m_pDevice->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
	m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	m_pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
	m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_COLORVERTEX, TRUE);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
	m_pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
	m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

	if (!m_pWorld)
	{
		DrawHudRect(12.0f, 12.0f, 520.0f, 64.0f, 0xCC10141Cu);
		DrawHudText(24.0f, 22.0f, 0xFFFFFFFFu, "DatViewer (LithTech v85) - No map loaded");
		DrawHudText(24.0f, 44.0f, 0xFF9CD2FFu, "Drag & drop a .dat file here or use File -> Open .dat (Ctrl+O)");
	}
	else
	{
		const char *pszMode = (opts.viewMode == eView_LightmapOnly) ? "2: Lightmap Only"
			: ((opts.viewMode == eView_TexturedUnlit) ? "3: Unlit Textures" : "1: Textured + Lightmap");

		const char *pSlash = strrchr(m_pWorld->datPath.c_str(), '\\');
		const char *pSlash2 = strrchr(m_pWorld->datPath.c_str(), '/');
		const char *pName = (pSlash > pSlash2) ? (pSlash + 1) : (pSlash2 ? (pSlash2 + 1) : m_pWorld->datPath.c_str());

		char line1[256], line2[256], line3[256], line4[256];
		const char *line5 = "RMB/Space: Look | WASD+QE: Move | Shift/Wheel: Speed | ,/.: FOV | F11: Full | 1/2/3: Mode | F1: HUD";

		snprintf(line1, sizeof(line1), "Map: %s | Mode: %s%s", pName, pszMode, opts.wireframe ? " + WIRE" : "");
		snprintf(line2, sizeof(line2), "FPS: %.0f | Tris: %u / %u | LMs: %u | Tex: %u ok / %u miss",
			fps, m_nLastDrawnTris, m_pWorld->totalTriangles, m_pWorld->totalLightmaps,
			m_TexCache.GetLoadedCount(), m_TexCache.GetMissingCount());
		snprintf(line3, sizeof(line3), "Pos: (%.0f, %.0f, %.0f) | Speed: %.0f | FOV: %.0f | View: %s",
			cam.pos.x, cam.pos.y, cam.pos.z, flySpeed, opts.fovDegrees, pszViewpointLabel ? pszViewpointLabel : "-");
		snprintf(line4, sizeof(line4), "Flags: [F2]Sky:%s [F4]WM:%s [P]Water:%s [F6]Fog:%s [F7]Alpha:%s [F8]Cull:%s [F10]2x:%s [F11]Full:%s",
			opts.showSkybox ? "ON" : "OFF",
			opts.showWorldModels ? "ON" : "OFF",
			opts.showPolyGrids ? "ON" : "OFF",
			opts.enableFog ? "ON" : "OFF",
			opts.enableAlphaTest ? "ON" : "OFF",
			opts.backfaceCull ? "ON" : "OFF",
			opts.saturate2x ? "ON" : "OFF",
			opts.fullscreen ? "ON" : "OFF");

		auto measureWidth = [&](const char *s) -> float
		{
			float w = 0.0f;
			for (const unsigned char *p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
				w += (*p >= 32 && *p < 127) ? m_Glyphs[*p - 32].advanceX : 8.0f;
			return w;
		};
		float maxW = (std::max)(measureWidth(line1), measureWidth(line2));
		maxW = (std::max)(maxW, measureWidth(line3));
		maxW = (std::max)(maxW, measureWidth(line4));
		maxW = (std::max)(maxW, measureWidth(line5));

		DrawHudRect(10.0f, 10.0f, maxW + 24.0f, 114.0f, 0xCC10141Cu);
		DrawHudText(18.0f, 16.0f, 0xFFFFFFFFu, line1);
		DrawHudText(18.0f, 36.0f, 0xFFB8E2FFu, line2);
		DrawHudText(18.0f, 56.0f, 0xFFDCE6F0u, line3);
		DrawHudText(18.0f, 76.0f, 0xFFA6D8B8u, line4);
		DrawHudText(18.0f, 96.0f, 0xFF9AA4B0u, line5);
	}

	m_pDevice->SetTexture(0, NULL);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
	m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
}

bool CDatRenderer::SaveBackBufferBMP(const char *pszBmpPath)
{
	if (!m_pDevice || !pszBmpPath || !pszBmpPath[0] || m_PP.BackBufferWidth == 0 || m_PP.BackBufferHeight == 0)
		return false;

	IDirect3DSurface9 *pBB = NULL;
	IDirect3DSurface9 *pSys = NULL;
	if (FAILED(m_pDevice->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &pBB)) || !pBB)
		return false;

	D3DSURFACE_DESC desc;
	pBB->GetDesc(&desc);
	if (FAILED(m_pDevice->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &pSys, NULL)) || !pSys)
	{
		pBB->Release();
		return false;
	}

	bool ok = false;
	if (SUCCEEDED(m_pDevice->GetRenderTargetData(pBB, pSys)))
	{
		D3DLOCKED_RECT lr;
		if (SUCCEEDED(pSys->LockRect(&lr, NULL, D3DLOCK_READONLY)))
		{
			FILE *fp = fopen(pszBmpPath, "wb");
			if (fp)
			{
				const uint32_t w = desc.Width;
				const uint32_t h = desc.Height;
				const uint32_t imgSize = w * h * 4u;
				BITMAPFILEHEADER bfh;
				BITMAPINFOHEADER bih;
				memset(&bfh, 0, sizeof(bfh));
				memset(&bih, 0, sizeof(bih));
				bfh.bfType = 0x4D42;
				bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
				bfh.bfSize = bfh.bfOffBits + imgSize;
				bih.biSize = sizeof(bih);
				bih.biWidth = (LONG)w;
				bih.biHeight = -(LONG)h;
				bih.biPlanes = 1;
				bih.biBitCount = 32;
				bih.biCompression = BI_RGB;
				fwrite(&bfh, sizeof(bfh), 1, fp);
				fwrite(&bih, sizeof(bih), 1, fp);
				for (uint32_t y = 0; y < h; ++y)
				{
					fwrite(reinterpret_cast<const uint8_t*>(lr.pBits) + (size_t)y * lr.Pitch, 4, w, fp);
				}
				fclose(fp);
				ok = true;
			}
			pSys->UnlockRect();
		}
	}

	pSys->Release();
	pBB->Release();
	return ok;
}

void CDatRenderer::DrawPolyGrids(
	const LTVector &camPos,
	const LTVector &camRight,
	const LTVector &camUp,
	const LTVector &camForward,
	const SDatRenderOptions &opts,
	const SFrustumPlane planes[6],
	bool renderEarlyPass)
{
	if (m_PolyGrids.empty())
		return;

	D3DMATRIX matIdent;
	MakeIdentityMatrix(matIdent);

	DWORD oldFogEnable = FALSE;
	DWORD oldFogColor = 0;
	m_pDevice->GetRenderState(D3DRS_FOGENABLE, &oldFogEnable);
	m_pDevice->GetRenderState(D3DRS_FOGCOLOR, &oldFogColor);

	static std::vector<SPolyGridVertex> s_verts;
	m_pDevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_COLORVERTEX, TRUE);

	struct SPolyGridDrawItem
	{
		size_t idx;
		float aabbDistSq;
		int layerRank;
	};
	std::vector<SPolyGridDrawItem> drawOrder;
	drawOrder.reserve(m_PolyGrids.size());

	for (size_t gi = 0; gi < m_PolyGrids.size(); ++gi)
	{
		const SGpuPolyGrid &pg = m_PolyGrids[gi];
		const SDatPolyGrid &desc = pg.desc;
		if (desc.renderEarly != renderEarlyPass)
			continue;
		if (pg.width < 2 || pg.height < 2 || pg.triCount == 0 || pg.indices.empty())
			continue;
		if (opts.frustumCull && !IsAABBVisible(planes, pg.boundsMin, pg.boundsMax))
			continue;

		const float cx = (std::max)(pg.boundsMin.x, (std::min)(camPos.x, pg.boundsMax.x));
		const float cy = (std::max)(pg.boundsMin.y, (std::min)(camPos.y, pg.boundsMax.y));
		const float cz = (std::max)(pg.boundsMin.z, (std::min)(camPos.z, pg.boundsMax.z));
		const float dx = camPos.x - cx;
		const float dy = camPos.y - cy;
		const float dz = camPos.z - cz;

		SPolyGridDrawItem item;
		item.idx = gi;
		item.aabbDistSq = dx * dx + dy * dy + dz * dz;
		item.layerRank = desc.additive ? 2 : (desc.multiply ? 0 : 1);
		drawOrder.push_back(item);
	}

	std::sort(drawOrder.begin(), drawOrder.end(),
		[](const SPolyGridDrawItem &a, const SPolyGridDrawItem &b)
		{
			if (fabsf(a.aabbDistSq - b.aabbDistSq) > 1e-2f)
				return a.aabbDistSq > b.aabbDistSq;
			if (a.layerRank != b.layerRank)
				return a.layerRank < b.layerRank;
			return a.idx < b.idx;
		});

	// Keep overlapping stacked water layers (e.g. Multiply base + Additive surface glow)
	// in proper blend order (Multiply -> Alpha -> Additive) regardless of side edges.
	for (size_t i = 0; i < drawOrder.size(); ++i)
	{
		for (size_t j = i + 1; j < drawOrder.size(); ++j)
		{
			const SGpuPolyGrid &pgI = m_PolyGrids[drawOrder[i].idx];
			const SGpuPolyGrid &pgJ = m_PolyGrids[drawOrder[j].idx];
			const bool overlapXZ =
				(pgI.boundsMin.x <= pgJ.boundsMax.x && pgI.boundsMax.x >= pgJ.boundsMin.x) &&
				(pgI.boundsMin.z <= pgJ.boundsMax.z && pgI.boundsMax.z >= pgJ.boundsMin.z);
			const float yDiff = fabsf(pgI.desc.pos.y - pgJ.desc.pos.y);
			if (overlapXZ && yDiff < 64.0f && drawOrder[i].layerRank > drawOrder[j].layerRank)
				std::swap(drawOrder[i], drawOrder[j]);
		}
	}

	for (size_t di = 0; di < drawOrder.size(); ++di)
	{
		const SGpuPolyGrid &pg = m_PolyGrids[drawOrder[di].idx];
		const SDatPolyGrid &desc = pg.desc;

		const uint32_t w = pg.width;
		const uint32_t h = pg.height;

		const float xInc = (desc.dims.x * 2.0f) / (float)(w - 1u);
		const float zInc = (desc.dims.z * 2.0f) / (float)(h - 1u);
		const float yScale = desc.dims.y / 127.0f;
		const float xStart = -((float)(w - 1u) * 0.5f) * xInc;
		const float zStart = -((float)(h - 1u) * 0.5f) * zInc;

		const float xTexScale = (desc.dims.x > 0.001f) ? (pg.curXScale / (2.0f * desc.dims.x)) : 0.0f;
		const float zTexScale = (desc.dims.z > 0.001f) ? (pg.curYScale / (2.0f * desc.dims.z)) : 0.0f;
		const float startU = fmodf(pg.curXPan, 1.0f);
		const float startV = fmodf(pg.curYPan, 1.0f);
		const float uInc = xInc * xTexScale;
		const float vInc = zInc * zTexScale;

		// Build world transform and transform camera pos into local PolyGrid space for Fresnel
		LTMatrix rotMat;
		gr_SetupMatrixEuler(desc.euler, rotMat.m);
		D3DMATRIX matWorld;
		MakeIdentityMatrix(matWorld);
		matWorld._11 = rotMat.m[0][0]; matWorld._12 = rotMat.m[1][0]; matWorld._13 = rotMat.m[2][0];
		matWorld._21 = rotMat.m[0][1]; matWorld._22 = rotMat.m[1][1]; matWorld._23 = rotMat.m[2][1];
		matWorld._31 = rotMat.m[0][2]; matWorld._32 = rotMat.m[1][2]; matWorld._33 = rotMat.m[2][2];
		matWorld._41 = desc.pos.x;     matWorld._42 = desc.pos.y;     matWorld._43 = desc.pos.z;

		const LTVector camDelta = camPos - desc.pos;
		const LTVector camLocal(
			camDelta.x * rotMat.m[0][0] + camDelta.y * rotMat.m[1][0] + camDelta.z * rotMat.m[2][0],
			camDelta.x * rotMat.m[0][1] + camDelta.y * rotMat.m[1][1] + camDelta.z * rotMat.m[2][1],
			camDelta.x * rotMat.m[0][2] + camDelta.y * rotMat.m[1][2] + camDelta.z * rotMat.m[2][2]);

		const bool bEnvMap = (pg.envMapTex && !pg.envMapTex->missing && (pg.envMapTex->pD3DTex || pg.envMapTex->pD3DCubeTex));
		const uint32_t clampedAlphaByte = (uint32_t)(LTCLAMP(desc.alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
		const uint32_t baseAlphaBits = bEnvMap ? (desc.fresnel ? 0u : (128u << 24)) : (clampedAlphaByte << 24);

		s_verts.clear();
		s_verts.reserve(pg.vertCount);

		float curZ = zStart;
		float curV = startV;
		for (uint32_t py = 0; py < h; ++py)
		{
			float curX = xStart;
			float curU = startU;
			const uint32_t yUp = (py > 0) ? (py - 1u) : 0u;
			const uint32_t yDn = (py + 1u < h) ? (py + 1u) : (h - 1u);
			const float zSpan = (std::max)(0.001f, (float)(yDn - yUp) * zInc);

			for (uint32_t px = 0; px < w; ++px)
			{
				const size_t idx = (size_t)py * w + px;
				if (pg.validVerts[idx])
				{
					const int8_t hVal = pg.data[idx];
					const uint32_t xL = (px > 0) ? (px - 1u) : 0u;
					const uint32_t xR = (px + 1u < w) ? (px + 1u) : (w - 1u);
					const float xSpan = (std::max)(0.001f, (float)(xR - xL) * xInc);

					const float dHx = (float)(pg.data[(size_t)py * w + xL] - pg.data[(size_t)py * w + xR]) * yScale;
					const float dHz = (float)(pg.data[(size_t)yUp * w + px] - pg.data[(size_t)yDn * w + px]) * yScale;
					LTVector nrm(dHx * zSpan, xSpan * zSpan, dHz * xSpan);
					nrm.Norm();

					uint32_t col = pg.colorTable[hVal + 128] | baseAlphaBits;
					const LTVector vPos(curX, (float)hVal * yScale, curZ);
					if (bEnvMap && desc.fresnel)
					{
						const LTVector toPt = camLocal - vPos;
						const float mag = toPt.Mag();
						const float absDot = (mag > 1e-5f) ? fabsf(toPt.Dot(nrm) / mag) : 1.0f;
						const uint32_t lutIdx = (std::min)(1023u, (uint32_t)(absDot * 1023.0f));
						col = (col & 0x00FFFFFFu) | pg.fresnelLUT[lutIdx];
					}

					SPolyGridVertex v;
					v.x = vPos.x; v.y = vPos.y; v.z = vPos.z;
					v.nx = nrm.x; v.ny = nrm.y; v.nz = nrm.z;
					v.color = col;
					v.u0 = curU;
					v.v0 = curV;
					s_verts.push_back(v);
				}
				curX += xInc;
				curU += uInc;
			}
			curZ += zInc;
			curV += vInc;
		}

		if (s_verts.empty())
			continue;

		m_pDevice->SetTransform(D3DTS_WORLD, &matWorld);
		m_pDevice->SetRenderState(D3DRS_CULLMODE, (!opts.backfaceCull || !desc.backfaceCull) ? D3DCULL_NONE : D3DCULL_CCW);

		if (opts.wireframe)
		{
			m_pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_WIREFRAME);
			m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			m_pDevice->SetTexture(0, NULL);
			m_pDevice->SetTexture(1, NULL);
			m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
			m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
			m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
			m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
			m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
		}
		else
		{
			m_pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);

			if (desc.additive)
			{
				m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
				m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
				m_pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
				m_pDevice->SetRenderState(D3DRS_FOGENABLE, FALSE);
				m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			}
			else if (desc.multiply)
			{
				m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
				m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ZERO);
				m_pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCCOLOR);
				m_pDevice->SetRenderState(D3DRS_FOGENABLE, FALSE);
				m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			}
			else
			{
				const bool translucent = bEnvMap || (desc.alpha < 0.999f);
				m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, translucent ? TRUE : FALSE);
				m_pDevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
				m_pDevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
				m_pDevice->SetRenderState(D3DRS_FOGENABLE, oldFogEnable);
				m_pDevice->SetRenderState(D3DRS_FOGCOLOR, oldFogColor);
				m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, translucent ? FALSE : TRUE);
			}

			IDirect3DTexture9 *pBase = (pg.baseTex && pg.baseTex->pD3DTex && !pg.baseTex->missing)
				? pg.baseTex->pD3DTex
				: m_TexCache.GetWhiteTexture();
			m_pDevice->SetTexture(0, pBase);
			m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
			m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);

			if (bEnvMap)
			{
				// Matches d3d_SetEnvMapTextureStates in drawpolygrid.cpp
				const uint32_t tfactor = (clampedAlphaByte << 24) | 0x00FFFFFFu;
				m_pDevice->SetRenderState(D3DRS_TEXTUREFACTOR, tfactor);

				m_pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);

				const bool bCubic = (pg.envMapTex->isCubeMap && pg.envMapTex->pD3DCubeTex != NULL);
				if (bCubic)
					m_pDevice->SetTexture(1, pg.envMapTex->pD3DCubeTex);
				else
					m_pDevice->SetTexture(1, pg.envMapTex->pD3DTex);

				m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
				m_pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR | 1);
				m_pDevice->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, bCubic ? D3DTTFF_COUNT3 : D3DTTFF_COUNT2);

				D3DMATRIX matTex1;
				MakeIdentityMatrix(matTex1);
				if (bCubic)
				{
					// Pure cam->world 3D reflection vector transform for IDirect3DCubeTexture9
					matTex1._11 = camRight.x;   matTex1._12 = camRight.y;   matTex1._13 = camRight.z;
					matTex1._21 = camUp.x;      matTex1._22 = camUp.y;      matTex1._23 = camUp.z;
					matTex1._31 = camForward.x; matTex1._32 = camForward.y; matTex1._33 = camForward.z;
				}
				else
				{
					// mCamToWorld * mTex1Trans: maps world-space reflection (Rx, Ry, Rz) -> (0.5*Rx + 0.5, 0.5*Rz + 0.5)
					matTex1._11 = 0.5f * camRight.x;   matTex1._12 = 0.5f * camRight.z;   matTex1._13 = camRight.z;
					matTex1._21 = 0.5f * camUp.x;      matTex1._22 = 0.5f * camUp.z;      matTex1._23 = camUp.z;
					matTex1._31 = 0.5f * camForward.x; matTex1._32 = 0.5f * camForward.z; matTex1._33 = camForward.z;
					matTex1._41 = 0.5f;                matTex1._42 = 0.5f;                matTex1._43 = 0.0f;
				}
				m_pDevice->SetTransform(D3DTS_TEXTURE1, &matTex1);
			}
			else
			{
				m_pDevice->SetTexture(1, NULL);
				m_pDevice->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
				m_pDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
				m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
				m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
			}
		}

		m_pDevice->SetFVF(k_PolyGridFVF);
		m_pDevice->DrawIndexedPrimitiveUP(
			D3DPT_TRIANGLELIST,
			0,
			(UINT)s_verts.size(),
			pg.triCount,
			pg.indices.data(),
			D3DFMT_INDEX16,
			s_verts.data(),
			sizeof(SPolyGridVertex));
		m_nLastDrawnTris += pg.triCount;
	}

	m_pDevice->SetTexture(0, NULL);
	m_pDevice->SetTexture(1, NULL);
	m_pDevice->SetSamplerState(1, D3DSAMP_ADDRESSW, D3DTADDRESS_WRAP);
	m_pDevice->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
	m_pDevice->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, D3DTSS_TCI_PASSTHRU | 1);
	m_pDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
	m_pDevice->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
	m_pDevice->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFFFFFFFFu);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
	m_pDevice->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
	m_pDevice->SetRenderState(D3DRS_FOGENABLE, oldFogEnable);
	m_pDevice->SetRenderState(D3DRS_FOGCOLOR, oldFogColor);
	m_pDevice->SetRenderState(D3DRS_CULLMODE, opts.backfaceCull ? D3DCULL_CCW : D3DCULL_NONE);
	m_pDevice->SetTransform(D3DTS_WORLD, &matIdent);
}

LTVector CDatRenderer::SelectBestWaterCapturePos(
	const SGpuPolyGrid &pg,
	const LTVector &defaultPos,
	const SDatRenderOptions &bakeOpts)
{
	IDirect3DDevice9 *pDevice = m_pDevice;
	const D3DFORMAT depthFmt = m_PP.AutoDepthStencilFormat;
	LTMatrix rotMat;
	gr_SetupMatrixEuler(pg.desc.euler, rotMat.m);
	const float dimsX = pg.desc.dims.x;
	const float dimsZ = pg.desc.dims.z;
	const uint32_t kProbeSize = 64u;
		IDirect3DTexture9 *pRTColor = NULL;
		IDirect3DSurface9 *pRTSurf = NULL;
		IDirect3DSurface9 *pRTDepth = NULL;
		IDirect3DSurface9 *pSysSurf = NULL;

		if (FAILED(pDevice->CreateTexture(kProbeSize, kProbeSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &pRTColor, NULL)) ||
			!pRTColor ||
			FAILED(pRTColor->GetSurfaceLevel(0, &pRTSurf)) ||
			!pRTSurf)
		{
			if (pRTSurf) pRTSurf->Release();
			if (pRTColor) pRTColor->Release();
			return defaultPos;
		}

		HRESULT hrDS = pDevice->CreateDepthStencilSurface(kProbeSize, kProbeSize, depthFmt, D3DMULTISAMPLE_NONE, 0, TRUE, &pRTDepth, NULL);
		if (FAILED(hrDS) || !pRTDepth)
			hrDS = pDevice->CreateDepthStencilSurface(kProbeSize, kProbeSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &pRTDepth, NULL);
		if (FAILED(hrDS) || !pRTDepth)
			hrDS = pDevice->CreateDepthStencilSurface(kProbeSize, kProbeSize, D3DFMT_D16, D3DMULTISAMPLE_NONE, 0, TRUE, &pRTDepth, NULL);
		if (FAILED(hrDS) || !pRTDepth ||
			FAILED(pDevice->CreateOffscreenPlainSurface(kProbeSize, kProbeSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &pSysSurf, NULL)) ||
			!pSysSurf)
		{
			if (pSysSurf) pSysSurf->Release();
			if (pRTDepth) pRTDepth->Release();
			pRTSurf->Release();
			pRTColor->Release();
			return defaultPos;
		}

		IDirect3DSurface9 *pOldRT = NULL;
		IDirect3DSurface9 *pOldDS = NULL;
		D3DVIEWPORT9 oldVP;
		D3DMATRIX oldWorld, oldView, oldProj;
		pDevice->GetRenderTarget(0, &pOldRT);
		pDevice->GetDepthStencilSurface(&pOldDS);
		pDevice->GetViewport(&oldVP);
		pDevice->GetTransform(D3DTS_WORLD, &oldWorld);
		pDevice->GetTransform(D3DTS_VIEW, &oldView);
		pDevice->GetTransform(D3DTS_PROJECTION, &oldProj);

		pDevice->SetRenderTarget(0, pRTSurf);
		pDevice->SetDepthStencilSurface(pRTDepth);
		D3DVIEWPORT9 vp;
		vp.X = 0; vp.Y = 0; vp.Width = kProbeSize; vp.Height = kProbeSize; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
		pDevice->SetViewport(&vp);

		struct SProbeFace { LTVector right, up, forward; };
		const SProbeFace kProbeFaces[6] =
		{
			{ LTVector( 0.0f, 0.0f, -1.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 1.0f, 0.0f,  0.0f) }, // 0: +X
			{ LTVector( 0.0f, 0.0f,  1.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector(-1.0f, 0.0f,  0.0f) }, // 1: -X
			{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 0.0f, -1.0f), LTVector( 0.0f, 1.0f,  0.0f) }, // 2: +Y
			{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 0.0f,  1.0f), LTVector( 0.0f, -1.0f, 0.0f) }, // 3: -Y
			{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 0.0f, 0.0f,  1.0f) }, // 4: +Z
			{ LTVector(-1.0f, 0.0f,  0.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 0.0f, 0.0f, -1.0f) }  // 5: -Z
		};

		SDatRenderOptions voidOpts = bakeOpts;
		voidOpts.showSkybox = false;
		voidOpts.enableFog = false;

		SDatRenderOptions litOpts = bakeOpts;

		struct SProbeStats
		{
			bool valid;
			float belowHorizonVoid;
			float downFaceVoid;
			float totalVoid;
			float upperMeanLuma;
			float darkFrac;
		};

		auto evalCandidate = [&](const LTVector &pos, bool forceLit) -> SProbeStats
		{
			SProbeStats st;
			st.valid = false;
			st.belowHorizonVoid = 1.0f;
			st.downFaceVoid = 1.0f;
			st.totalVoid = 1.0f;
			st.upperMeanLuma = 0.0f;
			st.darkFrac = 1.0f;

			uint32_t downVoidCount = 0;
			uint32_t horizBottomVoid = 0;
			uint32_t totalVoidCount = 0;
			float maxSideBottomVoid = 0.0f;

			for (int f = 0; f < 6; ++f)
			{
				pDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFFFF00FFu, 1.0f, 0);
				if (FAILED(pDevice->BeginScene()))
					return st;
				RenderWorldScene(pos, kProbeFaces[f].right, kProbeFaces[f].up, kProbeFaces[f].forward, 90.0f, 1.0f, 2.0f, voidOpts, false);
				pDevice->EndScene();
				if (FAILED(pDevice->GetRenderTargetData(pRTSurf, pSysSurf)))
					return st;
				D3DLOCKED_RECT lr;
				if (FAILED(pSysSurf->LockRect(&lr, NULL, D3DLOCK_READONLY)))
					return st;

				uint32_t faceBottomVoid = 0;
				for (uint32_t py = 0; py < kProbeSize; ++py)
				{
					const uint32_t *row = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(lr.pBits) + (size_t)py * lr.Pitch);
					for (uint32_t px = 0; px < kProbeSize; ++px)
					{
						const uint32_t c = row[px];
						const uint32_t r = (c >> 16) & 0xFFu;
						const uint32_t g = (c >> 8) & 0xFFu;
						const uint32_t b = c & 0xFFu;
						const bool isVoid = (r >= 245u && g <= 10u && b >= 245u);
						if (isVoid)
						{
							++totalVoidCount;
							if (f == 3)
								++downVoidCount;
							else if (f != 2 && py >= (kProbeSize / 2u))
							{
								++horizBottomVoid;
								++faceBottomVoid;
							}
						}
					}
				}
				pSysSurf->UnlockRect();
				if (f != 2 && f != 3)
				{
					const float sideFrac = (float)faceBottomVoid / (float)(kProbeSize * (kProbeSize / 2u));
					if (sideFrac > maxSideBottomVoid)
						maxSideBottomVoid = sideFrac;
				}
			}

			st.downFaceVoid = (float)downVoidCount / (float)(kProbeSize * kProbeSize);
			st.belowHorizonVoid = (float)(downVoidCount + horizBottomVoid) / (float)(3u * kProbeSize * kProbeSize);
			st.totalVoid = (float)totalVoidCount / (float)(6u * kProbeSize * kProbeSize);
			st.valid = (st.downFaceVoid <= 0.03f) &&
				(st.belowHorizonVoid <= 0.04f) &&
				(maxSideBottomVoid <= 0.12f) &&
				(st.totalVoid <= 0.60f);

			if (st.valid || forceLit)
			{
				double lumaSum = 0.0;
				uint32_t darkCount = 0;
				uint32_t upperCount = 0;
				const int kUpperFaces[5] = { 0, 1, 2, 4, 5 };
				for (int ui = 0; ui < 5; ++ui)
				{
					const int f = kUpperFaces[ui];
					pDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF181C24u, 1.0f, 0);
					if (FAILED(pDevice->BeginScene()))
						return st;
					RenderWorldScene(pos, kProbeFaces[f].right, kProbeFaces[f].up, kProbeFaces[f].forward, 90.0f, 1.0f, 2.0f, litOpts, false);
					pDevice->EndScene();
					if (FAILED(pDevice->GetRenderTargetData(pRTSurf, pSysSurf)))
						return st;
					D3DLOCKED_RECT lr;
					if (FAILED(pSysSurf->LockRect(&lr, NULL, D3DLOCK_READONLY)))
						return st;
					const uint32_t yLimit = (f == 2) ? kProbeSize : (kProbeSize / 2u);
					for (uint32_t py = 0; py < yLimit; ++py)
					{
						const uint32_t *row = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(lr.pBits) + (size_t)py * lr.Pitch);
						for (uint32_t px = 0; px < kProbeSize; ++px)
						{
							const uint32_t c = row[px];
							const float luma = 0.299f * (float)((c >> 16) & 0xFFu) +
								0.587f * (float)((c >> 8) & 0xFFu) +
								0.114f * (float)(c & 0xFFu);
							lumaSum += luma;
							if (luma < 24.0f)
								++darkCount;
							++upperCount;
						}
					}
					pSysSurf->UnlockRect();
				}
				if (upperCount > 0)
				{
					st.upperMeanLuma = (float)(lumaSum / (double)upperCount);
					st.darkFrac = (float)darkCount / (float)upperCount;
				}
			}
			return st;
		};

		LTVector bestPos = defaultPos;
		const SProbeStats p0 = evalCandidate(defaultPos, true);
		const bool p0Healthy = p0.valid && (p0.upperMeanLuma >= 35.0f) && (p0.darkFrac <= 0.75f);
		if (!p0Healthy)
		{
			const float kSteps[7] = { 0.0f, -0.22f, 0.22f, -0.45f, 0.45f, -0.68f, 0.68f };
			bool hasValid = p0.valid;
			float bestScore = p0.valid
				? (p0.upperMeanLuma * (1.0f - 0.5f * p0.darkFrac))
				: -1e9f;
			float minVoid = p0.belowHorizonVoid + 0.25f * p0.totalVoid;

			for (int ix = 0; ix < 7; ++ix)
			{
				for (int iz = 0; iz < 7; ++iz)
				{
					if (ix == 0 && iz == 0)
						continue;
					const float lx = kSteps[ix] * dimsX;
					const float lz = kSteps[iz] * dimsZ;
					const LTVector candPos(
						defaultPos.x + lx * rotMat.m[0][0] + lz * rotMat.m[0][2],
						defaultPos.y + lx * rotMat.m[1][0] + lz * rotMat.m[1][2],
						defaultPos.z + lx * rotMat.m[2][0] + lz * rotMat.m[2][2]);

					const SProbeStats st = evalCandidate(candPos, false);
					if (st.valid)
					{
						const float distPenalty = 6.0f * (fabsf(kSteps[ix]) + fabsf(kSteps[iz]));
						const float score = st.upperMeanLuma * (1.0f - 0.5f * st.darkFrac) - distPenalty;
						if (!hasValid || score > bestScore)
						{
							hasValid = true;
							bestScore = score;
							bestPos = candPos;
						}
					}
					else if (!hasValid)
					{
						const float v = st.belowHorizonVoid + 0.25f * st.totalVoid;
						if (v < minVoid)
						{
							minVoid = v;
							bestPos = candPos;
						}
					}
				}
			}
		}

		if (pOldRT) { pDevice->SetRenderTarget(0, pOldRT); pOldRT->Release(); }
		pDevice->SetDepthStencilSurface(pOldDS);
		if (pOldDS) pOldDS->Release();
		pDevice->SetViewport(&oldVP);
		pDevice->SetTransform(D3DTS_WORLD, &oldWorld);
		pDevice->SetTransform(D3DTS_VIEW, &oldView);
		pDevice->SetTransform(D3DTS_PROJECTION, &oldProj);

		pSysSurf->Release();
		pRTDepth->Release();
		pRTSurf->Release();
		pRTColor->Release();

		return bestPos;
	}

bool CDatRenderer::BakeWaterEnvMapDTX(
	const LTVector &captureWorldPos,
	uint32_t outputSize,
	bool cubeMap,
	const SDatRenderOptions &opts,
	const char *pszOutDtxPath,
	int32_t applyGridIndex,
	std::string &outError)
{
	outError.clear();
	if (!m_pDevice || !m_pWorld)
	{
		outError = "No world or D3D9 device initialized.";
		return false;
	}
	if (!pszOutDtxPath || !pszOutDtxPath[0])
	{
		outError = "No output .dtx path specified.";
		return false;
	}
	if (m_pDevice->TestCooperativeLevel() != D3D_OK)
	{
		outError = "D3D9 device is not ready (minimized or lost).";
		return false;
	}

	uint32_t maxTex = 2048u;
	D3DCAPS9 caps;
	if (SUCCEEDED(m_pDevice->GetDeviceCaps(&caps)))
	{
		const uint32_t capMin = (std::min)((uint32_t)caps.MaxTextureWidth, (uint32_t)caps.MaxTextureHeight);
		if (capMin >= 128u)
			maxTex = (std::min)(maxTex, capMin);
	}
	const uint32_t faceSize = (std::min)(maxTex, (std::max)(256u, outputSize * 2u));

	IDirect3DTexture9 *pRTColor = NULL;
	IDirect3DSurface9 *pRTSurf = NULL;
	IDirect3DSurface9 *pRTDepth = NULL;
	IDirect3DSurface9 *pSysSurf = NULL;

	if (FAILED(m_pDevice->CreateTexture(faceSize, faceSize, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &pRTColor, NULL)) ||
		!pRTColor ||
		FAILED(pRTColor->GetSurfaceLevel(0, &pRTSurf)) ||
		!pRTSurf)
	{
		if (pRTSurf) pRTSurf->Release();
		if (pRTColor) pRTColor->Release();
		outError = "Failed creating offscreen D3D9 render target for cubemap capture.";
		return false;
	}

	HRESULT hrDS = m_pDevice->CreateDepthStencilSurface(faceSize, faceSize, m_PP.AutoDepthStencilFormat, D3DMULTISAMPLE_NONE, 0, TRUE, &pRTDepth, NULL);
	if (FAILED(hrDS) || !pRTDepth)
		hrDS = m_pDevice->CreateDepthStencilSurface(faceSize, faceSize, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &pRTDepth, NULL);
	if (FAILED(hrDS) || !pRTDepth)
		hrDS = m_pDevice->CreateDepthStencilSurface(faceSize, faceSize, D3DFMT_D16, D3DMULTISAMPLE_NONE, 0, TRUE, &pRTDepth, NULL);
	if (FAILED(hrDS) || !pRTDepth ||
		FAILED(m_pDevice->CreateOffscreenPlainSurface(faceSize, faceSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &pSysSurf, NULL)) ||
		!pSysSurf)
	{
		if (pSysSurf) pSysSurf->Release();
		if (pRTDepth) pRTDepth->Release();
		pRTSurf->Release();
		pRTColor->Release();
		outError = "Failed creating offscreen depth-stencil or readback surface.";
		return false;
	}

	IDirect3DSurface9 *pOldRT = NULL;
	IDirect3DSurface9 *pOldDS = NULL;
	D3DVIEWPORT9 oldVP;
	D3DMATRIX oldWorld, oldView, oldProj;
	m_pDevice->GetRenderTarget(0, &pOldRT);
	m_pDevice->GetDepthStencilSurface(&pOldDS);
	m_pDevice->GetViewport(&oldVP);
	m_pDevice->GetTransform(D3DTS_WORLD, &oldWorld);
	m_pDevice->GetTransform(D3DTS_VIEW, &oldView);
	m_pDevice->GetTransform(D3DTS_PROJECTION, &oldProj);

	m_pDevice->SetRenderTarget(0, pRTSurf);
	m_pDevice->SetDepthStencilSurface(pRTDepth);
	D3DVIEWPORT9 faceVP;
	faceVP.X = 0;
	faceVP.Y = 0;
	faceVP.Width = faceSize;
	faceVP.Height = faceSize;
	faceVP.MinZ = 0.0f;
	faceVP.MaxZ = 1.0f;
	m_pDevice->SetViewport(&faceVP);

	struct SCubeFaceBasis
	{
		LTVector right, up, forward;
	};
	// 2D mode uses 5 upper-hemisphere faces; CubeMap mode captures all 6 D3DCUBEMAP_FACES (+X,-X,+Y,-Y,+Z,-Z).
	const SCubeFaceBasis kFaces2D[5] =
	{
		{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 0.0f, -1.0f), LTVector( 0.0f, 1.0f,  0.0f) }, // 0: +Y (UP)
		{ LTVector( 0.0f, 0.0f, -1.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 1.0f, 0.0f,  0.0f) }, // 1: +X (RT)
		{ LTVector( 0.0f, 0.0f,  1.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector(-1.0f, 0.0f,  0.0f) }, // 2: -X (LF)
		{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 0.0f, 0.0f,  1.0f) }, // 3: +Z (FR)
		{ LTVector(-1.0f, 0.0f,  0.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 0.0f, 0.0f, -1.0f) }  // 4: -Z (BK)
	};
	const SCubeFaceBasis kFacesCube[6] =
	{
		{ LTVector( 0.0f, 0.0f, -1.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 1.0f, 0.0f,  0.0f) }, // 0: +X
		{ LTVector( 0.0f, 0.0f,  1.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector(-1.0f, 0.0f,  0.0f) }, // 1: -X
		{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 0.0f, -1.0f), LTVector( 0.0f, 1.0f,  0.0f) }, // 2: +Y
		{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 0.0f,  1.0f), LTVector( 0.0f, -1.0f, 0.0f) }, // 3: -Y
		{ LTVector( 1.0f, 0.0f,  0.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 0.0f, 0.0f,  1.0f) }, // 4: +Z
		{ LTVector(-1.0f, 0.0f,  0.0f), LTVector(0.0f, 1.0f,  0.0f), LTVector( 0.0f, 0.0f, -1.0f) }  // 5: -Z
	};
	const int faceCount = cubeMap ? 6 : 5;
	const SCubeFaceBasis *pFaceBases = cubeMap ? kFacesCube : kFaces2D;

	SDatRenderOptions bakeOpts = opts;
	bakeOpts.viewMode = eView_TexturedLightmap;
	bakeOpts.wireframe = false;
	bakeOpts.showSkybox = true;
	bakeOpts.showWorldModels = true;
	bakeOpts.showHiddenWorldModels = false;
	bakeOpts.enableAlphaTest = true;
	bakeOpts.backfaceCull = true;
	bakeOpts.frustumCull = true;
	bakeOpts.showHUD = false;
	bakeOpts.showPolyGrids = false;

	LTVector effectiveCapturePos = captureWorldPos;
	if (applyGridIndex >= 0 && (size_t)applyGridIndex < m_PolyGrids.size())
	{
		effectiveCapturePos = SelectBestWaterCapturePos(
			m_PolyGrids[(size_t)applyGridIndex],
			captureWorldPos,
			bakeOpts);
	}

	const uint32_t clearColor = (bakeOpts.enableFog && m_pWorld->fogEnabled)
		? (0xFF000000u | (m_pWorld->fogColor & 0x00FFFFFFu))
		: 0xFF181C24u;

	std::vector<std::vector<uint32_t>> facePixels((size_t)faceCount);
	bool captureOk = true;
	for (int f = 0; f < faceCount; ++f)
	{
		m_pDevice->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, clearColor, 1.0f, 0);
		if (FAILED(m_pDevice->BeginScene()))
		{
			captureOk = false;
			break;
		}
		RenderWorldScene(
			effectiveCapturePos,
			pFaceBases[f].right,
			pFaceBases[f].up,
			pFaceBases[f].forward,
			90.0f,
			1.0f,
			2.0f,
			bakeOpts,
			false);
		m_pDevice->EndScene();

		if (FAILED(m_pDevice->GetRenderTargetData(pRTSurf, pSysSurf)))
		{
			captureOk = false;
			break;
		}
		D3DLOCKED_RECT lr;
		if (FAILED(pSysSurf->LockRect(&lr, NULL, D3DLOCK_READONLY)))
		{
			captureOk = false;
			break;
		}
		facePixels[f].resize((size_t)faceSize * faceSize);
		for (uint32_t y = 0; y < faceSize; ++y)
		{
			const uint8_t *pRow = reinterpret_cast<const uint8_t*>(lr.pBits) + (size_t)y * lr.Pitch;
			memcpy(&facePixels[f][(size_t)y * faceSize], pRow, faceSize * sizeof(uint32_t));
		}
		pSysSurf->UnlockRect();
	}

	if (pOldRT) { m_pDevice->SetRenderTarget(0, pOldRT); pOldRT->Release(); }
	m_pDevice->SetDepthStencilSurface(pOldDS);
	if (pOldDS) pOldDS->Release();
	m_pDevice->SetViewport(&oldVP);
	m_pDevice->SetTransform(D3DTS_WORLD, &oldWorld);
	m_pDevice->SetTransform(D3DTS_VIEW, &oldView);
	m_pDevice->SetTransform(D3DTS_PROJECTION, &oldProj);

	pSysSurf->Release();
	pRTDepth->Release();
	pRTSurf->Release();
	pRTColor->Release();

	if (!captureOk)
	{
		outError = "Failed capturing 3D environment faces around PolyGrid.";
		return false;
	}

	if (cubeMap)
	{
		std::vector<std::vector<uint32_t>> outFaces(6);
		const uint32_t *pFacePtrs[6] = { NULL, NULL, NULL, NULL, NULL, NULL };

		for (int f = 0; f < 6; ++f)
		{
			if (faceSize == outputSize)
			{
				pFacePtrs[f] = facePixels[(size_t)f].data();
			}
			else
			{
				outFaces[(size_t)f].resize((size_t)outputSize * outputSize);
				const std::vector<uint32_t> &src = facePixels[(size_t)f];
				const float scale = (float)faceSize / (float)outputSize;
				for (uint32_t py = 0; py < outputSize; ++py)
				{
					const uint32_t sy0 = (std::min)(faceSize - 1u, (uint32_t)((float)py * scale));
					const uint32_t sy1 = (std::min)(faceSize - 1u, sy0 + ((scale >= 1.5f) ? 1u : 0u));
					for (uint32_t px = 0; px < outputSize; ++px)
					{
						const uint32_t sx0 = (std::min)(faceSize - 1u, (uint32_t)((float)px * scale));
						const uint32_t sx1 = (std::min)(faceSize - 1u, sx0 + ((scale >= 1.5f) ? 1u : 0u));
						const uint32_t c00 = src[(size_t)sy0 * faceSize + sx0];
						const uint32_t c10 = src[(size_t)sy0 * faceSize + sx1];
						const uint32_t c01 = src[(size_t)sy1 * faceSize + sx0];
						const uint32_t c11 = src[(size_t)sy1 * faceSize + sx1];
						const uint32_t r = (((c00 >> 16) & 0xFFu) + ((c10 >> 16) & 0xFFu) + ((c01 >> 16) & 0xFFu) + ((c11 >> 16) & 0xFFu) + 2u) >> 2;
						const uint32_t g = (((c00 >> 8) & 0xFFu) + ((c10 >> 8) & 0xFFu) + ((c01 >> 8) & 0xFFu) + ((c11 >> 8) & 0xFFu) + 2u) >> 2;
						const uint32_t b = ((c00 & 0xFFu) + (c10 & 0xFFu) + (c01 & 0xFFu) + (c11 & 0xFFu) + 2u) >> 2;
						outFaces[(size_t)f][(size_t)py * outputSize + px] = 0xFF000000u | (r << 16) | (g << 8) | b;
					}
				}
				pFacePtrs[f] = outFaces[(size_t)f].data();
			}
		}

		if (!CTexCache::SaveCubeFacesAsDXT1Dtx(pszOutDtxPath, outputSize, pFacePtrs, 4u, outError))
			return false;
	}
	else
	{
		// Reproject upper hemisphere to match drawpolygrid.cpp (u = 0.5*Rx + 0.5, v = 0.5*Rz + 0.5)
		auto sampleFaceBilinear = [&](int faceIdx, float ndcX, float ndcY, float &outR, float &outG, float &outB)
		{
			const std::vector<uint32_t> &buf = facePixels[(size_t)faceIdx];
			float fx = (0.5f + 0.5f * ndcX) * (float)faceSize - 0.5f;
			float fy = (0.5f - 0.5f * ndcY) * (float)faceSize - 0.5f;
			fx = (std::max)(0.0f, (std::min)((float)(faceSize - 1u), fx));
			fy = (std::max)(0.0f, (std::min)((float)(faceSize - 1u), fy));

			const uint32_t x0 = (uint32_t)fx;
			const uint32_t y0 = (uint32_t)fy;
			const uint32_t x1 = (std::min)(faceSize - 1u, x0 + 1u);
			const uint32_t y1 = (std::min)(faceSize - 1u, y0 + 1u);
			const float tx = fx - (float)x0;
			const float ty = fy - (float)y0;

			const uint32_t c00 = buf[(size_t)y0 * faceSize + x0];
			const uint32_t c10 = buf[(size_t)y0 * faceSize + x1];
			const uint32_t c01 = buf[(size_t)y1 * faceSize + x0];
			const uint32_t c11 = buf[(size_t)y1 * faceSize + x1];

			const float w00 = (1.0f - tx) * (1.0f - ty);
			const float w10 = tx * (1.0f - ty);
			const float w01 = (1.0f - tx) * ty;
			const float w11 = tx * ty;

			outR = w00 * (float)((c00 >> 16) & 0xFFu) + w10 * (float)((c10 >> 16) & 0xFFu) + w01 * (float)((c01 >> 16) & 0xFFu) + w11 * (float)((c11 >> 16) & 0xFFu);
			outG = w00 * (float)((c00 >> 8) & 0xFFu)  + w10 * (float)((c10 >> 8) & 0xFFu)  + w01 * (float)((c01 >> 8) & 0xFFu)  + w11 * (float)((c11 >> 8) & 0xFFu);
			outB = w00 * (float)(c00 & 0xFFu)         + w10 * (float)(c10 & 0xFFu)         + w01 * (float)(c01 & 0xFFu)         + w11 * (float)(c11 & 0xFFu);
		};

		auto sampleUpperCube = [&](float dx, float dy, float dz, float &outR, float &outG, float &outB)
		{
			const float clampedY = (std::max)(0.0f, dy);
			const float ax = fabsf(dx);
			const float az = fabsf(dz);
			if (clampedY >= ax && clampedY >= az && clampedY > 1e-6f)
			{
				sampleFaceBilinear(0, dx / clampedY, -dz / clampedY, outR, outG, outB);
			}
			else if (ax >= az && ax > 1e-6f)
			{
				if (dx > 0.0f)
					sampleFaceBilinear(1, -dz / ax, clampedY / ax, outR, outG, outB);
				else
					sampleFaceBilinear(2, dz / ax, clampedY / ax, outR, outG, outB);
			}
			else if (az > 1e-6f)
			{
				if (dz > 0.0f)
					sampleFaceBilinear(3, dx / az, clampedY / az, outR, outG, outB);
				else
					sampleFaceBilinear(4, -dx / az, clampedY / az, outR, outG, outB);
			}
			else
			{
				sampleFaceBilinear(0, 0.0f, 0.0f, outR, outG, outB);
			}
		};

		std::vector<uint32_t> bakedPixels((size_t)outputSize * outputSize);
		const int kSuper = 3;
		const float kInvSamples = 1.0f / (float)(kSuper * kSuper);
		for (uint32_t py = 0; py < outputSize; ++py)
		{
			for (uint32_t px = 0; px < outputSize; ++px)
			{
				float sumR = 0.0f, sumG = 0.0f, sumB = 0.0f;
				for (int sy = 0; sy < kSuper; ++sy)
				{
					const float v = ((float)py + ((float)sy + 0.5f) / (float)kSuper) / (float)outputSize;
					const float rzRaw = 2.0f * v - 1.0f;
					for (int sx = 0; sx < kSuper; ++sx)
					{
						const float u = ((float)px + ((float)sx + 0.5f) / (float)kSuper) / (float)outputSize;
						float rx = 2.0f * u - 1.0f;
						float rz = rzRaw;
						const float r2 = rx * rx + rz * rz;
						float ry = 0.0f;
						if (r2 <= 1.0f)
						{
							ry = sqrtf(1.0f - r2);
						}
						else
						{
							const float invR = 1.0f / sqrtf(r2);
							rx *= invR;
							rz *= invR;
							ry = 0.0f;
						}
						float cr = 0.0f, cg = 0.0f, cb = 0.0f;
						sampleUpperCube(rx, ry, rz, cr, cg, cb);
						sumR += cr;
						sumG += cg;
						sumB += cb;
					}
				}
				const uint32_t r = (uint32_t)LTCLAMP((int)(sumR * kInvSamples + 0.5f), 0, 255);
				const uint32_t g = (uint32_t)LTCLAMP((int)(sumG * kInvSamples + 0.5f), 0, 255);
				const uint32_t b = (uint32_t)LTCLAMP((int)(sumB * kInvSamples + 0.5f), 0, 255);
				bakedPixels[(size_t)py * outputSize + px] = 0xFF000000u | (r << 16) | (g << 8) | b;
			}
		}

		if (!CTexCache::SavePixelsAsDXT1Dtx(pszOutDtxPath, outputSize, bakedPixels.data(), 4u, outError))
			return false;
	}

	if (applyGridIndex >= 0 && (size_t)applyGridIndex < m_PolyGrids.size())
	{
		const SDatTexture *pNewTex = m_TexCache.ReloadTexture(pszOutDtxPath);
		if (pNewTex && !pNewTex->missing && (pNewTex->pD3DTex || pNewTex->pD3DCubeTex))
		{
			m_PolyGrids[(size_t)applyGridIndex].envMapTex = pNewTex;
			m_PolyGrids[(size_t)applyGridIndex].desc.envMapName = pszOutDtxPath;
		}
	}

	return true;
}
