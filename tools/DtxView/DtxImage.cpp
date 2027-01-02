#include "DtxImage.h"
#include "DtxUtils.h"

#include "ltbasetypes.h"
#ifndef ASSERT
#include <cassert>
#define ASSERT assert
#endif
#include "dtxmgr.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static_assert(sizeof(DtxHeader) == 164, "DtxHeader binary size mismatch");

namespace
{
	inline bool IsPow2(uint32_t v)
	{
		return v != 0 && ((v & (v - 1u)) == 0);
	}

	inline EDtxBpp ConvertBppIdent(BPPIdent ident)
	{
		switch (ident)
		{
		case BPP_8P:        return EDtxBpp::Bpp8P;
		case BPP_8:         return EDtxBpp::Bpp8;
		case BPP_16:        return EDtxBpp::Bpp16;
		case BPP_32:        return EDtxBpp::Bpp32;
		case BPP_S3TC_DXT1: return EDtxBpp::Dxt1;
		case BPP_S3TC_DXT3: return EDtxBpp::Dxt3;
		case BPP_S3TC_DXT5: return EDtxBpp::Dxt5;
		case BPP_32P:       return EDtxBpp::Bpp32P;
		default:            return EDtxBpp::Unknown;
		}
	}

	inline uint32_t CalcMipByteSize(EDtxBpp bpp, uint32_t w, uint32_t h, bool blockAlignedSub4)
	{
		if (w == 0 || h == 0)
			return 0;

		switch (bpp)
		{
		case EDtxBpp::Bpp8P:
		case EDtxBpp::Bpp8:
		case EDtxBpp::Bpp32P:
			return w * h;
		case EDtxBpp::Bpp16:
			return w * h * 2u;
		case EDtxBpp::Bpp32:
			return w * h * 4u;
		case EDtxBpp::Dxt1:
			if (blockAlignedSub4 || w < 4u || h < 4u)
			{
				if (blockAlignedSub4)
					return ((w + 3u) / 4u) * ((h + 3u) / 4u) * 8u;
				return (w * h) >> 1;
			}
			return ((w + 3u) / 4u) * ((h + 3u) / 4u) * 8u;
		case EDtxBpp::Dxt3:
		case EDtxBpp::Dxt5:
			if (blockAlignedSub4 || w < 4u || h < 4u)
			{
				if (blockAlignedSub4)
					return ((w + 3u) / 4u) * ((h + 3u) / 4u) * 16u;
				return w * h;
			}
			return ((w + 3u) / 4u) * ((h + 3u) / 4u) * 16u;
		default:
			return 0;
		}
	}

	inline int32_t CalcMipPitch(EDtxBpp bpp, uint32_t w)
	{
		switch (bpp)
		{
		case EDtxBpp::Bpp32:  return (int32_t)(w * 4u);
		case EDtxBpp::Bpp16:  return (int32_t)(w * 2u);
		case EDtxBpp::Bpp8:
		case EDtxBpp::Bpp8P:
		case EDtxBpp::Bpp32P: return (int32_t)w;
		default:              return 0;
		}
	}

	inline uint32_t UnpackRGB565ToBGRA(uint16_t c, uint8_t alpha = 255)
	{
		const uint32_t r5 = (c >> 11) & 0x1Fu;
		const uint32_t g6 = (c >> 5) & 0x3Fu;
		const uint32_t b5 = c & 0x1Fu;
		const uint32_t r8 = (r5 << 3) | (r5 >> 2);
		const uint32_t g8 = (g6 << 2) | (g6 >> 4);
		const uint32_t b8 = (b5 << 3) | (b5 >> 2);
		return ((uint32_t)alpha << 24) | (r8 << 16) | (g8 << 8) | b8;
	}

	inline uint32_t LerpColor2_1(uint32_t c0, uint32_t c1, uint8_t alpha)
	{
		const uint32_t r = (((c0 >> 16) & 0xFFu) * 2u + ((c1 >> 16) & 0xFFu)) / 3u;
		const uint32_t g = (((c0 >> 8) & 0xFFu) * 2u + ((c1 >> 8) & 0xFFu)) / 3u;
		const uint32_t b = ((c0 & 0xFFu) * 2u + (c1 & 0xFFu)) / 3u;
		return ((uint32_t)alpha << 24) | (r << 16) | (g << 8) | b;
	}

