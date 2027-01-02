#include "DtxRenderer.h"
#include "imgui_impl_dx9.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
	struct SDtxQuadVertex
	{
		float x, y, z, rhw;
		float u, v;
		float qx, qy;
	};
	constexpr DWORD k_QuadFVF = D3DFVF_XYZRHW | D3DFVF_TEX2;

	struct SDtxCubeQuadVertex
	{
		float x, y, z, rhw;
		float dx, dy, dz;
		float qx, qy;
	};
	constexpr DWORD k_CubeQuadFVF = D3DFVF_XYZRHW | D3DFVF_TEX2 | D3DFVF_TEXCOORDSIZE3(0) | D3DFVF_TEXCOORDSIZE2(1);

	inline bool IsPow2(uint32_t v)
	{
		return v != 0 && ((v & (v - 1u)) == 0);
	}

	inline D3DFORMAT DtxBppToD3DFormat(EDtxBpp bpp)
	{
		switch (bpp)
		{
		case EDtxBpp::Dxt1: return D3DFMT_DXT1;
		case EDtxBpp::Dxt3: return D3DFMT_DXT3;
		case EDtxBpp::Dxt5: return D3DFMT_DXT5;
		default:            return D3DFMT_A8R8G8B8;
		}
	}

	static const char* k_Shader2DSource = R"(
sampler2D sTex : register(s0);

float4 cParams0 : register(c0); // x: channelMode, y: mipLod, z: exposureMul, w: srgbOut
float4 cParams1 : register(c1); // x: alphaTestOn, y: alphaRef, z: highlightClipped, w: useMipLod
float4 cParams2 : register(c2); // x: texW, y: texH, z: zoomScale, w: checkerSizePx
float4 cParams3 : register(c3); // x: showPixelGrid, y: showBlockGrid, z: bumpType, w: useBgChecker
float4 cBgA     : register(c4);
float4 cBgB     : register(c5);
float4 cQuad    : register(c6); // xy: quad screen origin, zw: quad screen size

struct PS_IN
{
	float2 uv : TEXCOORD0;
	float2 q  : TEXCOORD1;
};

float4 main(PS_IN inp) : COLOR0
{
#ifdef USE_PS30
	float4 s = (cParams1.w > 0.5)
		? tex2Dlod(sTex, float4(inp.uv, 0.0, cParams0.y))
		: tex2D(sTex, inp.uv);
#else
	float4 s = tex2D(sTex, inp.uv);
#endif

	float3 rgb = s.rgb;
	float alpha = s.a;
	int mode = (int)(cParams0.x + 0.5);

	if (mode == 1)
	{
		alpha = 1.0;
	}
	else if (mode == 2)
	{
		rgb = s.rrr;
		alpha = 1.0;
	}
	else if (mode == 3)
	{
		rgb = s.ggg;
		alpha = 1.0;
	}
	else if (mode == 4)
	{
		rgb = s.bbb;
		alpha = 1.0;
	}
	else if (mode == 5)
	{
		rgb = s.aaa;
		alpha = 1.0;
	}
	else if (mode == 7)
	{
		// DTX_BUMPMAP / DTX_LUMBUMPMAP: B = dU, G = dV, R = Luminance
		float nx = s.b * 2.0 - 1.0;
		float ny = s.g * 2.0 - 1.0;
		float nz = sqrt(saturate(1.0 - nx * nx - ny * ny));
		rgb = float3(nx, ny, nz) * 0.5 + 0.5;
		alpha = 1.0;
	}
	else if (mode == 8)
	{
		rgb = s.rrr;
		alpha = 1.0;
	}

	if (mode <= 1)
	{
		rgb *= cParams0.z;
		if (cParams0.w > 0.5)
			rgb = pow(saturate(rgb), 1.0 / 2.2);
	}

	float2 sp = cQuad.xy + inp.q * cQuad.zw;
	float2 cell = floor(sp / max(cParams2.w, 1.0));
	float chk = step(0.5, frac((cell.x + cell.y) * 0.5) * 2.0);
	float3 bg = (cParams3.w > 0.5) ? lerp(cBgA.rgb, cBgB.rgb, chk) : cBgA.rgb;

	bool clipped = (cParams1.x > 0.5) && (s.a < cParams1.y);
	float3 outCol;
	if (clipped)
	{
		outCol = (cParams1.z > 0.5) ? lerp(bg, float3(0.90, 0.14, 0.16), 0.60) : bg;
	}
	else
	{
		outCol = lerp(bg, rgb, alpha);
	}

#ifdef USE_PS30
	float2 texelPos = inp.uv * float2(cParams2.x, cParams2.y);
	if (cParams3.x > 0.5 && cParams2.z >= 6.0)
	{
		float2 f1 = frac(texelPos);
		float2 d1 = min(f1, 1.0 - f1) * cParams2.z;
		if (min(d1.x, d1.y) < 0.75)
			outCol = lerp(outCol, float3(0.62, 0.64, 0.68), 0.45);
	}
	if (cParams3.y > 0.5 && cParams2.z >= 2.0)
	{
		float2 f4 = frac(texelPos * 0.25);
		float2 d4 = min(f4, 1.0 - f4) * (cParams2.z * 4.0);
		if (min(d4.x, d4.y) < 1.0)
			outCol = lerp(outCol, float3(0.24, 0.78, 1.0), 0.65);
	}
#endif

	return float4(saturate(outCol), 1.0);
}
)";

	static const char* k_ShaderCubeCrossSource = R"(
samplerCUBE sCube : register(s0);

float4 cParams0 : register(c0);
float4 cParams1 : register(c1);
float4 cParams2 : register(c2);
float4 cParams3 : register(c3);
float4 cBgA     : register(c4);
float4 cBgB     : register(c5);
float4 cQuad    : register(c6);

struct PS_IN
{
	float3 dir : TEXCOORD0;
	float2 q   : TEXCOORD1;
};

float4 main(PS_IN inp) : COLOR0
{
	float3 d = normalize(inp.dir);
#ifdef USE_PS30
	float4 s = (cParams1.w > 0.5)
		? texCUBElod(sCube, float4(d, cParams0.y))
		: texCUBE(sCube, d);
#else
	float4 s = texCUBE(sCube, d);
#endif

	float3 rgb = s.rgb;
	float alpha = s.a;
	int mode = (int)(cParams0.x + 0.5);

	if (mode == 1)      { alpha = 1.0; }
	else if (mode == 2) { rgb = s.rrr; alpha = 1.0; }
	else if (mode == 3) { rgb = s.ggg; alpha = 1.0; }
	else if (mode == 4) { rgb = s.bbb; alpha = 1.0; }
	else if (mode == 5) { rgb = s.aaa; alpha = 1.0; }

	if (mode <= 1)
	{
		rgb *= cParams0.z;
		if (cParams0.w > 0.5)
			rgb = pow(saturate(rgb), 1.0 / 2.2);
	}

	float2 sp = cQuad.xy + inp.q * cQuad.zw;
	float2 cell = floor(sp / max(cParams2.w, 1.0));
	float chk = step(0.5, frac((cell.x + cell.y) * 0.5) * 2.0);
	float3 bg = (cParams3.w > 0.5) ? lerp(cBgA.rgb, cBgB.rgb, chk) : cBgA.rgb;

	bool clipped = (cParams1.x > 0.5) && (s.a < cParams1.y);
	float3 outCol = clipped
		? ((cParams1.z > 0.5) ? lerp(bg, float3(0.90, 0.14, 0.16), 0.60) : bg)
		: lerp(bg, rgb, alpha);

#ifdef USE_PS30
	float2 texelPos = inp.q * float2(cParams2.x, cParams2.y);
	if (cParams3.x > 0.5 && cParams2.z >= 6.0)
	{
		float2 f1 = frac(texelPos);
		float2 d1 = min(f1, 1.0 - f1) * cParams2.z;
		if (min(d1.x, d1.y) < 0.75)
			outCol = lerp(outCol, float3(0.62, 0.64, 0.68), 0.45);
	}
	if (cParams3.y > 0.5 && cParams2.z >= 2.0)
	{
		float2 f4 = frac(texelPos * 0.25);
		float2 d4 = min(f4, 1.0 - f4) * (cParams2.z * 4.0);
		if (min(d4.x, d4.y) < 1.0)
			outCol = lerp(outCol, float3(0.24, 0.78, 1.0), 0.65);
	}
#endif

	return float4(saturate(outCol), 1.0);
}
)";

	static const char* k_ShaderCube3DSource = R"(
