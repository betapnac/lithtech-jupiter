
#include "bdefs.h"
#include "light_table.h"
#include "parse_world_info.h"



// ----------------------------------------------------------------------------- //
// LightTable.
// ----------------------------------------------------------------------------- //

LightTable::LightTable()
{
	Clear();
}


LightTable::~LightTable()
{
	Term();
}


namespace
{
	// Keep LightGrid sample counts comfortably inside Win32 address space and
	// runtime int32/uint32 (X * Y * Z * 3) limits without changing the .dat format.
	static const uint64 k_nMaxLightGridSamples = 16777216ULL;

	static double CalcAxisSampleCount(double dSpan, double dStep)
	{
		if (!(dSpan > 0.0))
			return 1.0;
		const double dCells = ceil(dSpan / dStep) + 1.0;
		return (dCells >= 1.0) ? dCells : 1.0;
	}

	static double CalcTotalSampleCountDouble(double dSpanX, double dSpanY, double dSpanZ, double dStep)
	{
		return CalcAxisSampleCount(dSpanX, dStep) *
			CalcAxisSampleCount(dSpanY, dStep) *
			CalcAxisSampleCount(dSpanZ, dStep);
	}

	static uint64 ComputeSafeGridDims(
		double dSpanX, double dSpanY, double dSpanZ,
		float fRes,
		LTVector &outBlockSize,
		LTVector &outInvBlockSize,
		uint32 outLookupSize[3])
	{
		outBlockSize.Init(fRes, fRes, fRes);
		outInvBlockSize.x = 1.0f / fRes;
		outInvBlockSize.y = 1.0f / fRes;
		outInvBlockSize.z = 1.0f / fRes;

		const double dNx = (dSpanX > 0.0) ? (ceil((double)((float)dSpanX * outInvBlockSize.x)) + 1.0) : 1.0;
		const double dNy = (dSpanY > 0.0) ? (ceil((double)((float)dSpanY * outInvBlockSize.y)) + 1.0) : 1.0;
		const double dNz = (dSpanZ > 0.0) ? (ceil((double)((float)dSpanZ * outInvBlockSize.z)) + 1.0) : 1.0;

		if (!(dNx >= 1.0 && dNx <= (double)k_nMaxLightGridSamples) ||
			!(dNy >= 1.0 && dNy <= (double)k_nMaxLightGridSamples) ||
			!(dNz >= 1.0 && dNz <= (double)k_nMaxLightGridSamples))
		{
			return k_nMaxLightGridSamples + 1ULL;
		}

		outLookupSize[0] = (uint32)dNx;
		outLookupSize[1] = (uint32)dNy;
		outLookupSize[2] = (uint32)dNz;
		if (outLookupSize[0] == 0) outLookupSize[0] = 1;
		if (outLookupSize[1] == 0) outLookupSize[1] = 1;
		if (outLookupSize[2] == 0) outLookupSize[2] = 1;

		const uint64 nXY = (uint64)outLookupSize[0] * (uint64)outLookupSize[1];
		if (nXY > k_nMaxLightGridSamples)
			return k_nMaxLightGridSamples + 1ULL;

		return nXY * (uint64)outLookupSize[2];
	}
}

void LightTable::InitLightTableSize(
	LTVector *pMin, 
	LTVector *pMax, 
	float lightTableRes)
{
	if (!pMin || !pMax)
	{
		Clear();
		return;
	}

	if(!(lightTableRes > 0.0f && lightTableRes < 1e30f))
		lightTableRes = DEFAULT_LIGHT_TABLE_RES;

	double dSpanX = (pMax->x > pMin->x) ? ((double)pMax->x - (double)pMin->x) : 0.0;
	double dSpanY = (pMax->y > pMin->y) ? ((double)pMax->y - (double)pMin->y) : 0.0;
	double dSpanZ = (pMax->z > pMin->z) ? ((double)pMax->z - (double)pMin->z) : 0.0;
	if (!(dSpanX >= 0.0 && dSpanX < 1e30)) dSpanX = 0.0;
	if (!(dSpanY >= 0.0 && dSpanY < 1e30)) dSpanY = 0.0;
	if (!(dSpanZ >= 0.0 && dSpanZ < 1e30)) dSpanZ = 0.0;

	double dStep = (double)lightTableRes;
	if (CalcTotalSampleCountDouble(dSpanX, dSpanY, dSpanZ, dStep) > (double)k_nMaxLightGridSamples)
	{
		double dMaxSpan = dSpanX;
		if (dSpanY > dMaxSpan) dMaxSpan = dSpanY;
		if (dSpanZ > dMaxSpan) dMaxSpan = dSpanZ;

		double dLo = dStep;
		double dHi = (dMaxSpan * 2.0 + 1.0 > dStep) ? (dMaxSpan * 2.0 + 1.0) : (dStep * 2.0);
		while (CalcTotalSampleCountDouble(dSpanX, dSpanY, dSpanZ, dHi) > (double)k_nMaxLightGridSamples)
		{
			dHi *= 2.0;
		}

		for (int i = 0; i < 48; ++i)
		{
			const double dMid = 0.5 * (dLo + dHi);
			if (CalcTotalSampleCountDouble(dSpanX, dSpanY, dSpanZ, dMid) <= (double)k_nMaxLightGridSamples)
				dHi = dMid;
			else
				dLo = dMid;
		}
		dStep = dHi;
	}

	float fFinalRes = (float)dStep;
	if (!(fFinalRes > 0.0f && fFinalRes < 1e30f))
		fFinalRes = DEFAULT_LIGHT_TABLE_RES;

	uint64 nTotalPoints64 = ComputeSafeGridDims(
		dSpanX, dSpanY, dSpanZ, fFinalRes,
		m_BlockSize, m_InvBlockSize, m_LookupSize);
	while (nTotalPoints64 > k_nMaxLightGridSamples && fFinalRes < 1e29f)
	{
		fFinalRes *= 1.02f;
		nTotalPoints64 = ComputeSafeGridDims(
			dSpanX, dSpanY, dSpanZ, fFinalRes,
			m_BlockSize, m_InvBlockSize, m_LookupSize);
	}
	
	m_LookupSizeMinus1[0] = (int32)m_LookupSize[0] - 1;
	m_LookupSizeMinus1[1] = (int32)m_LookupSize[1] - 1;
	m_LookupSizeMinus1[2] = (int32)m_LookupSize[2] - 1;

	m_XSizeTimesYSize = (uint32)((uint64)m_LookupSize[0] * (uint64)m_LookupSize[1]);
	m_FullLookupSize = (uint32)nTotalPoints64;

	m_LookupStart = *pMin;
}


void LightTable::Clear()
{
	m_Lookup = LTNULL;
	m_FullLookupSize = 0;
	m_LookupSize[0] = m_LookupSize[1] = m_LookupSize[2] = 0;
	m_LookupSizeMinus1[0] = m_LookupSizeMinus1[1] = m_LookupSizeMinus1[2] = 0;
	m_BlockSize.Init();
	m_InvBlockSize.Init();
	m_LookupStart.Init();
}


void LightTable::Term()
{
	dfree(m_Lookup);
	Clear();
}