	inline uint32_t LerpColor1_1(uint32_t c0, uint32_t c1, uint8_t alpha)
	{
		const uint32_t r = (((c0 >> 16) & 0xFFu) + ((c1 >> 16) & 0xFFu)) >> 1;
		const uint32_t g = (((c0 >> 8) & 0xFFu) + ((c1 >> 8) & 0xFFu)) >> 1;
		const uint32_t b = ((c0 & 0xFFu) + (c1 & 0xFFu)) >> 1;
		return ((uint32_t)alpha << 24) | (r << 16) | (g << 8) | b;
	}

	void DecodeDxt1Block(const uint8_t* block, uint32_t outPixels[16])
	{
		const uint16_t c0 = (uint16_t)block[0] | ((uint16_t)block[1] << 8);
		const uint16_t c1 = (uint16_t)block[2] | ((uint16_t)block[3] << 8);
		const uint32_t bits = (uint32_t)block[4]
			| ((uint32_t)block[5] << 8)
			| ((uint32_t)block[6] << 16)
			| ((uint32_t)block[7] << 24);

		uint32_t colors[4];
		colors[0] = UnpackRGB565ToBGRA(c0, 255);
		colors[1] = UnpackRGB565ToBGRA(c1, 255);
		if (c0 > c1)
		{
			colors[2] = LerpColor2_1(colors[0], colors[1], 255);
			colors[3] = LerpColor2_1(colors[1], colors[0], 255);
		}
		else
		{
			colors[2] = LerpColor1_1(colors[0], colors[1], 255);
			colors[3] = 0x00000000u;
		}

		for (int i = 0; i < 16; ++i)
			outPixels[i] = colors[(bits >> (i * 2)) & 0x3u];
	}

	void DecodeDxt3Block(const uint8_t* block, uint32_t outPixels[16])
	{
		const uint16_t c0 = (uint16_t)block[8] | ((uint16_t)block[9] << 8);
		const uint16_t c1 = (uint16_t)block[10] | ((uint16_t)block[11] << 8);
		const uint32_t bits = (uint32_t)block[12]
			| ((uint32_t)block[13] << 8)
			| ((uint32_t)block[14] << 16)
			| ((uint32_t)block[15] << 24);

		uint32_t colors[4];
		colors[0] = UnpackRGB565ToBGRA(c0, 0);
		colors[1] = UnpackRGB565ToBGRA(c1, 0);
		colors[2] = LerpColor2_1(colors[0], colors[1], 0);
		colors[3] = LerpColor2_1(colors[1], colors[0], 0);

		for (int i = 0; i < 16; ++i)
		{
			const uint8_t ab = block[i >> 1];
			const uint32_t a4 = ((i & 1) == 0) ? (ab & 0x0Fu) : ((ab >> 4) & 0x0Fu);
			const uint32_t a8 = (a4 << 4) | a4;
			outPixels[i] = (colors[(bits >> (i * 2)) & 0x3u] & 0x00FFFFFFu) | (a8 << 24);
		}
	}

	void DecodeDxt5Block(const uint8_t* block, uint32_t outPixels[16])
	{
		uint32_t alphas[8];
		alphas[0] = block[0];
		alphas[1] = block[1];
		if (alphas[0] > alphas[1])
		{
			for (int i = 1; i <= 6; ++i)
				alphas[1 + i] = ((7 - i) * alphas[0] + i * alphas[1]) / 7;
		}
		else
		{
			for (int i = 1; i <= 4; ++i)
				alphas[1 + i] = ((5 - i) * alphas[0] + i * alphas[1]) / 5;
			alphas[6] = 0;
			alphas[7] = 255;
		}

		uint64_t alphaBits = 0;
		for (int b = 0; b < 6; ++b)
			alphaBits |= ((uint64_t)block[2 + b]) << (b * 8);

		const uint16_t c0 = (uint16_t)block[8] | ((uint16_t)block[9] << 8);
		const uint16_t c1 = (uint16_t)block[10] | ((uint16_t)block[11] << 8);
		const uint32_t colorBits = (uint32_t)block[12]
			| ((uint32_t)block[13] << 8)
			| ((uint32_t)block[14] << 16)
			| ((uint32_t)block[15] << 24);

		uint32_t colors[4];
		colors[0] = UnpackRGB565ToBGRA(c0, 0);
		colors[1] = UnpackRGB565ToBGRA(c1, 0);
		colors[2] = LerpColor2_1(colors[0], colors[1], 0);
		colors[3] = LerpColor2_1(colors[1], colors[0], 0);

		for (int i = 0; i < 16; ++i)
		{
			const uint32_t aIdx = (uint32_t)((alphaBits >> (i * 3)) & 0x7ULL);
			const uint32_t cIdx = (colorBits >> (i * 2)) & 0x3u;
			outPixels[i] = (colors[cIdx] & 0x00FFFFFFu) | (alphas[aIdx] << 24);
		}
	}