samplerCUBE sCube : register(s0);

float4 cParams0    : register(c0);
float4 cParams1    : register(c1);
float4 cParams2    : register(c2);
float4 cParams3    : register(c3);
float4 cBgA        : register(c4);
float4 cBgB        : register(c5);
float4 cQuad       : register(c6);
float4 cCamRight   : register(c7);
float4 cCamUp      : register(c8);
float4 cCamForward : register(c9);
float4 cView3D     : register(c10); // x: aspect, y: tanHalfFov, z: isSkybox, w: sphereRadius

struct PS_IN
{
	float2 uv : TEXCOORD0;
	float2 q  : TEXCOORD1;
};

float4 main(PS_IN inp) : COLOR0
{
	float2 sp = cQuad.xy + inp.q * cQuad.zw;
	float2 cell = floor(sp / max(cParams2.w, 1.0));
	float chk = step(0.5, frac((cell.x + cell.y) * 0.5) * 2.0);
	float3 bg = (cParams3.w > 0.5) ? lerp(cBgA.rgb, cBgB.rgb, chk) : cBgA.rgb;

	float2 ndc = float2(inp.q.x * 2.0 - 1.0, 1.0 - inp.q.y * 2.0);
	float3 sampleDir = cCamForward.xyz;
	float mask = 1.0;

	if (cView3D.z > 0.5)
	{
		sampleDir = normalize(
			cCamRight.xyz * (ndc.x * cView3D.x * cView3D.y) +
			cCamUp.xyz * (ndc.y * cView3D.y) +
			cCamForward.xyz);
	}
	else
	{
		float2 p = float2(ndc.x * cView3D.x, ndc.y) / max(cView3D.w, 0.1);
		float r2 = dot(p, p);
		if (r2 > 1.0)
			return float4(bg, 1.0);
		float pz = sqrt(saturate(1.0 - r2));
		sampleDir = normalize(cCamRight.xyz * p.x + cCamUp.xyz * p.y - cCamForward.xyz * pz);
		mask = smoothstep(1.0, 0.985, r2);
	}

#ifdef USE_PS30
	float4 s = (cParams1.w > 0.5)
		? texCUBElod(sCube, float4(sampleDir, cParams0.y))
		: texCUBE(sCube, sampleDir);
#else
	float4 s = texCUBE(sCube, sampleDir);
#endif

	float3 rgb = s.rgb;
	float alpha = s.a;
	int mode = (int)(cParams0.x + 0.5);

	if (mode == 1)      { alpha = 1.0; }
	else if (mode == 2) { rgb = s.rrr; alpha = 1.0; }
	else if (mode == 3) { rgb = s.ggg; alpha = 1.0; }
	else if (mode == 4) { rgb = s.bbb; alpha = 1.0; }
	else if (mode == 5) { rgb = s.aaa; alpha = 1.0; }

	if (mode <= 1)
	{
		rgb *= cParams0.z;
		if (cParams0.w > 0.5)
			rgb = pow(saturate(rgb), 1.0 / 2.2);
	}

	bool clipped = (cParams1.x > 0.5) && (s.a < cParams1.y);
	float3 texCol = clipped
		? ((cParams1.z > 0.5) ? lerp(bg, float3(0.90, 0.14, 0.16), 0.60) : bg)
		: lerp(bg, rgb, alpha);

	float3 outCol = lerp(bg, texCol, mask);
	return float4(saturate(outCol), 1.0);
}
)";
} // namespace

CDtxRenderer::CDtxRenderer() = default;

CDtxRenderer::~CDtxRenderer()
{
	Term();
}

bool CDtxRenderer::Init(HWND hWnd, std::string& outError)
{
	Term();
	m_hWnd = hWnd;

	if (!CreateDeviceInternal(hWnd))
	{
		outError = "Failed to initialize Direct3D 9 device.";
		Term();
		return false;
	}

	if (!CompileShaders())
	{
		outError = "Failed to compile Direct3D 9 pixel shaders.";
		Term();
		return false;
	}

	return true;
}

void CDtxRenderer::Term()
{
	ReleaseUploadedTexture();
	ReleaseShaders();

	if (m_pDevice)
	{
		m_pDevice->Release();
		m_pDevice = nullptr;
	}
	if (m_pD3D)
	{
		m_pD3D->Release();
		m_pD3D = nullptr;
	}
	m_hWnd = nullptr;
}

bool CDtxRenderer::CreateDeviceInternal(HWND hWnd)
{
	m_pD3D = ::Direct3DCreate9(D3D_SDK_VERSION);
	if (!m_pD3D)
		return false;

	RECT rc = {};
	::GetClientRect(hWnd, &rc);
	const UINT w = (UINT)(std::max<LONG>)(1, rc.right - rc.left);
	const UINT h = (UINT)(std::max<LONG>)(1, rc.bottom - rc.top);

	std::memset(&m_PP, 0, sizeof(m_PP));
	m_PP.Windowed = TRUE;
	m_PP.SwapEffect = D3DSWAPEFFECT_DISCARD;
	m_PP.BackBufferFormat = D3DFMT_UNKNOWN;
	m_PP.BackBufferWidth = w;
	m_PP.BackBufferHeight = h;
	m_PP.hDeviceWindow = hWnd;
	m_PP.EnableAutoDepthStencil = FALSE;
	m_PP.PresentationInterval = D3DPRESENT_INTERVAL_ONE;

	DWORD behavior = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
	HRESULT hr = m_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, behavior, &m_PP, &m_pDevice);
	if (FAILED(hr))
	{
		behavior = D3DCREATE_MIXED_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
		hr = m_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, behavior, &m_PP, &m_pDevice);
	}
	if (FAILED(hr))
	{
		behavior = D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
		hr = m_pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hWnd, behavior, &m_PP, &m_pDevice);
	}
	if (FAILED(hr) || !m_pDevice)
		return false;

	std::memset(&m_Caps, 0, sizeof(m_Caps));
	m_pDevice->GetDeviceCaps(&m_Caps);
	m_UsePS30 = (m_Caps.PixelShaderVersion >= D3DPS_VERSION(3, 0));

	D3DDISPLAYMODE dispMode = {};
	if (SUCCEEDED(m_pD3D->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &dispMode)))
	{
		m_SupportsDXT1 = SUCCEEDED(m_pD3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dispMode.Format, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT1));
		m_SupportsDXT3 = SUCCEEDED(m_pD3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dispMode.Format, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT3));
		m_SupportsDXT5 = SUCCEEDED(m_pD3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dispMode.Format, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT5));

		m_SupportsCubeDXT1 = SUCCEEDED(m_pD3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dispMode.Format, 0, D3DRTYPE_CUBETEXTURE, D3DFMT_DXT1));
		m_SupportsCubeDXT3 = SUCCEEDED(m_pD3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dispMode.Format, 0, D3DRTYPE_CUBETEXTURE, D3DFMT_DXT3));
		m_SupportsCubeDXT5 = SUCCEEDED(m_pD3D->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dispMode.Format, 0, D3DRTYPE_CUBETEXTURE, D3DFMT_DXT5));
	}

	return true;
}

