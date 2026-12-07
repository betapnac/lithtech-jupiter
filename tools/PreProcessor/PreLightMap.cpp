//------------------------------------------------------------------
//
//	FILE	  : PreLightMap.cpp
//
//	PURPOSE	  : Implements the CPreLightMap class.
//
//	CREATED	  : September 30 1996
//
//	COPYRIGHT : Microsoft 1996 All Rights Reserved
//
//------------------------------------------------------------------

// Includes....

#include "bdefs.h"
#include "prelightmap.h"
#include "lightmap_compress.h"
#include "lightmapdefs.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
	struct SResampleWeights
	{
		uint32 m_nStart;
		uint32 m_nEnd;
		std::vector<double> m_aWeights;
	};

	void BuildDownsampleCandidates(uint32 nOrig, std::vector<uint32> &aOut)
	{
		aOut.clear();
		aOut.push_back(nOrig);
		uint32 nCur = nOrig;
		while (nCur > 2u)
		{
			uint32 nNext = (nCur + 1u) / 2u;
			if (nNext < nCur)
			{
				aOut.push_back(nNext);
				nCur = nNext;
			}
			else
			{
				break;
			}
		}
		if (nOrig > 1u && aOut.back() != 1u)
			aOut.push_back(1u);
	}

	void BuildAxisResampleTable(uint32 nSrc, uint32 nDst, std::vector<SResampleWeights> &aTable)
	{
		aTable.resize(nDst);
		if (nDst == 1u)
		{
			aTable[0].m_nStart = 0u;
			aTable[0].m_nEnd = nSrc;
			const double w = 1.0 / (double)nSrc;
			aTable[0].m_aWeights.assign(nSrc, w);
			return;
		}
		if (nDst == nSrc)
		{
			for (uint32 k = 0; k < nDst; ++k)
			{
				aTable[k].m_nStart = k;
				aTable[k].m_nEnd = k + 1u;
				aTable[k].m_aWeights.assign(1u, 1.0);
			}
			return;
		}

		const double dStride = (double)(nSrc - 1u) / (double)(nDst - 1u);
		const double dBaseRadius = (dStride * 0.5 > 0.55) ? (dStride * 0.5) : 0.55;
		const double dEdgeRadius = (dStride * 0.35 < 0.75) ? (dStride * 0.35) : 0.75;

		for (uint32 k = 0; k < nDst; ++k)
		{
			const double dCenter = (double)k * dStride;
			const bool bEnd = (k == 0u || (k + 1u) == nDst);
			const double dRadius = bEnd ? ((dEdgeRadius > 0.55) ? dEdgeRadius : 0.55) : dBaseRadius;

			int32 nStart = (int32)floor(dCenter - dRadius);
			int32 nEnd = (int32)ceil(dCenter + dRadius) + 1;
			if (nStart < 0) nStart = 0;
			if (nEnd > (int32)nSrc) nEnd = (int32)nSrc;

			SResampleWeights &entry = aTable[k];
			entry.m_nStart = (uint32)nStart;
			entry.m_nEnd = (uint32)nEnd;
			entry.m_aWeights.clear();
			entry.m_aWeights.reserve((size_t)(nEnd - nStart));

			double dSum = 0.0;
			for (int32 i = nStart; i < nEnd; ++i)
			{
				const double dDist = fabs((double)i - dCenter);
				const double w = (dDist < dRadius) ? (1.0 - dDist / dRadius) : 0.0;
				entry.m_aWeights.push_back(w);
				dSum += w;
			}
			if (dSum > 1e-12)
			{
				const double dInvSum = 1.0 / dSum;
				for (size_t i = 0; i < entry.m_aWeights.size(); ++i)
					entry.m_aWeights[i] *= dInvSum;
			}
			else
			{
				uint32 nNearest = (uint32)floor(dCenter + 0.5);
				if (nNearest >= nSrc) nNearest = nSrc - 1u;
				entry.m_nStart = nNearest;
				entry.m_nEnd = nNearest + 1u;
				entry.m_aWeights.assign(1u, 1.0);
			}
		}
	}

	void DownsampleLightMapRGB(const LM_DATA *pSrc, uint32 srcW, uint32 srcH, uint32 dstW, uint32 dstH,
		std::vector<double> &aTempBuf, std::vector<LM_DATA> &aDst)
	{
		std::vector<SResampleWeights> aWeightsX, aWeightsY;
		BuildAxisResampleTable(srcW, dstW, aWeightsX);
		BuildAxisResampleTable(srcH, dstH, aWeightsY);

		aTempBuf.resize((size_t)dstW * (size_t)srcH * 3u);
		for (uint32 y = 0; y < srcH; ++y)
		{
			const LM_DATA *pSrcRow = pSrc + (size_t)y * (size_t)srcW * 3u;
			double *pTmpRow = &aTempBuf[(size_t)y * (size_t)dstW * 3u];
			for (uint32 kx = 0; kx < dstW; ++kx)
			{
				const SResampleWeights &wx = aWeightsX[kx];
				double r = 0.0, g = 0.0, b = 0.0;
				for (uint32 sx = wx.m_nStart, idx = 0; sx < wx.m_nEnd; ++sx, ++idx)
				{
					const double w = wx.m_aWeights[idx];
					const LM_DATA *pPx = pSrcRow + (size_t)sx * 3u;
					r += (double)pPx[0] * w;
					g += (double)pPx[1] * w;
					b += (double)pPx[2] * w;
				}
				pTmpRow[kx * 3u + 0u] = r;
				pTmpRow[kx * 3u + 1u] = g;
				pTmpRow[kx * 3u + 2u] = b;
			}
		}

		aDst.resize((size_t)dstW * (size_t)dstH * 3u);
		for (uint32 ky = 0; ky < dstH; ++ky)
		{
			const SResampleWeights &wy = aWeightsY[ky];
			LM_DATA *pDstRow = &aDst[(size_t)ky * (size_t)dstW * 3u];
			for (uint32 kx = 0; kx < dstW; ++kx)
			{
				double r = 0.0, g = 0.0, b = 0.0;
				for (uint32 sy = wy.m_nStart, idx = 0; sy < wy.m_nEnd; ++sy, ++idx)
				{
					const double w = wy.m_aWeights[idx];
					const double *pTmpPx = &aTempBuf[((size_t)sy * (size_t)dstW + (size_t)kx) * 3u];
					r += pTmpPx[0] * w;
					g += pTmpPx[1] * w;
					b += pTmpPx[2] * w;
				}
				const int32 ir = (int32)(r + 0.5);
				const int32 ig = (int32)(g + 0.5);
				const int32 ib = (int32)(b + 0.5);
				pDstRow[kx * 3u + 0u] = (LM_DATA)((ir < 0) ? 0 : ((ir > 255) ? 255 : ir));
				pDstRow[kx * 3u + 1u] = (LM_DATA)((ig < 0) ? 0 : ((ig > 255) ? 255 : ig));
				pDstRow[kx * 3u + 2u] = (LM_DATA)((ib < 0) ? 0 : ((ib > 255) ? 255 : ib));
			}
		}
	}

	bool VerifyBilinearUpsampleRGB(const LM_DATA *pOrig, uint32 origW, uint32 origH,
		const LM_DATA *pCand, uint32 candW, uint32 candH)
	{
		std::vector<uint32> x0(origW), x1(origW);
		std::vector<float> fx(origW);
		for (uint32 x = 0; x < origW; ++x)
		{
			if (candW == 1u)
			{
				x0[x] = 0u;
				x1[x] = 0u;
				fx[x] = 0.0f;
			}
			else
			{
				const double u = (double)x * (double)(candW - 1u) / (double)(origW - 1u);
				uint32 i0 = (uint32)floor(u);
				if (i0 >= candW) i0 = candW - 1u;
				const uint32 i1 = (i0 + 1u < candW) ? (i0 + 1u) : i0;
				x0[x] = i0 * 3u;
				x1[x] = i1 * 3u;
				fx[x] = (float)(u - (double)i0);
			}
		}

		for (uint32 y = 0; y < origH; ++y)
		{
			uint32 y0 = 0u, y1 = 0u;
			float fy = 0.0f;
			if (candH > 1u)
			{
				const double v = (double)y * (double)(candH - 1u) / (double)(origH - 1u);
				y0 = (uint32)floor(v);
				if (y0 >= candH) y0 = candH - 1u;
				y1 = (y0 + 1u < candH) ? (y0 + 1u) : y0;
				fy = (float)(v - (double)y0);
			}

			const LM_DATA *pRow0 = pCand + (size_t)y0 * (size_t)candW * 3u;
			const LM_DATA *pRow1 = pCand + (size_t)y1 * (size_t)candW * 3u;
			const LM_DATA *pOrigRow = pOrig + (size_t)y * (size_t)origW * 3u;
			const bool bRowBorder = (y == 0u || (y + 1u) == origH);

			for (uint32 x = 0; x < origW; ++x)
			{
				const uint32 i0 = x0[x];
				const uint32 i1 = x1[x];
				const float fX = fx[x];
				const LM_DATA *pO = pOrigRow + (size_t)x * 3u;
				const uint8 oR = pO[0], oG = pO[1], oB = pO[2];
				const uint8 maxOrig = (oR > oG) ? ((oR > oB) ? oR : oB) : ((oG > oB) ? oG : oB);
				const bool bBorder = bRowBorder || (x == 0u || (x + 1u) == origW);
				const int32 tol = (maxOrig == 0) ? 0 : ((maxOrig < 24 || bBorder) ? 1 : 2);

				for (uint32 c = 0; c < 3u; ++c)
				{
					const float top = (float)pRow0[i0 + c] + ((float)pRow0[i1 + c] - (float)pRow0[i0 + c]) * fX;
					const float bot = (float)pRow1[i0 + c] + ((float)pRow1[i1 + c] - (float)pRow1[i0 + c]) * fX;
					const int32 rec = (int32)(top + (bot - top) * fy + 0.5f);
					const int32 diff = rec - (int32)pO[c];
					if (diff > tol || diff < -tol)
						return false;
				}
			}
		}

		return true;
	}
}



