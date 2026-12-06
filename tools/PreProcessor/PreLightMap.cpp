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

	// Build and factorize symmetric tridiagonal normal matrix (B^T W B) for 1D bilinear upsampling.
	struct STridiag1D
	{
		uint32 m_nSrc;
		uint32 m_nDst;
		std::vector<uint32> m_aI0;
		std::vector<uint32> m_aI1;
		std::vector<double> m_aFx;
		std::vector<double> m_aOff;
		std::vector<double> m_aInvDiag;
		std::vector<double> m_aCPrime;
		double m_dSumWeight;

		void Build(uint32 nSrc, uint32 nDst)
		{
			m_nSrc = nSrc;
			m_nDst = nDst;
			m_dSumWeight = 0.0;
			if (nDst <= 1u || nDst >= nSrc)
			{
				for (uint32 x = 0; x < nSrc; ++x)
					m_dSumWeight += (x == 0u || (x + 1u) == nSrc) ? 4.0 : 1.0;
				return;
			}

			m_aI0.resize(nSrc);
			m_aI1.resize(nSrc);
			m_aFx.resize(nSrc);
			std::vector<double> diag(nDst, 0.0);
			m_aOff.assign(nDst - 1u, 0.0);

			for (uint32 x = 0; x < nSrc; ++x)
			{
				const double u = (double)x * (double)(nDst - 1u) / (double)(nSrc - 1u);
				uint32 i0 = (uint32)floor(u);
				if (i0 >= nDst) i0 = nDst - 1u;
				const uint32 i1 = (i0 + 1u < nDst) ? (i0 + 1u) : i0;
				const double fx = u - (double)i0;
				const double wRow = (x == 0u || (x + 1u) == nSrc) ? 4.0 : 1.0;

				m_aI0[x] = i0;
				m_aI1[x] = i1;
				m_aFx[x] = fx;

				if (i0 == i1)
				{
					diag[i0] += wRow;
				}
				else
				{
					const double w0 = 1.0 - fx;
					const double w1 = fx;
					diag[i0] += wRow * w0 * w0;
					diag[i1] += wRow * w1 * w1;
					m_aOff[i0] += wRow * w0 * w1;
				}
			}

			m_aInvDiag.resize(nDst);
			m_aCPrime.resize(nDst - 1u);
			const double d0 = (diag[0] > 1e-12) ? diag[0] : 1e-12;
			m_aInvDiag[0] = 1.0 / d0;
			for (uint32 k = 0; k + 1u < nDst; ++k)
			{
				m_aCPrime[k] = m_aOff[k] * m_aInvDiag[k];
				const double nextD = diag[k + 1u] - m_aOff[k] * m_aCPrime[k];
				m_aInvDiag[k + 1u] = (nextD > 1e-12) ? (1.0 / nextD) : 0.0;
			}
		}

		// Accumulate rhs[0..nDst-1] and solve tridiagonal system in-place across 3 interleaved channels.
		void SolveRGBVector(const double *rhsR, const double *rhsG, const double *rhsB,
			double *outR, double *outG, double *outB) const
		{
			outR[0] = rhsR[0] * m_aInvDiag[0];
			outG[0] = rhsG[0] * m_aInvDiag[0];
			outB[0] = rhsB[0] * m_aInvDiag[0];
			for (uint32 k = 1; k < m_nDst; ++k)
			{
				const double o = m_aOff[k - 1u];
				const double inv = m_aInvDiag[k];
				outR[k] = (rhsR[k] - o * outR[k - 1u]) * inv;
				outG[k] = (rhsG[k] - o * outG[k - 1u]) * inv;
				outB[k] = (rhsB[k] - o * outB[k - 1u]) * inv;
			}
			for (uint32 k = m_nDst - 1u; k > 0u; --k)
			{
				const double c = m_aCPrime[k - 1u];
				outR[k - 1u] -= c * outR[k];
				outG[k - 1u] -= c * outG[k];
				outB[k - 1u] -= c * outB[k];
			}
		}
	};

	void DownsampleBilinearLSRGB(const LM_DATA *pSrc, uint32 srcW, uint32 srcH, uint32 dstW, uint32 dstH,
		std::vector<double> &aTempBuf, std::vector<LM_DATA> &aDst)
	{
		STridiag1D triX, triY;
		triX.Build(srcW, dstW);
		triY.Build(srcH, dstH);

		aTempBuf.resize((size_t)dstW * (size_t)srcH * 3u);
		std::vector<double> rhsR(LTMAX(dstW, dstH)), rhsG(LTMAX(dstW, dstH)), rhsB(LTMAX(dstW, dstH));
		std::vector<double> solR(LTMAX(dstW, dstH)), solG(LTMAX(dstW, dstH)), solB(LTMAX(dstW, dstH));

		for (uint32 y = 0; y < srcH; ++y)
		{
			const LM_DATA *pRow = pSrc + (size_t)y * (size_t)srcW * 3u;
			double *pTmpRow = &aTempBuf[(size_t)y * (size_t)dstW * 3u];
			if (dstW == srcW)
			{
				for (uint32 x = 0; x < srcW; ++x)
				{
					pTmpRow[x * 3u + 0u] = (double)pRow[x * 3u + 0u];
					pTmpRow[x * 3u + 1u] = (double)pRow[x * 3u + 1u];
					pTmpRow[x * 3u + 2u] = (double)pRow[x * 3u + 2u];
				}
			}
			else if (dstW == 1u)
			{
				double r = 0.0, g = 0.0, b = 0.0;
				for (uint32 x = 0; x < srcW; ++x)
				{
					const double wRow = (x == 0u || (x + 1u) == srcW) ? 4.0 : 1.0;
					r += (double)pRow[x * 3u + 0u] * wRow;
					g += (double)pRow[x * 3u + 1u] * wRow;
					b += (double)pRow[x * 3u + 2u] * wRow;
				}
				const double invW = 1.0 / triX.m_dSumWeight;
				pTmpRow[0] = r * invW;
				pTmpRow[1] = g * invW;
				pTmpRow[2] = b * invW;
			}
			else
			{
				std::fill(rhsR.begin(), rhsR.begin() + dstW, 0.0);
				std::fill(rhsG.begin(), rhsG.begin() + dstW, 0.0);
				std::fill(rhsB.begin(), rhsB.begin() + dstW, 0.0);
				for (uint32 x = 0; x < srcW; ++x)
				{
					const double wRow = (x == 0u || (x + 1u) == srcW) ? 4.0 : 1.0;
					const uint32 i0 = triX.m_aI0[x];
					const uint32 i1 = triX.m_aI1[x];
					const double sr = (double)pRow[x * 3u + 0u];
					const double sg = (double)pRow[x * 3u + 1u];
					const double sb = (double)pRow[x * 3u + 2u];
					if (i0 == i1)
					{
						rhsR[i0] += wRow * sr;
						rhsG[i0] += wRow * sg;
						rhsB[i0] += wRow * sb;
					}
					else
					{
						const double w1 = wRow * triX.m_aFx[x];
						const double w0 = wRow - w1;
						rhsR[i0] += w0 * sr; rhsR[i1] += w1 * sr;
						rhsG[i0] += w0 * sg; rhsG[i1] += w1 * sg;
						rhsB[i0] += w0 * sb; rhsB[i1] += w1 * sb;
					}
				}
				triX.SolveRGBVector(rhsR.data(), rhsG.data(), rhsB.data(), solR.data(), solG.data(), solB.data());
				for (uint32 k = 0; k < dstW; ++k)
				{
					pTmpRow[k * 3u + 0u] = solR[k];
					pTmpRow[k * 3u + 1u] = solG[k];
					pTmpRow[k * 3u + 2u] = solB[k];
				}
			}
		}

		aDst.resize((size_t)dstW * (size_t)dstH * 3u);
		auto ClampRoundU8 = [](double v) -> LM_DATA
		{
			if (v <= 0.0) return 0;
			if (v >= 255.0) return 255;
			const int32 iv = (int32)(v + 0.5);
			return (LM_DATA)((iv < 0) ? 0 : ((iv > 255) ? 255 : iv));
		};

		for (uint32 kx = 0; kx < dstW; ++kx)
		{
			if (dstH == srcH)
			{
				for (uint32 y = 0; y < srcH; ++y)
				{
					const double *pInPx = &aTempBuf[((size_t)y * (size_t)dstW + (size_t)kx) * 3u];
					LM_DATA *pOutPx = &aDst[((size_t)y * (size_t)dstW + (size_t)kx) * 3u];
					pOutPx[0] = ClampRoundU8(pInPx[0]);
					pOutPx[1] = ClampRoundU8(pInPx[1]);
					pOutPx[2] = ClampRoundU8(pInPx[2]);
				}
			}
			else if (dstH == 1u)
			{
				double r = 0.0, g = 0.0, b = 0.0;
				for (uint32 y = 0; y < srcH; ++y)
				{
					const double wRow = (y == 0u || (y + 1u) == srcH) ? 4.0 : 1.0;
					const double *pInPx = &aTempBuf[((size_t)y * (size_t)dstW + (size_t)kx) * 3u];
					r += pInPx[0] * wRow;
					g += pInPx[1] * wRow;
					b += pInPx[2] * wRow;
				}
				const double invW = 1.0 / triY.m_dSumWeight;
				LM_DATA *pOutPx = &aDst[(size_t)kx * 3u];
				pOutPx[0] = ClampRoundU8(r * invW);
				pOutPx[1] = ClampRoundU8(g * invW);
				pOutPx[2] = ClampRoundU8(b * invW);
			}
			else
			{
				std::fill(rhsR.begin(), rhsR.begin() + dstH, 0.0);
				std::fill(rhsG.begin(), rhsG.begin() + dstH, 0.0);
				std::fill(rhsB.begin(), rhsB.begin() + dstH, 0.0);
				for (uint32 y = 0; y < srcH; ++y)
				{
					const double wRow = (y == 0u || (y + 1u) == srcH) ? 4.0 : 1.0;
					const uint32 i0 = triY.m_aI0[y];
					const uint32 i1 = triY.m_aI1[y];
					const double *pInPx = &aTempBuf[((size_t)y * (size_t)dstW + (size_t)kx) * 3u];
					if (i0 == i1)
					{
						rhsR[i0] += wRow * pInPx[0];
						rhsG[i0] += wRow * pInPx[1];
						rhsB[i0] += wRow * pInPx[2];
					}
					else
					{
						const double w1 = wRow * triY.m_aFx[y];
						const double w0 = wRow - w1;
						rhsR[i0] += w0 * pInPx[0]; rhsR[i1] += w1 * pInPx[0];
						rhsG[i0] += w0 * pInPx[1]; rhsG[i1] += w1 * pInPx[1];
						rhsB[i0] += w0 * pInPx[2]; rhsB[i1] += w1 * pInPx[2];
					}
				}
				triY.SolveRGBVector(rhsR.data(), rhsG.data(), rhsB.data(), solR.data(), solG.data(), solB.data());
				for (uint32 ky = 0; ky < dstH; ++ky)
				{
					LM_DATA *pOutPx = &aDst[((size_t)ky * (size_t)dstW + (size_t)kx) * 3u];
					pOutPx[0] = ClampRoundU8(solR[ky]);
					pOutPx[1] = ClampRoundU8(solG[ky]);
					pOutPx[2] = ClampRoundU8(solB[ky]);
				}
			}
		}
	}

	bool TryDownsampleCandidate(const LM_DATA *pSrcRGB, uint32 srcW, uint32 srcH,
		uint32 candW, uint32 candH, std::vector<double> &aTempBuf, std::vector<LM_DATA> &aCandRGB)
	{
		DownsampleBilinearLSRGB(pSrcRGB, srcW, srcH, candW, candH, aTempBuf, aCandRGB);
		if (VerifyBilinearUpsampleRGB(pSrcRGB, srcW, srcH, &aCandRGB[0], candW, candH))
			return true;

		DownsampleLightMapRGB(pSrcRGB, srcW, srcH, candW, candH, aTempBuf, aCandRGB);
		return VerifyBilinearUpsampleRGB(pSrcRGB, srcW, srcH, &aCandRGB[0], candW, candH);
	}

	void BuildRefinedAxisList(uint32 nOrig, uint32 nMinValid, std::vector<uint32> &aOut)
	{
		aOut.clear();
		aOut.push_back(nOrig);
		if (nMinValid >= nOrig)
			return;

		std::vector<uint32> aHalves;
		BuildDownsampleCandidates(nOrig, aHalves);
		for (size_t i = 0; i < aHalves.size(); ++i)
		{
			if (aHalves[i] >= nMinValid && aHalves[i] <= nOrig)
				aOut.push_back(aHalves[i]);
		}

		// Add intermediate steps between nMinValid and the next larger candidate so
		// gradual 2D shrinkage finds tighter pairs without jumping straight back to 2x.
		const uint32 span = nOrig - nMinValid;
		if (span > 2u)
		{
			aOut.push_back(nMinValid + (span + 3u) / 4u);
			aOut.push_back(nMinValid + (span + 1u) / 2u);
			aOut.push_back(nMinValid + (span * 3u + 2u) / 4u);
		}
		aOut.push_back(nMinValid);

		std::sort(aOut.begin(), aOut.end(), [](uint32 a, uint32 b) { return a > b; });
		aOut.erase(std::unique(aOut.begin(), aOut.end()), aOut.end());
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


bool CPreLightMap::EncodeRLE(uint32 width, uint32 height, const LM_DATA *pData, uint32 maxChannelDelta,
	std::vector<uint8> &scratchBuf, uint32 &outLen)
{
	if(!pData || width == 0 || height == 0 || width > LIGHTMAP_MAX_PIXELS_I || height > LIGHTMAP_MAX_PIXELS_I)
		return false;

	if(scratchBuf.size() < LIGHTMAP_MAX_DATA_SIZE)
		scratchBuf.resize(LIGHTMAP_MAX_DATA_SIZE);

	LTBOOL bResult = (maxChannelDelta == 0u)
		? CompressLMData(pData, width, height, &scratchBuf[0], outLen)
		: CompressLMDataTolerant(pData, width, height, &scratchBuf[0], outLen, maxChannelDelta);
	return bResult != FALSE;
}


bool CPreLightMap::SetCompressedData(uint32 width, uint32 height, const uint8 *pCompressed, uint32 dataLen)
{
	Term();

	if(!pCompressed || width == 0 || height == 0 || width > LIGHTMAP_MAX_PIXELS_I || height > LIGHTMAP_MAX_PIXELS_I || dataLen == 0)
		return false;

	if(!m_Data.SetSize(dataLen))
		return false;

	memcpy(m_Data.GetArray(), pCompressed, dataLen);
	m_Width = width;
	m_Height = height;

	return true;
}


bool CPreLightMap::CompressTolerant(uint32 width, uint32 height, LM_DATA *pData, uint32 maxChannelDelta)
{
	Term();

	std::vector<BYTE> compressedData;
	uint32 dataLen = 0;
	if(!EncodeRLE(width, height, pData, maxChannelDelta, compressedData, dataLen))
		return false;

	return SetCompressedData(width, height, &compressedData[0], dataLen);
}


bool CPreLightMap::ComputeAdaptiveDownsample(const LM_DATA *pSrcRGB, uint32 srcW, uint32 srcH,
	uint32 &outW, uint32 &outH, std::vector<LM_DATA> &outRGB)
{
	if (!pSrcRGB || srcW == 0u || srcH == 0u || srcW > LIGHTMAP_MAX_PIXELS_I || srcH > LIGHTMAP_MAX_PIXELS_I)
		return false;

	const uint64 origArea = (uint64)srcW * (uint64)srcH;
	if (origArea <= 1ull)
		return false;

	std::vector<uint32> aHalvesX, aHalvesY;
	BuildDownsampleCandidates(srcW, aHalvesX);
	BuildDownsampleCandidates(srcH, aHalvesY);

	std::vector<double> aTempBuf;
	std::vector<LM_DATA> aCandRGB;

	auto FindMinValidAxis = [&](bool bXAxis, const std::vector<uint32> &aHalves) -> uint32
	{
		uint32 passVal = aHalves[0];
		uint32 failVal = 0u;
		bool bAnyFail = false;

		for (size_t i = 1; i < aHalves.size(); ++i)
		{
			const uint32 cand = aHalves[i];
			const bool bOK = bXAxis
				? TryDownsampleCandidate(pSrcRGB, srcW, srcH, cand, srcH, aTempBuf, aCandRGB)
				: TryDownsampleCandidate(pSrcRGB, srcW, srcH, srcW, cand, aTempBuf, aCandRGB);
			if (!bOK)
			{
				failVal = cand;
				bAnyFail = true;
				break;
			}
			passVal = cand;
		}

		// Binary search between failVal and passVal to catch intermediate non-halving widths/heights.
		if (bAnyFail && passVal > failVal + 1u)
		{
			uint32 lo = failVal + 1u;
			uint32 hi = passVal - 1u;
			while (lo <= hi)
			{
				const uint32 mid = lo + (hi - lo) / 2u;
				const bool bOK = bXAxis
					? TryDownsampleCandidate(pSrcRGB, srcW, srcH, mid, srcH, aTempBuf, aCandRGB)
					: TryDownsampleCandidate(pSrcRGB, srcW, srcH, srcW, mid, aTempBuf, aCandRGB);
				if (bOK)
				{
					passVal = mid;
					if (mid == 0u) break;
					hi = mid - 1u;
				}
				else
				{
					lo = mid + 1u;
				}
			}
		}

		return passVal;
	};

	const uint32 minValidW = FindMinValidAxis(true, aHalvesX);
	const uint32 minValidH = FindMinValidAxis(false, aHalvesY);

	if (minValidW == srcW && minValidH == srcH)
		return false;

	std::vector<uint32> aCandsX, aCandsY;
	BuildRefinedAxisList(srcW, minValidW, aCandsX);
	BuildRefinedAxisList(srcH, minValidH, aCandsY);

	struct SPairCand
	{
		uint32 m_nW;
		uint32 m_nH;
		uint64 m_nArea;
		uint32 m_nMaxDim;
	};
	std::vector<SPairCand> aPairs;
	aPairs.reserve(aCandsX.size() * aCandsY.size());
	for (size_t ix = 0; ix < aCandsX.size(); ++ix)
	{
		for (size_t iy = 0; iy < aCandsY.size(); ++iy)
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
		if (TryDownsampleCandidate(pSrcRGB, srcW, srcH, candW, candH, aTempBuf, aCandRGB))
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