bool CDtxRenderer::CompileShaders()
{
	ReleaseShaders();
	if (!m_pDevice)
		return false;

	auto compileOne = [&](const char* src, IDirect3DPixelShader9** outShader) -> bool
	{
		const char* target = m_UsePS30 ? "ps_3_0" : "ps_2_0";
		D3D_SHADER_MACRO macros[2] = {
			{ m_UsePS30 ? "USE_PS30" : "USE_PS20", "1" },
			{ nullptr, nullptr }
		};
		ID3DBlob* code = nullptr;
		ID3DBlob* err = nullptr;
		HRESULT hr = ::D3DCompile(src, std::strlen(src), nullptr, macros, nullptr, "main", target, 0, 0, &code, &err);
		if ((FAILED(hr) || !code) && m_UsePS30)
		{
			if (err) { err->Release(); err = nullptr; }
			if (code) { code->Release(); code = nullptr; }
			m_UsePS30 = false;
			macros[0].Name = "USE_PS20";
			hr = ::D3DCompile(src, std::strlen(src), nullptr, macros, nullptr, "main", "ps_2_0", 0, 0, &code, &err);
		}
		if (err)
			err->Release();
		if (FAILED(hr) || !code)
		{
			if (code) code->Release();
			return false;
		}
		hr = m_pDevice->CreatePixelShader(reinterpret_cast<const DWORD*>(code->GetBufferPointer()), outShader);
		code->Release();
		return SUCCEEDED(hr) && (*outShader != nullptr);
	};

	if (!compileOne(k_Shader2DSource, &m_pPS2D))
		return false;
	if (!compileOne(k_ShaderCubeCrossSource, &m_pPSCubeCross))
		return false;
	if (!compileOne(k_ShaderCube3DSource, &m_pPSCube3D))
		return false;
	return true;
}

void CDtxRenderer::ReleaseShaders()
{
	if (m_pPS2D)        { m_pPS2D->Release(); m_pPS2D = nullptr; }
	if (m_pPSCubeCross) { m_pPSCubeCross->Release(); m_pPSCubeCross = nullptr; }
	if (m_pPSCube3D)    { m_pPSCube3D->Release(); m_pPSCube3D = nullptr; }
}

bool CDtxRenderer::ResizeBackBuffer(uint32_t width, uint32_t height)
{
	if (!m_pDevice || width == 0 || height == 0)
		return false;
	if (m_PP.BackBufferWidth == width && m_PP.BackBufferHeight == height)
		return true;

	ImGui_ImplDX9_InvalidateDeviceObjects();
	m_PP.BackBufferWidth = width;
	m_PP.BackBufferHeight = height;
	const HRESULT hr = m_pDevice->Reset(&m_PP);
	if (FAILED(hr))
		return false;
	ImGui_ImplDX9_CreateDeviceObjects();
	return true;
}

bool CDtxRenderer::BeginFrame()
{
	if (!m_pDevice)
		return false;

	m_pDevice->SetRenderState(D3DRS_ZENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
	m_pDevice->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(22, 24, 29), 1.0f, 0);
	return SUCCEEDED(m_pDevice->BeginScene());
}

void CDtxRenderer::EndFrameAndPresent(bool& outDeviceLost)
{
	outDeviceLost = false;
	if (!m_pDevice)
		return;
	m_pDevice->EndScene();
	const HRESULT hr = m_pDevice->Present(nullptr, nullptr, nullptr, nullptr);
	if (hr == D3DERR_DEVICELOST)
		outDeviceLost = true;
}

bool CDtxRenderer::TryRecoverDeviceLost()
{
	if (!m_pDevice)
		return false;
	const HRESULT coop = m_pDevice->TestCooperativeLevel();
	if (coop == D3DERR_DEVICELOST)
		return false;
	if (coop == D3DERR_DEVICENOTRESET)
	{
		ImGui_ImplDX9_InvalidateDeviceObjects();
		if (FAILED(m_pDevice->Reset(&m_PP)))
			return false;
		ImGui_ImplDX9_CreateDeviceObjects();
		return true;
	}
	return SUCCEEDED(coop);
}

void CDtxRenderer::ReleaseUploadedTexture()
{
	if (m_pTex2D)
	{
		m_pTex2D->Release();
		m_pTex2D = nullptr;
	}
	if (m_pTexCube)
	{
		m_pTexCube->Release();
		m_pTexCube = nullptr;
	}
	if (m_pThumbnailTex)
	{
		m_pThumbnailTex->Release();
		m_pThumbnailTex = nullptr;
	}
	for (size_t i = 0; i < m_PerMipTextures.size(); ++i)
	{
		if (m_PerMipTextures[i])
			m_PerMipTextures[i]->Release();
	}
	m_PerMipTextures.clear();
	m_MipWidths.clear();
	m_MipHeights.clear();

	m_BaseWidth = 0;
	m_BaseHeight = 0;
	m_TotalFileMips = 0;
	m_GpuBaseMipOffset = 0;
	m_UploadedMipCount = 0;
	m_ThumbW = 0;
	m_ThumbH = 0;
	m_IsCubeMap = false;
	m_IsBumpMap = false;
	m_IsLumBumpMap = false;
	m_IsCompressedUpload = false;
	m_UploadNote.clear();
}

