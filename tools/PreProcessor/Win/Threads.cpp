//
//   (c) 1998-1999 Monolith Productions, Inc.  All Rights Reserved
//
// ---------------------------------------------------------------
//
//------------------------------------------------------------------
//
//	FILE	  : Threads.h
//
//	PURPOSE	  : Implementation for the thread routines.
//
//	CREATED	  : 2nd May 1996
//
//
//------------------------------------------------------------------

#include <windows.h>
//#include "BDefs.h"
#include <process.h>
#include <sys/types.h>
#include <sys/timeb.h>
#include <time.h>
#include "oldtypes.h"
#include "threads.h"

static uint32 g_nProcessors=1, g_CurProcessor=0;


void *thd_CreateCriticalSection()
{
	CRITICAL_SECTION		*pRet;

	pRet = new CRITICAL_SECTION;
	if( pRet )
		InitializeCriticalSection( pRet );

	return pRet;
}

void thd_DeleteCriticalSection( void *pCS )
{
	DeleteCriticalSection( (LPCRITICAL_SECTION)pCS );
	delete pCS;
}


BOOL thd_EnterCriticalSection( void *pCS )
{
	if(!pCS)
		return FALSE;
	
	EnterCriticalSection( (LPCRITICAL_SECTION)pCS );
	return TRUE;
}


void thd_LeaveCriticalSection( void *pCS )
{
	LeaveCriticalSection( (LPCRITICAL_SECTION)pCS );
}



// A ThreadStarter is passed into InternalThreadFn.
class CThreadStarter
{
	public:
		
		void (*pFn)(void *pData);
		void *pData;
};

static unsigned long WINAPI InternalThreadFn(void *pData)
{
	CThreadStarter	starter = *((CThreadStarter*)pData);
	delete (CThreadStarter*)pData;

	starter.pFn(starter.pData);
	return 0;
}


THREAD_ID thd_BeginThread(void (*pFn)(void *pData), void *pArg)
{
	HANDLE			handle;
	CThreadStarter	*pStarter;
	uint32			threadID;

	pStarter = new CThreadStarter;
	pStarter->pFn = pFn;
	pStarter->pData = pArg;
	handle = CreateThread(NULL, 0, InternalThreadFn, pStarter, 0, (unsigned long *)&threadID);

	if(g_nProcessors > 1)
	{
		g_CurProcessor = (g_CurProcessor+1) % g_nProcessors;
	}

	return (uint32)handle;
}

void thd_EndThread()
{
	ExitThread(0);
}


void thd_WaitForFinish(THREAD_ID id)
{
	if(id != INVALID_THREAD_ID)
	{
		WaitForSingleObject((HANDLE)id, INFINITE);
		CloseHandle((HANDLE)id);
	}
}


void thd_WaitForMultipleToFinish(THREAD_ID *pIDs, uint32 nThreads)
{
	if(!pIDs || nThreads == 0)
		return;

	uint32 nOffset = 0;
	while(nOffset < nThreads)
	{
		HANDLE handles[MAXIMUM_WAIT_OBJECTS];
		uint32 nCount = 0;
		uint32 nChunkEnd = nOffset + MAXIMUM_WAIT_OBJECTS;
		if(nChunkEnd > nThreads)
			nChunkEnd = nThreads;

		for(uint32 i = nOffset; i < nChunkEnd; i++)
		{
			if(pIDs[i] != INVALID_THREAD_ID)
				handles[nCount++] = (HANDLE)pIDs[i];
		}

		if(nCount > 0)
		{
			WaitForMultipleObjects(nCount, handles, TRUE, INFINITE);
			for(uint32 i = 0; i < nCount; i++)
				CloseHandle(handles[i]);
		}

		nOffset = nChunkEnd;
	}
}


uint32 thd_Init()
{
	SYSTEM_INFO		info;
	uint32			nActive = 0;

	GetSystemInfo(&info);
	for(uint32 i = 0; i < sizeof(DWORD_PTR) * 8; i++)
	{
		if(info.dwActiveProcessorMask & ((DWORD_PTR)1 << i))
			++nActive;
	}

	if(nActive == 0)
		nActive = info.dwNumberOfProcessors;
	if(nActive == 0)
		nActive = 1;

	g_nProcessors = nActive;
	g_CurProcessor = 0;
	return g_nProcessors;
}


uint32 thd_ResolveThreadCount(uint32 nRequested, uint32 nWorkItems, uint32 nMaxThreads)
{
	if(nWorkItems <= 1 || nMaxThreads <= 1)
		return 1;

	uint32 nCount = nRequested;
	if(nCount == 0)
	{
		// Auto-detect logical cores, capped at 16 for 32-bit virtual address headroom.
		nCount = thd_Init();
		if(nCount > 16)
			nCount = 16;
	}

	if(nCount > nMaxThreads)
		nCount = nMaxThreads;
	if(nCount > nWorkItems)
		nCount = nWorkItems;
	if(nCount == 0)
		nCount = 1;

	return nCount;
}


void thd_RunWorkers(void (*pFn)(void *pData), void *pArg, uint32 nThreads)
{
	if(!pFn)
		return;

	if(nThreads <= 1)
	{
		pFn(pArg);
		return;
	}

	const uint32 nSpawnCount = nThreads - 1;
	THREAD_ID *pThreadIDs = new THREAD_ID[nSpawnCount];
	uint32 nSpawned = 0;

	for(uint32 i = 0; i < nSpawnCount; i++)
	{
		THREAD_ID tid = thd_BeginThread(pFn, pArg);
		if(tid != INVALID_THREAD_ID)
			pThreadIDs[nSpawned++] = tid;
	}

	// Execute one worker slot directly on the calling thread to save a stack/thread.
	pFn(pArg);

	thd_WaitForMultipleToFinish(pThreadIDs, nSpawned);
	delete [] pThreadIDs;
}


void thd_Term()
{
}


void thd_Sleep(uint32 nMilliseconds)
{
	Sleep(nMilliseconds);
}


void thd_GetTimeString(char *pStr)
{
	_tzset();
	_strtime(pStr);
}


void thd_GetDateString(char *pStr)
{
	_tzset();
	_strdate(pStr);
}




