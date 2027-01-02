#ifndef __DTXVIEW_DTXIMAGE_H__
#define __DTXVIEW_DTXIMAGE_H__

#include <cstdint>
#include <string>
#include <vector>

enum class EDtxBpp : uint8_t
{
	Bpp8P = 0,
	Bpp8 = 1,
	Bpp16 = 2,
	Bpp32 = 3,
	Dxt1 = 4,
	Dxt3 = 5,
	Dxt5 = 6,
	Bpp32P = 7,
	Unknown = 255
};

namespace DtxFlagBits
{
	constexpr int32_t FullBrite     = (1 << 0);
	constexpr int32_t Prefer16Bit   = (1 << 1);
	constexpr int32_t MipsAlloced   = (1 << 2);
	constexpr int32_t SectionsFixed = (1 << 3);
	constexpr int32_t NoSysCache    = (1 << 6);
	constexpr int32_t Prefer4444    = (1 << 7);
	constexpr int32_t Prefer5551    = (1 << 8);
	constexpr int32_t SysCopy32Bit  = (1 << 9);
	constexpr int32_t CubeMap       = (1 << 10);
	constexpr int32_t BumpMap       = (1 << 11);
	constexpr int32_t LumBumpMap    = (1 << 12);
}

struct SDtxMipLevel
{
	uint32_t width = 0;
	uint32_t height = 0;
	int32_t pitch = 0;
	std::vector<uint8_t> rawBytes;
};

struct SDtxSectionInfo
{
	std::string type;
	std::string name;
	uint32_t dataLen = 0;
	std::vector<uint8_t> data;
};

struct SDtxInfo
{
	std::string filePath;
	uint64_t fileSizeBytes = 0;
	uint32_t resType = 0;
	int32_t version = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t nMipmapsFile = 0;
	uint8_t rawExtra1 = 0;
	uint32_t nMipmapsRuntime = 0;
	uint32_t nSections = 0;
	int32_t iFlags = 0;
	int32_t userFlags = 0;
	EDtxBpp bpp = EDtxBpp::Unknown;
	uint32_t textureGroup = 0;
	uint32_t nonS3tcMipOffset = 0;
	uint32_t uiMipOffset = 0;
	uint32_t texturePriority = 0;
	float detailScale = 1.0f;
	int16_t detailAngle = 0;
	std::string commandString;

	bool hasAlphaRef = false;
	uint32_t parsedAlphaRef = 0;
	bool hasMipMapBias = false;
	float parsedMipMapBias = 0.0f;

	bool isCubeMap = false;
	bool isBumpMap = false;
	bool isLumBumpMap = false;
	bool isPowerOfTwo = false;
	bool hasSub4x4DxtMips = false;
	bool usingLegacySub4x4Packing = false;

	uint64_t rawImageBytes = 0;
	uint64_t estimatedVramBytes = 0;
};

struct SDtxHistogram
{
	bool valid = false;
	uint64_t totalPixels = 0;
	uint32_t histR[256] = {};
	uint32_t histG[256] = {};
	uint32_t histB[256] = {};
	uint32_t histA[256] = {};
	uint32_t maxRgbCount = 0;
	uint32_t maxAlphaCount = 0;
	uint8_t minAlpha = 255;
	uint8_t maxAlpha = 0;
	double avgAlpha = 0.0;
	uint64_t transparentPixels = 0; // a == 0
	uint64_t translucentPixels = 0; // 0 < a < 255
	uint64_t opaquePixels = 0;      // a == 255
};

class CDtxImage
{
public:
	bool LoadFromFile(const std::string& utf8Path, std::string& outError);
	void Clear();

	bool IsLoaded() const { return m_Loaded; }
	const SDtxInfo& GetInfo() const { return m_Info; }
	uint32_t GetFaceCount() const { return m_Loaded ? (uint32_t)m_Faces.size() : 0u; }
	uint32_t GetMipCount() const;
	const SDtxMipLevel* GetMip(uint32_t face, uint32_t mip) const;
	const std::vector<SDtxSectionInfo>& GetSections() const { return m_Sections; }

	bool HasPalette() const { return m_HasPalette; }
	bool IsPaletteFromSection() const { return m_HasPaletteSection; }
	bool GetPaletteBGRA(uint32_t outBgra[256], bool swapRgbaOrder) const;

	bool SamplePixelBGRA(
		uint32_t face,
		uint32_t mip,
		uint32_t x,
		uint32_t y,
		bool swap32pOrder,
		uint8_t& outR,
		uint8_t& outG,
		uint8_t& outB,
		uint8_t& outA,
		int& outPaletteIndex) const;

	bool DecodeMipToBGRA8(
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		std::vector<uint8_t>& outBgra) const;

	bool ComputeHistogram(
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		SDtxHistogram& outHist) const;

	static const char* GetBppName(EDtxBpp bpp);
	static bool IsCompressedBpp(EDtxBpp bpp);
	static const char* GetCubeFaceLabel(uint32_t face);

private:
	bool m_Loaded = false;
	SDtxInfo m_Info;
	std::vector<std::vector<SDtxMipLevel>> m_Faces; // [face][mip]
	std::vector<SDtxSectionInfo> m_Sections;
	bool m_HasPalette = false;
	bool m_HasPaletteSection = false;
	uint8_t m_PaletteRaw[256 * 4] = {};
};

#endif // __DTXVIEW_DTXIMAGE_H__