	uint32_t DecodeUncompressedPixel(EDtxBpp bpp, int32_t iFlags, const uint8_t* ptr, const uint32_t paletteBgra[256], int* outPalIndex)
	{
		if (outPalIndex)
			*outPalIndex = -1;

		switch (bpp)
		{
		case EDtxBpp::Bpp32:
		{
			return (uint32_t)ptr[0]
				| ((uint32_t)ptr[1] << 8)
				| ((uint32_t)ptr[2] << 16)
				| ((uint32_t)ptr[3] << 24);
		}
		case EDtxBpp::Bpp16:
		{
			const uint16_t p = (uint16_t)ptr[0] | ((uint16_t)ptr[1] << 8);
			if (iFlags & DtxFlagBits::Prefer4444)
			{
				const uint32_t a4 = (p >> 12) & 0xFu;
				const uint32_t r4 = (p >> 8) & 0xFu;
				const uint32_t g4 = (p >> 4) & 0xFu;
				const uint32_t b4 = p & 0xFu;
				return (((a4 << 4) | a4) << 24)
					| (((r4 << 4) | r4) << 16)
					| (((g4 << 4) | g4) << 8)
					| ((b4 << 4) | b4);
			}
			if ((iFlags & DtxFlagBits::Prefer5551) || (iFlags & DtxFlagBits::FullBrite))
			{
				const uint32_t a8 = (p & 0x8000u) ? 255u : 0u;
				const uint32_t r5 = (p >> 10) & 0x1Fu;
				const uint32_t g5 = (p >> 5) & 0x1Fu;
				const uint32_t b5 = p & 0x1Fu;
				return (a8 << 24)
					| (((r5 << 3) | (r5 >> 2)) << 16)
					| (((g5 << 3) | (g5 >> 2)) << 8)
					| ((b5 << 3) | (b5 >> 2));
			}
			return UnpackRGB565ToBGRA(p, 255);
		}
		case EDtxBpp::Bpp8:
		{
			const uint32_t v = ptr[0];
			return 0xFF000000u | (v << 16) | (v << 8) | v;
		}
		case EDtxBpp::Bpp8P:
		case EDtxBpp::Bpp32P:
		{
			const uint8_t idx = ptr[0];
			if (outPalIndex)
				*outPalIndex = (int)idx;
			return paletteBgra[idx];
		}
		default:
			return 0xFF000000u;
		}
	}

	std::string SafeFixedString(const char* src, size_t maxLen)
	{
		size_t len = 0;
		while (len < maxLen && src[len] != '\0')
			++len;
		return std::string(src, len);
	}

	void ParseCommandTokens(const std::string& cmd, SDtxInfo& info)
	{
		info.hasAlphaRef = false;
		info.parsedAlphaRef = 0;
		info.hasMipMapBias = false;
		info.parsedMipMapBias = 0.0f;

		std::vector<std::string> tokens;
		size_t i = 0;
		while (i < cmd.size())
		{
			while (i < cmd.size() && (std::isspace((unsigned char)cmd[i]) || cmd[i] == ';'))
				++i;
			if (i >= cmd.size())
				break;
			const size_t start = i;
			while (i < cmd.size() && !std::isspace((unsigned char)cmd[i]) && cmd[i] != ';')
				++i;
			tokens.push_back(cmd.substr(start, i - start));
		}

		for (size_t t = 0; t + 1 < tokens.size(); ++t)
		{
			if (_stricmp(tokens[t].c_str(), "AlphaRef") == 0)
			{
				const int v = std::atoi(tokens[t + 1].c_str());
				info.hasAlphaRef = true;
				info.parsedAlphaRef = (uint32_t)(std::max)(0, (std::min)(255, v));
			}
			else if (_stricmp(tokens[t].c_str(), "MipMapBias") == 0)
			{
				info.hasMipMapBias = true;
				info.parsedMipMapBias = (float)std::atof(tokens[t + 1].c_str());
			}
		}
	}
} // namespace