bool CDtxRenderer::UploadImage(const CDtxImage& image, bool swap32pOrder, std::string& outStatus)
{
	ReleaseUploadedTexture();
	outStatus.clear();

	if (!m_pDevice || !image.IsLoaded() || image.GetMipCount() == 0)
		return false;

	const SDtxInfo& info = image.GetInfo();
	m_BaseWidth = info.width;
	m_BaseHeight = info.height;
	m_TotalFileMips = image.GetMipCount();
	m_IsCubeMap = info.isCubeMap && (image.GetFaceCount() == 6);
	m_IsBumpMap = info.isBumpMap;
	m_IsLumBumpMap = info.isLumBumpMap;

	m_MipWidths.resize(m_TotalFileMips);
	m_MipHeights.resize(m_TotalFileMips);
	for (uint32_t m = 0; m < m_TotalFileMips; ++m)
	{
		const SDtxMipLevel* pMip = image.GetMip(0, m);
		m_MipWidths[m] = pMip ? pMip->width : 0u;
		m_MipHeights[m] = pMip ? pMip->height : 0u;
	}

	const uint32_t maxW = (m_Caps.MaxTextureWidth > 0) ? m_Caps.MaxTextureWidth : 4096u;
	const uint32_t maxH = (m_Caps.MaxTextureHeight > 0) ? m_Caps.MaxTextureHeight : 4096u;

	uint32_t startMip = 0;
	while (startMip < m_TotalFileMips)
	{
		if (m_MipWidths[startMip] <= maxW && m_MipHeights[startMip] <= maxH)
			break;
		++startMip;
	}
	if (startMip >= m_TotalFileMips)
	{
		outStatus = "Texture exceeds GPU MaxTextureWidth/Height.";
		return false;
	}
	m_GpuBaseMipOffset = startMip;

	const uint32_t uploadW = m_MipWidths[startMip];
	const uint32_t uploadH = m_MipHeights[startMip];
	const bool isPot = IsPow2(uploadW) && IsPow2(uploadH);

	bool wantCompressed = false;
	if (CDtxImage::IsCompressedBpp(info.bpp) && isPot)
	{
		if (m_IsCubeMap)
		{
			if (info.bpp == EDtxBpp::Dxt1) wantCompressed = m_SupportsCubeDXT1;
			else if (info.bpp == EDtxBpp::Dxt3) wantCompressed = m_SupportsCubeDXT3;
			else if (info.bpp == EDtxBpp::Dxt5) wantCompressed = m_SupportsCubeDXT5;
		}
		else
		{
			if (info.bpp == EDtxBpp::Dxt1) wantCompressed = m_SupportsDXT1;
			else if (info.bpp == EDtxBpp::Dxt3) wantCompressed = m_SupportsDXT3;
			else if (info.bpp == EDtxBpp::Dxt5) wantCompressed = m_SupportsDXT5;
		}
	}

	auto uploadDxtRect = [](const SDtxMipLevel* pMip, EDtxBpp bpp, D3DLOCKED_RECT& lr) -> bool
	{
		const uint32_t blockBytes = (bpp == EDtxBpp::Dxt1) ? 8u : 16u;
		const uint32_t blocksX = (std::max)(1u, (pMip->width + 3u) / 4u);
		const uint32_t blocksY = (std::max)(1u, (pMip->height + 3u) / 4u);
		const uint32_t srcStride = blocksX * blockBytes;
		if (pMip->rawBytes.size() < (size_t)blocksY * srcStride)
			return false;

		uint8_t* dst = reinterpret_cast<uint8_t*>(lr.pBits);
		const uint8_t* src = pMip->rawBytes.data();
		for (uint32_t by = 0; by < blocksY; ++by)
		{
			std::memcpy(dst, src, srcStride);
			src += srcStride;
			dst += lr.Pitch;
		}
		return true;
	};

	auto uploadBgraRect = [&](uint32_t face, uint32_t mipIdx, D3DLOCKED_RECT& lr) -> bool
	{
		const SDtxMipLevel* pMip = image.GetMip(face, mipIdx);
		if (!pMip)
			return false;
		std::vector<uint8_t> bgra;
		if (!image.DecodeMipToBGRA8(face, mipIdx, swap32pOrder, bgra))
			return false;
		const uint32_t rowBytes = pMip->width * 4u;
		uint8_t* dst = reinterpret_cast<uint8_t*>(lr.pBits);
		const uint8_t* src = bgra.data();
		for (uint32_t y = 0; y < pMip->height; ++y)
		{
			std::memcpy(dst, src, rowBytes);
			src += rowBytes;
			dst += lr.Pitch;
		}
		return true;
	};

	if (m_IsCubeMap)
	{
		uint32_t usableLevels = 0;
		for (uint32_t m = startMip; m < m_TotalFileMips; ++m)
		{
			if (wantCompressed && ((m_MipWidths[m] < 4u) || (m_MipHeights[m] < 4u) || (m_MipWidths[m] & 3u) || (m_MipHeights[m] & 3u)))
				break;
			++usableLevels;
		}
		if (!isPot || usableLevels == 0)
			usableLevels = 1;

		D3DFORMAT fmt = wantCompressed ? DtxBppToD3DFormat(info.bpp) : D3DFMT_A8R8G8B8;
		HRESULT hr = m_pDevice->CreateCubeTexture(uploadW, usableLevels, 0, fmt, D3DPOOL_MANAGED, &m_pTexCube, nullptr);
		if ((FAILED(hr) || !m_pTexCube) && wantCompressed)
		{
			wantCompressed = false;
			fmt = D3DFMT_A8R8G8B8;
			usableLevels = isPot ? (m_TotalFileMips - startMip) : 1u;
			hr = m_pDevice->CreateCubeTexture(uploadW, usableLevels, 0, fmt, D3DPOOL_MANAGED, &m_pTexCube, nullptr);
		}
		if (FAILED(hr) || !m_pTexCube)
		{
			outStatus = "Failed to create D3D9 CubeTexture.";
			return false;
		}

		const DWORD actualLevels = m_pTexCube->GetLevelCount();
		m_UploadedMipCount = (std::min)(usableLevels, (uint32_t)actualLevels);
		for (uint32_t f = 0; f < 6; ++f)
		{
			for (uint32_t l = 0; l < m_UploadedMipCount; ++l)
			{
				D3DLOCKED_RECT lr = {};
				if (FAILED(m_pTexCube->LockRect((D3DCUBEMAP_FACES)f, l, &lr, nullptr, 0)))
				{
					ReleaseUploadedTexture();
					outStatus = "Failed to lock CubeTexture surface.";
					return false;
				}
				const uint32_t fileMip = startMip + l;
				const SDtxMipLevel* pMip = image.GetMip(f, fileMip);
				bool ok = false;
				if (wantCompressed && pMip)
					ok = uploadDxtRect(pMip, info.bpp, lr);
				else
					ok = uploadBgraRect(f, fileMip, lr);
				m_pTexCube->UnlockRect((D3DCUBEMAP_FACES)f, l);
				if (!ok)
				{
					ReleaseUploadedTexture();
					outStatus = "Failed uploading cubemap pixels.";
					return false;
				}
			}
		}
		m_IsCompressedUpload = wantCompressed;
	}
	else if (isPot)
	{
		uint32_t usableLevels = 0;
		for (uint32_t m = startMip; m < m_TotalFileMips; ++m)
		{
			if (wantCompressed && ((m_MipWidths[m] < 4u) || (m_MipHeights[m] < 4u) || (m_MipWidths[m] & 3u) || (m_MipHeights[m] & 3u)))
				break;
			++usableLevels;
		}
		if (usableLevels == 0)
		{
			wantCompressed = false;
			usableLevels = m_TotalFileMips - startMip;
		}

		D3DFORMAT fmt = wantCompressed ? DtxBppToD3DFormat(info.bpp) : D3DFMT_A8R8G8B8;
		HRESULT hr = m_pDevice->CreateTexture(uploadW, uploadH, usableLevels, 0, fmt, D3DPOOL_MANAGED, &m_pTex2D, nullptr);
		if ((FAILED(hr) || !m_pTex2D) && wantCompressed)
		{
			wantCompressed = false;
			fmt = D3DFMT_A8R8G8B8;
			usableLevels = m_TotalFileMips - startMip;
			hr = m_pDevice->CreateTexture(uploadW, uploadH, usableLevels, 0, fmt, D3DPOOL_MANAGED, &m_pTex2D, nullptr);
		}
		if (FAILED(hr) || !m_pTex2D)
		{
			outStatus = "Failed to create D3D9 2D texture.";
			return false;
		}

		const DWORD actualLevels = m_pTex2D->GetLevelCount();
		m_UploadedMipCount = (std::min)(usableLevels, (uint32_t)actualLevels);
		for (uint32_t l = 0; l < m_UploadedMipCount; ++l)
		{
			D3DLOCKED_RECT lr = {};
			if (FAILED(m_pTex2D->LockRect(l, &lr, nullptr, 0)))
			{
				ReleaseUploadedTexture();
				outStatus = "Failed to lock D3D9 mip level.";
				return false;
			}
			const uint32_t fileMip = startMip + l;
			const SDtxMipLevel* pMip = image.GetMip(0, fileMip);
			bool ok = false;
			if (wantCompressed && pMip)
				ok = uploadDxtRect(pMip, info.bpp, lr);
			else
				ok = uploadBgraRect(0, fileMip, lr);
			m_pTex2D->UnlockRect(l);
			if (!ok)
			{
				ReleaseUploadedTexture();
				outStatus = "Failed uploading 2D mipmap pixels.";
				return false;
			}
		}

		// Also create lightweight single-level BGRA8 textures for any sub-4x4 mips skipped by compressed chain
		if (startMip + m_UploadedMipCount < m_TotalFileMips)
		{
			m_PerMipTextures.resize(m_TotalFileMips, nullptr);
			for (uint32_t m = startMip + m_UploadedMipCount; m < m_TotalFileMips; ++m)
			{
				IDirect3DTexture9* pSub = nullptr;
				if (SUCCEEDED(m_pDevice->CreateTexture(m_MipWidths[m], m_MipHeights[m], 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &pSub, nullptr)) && pSub)
				{
					D3DLOCKED_RECT lr = {};
					if (SUCCEEDED(pSub->LockRect(0, &lr, nullptr, 0)))
					{
						uploadBgraRect(0, m, lr);
						pSub->UnlockRect(0);
					}
					m_PerMipTextures[m] = pSub;
				}
			}
		}

		m_IsCompressedUpload = wantCompressed;
	}
	else
	{
		// Non-Power-Of-Two: create per-mip single-level A8R8G8B8 textures safely
		m_PerMipTextures.resize(m_TotalFileMips, nullptr);
		for (uint32_t m = startMip; m < m_TotalFileMips; ++m)
		{
			IDirect3DTexture9* pMipTex = nullptr;
			if (SUCCEEDED(m_pDevice->CreateTexture(m_MipWidths[m], m_MipHeights[m], 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &pMipTex, nullptr)) && pMipTex)
			{
				D3DLOCKED_RECT lr = {};
				if (SUCCEEDED(pMipTex->LockRect(0, &lr, nullptr, 0)))
				{
					uploadBgraRect(0, m, lr);
					pMipTex->UnlockRect(0);
				}
				m_PerMipTextures[m] = pMipTex;
			}
		}
		m_pTex2D = m_PerMipTextures[startMip];
		if (m_pTex2D)
			m_pTex2D->AddRef();
		m_UploadedMipCount = m_TotalFileMips - startMip;
		m_IsCompressedUpload = false;
	}

	// Build a lightweight thumbnail (<= 256px) for Minimap Navigator
	{
		uint32_t thumbMip = startMip;
		while (thumbMip + 1 < m_TotalFileMips && (m_MipWidths[thumbMip] > 256u || m_MipHeights[thumbMip] > 256u))
			++thumbMip;

		const SDtxMipLevel* srcMip = image.GetMip(0, thumbMip);
		if (srcMip && srcMip->width > 0 && srcMip->height > 0)
		{
			std::vector<uint8_t> srcBgra;
			if (image.DecodeMipToBGRA8(0, thumbMip, swap32pOrder, srcBgra))
			{
				uint32_t tw = srcMip->width;
				uint32_t th = srcMip->height;
				uint32_t step = 1;
				while ((tw / step) > 256u || (th / step) > 256u)
					step *= 2u;
				const uint32_t outW = (std::max)(1u, tw / step);
				const uint32_t outH = (std::max)(1u, th / step);

				if (SUCCEEDED(m_pDevice->CreateTexture(outW, outH, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &m_pThumbnailTex, nullptr)) && m_pThumbnailTex)
				{
					D3DLOCKED_RECT lr = {};
					if (SUCCEEDED(m_pThumbnailTex->LockRect(0, &lr, nullptr, 0)))
					{
						uint8_t* dst = reinterpret_cast<uint8_t*>(lr.pBits);
						for (uint32_t y = 0; y < outH; ++y)
						{
							const uint32_t sy = (std::min)(th - 1u, y * step);
							uint32_t* dst32 = reinterpret_cast<uint32_t*>(dst);
							for (uint32_t x = 0; x < outW; ++x)
							{
								const uint32_t sx = (std::min)(tw - 1u, x * step);
								const size_t si = ((size_t)sy * tw + sx) * 4u;
								dst32[x] = (uint32_t)srcBgra[si + 0]
									| ((uint32_t)srcBgra[si + 1] << 8)
									| ((uint32_t)srcBgra[si + 2] << 16)
									| (0xFFu << 24);
							}
							dst += lr.Pitch;
						}
						m_pThumbnailTex->UnlockRect(0);
						m_ThumbW = outW;
						m_ThumbH = outH;
					}
				}
			}
		}
	}

	if (m_IsCubeMap)
	{
		m_UploadNote = m_IsCompressedUpload
			? "GPU CubeMap (Native Compressed DXT)"
			: "GPU CubeMap (Decoded BGRA8)";
	}
	else if (!isPot)
	{
		m_UploadNote = "GPU NPOT (Per-Mip BGRA8)";
	}
	else
	{
		m_UploadNote = m_IsCompressedUpload
			? "GPU Direct Compressed (Zero CPU Decode)"
			: "GPU Decoded (A8R8G8B8)";
	}
	if (m_GpuBaseMipOffset > 0)
	{
		char capNote[128];
		std::snprintf(capNote, sizeof(capNote), " [GPU Max %ux%u -> Mip %u]", maxW, maxH, m_GpuBaseMipOffset);
		m_UploadNote += capNote;
	}

	outStatus = m_UploadNote;
	return true;
}