CPreLightMap::CPreLightMap()
{
	m_Width = m_Height = 0;
}


void CPreLightMap::Term()
{
	m_Width = m_Height = 0;
	m_Data.Term();
}


bool CPreLightMap::AllBlack()
{
	if(m_Width == 0 || m_Height == 0 || m_Width > LIGHTMAP_MAX_PIXELS_I || m_Height > LIGHTMAP_MAX_PIXELS_I || m_Data.GetSize() == 0)
		return true;

	std::vector<LM_DATA> tempData(LIGHTMAP_MAX_TOTAL_PIXELS * 3);
	if(!Decompress(&tempData[0]))
		return false;

	LM_DATA *pBytes = &tempData[0];
	LM_DATA *pEnd	= pBytes + m_Width * m_Height * 3;

	for(;pBytes != pEnd; pBytes++)
	{
		if(*pBytes != 0)
			return false;
	}

	return true;
}


bool CPreLightMap::Compress(uint32 width, uint32 height, LM_DATA *pData)
{
	return CompressTolerant(width, height, pData, 0u);
}


bool CPreLightMap::CompressTolerant(uint32 width, uint32 height, LM_DATA *pData, uint32 maxChannelDelta)
{
	Term();

	if(!pData || width == 0 || height == 0 || width > LIGHTMAP_MAX_PIXELS_I || height > LIGHTMAP_MAX_PIXELS_I)
		return false;

	std::vector<BYTE> compressedData(LIGHTMAP_MAX_DATA_SIZE);
	uint32 dataLen;

	LTBOOL bResult = (maxChannelDelta == 0u)
		? CompressLMData(pData, width, height, &compressedData[0], dataLen)
		: CompressLMDataTolerant(pData, width, height, &compressedData[0], dataLen, maxChannelDelta);
	if(!bResult)
		return false;

	if(!m_Data.SetSize(dataLen))
		return false;

	memcpy(m_Data.GetArray(), &compressedData[0], dataLen);
	m_Width = width;
	m_Height = height;

	return true;
}