void CDtxImage::Clear()
{
	m_Loaded = false;
	m_Info = SDtxInfo();
	m_Faces.clear();
	m_Sections.clear();
	m_HasPalette = false;
	m_HasPaletteSection = false;
	std::memset(m_PaletteRaw, 0, sizeof(m_PaletteRaw));
}

uint32_t CDtxImage::GetMipCount() const
{
	if (!m_Loaded || m_Faces.empty())
		return 0u;
	return (uint32_t)m_Faces[0].size();
}

const SDtxMipLevel* CDtxImage::GetMip(uint32_t face, uint32_t mip) const
{
	if (!m_Loaded || face >= m_Faces.size())
		return nullptr;
	if (mip >= m_Faces[face].size())
		return nullptr;
	return &m_Faces[face][mip];
}

const char* CDtxImage::GetBppName(EDtxBpp bpp)
{
	switch (bpp)
	{
	case EDtxBpp::Bpp8P:   return "BPP_8P (8-bit Paletted)";
	case EDtxBpp::Bpp8:    return "BPP_8 (8-bit)";
	case EDtxBpp::Bpp16:   return "BPP_16 (16-bit)";
	case EDtxBpp::Bpp32:   return "BPP_32 (32-bit ARGB)";
	case EDtxBpp::Dxt1:    return "DXT1 (S3TC BC1)";
	case EDtxBpp::Dxt3:    return "DXT3 (S3TC BC2)";
	case EDtxBpp::Dxt5:    return "DXT5 (S3TC BC3)";
	case EDtxBpp::Bpp32P:  return "BPP_32P (32-bit Palette)";
	default:               return "Unknown";
	}
}

bool CDtxImage::IsCompressedBpp(EDtxBpp bpp)
{
	return bpp == EDtxBpp::Dxt1 || bpp == EDtxBpp::Dxt3 || bpp == EDtxBpp::Dxt5;
}

const char* CDtxImage::GetCubeFaceLabel(uint32_t face)
{
	static const char* kFaces[6] = { "+X (Right)", "-X (Left)", "+Y (Top)", "-Y (Bottom)", "+Z (Front)", "-Z (Back)" };
	return (face < 6u) ? kFaces[face] : "?";
}