void CDtxRenderer::QueueCanvasDraw(ImDrawList* drawList, const SCanvasDrawCmdData& data)
{
	if (!drawList || !m_pDevice || (!m_pTex2D && !m_pTexCube))
		return;
	drawList->AddCallback(&CDtxRenderer::RenderCanvasCallback, const_cast<SCanvasDrawCmdData*>(&data), sizeof(SCanvasDrawCmdData));
	drawList->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
}

void CDtxRenderer::RenderCanvasCallback(const ImDrawList*, const ImDrawCmd* cmd)
{
	if (!cmd || !cmd->UserCallbackData)
		return;
	const SCanvasDrawCmdData* data = reinterpret_cast<const SCanvasDrawCmdData*>(cmd->UserCallbackData);
	if (!data->renderer)
		return;

	const RECT clipRect = {
		(LONG)(cmd->ClipRect.x - data->displayPosX),
		(LONG)(cmd->ClipRect.y - data->displayPosY),
		(LONG)(cmd->ClipRect.z - data->displayPosX),
		(LONG)(cmd->ClipRect.w - data->displayPosY)
	};
	if (clipRect.right <= clipRect.left || clipRect.bottom <= clipRect.top)
		return;

	data->renderer->RenderCanvasInternal(*data, clipRect);
}

void CDtxRenderer::SetupSamplerAndBgConstants(
	const SDtxRenderSettings& s,
	float quadX, float quadY, float quadW, float quadH,
	float zoomScale,
	bool wrapAddress)
{
	const bool wantPoint =
		(s.filter == ESampleFilter::Point) ||
		(s.filter == ESampleFilter::Auto && zoomScale >= 0.999f);

	const D3DTEXTUREFILTERTYPE filt = wantPoint ? D3DTEXF_POINT : D3DTEXF_LINEAR;
	const D3DTEXTUREADDRESS addr = wrapAddress ? D3DTADDRESS_WRAP : D3DTADDRESS_CLAMP;

	m_pDevice->SetSamplerState(0, D3DSAMP_MINFILTER, filt);
	m_pDevice->SetSamplerState(0, D3DSAMP_MAGFILTER, filt);
	m_pDevice->SetSamplerState(0, D3DSAMP_MIPFILTER, wantPoint ? D3DTEXF_POINT : D3DTEXF_LINEAR);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSU, addr);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSV, addr);
	m_pDevice->SetSamplerState(0, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);

	float bgA[4] = { 0.14f, 0.14f, 0.16f, 1.0f };
	float bgB[4] = { 0.21f, 0.21f, 0.24f, 1.0f };
	float useChecker = 0.0f;

	switch (s.bgMode)
	{
	case EBackgroundMode::CheckerDark:
		useChecker = 1.0f;
		bgA[0] = 0.13f; bgA[1] = 0.13f; bgA[2] = 0.15f;
		bgB[0] = 0.20f; bgB[1] = 0.20f; bgB[2] = 0.23f;
		break;
	case EBackgroundMode::CheckerLight:
		useChecker = 1.0f;
		bgA[0] = 0.72f; bgA[1] = 0.72f; bgA[2] = 0.74f;
		bgB[0] = 0.90f; bgB[1] = 0.90f; bgB[2] = 0.92f;
		break;
	case EBackgroundMode::SolidBlack:
		bgA[0] = bgA[1] = bgA[2] = 0.0f;
		break;
	case EBackgroundMode::SolidGray:
		bgA[0] = bgA[1] = bgA[2] = 0.5f;
		break;
	case EBackgroundMode::SolidWhite:
		bgA[0] = bgA[1] = bgA[2] = 1.0f;
		break;
	case EBackgroundMode::SolidCustom:
		bgA[0] = s.customBgColor[0];
		bgA[1] = s.customBgColor[1];
		bgA[2] = s.customBgColor[2];
		break;
	}

	const float bumpType = m_IsLumBumpMap ? 2.0f : (m_IsBumpMap ? 1.0f : 0.0f);
	const float p3[4] = { s.showPixelGrid ? 1.0f : 0.0f, s.showBlockGrid ? 1.0f : 0.0f, bumpType, useChecker };
	const float qRect[4] = { quadX, quadY, quadW, quadH };

	m_pDevice->SetPixelShaderConstantF(3, p3, 1);
	m_pDevice->SetPixelShaderConstantF(4, bgA, 1);
	m_pDevice->SetPixelShaderConstantF(5, bgB, 1);
	m_pDevice->SetPixelShaderConstantF(6, qRect, 1);
}

