#ifndef __DTXVIEW_DTXEXPORTER_H__
#define __DTXVIEW_DTXEXPORTER_H__

#include "DtxImage.h"
#include <string>

namespace dtxexp
{
	bool ExportPNG(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError);

	bool ExportBMP(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError);

	bool ExportTGA(
		const CDtxImage& image,
		uint32_t face,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError);

	bool ExportDDS(
		const CDtxImage& image,
		bool swap32pOrder,
		const std::string& utf8OutPath,
		std::string& outError);

	bool ExportAllCubemapFacesPNG(
		const CDtxImage& image,
		uint32_t mip,
		bool swap32pOrder,
		const std::string& utf8OutDir,
		const std::string& baseStem,
		std::string& outError);
} // namespace dtxexp

#endif // __DTXVIEW_DTXEXPORTER_H__