bool CDtxImage::LoadFromFile(const std::string& utf8Path, std::string& outError)
{
	Clear();
	outError.clear();

	const std::wstring wpath = dtxu::Utf8ToWide(utf8Path);
	HANDLE hFile = ::CreateFileW(
		wpath.c_str(),
		GENERIC_READ,
		FILE_SHARE_READ,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
		nullptr);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		outError = "Cannot open file for reading.";
		return false;
	}

	LARGE_INTEGER fileSizeLI = {};
	if (!::GetFileSizeEx(hFile, &fileSizeLI) || fileSizeLI.QuadPart < (LONGLONG)sizeof(DtxHeader))
	{
		::CloseHandle(hFile);
		outError = "File is empty or smaller than DtxHeader.";
		return false;
	}

	const uint64_t fileSize = (uint64_t)fileSizeLI.QuadPart;
	if (fileSize > (1024ULL * 1024ULL * 1024ULL))
	{
		::CloseHandle(hFile);
		outError = "DTX file exceeds 1 GB safety limit.";
		return false;
	}

	std::vector<uint8_t> fileBytes((size_t)fileSize);
	size_t totalRead = 0;
	while (totalRead < fileBytes.size())
	{
		const DWORD chunk = (DWORD)(std::min<size_t>)(16u * 1024u * 1024u, fileBytes.size() - totalRead);
		DWORD got = 0;
		if (!::ReadFile(hFile, fileBytes.data() + totalRead, chunk, &got, nullptr) || got == 0)
		{
			::CloseHandle(hFile);
			outError = "Failed while reading DTX file data.";
			return false;
		}
		totalRead += got;
	}
	::CloseHandle(hFile);

	DtxHeader hdr = {};
	std::memcpy(&hdr, fileBytes.data(), sizeof(DtxHeader));
	size_t cursor = sizeof(DtxHeader);

	if (hdr.m_ResType != LT_RESTYPE_DTX)
	{
		outError = "Invalid DTX resource type (not LT_RESTYPE_DTX).";
		return false;
	}
	if (hdr.m_Version != CURRENT_DTX_VERSION)
	{
		char buf[128];
		std::snprintf(buf, sizeof(buf), "Unsupported DTX version (%d, expected %d).", (int)hdr.m_Version, (int)CURRENT_DTX_VERSION);
		outError = buf;
		return false;
	}
	if (hdr.m_BaseWidth == 0 || hdr.m_BaseHeight == 0)
	{
		outError = "Invalid DTX base dimensions (0x0).";
		return false;
	}
	if (hdr.m_nMipmaps == 0 || hdr.m_nMipmaps > 16)
	{
		char buf[128];
		std::snprintf(buf, sizeof(buf), "Invalid mipmap count (%u).", (unsigned)hdr.m_nMipmaps);
		outError = buf;
		return false;
	}

	const EDtxBpp bpp = ConvertBppIdent(hdr.GetBPPIdent());
	if (bpp == EDtxBpp::Unknown)
	{
		char buf[128];
		std::snprintf(buf, sizeof(buf), "Unsupported DTX BPP format (%u).", (unsigned)hdr.GetBPPIdent());
		outError = buf;
		return false;
	}

	const uint64_t remainingAfterHeader = fileSize - cursor;
	uint64_t faceBytesBlockAligned = 0;
	uint64_t faceBytesLegacy = 0;
	bool hasSub4x4 = false;
	{
		uint32_t mw = hdr.m_BaseWidth;
		uint32_t mh = hdr.m_BaseHeight;
		for (uint32_t m = 0; m < hdr.m_nMipmaps; ++m)
		{
			if (IsCompressedBpp(bpp) && ((mw < 4u) || (mh < 4u) || (mw & 3u) || (mh & 3u)))
				hasSub4x4 = true;
			faceBytesBlockAligned += CalcMipByteSize(bpp, mw, mh, true);
			faceBytesLegacy += CalcMipByteSize(bpp, mw, mh, false);
			mw = (std::max)(1u, mw >> 1);
			mh = (std::max)(1u, mh >> 1);
		}
	}

	bool useLegacySub4x4 = false;
	uint64_t expectedFaceBytes = faceBytesBlockAligned;
	if (faceBytesBlockAligned > remainingAfterHeader)
	{
		if (faceBytesLegacy <= remainingAfterHeader)
		{
			useLegacySub4x4 = true;
			expectedFaceBytes = faceBytesLegacy;
		}
		else
		{
			outError = "DTX file is truncated (pixel data shorter than header declares).";
			return false;
		}
	}

	m_Faces.resize(1);
	m_Faces[0].resize(hdr.m_nMipmaps);
	{
		uint32_t mw = hdr.m_BaseWidth;
		uint32_t mh = hdr.m_BaseHeight;
		for (uint32_t m = 0; m < hdr.m_nMipmaps; ++m)
		{
			const uint32_t mipBytes = CalcMipByteSize(bpp, mw, mh, !useLegacySub4x4);
			if (cursor + mipBytes > fileBytes.size())
			{
				Clear();
				outError = "Unexpected EOF while reading DTX mipmap data.";
				return false;
			}
			SDtxMipLevel& dst = m_Faces[0][m];
			dst.width = mw;
			dst.height = mh;
			dst.pitch = CalcMipPitch(bpp, mw);
			dst.rawBytes.assign(fileBytes.data() + cursor, fileBytes.data() + cursor + mipBytes);
			cursor += mipBytes;

			mw = (std::max)(1u, mw >> 1);
			mh = (std::max)(1u, mh >> 1);
		}
	}

	if ((hdr.m_IFlags & DTX_SECTIONSFIXED) && hdr.m_nSections > 0)
	{
		for (uint32_t s = 0; s < hdr.m_nSections; ++s)
		{
			if (cursor + sizeof(SectionHeader) > fileBytes.size())
				break;
			SectionHeader sh = {};
			std::memcpy(&sh, fileBytes.data() + cursor, sizeof(SectionHeader));
			cursor += sizeof(SectionHeader);

			if (cursor + sh.m_DataLen > fileBytes.size())
				break;

			SDtxSectionInfo sec;
			sec.type = SafeFixedString(sh.m_Type, sizeof(sh.m_Type));
			sec.name = SafeFixedString(sh.m_Name, sizeof(sh.m_Name));
			sec.dataLen = sh.m_DataLen;
			sec.data.assign(fileBytes.data() + cursor, fileBytes.data() + cursor + sh.m_DataLen);
			cursor += sh.m_DataLen;
			m_Sections.push_back(std::move(sec));
		}
	}

	// Setup palette if BPP_32P or BPP_8P
	if (bpp == EDtxBpp::Bpp32P || bpp == EDtxBpp::Bpp8P)
	{
		for (size_t i = 0; i < m_Sections.size(); ++i)
		{
			if (m_Sections[i].type == "PALLETE32" && m_Sections[i].data.size() >= 256u * 4u)
			{
				std::memcpy(m_PaletteRaw, m_Sections[i].data.data(), 256u * 4u);
				m_HasPalette = true;
				m_HasPaletteSection = true;
				break;
			}
		}
		if (!m_HasPalette)
		{
			for (int i = 0; i < 256; ++i)
			{
				m_PaletteRaw[i * 4 + 0] = 255;
				m_PaletteRaw[i * 4 + 1] = (uint8_t)i;
				m_PaletteRaw[i * 4 + 2] = (uint8_t)i;
				m_PaletteRaw[i * 4 + 3] = (uint8_t)i;
			}
			m_HasPalette = true;
			m_HasPaletteSection = false;
		}
	}

	// Parse cubemap faces 1..5 from CUBEMAPDATA
	const bool isCubeMap = (hdr.m_IFlags & DTX_CUBEMAP) != 0;
	if (isCubeMap)
	{
		for (size_t s = 0; s < m_Sections.size(); ++s)
		{
			if (m_Sections[s].type == "CUBEMAPDATA" &&
				expectedFaceBytes > 0 &&
				m_Sections[s].data.size() >= expectedFaceBytes * 5ULL)
			{
				m_Faces.resize(6);
				const uint8_t* pCube = m_Sections[s].data.data();
				size_t off = 0;
				for (uint32_t f = 1; f < 6; ++f)
				{
					m_Faces[f].resize(hdr.m_nMipmaps);
					for (uint32_t m = 0; m < hdr.m_nMipmaps; ++m)
					{
						const SDtxMipLevel& ref = m_Faces[0][m];
						SDtxMipLevel& dst = m_Faces[f][m];
						dst.width = ref.width;
						dst.height = ref.height;
						dst.pitch = ref.pitch;
						const size_t sz = ref.rawBytes.size();
						dst.rawBytes.assign(pCube + off, pCube + off + sz);
						off += sz;
					}
				}
				break;
			}
		}
	}

	m_Info.filePath = utf8Path;
	m_Info.fileSizeBytes = fileSize;
	m_Info.resType = hdr.m_ResType;
	m_Info.version = hdr.m_Version;
	m_Info.width = hdr.m_BaseWidth;
	m_Info.height = hdr.m_BaseHeight;
	m_Info.nMipmapsFile = hdr.m_nMipmaps;
	m_Info.rawExtra1 = hdr.m_Extra[1];
	m_Info.nMipmapsRuntime = (hdr.m_Extra[1] == 0) ? 4u : (uint32_t)hdr.m_Extra[1];
	m_Info.nSections = (uint32_t)m_Sections.size();
	m_Info.iFlags = hdr.m_IFlags;
	m_Info.userFlags = hdr.m_UserFlags;
	m_Info.bpp = bpp;
	m_Info.textureGroup = hdr.GetTextureGroup();
	m_Info.nonS3tcMipOffset = hdr.GetNonS3TCMipmapOffset();
	m_Info.uiMipOffset = hdr.GetUIMipmapOffset();
	m_Info.texturePriority = hdr.GetTexturePriority();
	m_Info.detailScale = hdr.GetDetailTextureScale();
	m_Info.detailAngle = hdr.GetDetailTextureAngle();
	m_Info.commandString = SafeFixedString(hdr.m_CommandString, DTX_COMMANDSTRING_LEN);
	ParseCommandTokens(m_Info.commandString, m_Info);

	m_Info.isCubeMap = isCubeMap;
	m_Info.isBumpMap = (hdr.m_IFlags & DTX_BUMPMAP) != 0;
	m_Info.isLumBumpMap = (hdr.m_IFlags & DTX_LUMBUMPMAP) != 0;
	m_Info.isPowerOfTwo = IsPow2(m_Info.width) && IsPow2(m_Info.height);
	m_Info.hasSub4x4DxtMips = hasSub4x4;
	m_Info.usingLegacySub4x4Packing = useLegacySub4x4;

	m_Info.rawImageBytes = expectedFaceBytes * m_Faces.size();
	uint64_t vramPerFace = 0;
	for (size_t m = 0; m < m_Faces[0].size(); ++m)
	{
		const SDtxMipLevel& mip = m_Faces[0][m];
		if (IsCompressedBpp(bpp) && m_Info.isPowerOfTwo && (mip.width >= 4u) && (mip.height >= 4u) && ((mip.width & 3u) == 0) && ((mip.height & 3u) == 0))
			vramPerFace += mip.rawBytes.size();
		else
			vramPerFace += (uint64_t)mip.width * (uint64_t)mip.height * 4ULL;
	}
	m_Info.estimatedVramBytes = vramPerFace * m_Faces.size();

	m_Loaded = true;
	return true;
}

