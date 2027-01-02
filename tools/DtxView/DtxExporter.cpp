#include "DtxExporter.h"
#include "DtxUtils.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
	template <typename T>
	class TComPtr
	{
	public:
		TComPtr() : m_ptr(nullptr) {}
		~TComPtr() { Reset(); }
		TComPtr(const TComPtr&) = delete;
		TComPtr& operator=(const TComPtr&) = delete;

		T* Get() const { return m_ptr; }
		T* operator->() const { return m_ptr; }
		T** Put() { Reset(); return &m_ptr; }
		void Reset()
		{
			if (m_ptr)
			{
				m_ptr->Release();
				m_ptr = nullptr;
			}
		}

	private:
		T* m_ptr;
	};

	bool WriteAllBytesW(const std::wstring& wpath, const void* data, size_t size, std::string& outError)
	{
		HANDLE hFile = ::CreateFileW(
			wpath.c_str(),
			GENERIC_WRITE,
			0,
			nullptr,
			CREATE_ALWAYS,
			FILE_ATTRIBUTE_NORMAL,
			nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
		{
			outError = "Cannot open output file for writing.";
			return false;
		}

		const uint8_t* ptr = reinterpret_cast<const uint8_t*>(data);
		size_t written = 0;
		while (written < size)
		{
			const DWORD chunk = (DWORD)(std::min<size_t>)(16u * 1024u * 1024u, size - written);
			DWORD didWrite = 0;
			if (!::WriteFile(hFile, ptr + written, chunk, &didWrite, nullptr) || didWrite == 0)
			{
				::CloseHandle(hFile);
				outError = "Failed writing output file.";
				return false;
			}
			written += didWrite;
		}
		::CloseHandle(hFile);
		return true;
	}

	bool ExportWithWIC(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const GUID& containerFormat,
		const std::string& utf8OutPath,
		std::string& outError)
	{
		const SDtxMipLevel* pMip = image.GetMip(face, mip);
		if (!pMip)
		{
			outError = "Invalid face or mip level.";
			return false;
		}

		std::vector<uint8_t> bgra;
		if (!image.DecodeMipToBGRA8(face, mip, swap32pOrder, bgra))
		{
			outError = "Failed to decode DTX mipmap pixels.";
			return false;
		}

		TComPtr<IWICImagingFactory> factory;
		HRESULT hr = ::CoCreateInstance(
			CLSID_WICImagingFactory,
			nullptr,
			CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(factory.Put()));
		if (FAILED(hr) || !factory.Get())
		{
			outError = "Failed to create WIC ImagingFactory.";
			return false;
		}

		TComPtr<IWICStream> stream;
		hr = factory->CreateStream(stream.Put());
		if (FAILED(hr) || !stream.Get())
		{
			outError = "Failed to create WIC stream.";
			return false;
		}

		const std::wstring wpath = dtxu::Utf8ToWide(utf8OutPath);
		hr = stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE);
		if (FAILED(hr))
		{
			outError = "Cannot open output file for WIC export.";
			return false;
		}

		TComPtr<IWICBitmapEncoder> encoder;
		hr = factory->CreateEncoder(containerFormat, nullptr, encoder.Put());
		if (FAILED(hr) || !encoder.Get())
		{
			outError = "Failed to create WIC image encoder.";
			return false;
		}

		hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
		if (FAILED(hr))
		{
			outError = "Failed to initialize WIC encoder.";
			return false;
		}

		TComPtr<IWICBitmapFrameEncode> frame;
		hr = encoder->CreateNewFrame(frame.Put(), nullptr);
		if (FAILED(hr) || !frame.Get())
		{
			outError = "Failed to create WIC image frame.";
			return false;
		}

		hr = frame->Initialize(nullptr);
		if (FAILED(hr))
		{
			outError = "Failed to initialize WIC image frame.";
			return false;
		}

		hr = frame->SetSize(pMip->width, pMip->height);
		if (FAILED(hr))
		{
			outError = "Failed to set WIC frame dimensions.";
			return false;
		}

		WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
		hr = frame->SetPixelFormat(&pixelFormat);
		if (FAILED(hr))
		{
			outError = "Failed to set WIC 32bppBGRA pixel format.";
			return false;
		}

		// Note: If encoder didn't accept 32bppBGRA (e.g. legacy BMP), fallback to 24bppBGR
		if (::IsEqualGUID(pixelFormat, GUID_WICPixelFormat32bppBGRA))
		{
			hr = frame->WritePixels(pMip->height, pMip->width * 4u, (UINT)bgra.size(), bgra.data());
		}
		else
		{
			const uint32_t stride24 = pMip->width * 3u;
			std::vector<uint8_t> bgr((size_t)stride24 * pMip->height);
			const size_t n = (size_t)pMip->width * pMip->height;
			for (size_t i = 0; i < n; ++i)
			{
				bgr[i * 3 + 0] = bgra[i * 4 + 0];
				bgr[i * 3 + 1] = bgra[i * 4 + 1];
				bgr[i * 3 + 2] = bgra[i * 4 + 2];
			}
			hr = frame->WritePixels(pMip->height, stride24, (UINT)bgr.size(), bgr.data());
		}

		if (FAILED(hr))
		{
			outError = "Failed writing image pixels via WIC.";
			return false;
		}

		hr = frame->Commit();
		if (SUCCEEDED(hr))
			hr = encoder->Commit();
		if (FAILED(hr))
		{
			outError = "Failed committing encoded image.";
			return false;
		}

		return true;
	}