bool CPreLightMap::ComputeAdaptiveDownsample(const LM_DATA *pSrcRGB, uint32 srcW, uint32 srcH,
	uint32 &outW, uint32 &outH, std::vector<LM_DATA> &outRGB)
{
	if (!pSrcRGB || srcW == 0u || srcH == 0u || srcW > LIGHTMAP_MAX_PIXELS_I || srcH > LIGHTMAP_MAX_PIXELS_I)
		return false;

	const uint64 origArea = (uint64)srcW * (uint64)srcH;
	if (origArea <= 1ull)
		return false;

	std::vector<uint32> aCandsX, aCandsY;
	BuildDownsampleCandidates(srcW, aCandsX);
	BuildDownsampleCandidates(srcH, aCandsY);

	std::vector<double> aTempBuf;
	std::vector<LM_DATA> aCandRGB;

	// Find coarsest valid X resolution independently (holding Y at srcH).
	size_t minIdxX = 0;
	for (size_t ix = 1; ix < aCandsX.size(); ++ix)
	{
		DownsampleLightMapRGB(pSrcRGB, srcW, srcH, aCandsX[ix], srcH, aTempBuf, aCandRGB);
		if (!VerifyBilinearUpsampleRGB(pSrcRGB, srcW, srcH, &aCandRGB[0], aCandsX[ix], srcH))
			break;
		minIdxX = ix;
	}

	// Find coarsest valid Y resolution independently (holding X at srcW).
	size_t minIdxY = 0;
	for (size_t iy = 1; iy < aCandsY.size(); ++iy)
	{
		DownsampleLightMapRGB(pSrcRGB, srcW, srcH, srcW, aCandsY[iy], aTempBuf, aCandRGB);
		if (!VerifyBilinearUpsampleRGB(pSrcRGB, srcW, srcH, &aCandRGB[0], srcW, aCandsY[iy]))
			break;
		minIdxY = iy;
	}

	if (minIdxX == 0 && minIdxY == 0)
		return false;

	struct SPairCand
	{
		uint32 m_nW;
		uint32 m_nH;
		uint64 m_nArea;
		uint32 m_nMaxDim;
	};
	std::vector<SPairCand> aPairs;
	aPairs.reserve((minIdxX + 1u) * (minIdxY + 1u));
	for (size_t ix = 0; ix <= minIdxX; ++ix)
	{
		for (size_t iy = 0; iy <= minIdxY; ++iy)
		{
			if (ix == 0 && iy == 0)
				continue;
			SPairCand s;
			s.m_nW = aCandsX[ix];
			s.m_nH = aCandsY[iy];
			s.m_nArea = (uint64)s.m_nW * (uint64)s.m_nH;
			if (s.m_nArea >= origArea)
				continue;
			s.m_nMaxDim = (s.m_nW > s.m_nH) ? s.m_nW : s.m_nH;
			aPairs.push_back(s);
		}
	}

	std::sort(aPairs.begin(), aPairs.end(), [](const SPairCand &a, const SPairCand &b) {
		if (a.m_nArea != b.m_nArea)
			return a.m_nArea < b.m_nArea;
		return a.m_nMaxDim < b.m_nMaxDim;
	});

	for (size_t i = 0; i < aPairs.size(); ++i)
	{
		const uint32 candW = aPairs[i].m_nW;
		const uint32 candH = aPairs[i].m_nH;
		DownsampleLightMapRGB(pSrcRGB, srcW, srcH, candW, candH, aTempBuf, aCandRGB);
		if (VerifyBilinearUpsampleRGB(pSrcRGB, srcW, srcH, &aCandRGB[0], candW, candH))
		{
			outW = candW;
			outH = candH;
			outRGB.swap(aCandRGB);
			return true;
		}
	}

	return false;
}


bool CPreLightMap::Decompress(LM_DATA *pData) const
{
	return (DecompressLMData(m_Data.GetArray(), m_Data.GetSize(), pData)) ? true : false;
}

void CFullLightMap::ColorFill( PVector color )
{
	PVector *pCur, *pEnd;
	uint32 y;

	pCur = m_Map.GetArray();
	for(y=0; y < m_Height; y++)
	{
		pEnd = pCur + m_Width;
		while(pCur < pEnd)
		{
			*pCur = color;
			pCur++;
		}
	}
}

