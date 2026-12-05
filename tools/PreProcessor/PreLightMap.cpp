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
#include <vector>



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
	Term();

	if(!pData || width == 0 || height == 0 || width > LIGHTMAP_MAX_PIXELS_I || height > LIGHTMAP_MAX_PIXELS_I)
		return false;

	std::vector<BYTE> compressedData(LIGHTMAP_MAX_DATA_SIZE);
	uint32 dataLen;

	if(!CompressLMData(pData, width, height, &compressedData[0], dataLen))
		return false;

	if(!m_Data.SetSize(dataLen))
		return false;

	memcpy(m_Data.GetArray(), &compressedData[0], dataLen);
	m_Width = width;
	m_Height = height;

	return true;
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