#pragma pack(push, 1)
	struct STgaHeader
	{
		uint8_t  idLength;
		uint8_t  colorMapType;
		uint8_t  imageType;
		uint16_t colorMapStart;
		uint16_t colorMapLength;
		uint8_t  colorMapDepth;
		uint16_t xOrigin;
		uint16_t yOrigin;
		uint16_t width;
		uint16_t height;
		uint8_t  pixelDepth;
		uint8_t  imageDescriptor;
	};

	struct SDdsPixelFormat
	{
		uint32_t size;
		uint32_t flags;
		uint32_t fourCC;
		uint32_t rgbBitCount;
		uint32_t rBitMask;
		uint32_t gBitMask;
		uint32_t bBitMask;
		uint32_t aBitMask;
	};

	struct SDdsHeader
	{
		uint32_t        size;
		uint32_t        flags;
		uint32_t        height;
		uint32_t        width;
		uint32_t        pitchOrLinearSize;
		uint32_t        depth;
		uint32_t        mipMapCount;
		uint32_t        reserved1[11];
		SDdsPixelFormat ddspf;
		uint32_t        caps;
		uint32_t        caps2;
		uint32_t        caps3;
		uint32_t        caps4;
		uint32_t        reserved2;
	};
#pragma pack(pop)

	constexpr uint32_t MakeFourCC(char a, char b, char c, char d)
	{
		return (uint32_t)(uint8_t)a
			| ((uint32_t)(uint8_t)b << 8)
			| ((uint32_t)(uint8_t)c << 16)
			| ((uint32_t)(uint8_t)d << 24);
	}
} // namespace

namespace dtxexp
{
	bool ExportPNG(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError)
	{
		return ExportWithWIC(image, face, mip, swap32pOrder, GUID_ContainerFormatPng, utf8OutPath, outError);
	}

	bool ExportBMP(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError)
	{
		return ExportWithWIC(image, face, mip, swap32pOrder, GUID_ContainerFormatBmp, utf8OutPath, outError);
	}

	bool ExportTGA(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError)
	{
		const SDtxMipLevel* pMip = image.GetMip(face, mip);
		if (!pMip)
		{
			outError = "Invalid face or mip level.";
			return false;
		}
		if (pMip->width > 65535u || pMip->height > 65535u)
		{
			outError = "TGA dimensions exceed 65535.";
			return false;
		}

		std::vector<uint8_t> bgra;
		if (!image.DecodeMipToBGRA8(face, mip, swap32pOrder, bgra))
		{
			outError = "Failed to decode DTX mipmap pixels.";
			return false;
		}

		STgaHeader hdr = {};
		hdr.imageType = 2; // uncompressed true-color
		hdr.width = (uint16_t)pMip->width;
		hdr.height = (uint16_t)pMip->height;
		hdr.pixelDepth = 32;
		hdr.imageDescriptor = 0x28; // top-down origin + 8-bit alpha

		std::vector<uint8_t> fileBuf(sizeof(STgaHeader) + bgra.size());
		std::memcpy(fileBuf.data(), &hdr, sizeof(STgaHeader));
		std::memcpy(fileBuf.data() + sizeof(STgaHeader), bgra.data(), bgra.size());

		return WriteAllBytesW(dtxu::Utf8ToWide(utf8OutPath), fileBuf.data(), fileBuf.size(), outError);
	}