void CDtxRenderer::Draw2DQuad(
	IDirect3DTexture9* tex,
	float x0, float y0, float x1, float y1,
	float uMax, float vMax,
	uint32_t texW, uint32_t texH,
	float zoomScale,
	int channelMode,
	int shaderMipIndex,
	bool useExplicitMip,
	const SDtxRenderSettings& s)
{
	if (!tex || !m_pPS2D)
		return;

	m_pDevice->SetTexture(0, tex);
	m_pDevice->SetPixelShader(m_pPS2D);

	const float expMul = std::pow(2.0f, s.exposureEV);
	const float p0[4] = { (float)channelMode, (float)shaderMipIndex, expMul, s.srgbPreview ? 1.0f : 0.0f };
	const float p1[4] = { s.alphaTestEnabled ? 1.0f : 0.0f, (float)s.alphaRef / 255.0f, s.alphaHighlightClipped ? 1.0f : 0.0f, useExplicitMip ? 1.0f : 0.0f };
	const float p2[4] = { (float)texW, (float)texH, zoomScale, 12.0f };

	m_pDevice->SetPixelShaderConstantF(0, p0, 1);
	m_pDevice->SetPixelShaderConstantF(1, p1, 1);
	m_pDevice->SetPixelShaderConstantF(2, p2, 1);

	SetupSamplerAndBgConstants(s, x0, y0, x1 - x0, y1 - y0, zoomScale, (uMax > 1.01f || vMax > 1.01f));
	if (!m_UsePS30 && useExplicitMip)
		m_pDevice->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, (DWORD)(std::max)(0, shaderMipIndex));
	else
		m_pDevice->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);

	const SDtxQuadVertex verts[4] = {
		{ x0 - 0.5f, y0 - 0.5f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ x1 - 0.5f, y0 - 0.5f, 0.5f, 1.0f, uMax, 0.0f, 1.0f, 0.0f },
		{ x1 - 0.5f, y1 - 0.5f, 0.5f, 1.0f, uMax, vMax, 1.0f, 1.0f },
		{ x0 - 0.5f, y1 - 0.5f, 0.5f, 1.0f, 0.0f, vMax, 0.0f, 1.0f },
	};
	m_pDevice->SetFVF(k_QuadFVF);
	m_pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, verts, sizeof(SDtxQuadVertex));
}

void CDtxRenderer::DrawCubeCross(const SCanvasDrawCmdData& data)
{
	if (!m_pTexCube || !m_pPSCubeCross)
		return;

	const SDtxRenderSettings& s = data.settings;
	const uint32_t fileMip = (s.mipMode == EMipViewMode::SingleMip)
		? (uint32_t)(std::clamp)(s.selectedMip, (int)m_GpuBaseMipOffset, (int)m_TotalFileMips - 1)
		: m_GpuBaseMipOffset;
	const int gpuMip = (std::min)((int)m_UploadedMipCount - 1, (std::max)(0, (int)fileMip - (int)m_GpuBaseMipOffset));
	const bool explicitMip = (s.mipMode == EMipViewMode::SingleMip);

	const float faceSize = (float)m_BaseWidth * data.zoom;
	const float totalW = faceSize * 4.0f;
	const float totalH = faceSize * 3.0f;
	const float cx = data.canvasX + data.canvasW * 0.5f + data.panX;
	const float cy = data.canvasY + data.canvasH * 0.5f + data.panY;
	const float ox = cx - totalW * 0.5f;
	const float oy = cy - totalH * 0.5f;

	// Standard 4x3 horizontal cross:
	//       [+Y]
	// [-X]  [+Z]  [+X]  [-Z]
	//       [-Y]
	struct SCrossFace
	{
		int gx, gy;
		float center[3];
		float right[3];
		float down[3];
	};
	static const SCrossFace kCross[6] = {
		{ 1, 0, {  0,  1,  0 }, {  1,  0,  0 }, {  0,  0,  1 } }, // +Y
		{ 0, 1, { -1,  0,  0 }, {  0,  0,  1 }, {  0, -1,  0 } }, // -X
		{ 1, 1, {  0,  0,  1 }, {  1,  0,  0 }, {  0, -1,  0 } }, // +Z
		{ 2, 1, {  1,  0,  0 }, {  0,  0, -1 }, {  0, -1,  0 } }, // +X
		{ 3, 1, { -0,  0, -1 }, { -1,  0,  0 }, {  0, -1,  0 } }, // -Z
		{ 1, 2, {  0, -1,  0 }, {  1,  0,  0 }, {  0,  0, -1 } }, // -Y
	};

	m_pDevice->SetTexture(0, m_pTexCube);
	m_pDevice->SetPixelShader(m_pPSCubeCross);
	m_pDevice->SetFVF(k_CubeQuadFVF);

	const int chan = (int)s.channelMode;
	const float expMul = std::pow(2.0f, s.exposureEV);
	const float p0[4] = { (float)chan, (float)gpuMip, expMul, s.srgbPreview ? 1.0f : 0.0f };
	const float p1[4] = { s.alphaTestEnabled ? 1.0f : 0.0f, (float)s.alphaRef / 255.0f, s.alphaHighlightClipped ? 1.0f : 0.0f, explicitMip ? 1.0f : 0.0f };
	const float p2[4] = { (float)m_MipWidths[fileMip], (float)m_MipHeights[fileMip], data.zoom, 12.0f };
	m_pDevice->SetPixelShaderConstantF(0, p0, 1);
	m_pDevice->SetPixelShaderConstantF(1, p1, 1);
	m_pDevice->SetPixelShaderConstantF(2, p2, 1);
	if (!m_UsePS30 && explicitMip)
		m_pDevice->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, (DWORD)gpuMip);
	else
		m_pDevice->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);

	for (int f = 0; f < 6; ++f)
	{
		const SCrossFace& cf = kCross[f];
		const float x0 = ox + (float)cf.gx * faceSize;
		const float y0 = oy + (float)cf.gy * faceSize;
		const float x1 = x0 + faceSize;
		const float y1 = y0 + faceSize;

		SetupSamplerAndBgConstants(s, x0, y0, faceSize, faceSize, data.zoom, false);

		auto corner = [&](float sx, float sy, float qx, float qy, float uSign, float vSign) -> SDtxCubeQuadVertex
		{
			SDtxCubeQuadVertex v;
			v.x = sx - 0.5f;
			v.y = sy - 0.5f;
			v.z = 0.5f;
			v.rhw = 1.0f;
			v.dx = cf.center[0] + cf.right[0] * uSign + cf.down[0] * vSign;
			v.dy = cf.center[1] + cf.right[1] * uSign + cf.down[1] * vSign;
			v.dz = cf.center[2] + cf.right[2] * uSign + cf.down[2] * vSign;
			v.qx = qx;
			v.qy = qy;
			return v;
		};

		const SDtxCubeQuadVertex verts[4] = {
			corner(x0, y0, 0.0f, 0.0f, -1.0f, -1.0f),
			corner(x1, y0, 1.0f, 0.0f, +1.0f, -1.0f),
			corner(x1, y1, 1.0f, 1.0f, +1.0f, +1.0f),
			corner(x0, y1, 0.0f, 1.0f, -1.0f, +1.0f),
		};
		m_pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, verts, sizeof(SDtxCubeQuadVertex));
	}
}