bool CDtxImage::GetPaletteBGRA(uint32_t outBgra[256], bool swapRgbaOrder) const
{
	if (!m_HasPalette)
		return false;

	for (int i = 0; i < 256; ++i)
	{
		const uint8_t* p = &m_PaletteRaw[i * 4];
		if (swapRgbaOrder)
		{
			// Tools/TextureHelper order: [0]=r, [1]=g, [2]=b, [3]=a (or a/2)
			outBgra[i] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
		}
		else
		{
			// Runtime RPaletteColor order: { unsigned char a, r, g, b; }
			outBgra[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
		}
	}
	return true;
}

bool CDtxImage::SamplePixelBGRA(
	uint32_t face,
	uint32_t mip,
	uint32_t x,
	uint32_t y,
	bool swap32pOrder,
	uint8_t& outR,
	uint8_t& outG,
	uint8_t& outB,
	uint8_t& outA,
	int& outPaletteIndex) const
{
	outPaletteIndex = -1;
	const SDtxMipLevel* pMip = GetMip(face, mip);
	if (!pMip || x >= pMip->width || y >= pMip->height || pMip->rawBytes.empty())
		return false;

	uint32_t bgra = 0;
	if (IsCompressedBpp(m_Info.bpp))
	{
		const uint32_t blockBytes = (m_Info.bpp == EDtxBpp::Dxt1) ? 8u : 16u;
		const uint32_t blocksX = (std::max)(1u, (pMip->width + 3u) / 4u);
		const uint32_t bx = x >> 2;
		const uint32_t by = y >> 2;
		const size_t offset = ((size_t)by * blocksX + bx) * blockBytes;
		if (offset + blockBytes > pMip->rawBytes.size())
			return false;

		uint32_t blockPixels[16] = {};
		const uint8_t* blockPtr = pMip->rawBytes.data() + offset;
		if (m_Info.bpp == EDtxBpp::Dxt1)
			DecodeDxt1Block(blockPtr, blockPixels);
		else if (m_Info.bpp == EDtxBpp::Dxt3)
			DecodeDxt3Block(blockPtr, blockPixels);
		else
			DecodeDxt5Block(blockPtr, blockPixels);

		bgra = blockPixels[((y & 3u) << 2) | (x & 3u)];
	}
	else
	{
		uint32_t paletteBgra[256] = {};
		if (m_HasPalette)
			GetPaletteBGRA(paletteBgra, swap32pOrder);

		const uint32_t bppBytes = (m_Info.bpp == EDtxBpp::Bpp32) ? 4u : ((m_Info.bpp == EDtxBpp::Bpp16) ? 2u : 1u);
		const size_t offset = ((size_t)y * pMip->width + x) * bppBytes;
		if (offset + bppBytes > pMip->rawBytes.size())
			return false;
		bgra = DecodeUncompressedPixel(m_Info.bpp, m_Info.iFlags, pMip->rawBytes.data() + offset, paletteBgra, &outPaletteIndex);
	}

	outB = (uint8_t)(bgra & 0xFFu);
	outG = (uint8_t)((bgra >> 8) & 0xFFu);
	outR = (uint8_t)((bgra >> 16) & 0xFFu);
	outA = (uint8_t)((bgra >> 24) & 0xFFu);
	return true;
}

bool CDtxImage::DecodeMipToBGRA8(
	uint32_t face,
	uint32_t mip,
	bool swap32pOrder,
	std::vector<uint8_t>& outBgra) const
{
	const SDtxMipLevel* pMip = GetMip(face, mip);
	if (!pMip || pMip->width == 0 || pMip->height == 0 || pMip->rawBytes.empty())
		return false;

	const uint32_t w = pMip->width;
	const uint32_t h = pMip->height;
	const size_t totalPixels = (size_t)w * (size_t)h;
	outBgra.resize(totalPixels * 4u);
	uint32_t* dst32 = reinterpret_cast<uint32_t*>(outBgra.data());

	if (IsCompressedBpp(m_Info.bpp))
	{
		const uint32_t blockBytes = (m_Info.bpp == EDtxBpp::Dxt1) ? 8u : 16u;
		const uint32_t blocksX = (std::max)(1u, (w + 3u) / 4u);
		const uint32_t blocksY = (std::max)(1u, (h + 3u) / 4u);

		for (uint32_t by = 0; by < blocksY; ++by)
		{
			for (uint32_t bx = 0; bx < blocksX; ++bx)
			{
				const size_t offset = ((size_t)by * blocksX + bx) * blockBytes;
				uint32_t blockPixels[16] = {};
				if (offset + blockBytes <= pMip->rawBytes.size())
				{
					const uint8_t* blockPtr = pMip->rawBytes.data() + offset;
					if (m_Info.bpp == EDtxBpp::Dxt1)
						DecodeDxt1Block(blockPtr, blockPixels);
					else if (m_Info.bpp == EDtxBpp::Dxt3)
						DecodeDxt3Block(blockPtr, blockPixels);
					else
						DecodeDxt5Block(blockPtr, blockPixels);
				}

				for (uint32_t py = 0; py < 4u; ++py)
				{
					const uint32_t dy = (by << 2) + py;
					if (dy >= h)
						break;
					for (uint32_t px = 0; px < 4u; ++px)
					{
						const uint32_t dx = (bx << 2) + px;
						if (dx >= w)
							break;
						dst32[(size_t)dy * w + dx] = blockPixels[(py << 2) | px];
					}
				}
			}
		}
		return true;
	}

	if (m_Info.bpp == EDtxBpp::Bpp32)
	{
		if (pMip->rawBytes.size() < totalPixels * 4u)
			return false;
		std::memcpy(outBgra.data(), pMip->rawBytes.data(), totalPixels * 4u);
		return true;
	}

	uint32_t paletteBgra[256] = {};
	if (m_HasPalette)
		GetPaletteBGRA(paletteBgra, swap32pOrder);

	const uint32_t bppBytes = (m_Info.bpp == EDtxBpp::Bpp16) ? 2u : 1u;
	if (pMip->rawBytes.size() < totalPixels * bppBytes)
		return false;

	const uint8_t* src = pMip->rawBytes.data();
	for (size_t i = 0; i < totalPixels; ++i)
		dst32[i] = DecodeUncompressedPixel(m_Info.bpp, m_Info.iFlags, src + i * bppBytes, paletteBgra, nullptr);

	return true;
}

bool CDtxImage::ComputeHistogram(
	uint32_t face,
	uint32_t mip,
	bool swap32pOrder,
	SDtxHistogram& outHist) const
{
	outHist = SDtxHistogram();
	const SDtxMipLevel* pMip = GetMip(face, mip);
	if (!pMip || pMip->width == 0 || pMip->height == 0)
		return false;

	std::vector<uint8_t> bgra;
	if (!DecodeMipToBGRA8(face, mip, swap32pOrder, bgra))
		return false;

	const size_t n = (size_t)pMip->width * (size_t)pMip->height;
	uint64_t alphaSum = 0;
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t b = bgra[i * 4 + 0];
		const uint8_t g = bgra[i * 4 + 1];
		const uint8_t r = bgra[i * 4 + 2];
		const uint8_t a = bgra[i * 4 + 3];

		outHist.histR[r]++;
		outHist.histG[g]++;
		outHist.histB[b]++;
		outHist.histA[a]++;

		if (a < outHist.minAlpha) outHist.minAlpha = a;
		if (a > outHist.maxAlpha) outHist.maxAlpha = a;
		alphaSum += a;

		if (a == 0)
			outHist.transparentPixels++;
		else if (a == 255)
			outHist.opaquePixels++;
		else
			outHist.translucentPixels++;
	}

	for (int c = 0; c < 256; ++c)
	{
		outHist.maxRgbCount = (std::max)(outHist.maxRgbCount, outHist.histR[c]);
		outHist.maxRgbCount = (std::max)(outHist.maxRgbCount, outHist.histG[c]);
		outHist.maxRgbCount = (std::max)(outHist.maxRgbCount, outHist.histB[c]);
		outHist.maxAlphaCount = (std::max)(outHist.maxAlphaCount, outHist.histA[c]);
	}

	outHist.totalPixels = n;
	outHist.avgAlpha = (n > 0) ? ((double)alphaSum / (double)n) : 0.0;
	outHist.valid = true;
	return true;
}
