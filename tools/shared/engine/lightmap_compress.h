
// This module defines the lightmap compression and decompression routines.
// The compression is a simple lossless RLE scheme.

// These routines are used by the preprocessor, dedit, and the engine while
// dealing with lightmap data.

#ifndef __LIGHTMAP_COMPRESS_H__
#define __LIGHTMAP_COMPRESS_H__



	//compresses the 24 bit lightmap data found in pData into the output buffer pOut. 
	//Returns the sucess code
	//
	//the compression algorithm is of the form of TGA files, where a tag byte
	//indicates if it is a run or not with the high bit, and then uses the remaining
	//seven bits to encode the length. If it is not a run, raw data follows for the
	//specified span.
	//
	// pOut MUST be (LIGHTMAP_MAX_DATA_SIZE) in length.
	// outLen is filled in with how much data is actually needed in pOut.
	// outLen is guaranteed to be less than LIGHTMAP_MAX_DATASIZE (and usually less than
	// or equal to width * height * 3).
	LTBOOL CompressLMData(const uint8 *pData, 
		uint32 width, uint32 height, 
		uint8 *pOut, uint32 &outLen);

	// Bounded near-lossless RLE variant (every RGB channel remains within +/-maxChannelDelta).
	LTBOOL CompressLMDataTolerant(const uint8 *pData,
		uint32 width, uint32 height,
		uint8 *pOut, uint32 &outLen,
		uint32 maxChannelDelta);

	// Shared anchor-bounded RLE run tracker for 24-bit RGB streams (Lightmaps & LightGrid).
	struct SBoundedRGBRun
	{
		uint32 minR, maxR;
		uint32 minG, maxG;
		uint32 minB, maxB;
		bool   bFirstBlack;

		inline void Init(const uint8 *pRGB)
		{
			minR = maxR = pRGB[0];
			minG = maxG = pRGB[1];
			minB = maxB = pRGB[2];
			bFirstBlack = (minR == 0u && minG == 0u && minB == 0u);
		}

		inline bool TryExtend(const uint8 *pRGB, uint32 maxChannelDelta)
		{
			if (maxChannelDelta == 0u)
			{
				return (pRGB[0] == minR) && (pRGB[1] == minG) && (pRGB[2] == minB);
			}

			const uint32 r = pRGB[0];
			const uint32 g = pRGB[1];
			const uint32 b = pRGB[2];
			const bool bCurBlack = (r == 0u && g == 0u && b == 0u);
			if (bFirstBlack != bCurBlack)
				return false;

			const uint32 nextMinR = (r < minR) ? r : minR;
			const uint32 nextMaxR = (r > maxR) ? r : maxR;
			const uint32 nextMinG = (g < minG) ? g : minG;
			const uint32 nextMaxG = (g > maxG) ? g : maxG;
			const uint32 nextMinB = (b < minB) ? b : minB;
			const uint32 nextMaxB = (b > maxB) ? b : maxB;

			const uint32 tolR = (nextMinR < 24u) ? 1u : maxChannelDelta;
			const uint32 tolG = (nextMinG < 24u) ? 1u : maxChannelDelta;
			const uint32 tolB = (nextMinB < 24u) ? 1u : maxChannelDelta;

			if ((nextMaxR - nextMinR) > (tolR * 2u) ||
				(nextMaxG - nextMinG) > (tolG * 2u) ||
				(nextMaxB - nextMinB) > (tolB * 2u))
			{
				return false;
			}

			minR = nextMinR; maxR = nextMaxR;
			minG = nextMinG; maxG = nextMaxG;
			minB = nextMinB; maxB = nextMaxB;
			return true;
		}

		inline void GetMidpoint(uint8 outRGB[3]) const
		{
			outRGB[0] = (uint8)((minR + maxR + 1u) >> 1);
			outRGB[1] = (uint8)((minG + maxG + 1u) >> 1);
			outRGB[2] = (uint8)((minB + maxB + 1u) >> 1);
		}
	};

	// Decompresses the data in pCompressed, storing it in pOut.
	// pOut MUST be (LIGHTMAP_MAX_TOTAL_PIXELS * 3) in length.
	// returns the success code.
	LTBOOL DecompressLMData(const uint8 *pCompressed, uint32 dataLen, uint8 *pOut);

#endif