void CDtxRenderer::DrawCube3D(const SCanvasDrawCmdData& data)
{
	if (!m_pTexCube || !m_pPSCube3D)
		return;

	const SDtxRenderSettings& s = data.settings;
	const uint32_t fileMip = (s.mipMode == EMipViewMode::SingleMip)
		? (uint32_t)(std::clamp)(s.selectedMip, (int)m_GpuBaseMipOffset, (int)m_TotalFileMips - 1)
		: m_GpuBaseMipOffset;
	const int gpuMip = (std::min)((int)m_UploadedMipCount - 1, (std::max)(0, (int)fileMip - (int)m_GpuBaseMipOffset));
	const bool explicitMip = (s.mipMode == EMipViewMode::SingleMip);

	const float cy = std::cos(s.cubeYaw);
	const float sy = std::sin(s.cubeYaw);
	const float cp = std::cos(s.cubePitch);
	const float sp = std::sin(s.cubePitch);

	const float forward[4] = { cp * sy, sp, cp * cy, 0.0f };
	const float right[4] = { cy, 0.0f, -sy, 0.0f };
	const float up[4] = {
		right[1] * forward[2] - right[2] * forward[1],
		right[2] * forward[0] - right[0] * forward[2],
		right[0] * forward[1] - right[1] * forward[0],
		0.0f
	};
	// Fix up cross sign: forward x right = local up
	const float upFix[4] = {
		forward[1] * right[2] - forward[2] * right[1],
		forward[2] * right[0] - forward[0] * right[2],
		forward[0] * right[1] - forward[1] * right[0],
		0.0f
	};
	(void)up;

	const float aspect = (data.canvasH > 1.0f) ? (data.canvasW / data.canvasH) : 1.0f;
	const float tanHalfFov = std::tan(0.5f * s.cubeFovDeg * (3.1415926535f / 180.0f));
	const float isSkybox = (s.cubeMode == ECubeViewMode::Skybox360) ? 1.0f : 0.0f;
	const float sphereRadius = (std::clamp)(0.75f * data.zoom, 0.20f, 3.0f);

	m_pDevice->SetTexture(0, m_pTexCube);
	m_pDevice->SetPixelShader(m_pPSCube3D);
	m_pDevice->SetFVF(k_QuadFVF);

	const float expMul = std::pow(2.0f, s.exposureEV);
	const float p0[4] = { (float)s.channelMode, (float)gpuMip, expMul, s.srgbPreview ? 1.0f : 0.0f };
	const float p1[4] = { s.alphaTestEnabled ? 1.0f : 0.0f, (float)s.alphaRef / 255.0f, s.alphaHighlightClipped ? 1.0f : 0.0f, explicitMip ? 1.0f : 0.0f };
	const float p2[4] = { (float)m_MipWidths[fileMip], (float)m_MipHeights[fileMip], data.zoom, 12.0f };
	const float view3d[4] = { aspect, tanHalfFov, isSkybox, sphereRadius };

	m_pDevice->SetPixelShaderConstantF(0, p0, 1);
	m_pDevice->SetPixelShaderConstantF(1, p1, 1);
	m_pDevice->SetPixelShaderConstantF(2, p2, 1);
	m_pDevice->SetPixelShaderConstantF(7, right, 1);
	m_pDevice->SetPixelShaderConstantF(8, upFix, 1);
	m_pDevice->SetPixelShaderConstantF(9, forward, 1);
	m_pDevice->SetPixelShaderConstantF(10, view3d, 1);

	SetupSamplerAndBgConstants(s, data.canvasX, data.canvasY, data.canvasW, data.canvasH, 1.0f, false);
	if (!m_UsePS30 && explicitMip)
		m_pDevice->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, (DWORD)gpuMip);
	else
		m_pDevice->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0);

	const float x0 = data.canvasX;
	const float y0 = data.canvasY;
	const float x1 = data.canvasX + data.canvasW;
	const float y1 = data.canvasY + data.canvasH;
	const SDtxQuadVertex verts[4] = {
		{ x0 - 0.5f, y0 - 0.5f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ x1 - 0.5f, y0 - 0.5f, 0.5f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f },
		{ x1 - 0.5f, y1 - 0.5f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f },
		{ x0 - 0.5f, y1 - 0.5f, 0.5f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
	};
	m_pDevice->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, verts, sizeof(SDtxQuadVertex));
}

void CDtxRenderer::RenderCanvasInternal(const SCanvasDrawCmdData& data, const RECT& clipRect)
{
	// Preserve stream source / index buffer / FVF because DrawPrimitiveUP clears StreamSource 0 in DX9,
	// and ImGui_ImplDX9_SetupRenderState does not re-bind pVB/pIB/FVF on ResetRenderState.
	IDirect3DVertexBuffer9* savedVB = nullptr;
	UINT savedOffset = 0;
	UINT savedStride = 0;
	IDirect3DIndexBuffer9* savedIB = nullptr;
	DWORD savedFVF = 0;
	m_pDevice->GetStreamSource(0, &savedVB, &savedOffset, &savedStride);
	m_pDevice->GetIndices(&savedIB);
	m_pDevice->GetFVF(&savedFVF);

	m_pDevice->SetScissorRect(&clipRect);
	m_pDevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	m_pDevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

	const SDtxRenderSettings& s = data.settings;

	if (m_IsCubeMap && m_pTexCube)
	{
		if (s.cubeMode == ECubeViewMode::CrossUnfold)
			DrawCubeCross(data);
		else
			DrawCube3D(data);
	}
	else if (m_pTex2D || !m_PerMipTextures.empty())
	{
		const float cx = data.canvasX + data.canvasW * 0.5f + data.panX;
		const float cy = data.canvasY + data.canvasH * 0.5f + data.panY;
		const float tile = (float)(std::clamp)(s.tilingCount, 1, 3);

		auto resolveMipTexture = [&](uint32_t fileMip, IDirect3DTexture9*& outTex, int& outShaderMip, bool& outExplicitMip)
		{
			if (fileMip < m_PerMipTextures.size() && m_PerMipTextures[fileMip] != nullptr)
			{
				outTex = m_PerMipTextures[fileMip];
				outShaderMip = 0;
				outExplicitMip = false;
			}
			else
			{
				outTex = m_pTex2D;
				outShaderMip = (std::min)((int)m_UploadedMipCount - 1, (std::max)(0, (int)fileMip - (int)m_GpuBaseMipOffset));
				outExplicitMip = true;
			}
		};

		if (s.mipMode == EMipViewMode::MipStrip)
		{
			const float gap = 14.0f;
			float totalH = 0.0f;
			float maxW = 0.0f;
			for (uint32_t m = m_GpuBaseMipOffset; m < m_TotalFileMips; ++m)
			{
				totalH += (float)m_MipHeights[m] * data.zoom;
				if (m + 1 < m_TotalFileMips) totalH += gap;
				maxW = (std::max)(maxW, (float)m_MipWidths[m] * data.zoom);
			}

			const bool isSplit = (s.channelMode == EChannelMode::SplitRgbAlpha);
			const float stripW = isSplit ? (maxW * 2.0f + 12.0f) : maxW;
			const float startX = cx - stripW * 0.5f;
			float curY = cy - totalH * 0.5f;

			for (uint32_t m = m_GpuBaseMipOffset; m < m_TotalFileMips; ++m)
			{
				const float mw = (float)m_MipWidths[m] * data.zoom;
				const float mh = (float)m_MipHeights[m] * data.zoom;
				IDirect3DTexture9* tex = nullptr;
				int smip = 0;
				bool explicitMip = true;
				resolveMipTexture(m, tex, smip, explicitMip);

				if (isSplit)
				{
					Draw2DQuad(tex, startX, curY, startX + mw, curY + mh, 1.0f, 1.0f, m_MipWidths[m], m_MipHeights[m], data.zoom, (int)EChannelMode::RGB, smip, explicitMip, s);
					Draw2DQuad(tex, startX + maxW + 12.0f, curY, startX + maxW + 12.0f + mw, curY + mh, 1.0f, 1.0f, m_MipWidths[m], m_MipHeights[m], data.zoom, (int)EChannelMode::Alpha, smip, explicitMip, s);
				}
				else
				{
					Draw2DQuad(tex, startX, curY, startX + mw, curY + mh, 1.0f, 1.0f, m_MipWidths[m], m_MipHeights[m], data.zoom, (int)s.channelMode, smip, explicitMip, s);
				}
				curY += mh + gap;
			}
		}
		else
		{
			const uint32_t fileMip = (s.mipMode == EMipViewMode::SingleMip)
				? (uint32_t)(std::clamp)(s.selectedMip, (int)m_GpuBaseMipOffset, (int)m_TotalFileMips - 1)
				: m_GpuBaseMipOffset;

			IDirect3DTexture9* tex = nullptr;
			int smip = 0;
			bool explicitMip = false;
			if (s.mipMode == EMipViewMode::SingleMip)
			{
				resolveMipTexture(fileMip, tex, smip, explicitMip);
			}
			else
			{
				tex = m_pTex2D;
				smip = 0;
				explicitMip = false;
			}

			const float dispW = (float)m_MipWidths[fileMip] * data.zoom * tile;
			const float dispH = (float)m_MipHeights[fileMip] * data.zoom * tile;

			if (s.channelMode == EChannelMode::SplitRgbAlpha)
			{
				const float gap = 12.0f;
				const float totalW = dispW * 2.0f + gap;
				const float xLeft = cx - totalW * 0.5f;
				const float yTop = cy - dispH * 0.5f;
				Draw2DQuad(tex, xLeft, yTop, xLeft + dispW, yTop + dispH, tile, tile, m_MipWidths[fileMip], m_MipHeights[fileMip], data.zoom, (int)EChannelMode::RGB, smip, explicitMip, s);
				Draw2DQuad(tex, xLeft + dispW + gap, yTop, xLeft + dispW + gap + dispW, yTop + dispH, tile, tile, m_MipWidths[fileMip], m_MipHeights[fileMip], data.zoom, (int)EChannelMode::Alpha, smip, explicitMip, s);
			}
			else
			{
				const float x0 = cx - dispW * 0.5f;
				const float y0 = cy - dispH * 0.5f;
				Draw2DQuad(tex, x0, y0, x0 + dispW, y0 + dispH, tile, tile, m_MipWidths[fileMip], m_MipHeights[fileMip], data.zoom, (int)s.channelMode, smip, explicitMip, s);
			}
		}
	}

	if (savedVB)
	{
		m_pDevice->SetStreamSource(0, savedVB, savedOffset, savedStride);
		savedVB->Release();
	}
	if (savedIB)
	{
		m_pDevice->SetIndices(savedIB);
		savedIB->Release();
	}
	m_pDevice->SetFVF(savedFVF);
}