	bool ExportDDS(
		const CDtxImage& image,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError)
	{
		if (!image.IsLoaded() || image.GetMipCount() == 0 || image.GetFaceCount() == 0)
		{
			outError = "No texture loaded.";
			return false;
		}

		const SDtxInfo& info = image.GetInfo();
		const uint32_t faces = image.GetFaceCount();
		const uint32_t mips = image.GetMipCount();

		const bool writeCompressed =
			CDtxImage::IsCompressedBpp(info.bpp) &&
			((info.width & 3u) == 0 || info.width < 4u) &&
			((info.height & 3u) == 0 || info.height < 4u);

		const uint32_t magic = 0x20534444u; // "DDS "
		SDdsHeader hdr = {};
		hdr.size = 124;
		// DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT
		hdr.flags = 0x1u | 0x2u | 0x4u | 0x1000u | 0x20000u;
		hdr.width = info.width;
		hdr.height = info.height;
		hdr.depth = 1;
		hdr.mipMapCount = mips;
		hdr.ddspf.size = 32;

		// DDSCAPS_TEXTURE
		hdr.caps = 0x1000u;
		if (mips > 1 || faces == 6)
			hdr.caps |= 0x8u | 0x400000u; // DDSCAPS_COMPLEX | DDSCAPS_MIPMAP
		if (faces == 6)
			hdr.caps2 = 0xFE00u; // DDSCAPS2_CUBEMAP | ALLFACES

		if (writeCompressed)
		{
			hdr.flags |= 0x80000u; // DDSD_LINEARSIZE
			const uint32_t blockBytes = (info.bpp == EDtxBpp::Dxt1) ? 8u : 16u;
			hdr.pitchOrLinearSize = ((std::max)(1u, (info.width + 3u) / 4u) * (std::max)(1u, (info.height + 3u) / 4u)) * blockBytes;
			hdr.ddspf.flags = 0x4u; // DDPF_FOURCC
			if (info.bpp == EDtxBpp::Dxt1)      hdr.ddspf.fourCC = MakeFourCC('D', 'X', 'T', '1');
			else if (info.bpp == EDtxBpp::Dxt3) hdr.ddspf.fourCC = MakeFourCC('D', 'X', 'T', '3');
			else                                hdr.ddspf.fourCC = MakeFourCC('D', 'X', 'T', '5');
		}
		else
		{
			hdr.flags |= 0x8u; // DDSD_PITCH
			hdr.pitchOrLinearSize = info.width * 4u;
			hdr.ddspf.flags = 0x41u; // DDPF_RGB | DDPF_ALPHAPIXELS
			hdr.ddspf.rgbBitCount = 32;
			hdr.ddspf.rBitMask = 0x00FF0000u;
			hdr.ddspf.gBitMask = 0x0000FF00u;
			hdr.ddspf.bBitMask = 0x000000FFu;
			hdr.ddspf.aBitMask = 0xFF000000u;
		}

		std::vector<uint8_t> outBytes;
		outBytes.reserve(4u + sizeof(SDdsHeader) + (size_t)info.rawImageBytes);
		outBytes.insert(outBytes.end(), reinterpret_cast<const uint8_t*>(&magic), reinterpret_cast<const uint8_t*>(&magic) + 4);
		outBytes.insert(outBytes.end(), reinterpret_cast<const uint8_t*>(&hdr), reinterpret_cast<const uint8_t*>(&hdr) + sizeof(SDdsHeader));

		for (uint32_t f = 0; f < faces; ++f)
		{
			for (uint32_t m = 0; m < mips; ++m)
			{
				const SDtxMipLevel* pMip = image.GetMip(f, m);
				if (!pMip)
				{
					outError = "Missing mip level during DDS export.";
					return false;
				}
				if (writeCompressed)
				{
					const uint32_t blockBytes = (info.bpp == EDtxBpp::Dxt1) ? 8u : 16u;
					const size_t expected = (size_t)(std::max)(1u, (pMip->width + 3u) / 4u)
						* (size_t)(std::max)(1u, (pMip->height + 3u) / 4u) * blockBytes;
					if (pMip->rawBytes.size() >= expected)
					{
						outBytes.insert(outBytes.end(), pMip->rawBytes.begin(), pMip->rawBytes.begin() + expected);
					}
					else
					{
						const size_t oldSize = outBytes.size();
						outBytes.resize(oldSize + expected, 0);
						if (!pMip->rawBytes.empty())
							std::memcpy(outBytes.data() + oldSize, pMip->rawBytes.data(), pMip->rawBytes.size());
					}
				}
				else
				{
					std::vector<uint8_t> bgra;
					if (!image.DecodeMipToBGRA8(f, m, swap32pOrder, bgra))
					{
						outError = "Failed decoding mip level during DDS export.";
						return false;
					}
					outBytes.insert(outBytes.end(), bgra.begin(), bgra.end());
				}
			}
		}

		return WriteAllBytesW(dtxu::Utf8ToWide(utf8OutPath), outBytes.data(), outBytes.size(), outError);
	}

	bool ExportAllCubemapFacesPNG(
		const CDtxImage& image,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutDir,
		const std::string& baseStem,
		std::string& outError)
	{
		if (!image.IsLoaded() || image.GetFaceCount() < 6)
		{
			outError = "Loaded texture does not contain 6 cubemap faces.";
			return false;
		}
		static const char* kSuffix[6] = { "_px", "_nx", "_py", "_ny", "_pz", "_nz" };
		for (uint32_t f = 0; f < 6; ++f)
		{
			std::string path = dtxu::NormalizePathSlash(utf8OutDir) + "\\" + baseStem + kSuffix[f] + ".png";
			if (!ExportPNG(image, f, mip, swap32pOrder, path, outError))
				return false;
		}
		return true;
	}
} // namespace dtxexp