bool CDtxRenderer::ScreenToTexturePixel(
	const SCanvasDrawCmdData& data,
	float screenX,
	float screenY,
	uint32_t& outFace,
	uint32_t& outMip,
	uint32_t& outX,
	uint32_t& outY) const
{
	if (m_TotalFileMips == 0 || m_BaseWidth == 0 || m_BaseHeight == 0)
		return false;
	if (screenX < data.canvasX || screenX >= data.canvasX + data.canvasW ||
		screenY < data.canvasY || screenY >= data.canvasY + data.canvasH)
	{
		return false;
	}

	const SDtxRenderSettings& s = data.settings;
	const float cx = data.canvasX + data.canvasW * 0.5f + data.panX;
	const float cy = data.canvasY + data.canvasH * 0.5f + data.panY;

	if (m_IsCubeMap)
	{
		if (s.cubeMode != ECubeViewMode::CrossUnfold)
			return false;

		const uint32_t fileMip = (s.mipMode == EMipViewMode::SingleMip)
			? (uint32_t)(std::clamp)(s.selectedMip, (int)m_GpuBaseMipOffset, (int)m_TotalFileMips - 1)
			: m_GpuBaseMipOffset;
		const uint32_t mw = m_MipWidths[fileMip];
		const uint32_t mh = m_MipHeights[fileMip];

		const float faceSize = (float)m_BaseWidth * data.zoom;
		const float ox = cx - faceSize * 2.0f;
		const float oy = cy - faceSize * 1.5f;

		// Cross cell -> DTX face index: 0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z
		struct SCellMap { int gx, gy; uint32_t face; };
		static const SCellMap kMap[6] = {
			{ 1, 0, 2 }, // +Y
			{ 0, 1, 1 }, // -X
			{ 1, 1, 4 }, // +Z
			{ 2, 1, 0 }, // +X
			{ 3, 1, 5 }, // -Z
			{ 1, 2, 3 }, // -Y
		};
		for (int i = 0; i < 6; ++i)
		{
			const float fx0 = ox + (float)kMap[i].gx * faceSize;
			const float fy0 = oy + (float)kMap[i].gy * faceSize;
			if (screenX >= fx0 && screenX < fx0 + faceSize &&
				screenY >= fy0 && screenY < fy0 + faceSize)
			{
				const float u = (screenX - fx0) / faceSize;
				const float v = (screenY - fy0) / faceSize;
				outFace = kMap[i].face;
				outMip = fileMip;
				outX = (std::min)(mw - 1u, (uint32_t)(u * (float)mw));
				outY = (std::min)(mh - 1u, (uint32_t)(v * (float)mh));
				return true;
			}
		}
		return false;
	}

	if (s.mipMode == EMipViewMode::MipStrip)
	{
		const float gap = 14.0f;
		float totalH = 0.0f;
		float maxW = 0.0f;
		for (uint32_t m = m_GpuBaseMipOffset; m < m_TotalFileMips; ++m)
		{
			totalH += (float)m_MipHeights[m] * data.zoom;
			if (m + 1 < m_TotalFileMips) totalH += gap;
			maxW = (std::max)(maxW, (float)m_MipWidths[m] * data.zoom);
		}
		const bool isSplit = (s.channelMode == EChannelMode::SplitRgbAlpha);
		const float stripW = isSplit ? (maxW * 2.0f + 12.0f) : maxW;
		const float startX = cx - stripW * 0.5f;
		float curY = cy - totalH * 0.5f;

		for (uint32_t m = m_GpuBaseMipOffset; m < m_TotalFileMips; ++m)
		{
			const float mw = (float)m_MipWidths[m] * data.zoom;
			const float mh = (float)m_MipHeights[m] * data.zoom;
			if (screenY >= curY && screenY < curY + mh)
			{
				float hitX0 = -1.0f;
				if (screenX >= startX && screenX < startX + mw)
					hitX0 = startX;
				else if (isSplit && screenX >= startX + maxW + 12.0f && screenX < startX + maxW + 12.0f + mw)
					hitX0 = startX + maxW + 12.0f;

				if (hitX0 >= 0.0f)
				{
					const float u = (screenX - hitX0) / mw;
					const float v = (screenY - curY) / mh;
					outFace = 0;
					outMip = m;
					outX = (std::min)(m_MipWidths[m] - 1u, (uint32_t)(u * (float)m_MipWidths[m]));
					outY = (std::min)(m_MipHeights[m] - 1u, (uint32_t)(v * (float)m_MipHeights[m]));
					return true;
				}
			}
			curY += mh + gap;
		}
		return false;
	}

	const uint32_t fileMip = (s.mipMode == EMipViewMode::SingleMip)
		? (uint32_t)(std::clamp)(s.selectedMip, (int)m_GpuBaseMipOffset, (int)m_TotalFileMips - 1)
		: m_GpuBaseMipOffset;
	const uint32_t mw = m_MipWidths[fileMip];
	const uint32_t mh = m_MipHeights[fileMip];
	const float tile = (float)(std::clamp)(s.tilingCount, 1, 3);
	const float dispW = (float)mw * data.zoom * tile;
	const float dispH = (float)mh * data.zoom * tile;

	float localX = -1.0f;
	float localY = -1.0f;
	if (s.channelMode == EChannelMode::SplitRgbAlpha)
	{
		const float gap = 12.0f;
		const float totalW = dispW * 2.0f + gap;
		const float xLeft = cx - totalW * 0.5f;
		const float yTop = cy - dispH * 0.5f;
		if (screenY >= yTop && screenY < yTop + dispH)
		{
			if (screenX >= xLeft && screenX < xLeft + dispW)
			{
				localX = screenX - xLeft;
				localY = screenY - yTop;
			}
			else if (screenX >= xLeft + dispW + gap && screenX < xLeft + totalW)
			{
				localX = screenX - (xLeft + dispW + gap);
				localY = screenY - yTop;
			}
		}
	}
	else
	{
		const float x0 = cx - dispW * 0.5f;
		const float y0 = cy - dispH * 0.5f;
		if (screenX >= x0 && screenX < x0 + dispW && screenY >= y0 && screenY < y0 + dispH)
		{
			localX = screenX - x0;
			localY = screenY - y0;
		}
	}

	if (localX < 0.0f || localY < 0.0f)
		return false;

	const float uTile = std::fmod((localX / dispW) * tile, 1.0f);
	const float vTile = std::fmod((localY / dispH) * tile, 1.0f);
	outFace = 0;
	outMip = fileMip;
	outX = (std::min)(mw - 1u, (uint32_t)(uTile * (float)mw));
	outY = (std::min)(mh - 1u, (uint32_t)(vTile * (float)mh));
	return true;
}
