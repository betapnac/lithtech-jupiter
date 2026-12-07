// winpacker.cpp : Defines the class behaviors for the application.
//

#include "stdafx.h"
#include "winpacker.h"
#include "winpackerDlg.h"
#include "BatchQueueDlg.h"
#include "paramlist.h"
#include "associatepacker.h"
#include "dummypacker.h"
#include "backenddialog.h"
#include "DirDialog.h"
#include "IPackerImpl.h"
#include "IPackerOutput.h"
#include "LogPathUtil.h"
#include "tdguard.h"
#include <math.h>
#include <string.h>

#ifdef _DEBUG
#define new DEBUG_NEW
#undef THIS_FILE
static char THIS_FILE[] = __FILE__;
#endif

//the maximum length that a packer can have for its name
#define MAX_PACKER_NAME_LEN				256

/////////////////////////////////////////////////////////////////////////////
// CWinpackerApp

BEGIN_MESSAGE_MAP(CWinpackerApp, CWinApp)
	//{{AFX_MSG_MAP(CWinpackerApp)
		// NOTE - the ClassWizard will add and remove mapping macros here.
		//    DO NOT EDIT what you see in these blocks of generated code!
	//}}AFX_MSG
	ON_COMMAND(ID_HELP, CWinApp::OnHelp)
END_MESSAGE_MAP()

/////////////////////////////////////////////////////////////////////////////
// CWinpackerApp construction

CWinpackerApp::CWinpackerApp() :
	m_nExitCode(0)
{
	// TODO: add construction code here,
	// Place all significant initialization in InitInstance
}

/////////////////////////////////////////////////////////////////////////////
// The one and only CWinpackerApp object

CWinpackerApp theApp;

// Headless IPackerOutput implementation for child winpacker.exe workers spawned by CBatchQueueDlg
class CBatchChildOutput : public IPackerOutput
{
public:
	explicit CBatchChildOutput(HWND hParentWnd) :
		m_hParentWnd(hParentWnd),
		m_dwPid(GetCurrentProcessId()),
		m_bHadError(false),
		m_bSawDoneSummary(false),
		m_fLastSentProgress(-1.0f),
		m_dwLastProgressTick(0)
	{
		InitializeCriticalSection(&m_cs);
	}

	virtual ~CBatchChildOutput()
	{
		DeleteCriticalSection(&m_cs);
	}

	virtual bool CreateTask(const char* pszTaskName)
	{
		return true;
	}

	virtual bool ActivateTask(const char* pszTaskName)
	{
		if(!pszTaskName)
			return false;
		EnterCriticalSection(&m_cs);
		m_fLastSentProgress = -1.0f;
		LeaveCriticalSection(&m_cs);
		SendCopyData(BATCH_COPYDATA_TASK, pszTaskName, (DWORD)strlen(pszTaskName) + 1);
		return true;
	}

	virtual bool ActivateSubTask(const char* pszSubTaskName)
	{
		if(!pszSubTaskName)
			return false;
		SendCopyData(BATCH_COPYDATA_SUBTASK, pszSubTaskName, (DWORD)strlen(pszSubTaskName) + 1);
		return true;
	}

	virtual bool UpdateProgress(float fProgress)
	{
		bool bShouldSend = false;
		DWORD dwNow = GetTickCount();

		EnterCriticalSection(&m_cs);
		if((m_fLastSentProgress < 0.0f) ||
			(fabsf(fProgress - m_fLastSentProgress) >= 0.5f) ||
			((dwNow - m_dwLastProgressTick) >= 100) ||
			(fProgress <= 0.0f) ||
			(fProgress >= 99.9f))
		{
			m_fLastSentProgress = fProgress;
			m_dwLastProgressTick = dwNow;
			bShouldSend = true;
		}
		LeaveCriticalSection(&m_cs);

		if(bShouldSend)
			SendCopyData(BATCH_COPYDATA_PROGRESS, &fProgress, sizeof(fProgress));
		return true;
	}

	virtual bool LogMessage(EMsgType nStatus, const char* pszMsg)
	{
		return SendLog(nStatus, pszMsg);
	}

	virtual bool LogMessageH(EMsgType nStatus, const char* pszHelpMsg, const char* pszMsg)
	{
		return SendLog(nStatus, pszMsg);
	}

	bool HadError() const
	{
		return m_bHadError;
	}

	bool SawDoneSummary() const
	{
		return m_bSawDoneSummary;
	}

private:
	bool SendLog(EMsgType nStatus, const char* pszMsg)
	{
		if(!pszMsg)
			return false;

		EnterCriticalSection(&m_cs);
		if(nStatus == MSG_CRITICAL || nStatus == MSG_ERROR)
			m_bHadError = true;
		else if(nStatus == MSG_NORMAL && strncmp(pszMsg, "Done in ", 8) == 0)
			m_bSawDoneSummary = true;
		LeaveCriticalSection(&m_cs);

		SBatchLogPayload payload;
		payload.nSeverity = (uint32)nStatus;
		strncpy(payload.szText, pszMsg, sizeof(payload.szText) - 1);
		payload.szText[sizeof(payload.szText) - 1] = '\0';

		SendCopyData(BATCH_COPYDATA_LOG, &payload, sizeof(payload));
		return true;
	}

	void SendCopyData(ULONG_PTR dwType, const void* pData, DWORD cbData)
	{
		if(!m_hParentWnd || !::IsWindow(m_hParentWnd))
			return;

		COPYDATASTRUCT cds;
		cds.dwData = dwType;
		cds.cbData = cbData;
		cds.lpData = const_cast<void*>(pData);
		DWORD_PTR dwRes = 0;
		::SendMessageTimeout(m_hParentWnd, WM_COPYDATA, (WPARAM)m_dwPid, (LPARAM)&cds,
			SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &dwRes);
	}

	HWND				m_hParentWnd;
	DWORD				m_dwPid;
	CRITICAL_SECTION	m_cs;
	bool				m_bHadError;
	bool				m_bSawDoneSummary;
	float				m_fLastSentProgress;
	DWORD				m_dwLastProgressTick;
};

/////////////////////////////////////////////////////////////////////////////
// BrowseForFiles
//
// Brings up a multi-select file dialog for the user to find the file(s) they wish to pack.
//
bool BrowseForFiles(DWORD nFilterID, std::vector<CString>& outFiles, const char* pszDlgTitle = NULL)
{
	outFiles.clear();

	//save the current working directory, since the file dialog messes it up
	char pszWorkingDir[MAX_PATH];
	GetCurrentDirectory(sizeof(pszWorkingDir), pszWorkingDir);

	CString sFilter;
	sFilter.LoadString(nFilterID);

	std::vector<char> aFileBuf(65536, 0);
	CFileDialog dlg(TRUE, NULL, NULL,
		OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_HIDEREADONLY | OFN_EXPLORER,
		sFilter);

	dlg.m_ofn.lpstrFile = &aFileBuf[0];
	dlg.m_ofn.nMaxFile = (DWORD)aFileBuf.size();

	if(pszDlgTitle)
	{
		dlg.m_ofn.lpstrTitle = pszDlgTitle;
	}

	INT_PTR nDlgRes = dlg.DoModal();
	SetCurrentDirectory(pszWorkingDir);

	if(nDlgRes == IDOK)
	{
		POSITION pos = dlg.GetStartPosition();
		while(pos != NULL)
		{
			outFiles.push_back(dlg.GetNextPathName(pos));
		}
		return !outFiles.empty();
	}

	return false;
}

static bool AddUniqueFilePath(std::vector<CString>& outFiles, const CString& sPath)
{
	CString sClean = sPath;
	sClean.TrimLeft();
	sClean.TrimRight();
	if(sClean.IsEmpty())
		return false;

	for(size_t i = 0; i < outFiles.size(); ++i)
	{
		if(outFiles[i].CompareNoCase(sClean) == 0)
			return false;
	}
	outFiles.push_back(sClean);
	return true;
}

static bool EndsWithWorldExt(const CString& sPath)
{
	int nDot = sPath.ReverseFind('.');
	if(nDot < 0)
		return false;
	CString sExt = sPath.Mid(nDot);
	return (sExt.CompareNoCase(".lta") == 0) || (sExt.CompareNoCase(".ltc") == 0);
}

static void AppendWorldFilesFromFolder(const CString& sFolder, std::vector<CString>& outFiles)
{
	CString sDir = sFolder;
	if(!sDir.IsEmpty() && sDir[sDir.GetLength() - 1] != '\\' && sDir[sDir.GetLength() - 1] != '/')
		sDir += "\\";

	WIN32_FIND_DATA fd;
	HANDLE hFind = FindFirstFile(sDir + "*", &fd);
	if(hFind == INVALID_HANDLE_VALUE)
		return;

	do
	{
		if(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			continue;
		CString sFull = sDir + fd.cFileName;
		if(EndsWithWorldExt(sFull))
			AddUniqueFilePath(outFiles, sFull);
	} while(FindNextFile(hFind, &fd));

	FindClose(hFind);
}

//this will try and get the file(s) to pack. If unable to get any file,
//it returns FALSE unless explicit -Queue was requested.
BOOL CWinpackerApp::GetFilesToPack(const CParamList& ParamList, std::vector<CString>& outFiles, bool bInteractiveBrowse)
{
	outFiles.clear();

	// 1. Collect all explicit -file <path> arguments
	for(uint32 i = 0; i + 1 < ParamList.GetNumParams(); ++i)
	{
		if(stricmp("-file", ParamList.GetParameter(i)) == 0)
		{
			AddUniqueFilePath(outFiles, ParamList.GetParameter(i + 1));
			++i;
		}
	}

	// 2. Collect leading positional arguments (Explorer drag-and-drop onto winpacker.exe)
	uint32 nFirstFlag = ParamList.GetNumParams();
	for(uint32 i = 0; i < ParamList.GetNumParams(); ++i)
	{
		const char* pszArg = ParamList.GetParameter(i);
		if(!pszArg || pszArg[0] == '-')
		{
			nFirstFlag = i;
			break;
		}
		AddUniqueFilePath(outFiles, pszArg);
	}

	// 3. Also accept trailing .lta/.ltc files or directory paths passed after CLI switches
	for(uint32 i = nFirstFlag; i < ParamList.GetNumParams(); ++i)
	{
		const char* pszArg = ParamList.GetParameter(i);
		if(!pszArg || pszArg[0] == '-')
			continue;
		if(i > 0)
		{
			const char* pszPrev = ParamList.GetParameter(i - 1);
			if(pszPrev && (
				stricmp("-file", pszPrev) == 0 ||
				stricmp("-PackerDir", pszPrev) == 0 ||
				stricmp("-OutFile", pszPrev) == 0 ||
				stricmp("-ProjectPath", pszPrev) == 0 ||
				stricmp("-LoadOptions", pszPrev) == 0 ||
				stricmp("-LogDir", pszPrev) == 0 ||
				stricmp("-BatchLogDir", pszPrev) == 0 ||
				stricmp("-BatchLogPrefix", pszPrev) == 0))
			{
				continue;
			}
		}
		CString sCandidate(pszArg);
		CFileStatus fsDir;
		if(EndsWithWorldExt(sCandidate) ||
			(CFile::GetStatus(sCandidate, fsDir) && (fsDir.m_attribute & CFile::directory)))
		{
			AddUniqueFilePath(outFiles, sCandidate);
		}
	}

	// Expand any dropped directory paths into their .lta/.ltc files
	std::vector<CString> aExpanded;
	for(size_t i = 0; i < outFiles.size(); ++i)
	{
		CFileStatus fs;
		if(CFile::GetStatus(outFiles[i], fs) && (fs.m_attribute & CFile::directory))
			AppendWorldFilesFromFolder(outFiles[i], aExpanded);
		else
			AddUniqueFilePath(aExpanded, outFiles[i]);
	}
	outFiles.swap(aExpanded);

	if(outFiles.empty())
	{
		if(!bInteractiveBrowse)
			return FALSE;

		if(!BrowseForFiles(IDS_BROWSE_PACK_FILTER, outFiles, "Select File(s) to Pack (Hold Ctrl/Shift for Batch Queue)"))
			return FALSE;
	}

	// Verify existence of all files
	for(size_t i = 0; i < outFiles.size(); ++i)
	{
		CFileStatus DummyStats;
		if(CFile::GetStatus(outFiles[i], DummyStats) == FALSE || (DummyStats.m_attribute & CFile::directory))
		{
			if(!bInteractiveBrowse)
				return FALSE;

			CString sMsg;
			sMsg.Format(IDS_PACK_FILE_NOT_FOUND, (const char*)outFiles[i]);
			if(MessageBox(NULL, sMsg, "Error", MB_ICONEXCLAMATION | MB_OKCANCEL) == IDCANCEL)
				return FALSE;

			if(outFiles.size() == 1)
			{
				std::vector<CString> aBrowsed;
				if(!BrowseForFiles(IDS_BROWSE_PACK_FILTER, aBrowsed, "Select File(s) to Pack"))
					return FALSE;
				outFiles = aBrowsed;
				i = (size_t)-1; // re-validate browsed files
			}
			else
			{
				outFiles.erase(outFiles.begin() + i);
				--i;
			}
		}
	}

	return !outFiles.empty();
}

//this will try and get the packer to be used. It will return the success code,
//and if successful, will fill out the packer interface
BOOL CWinpackerApp::GetPacker(const CParamList& ParamList, const CString& sFilename, IPackerImpl*& pIPacker, CString& sOutPackerDir, bool bAllowPrompt)
{
	//---------------------------------------------------------------------------------------
	//Uncomment the lines below to use the dummy packer. This is useful for debugging and
	//testing new features
	//---------------------------------------------------------------------------------------
	//static CDummyPacker DummyPacker;
	//pIPacker = &DummyPacker;
	//return TRUE;

	sOutPackerDir.Empty();

	//now we need to get the pack directory
	const char* pszDir = NULL;
	int32 nDirPos = ParamList.FindParam("-PackerDir");
	if((nDirPos != -1) && (nDirPos < (int32)ParamList.GetNumParams() - 1))
	{
		pszDir = ParamList.GetParameter(nDirPos + 1);
		sOutPackerDir = pszDir;
	}

	//now we need to find the interface
	pIPacker = AssociatePacker(sFilename, pszDir);

	// Fallback: also probe the directory containing winpacker.exe itself
	if(pIPacker == NULL && pszDir == NULL)
	{
		char szExeDir[MAX_PATH] = "";
		if(GetModuleFileName(NULL, szExeDir, sizeof(szExeDir)) > 0)
		{
			char* pSlash = strrchr(szExeDir, '\\');
			if(!pSlash) pSlash = strrchr(szExeDir, '/');
			if(pSlash)
			{
				*pSlash = '\0';
				pIPacker = AssociatePacker(sFilename, szExeDir);
				if(pIPacker != NULL)
					sOutPackerDir = szExeDir;
			}
		}
	}

	while(pIPacker == NULL)
	{
		if(!bAllowPrompt)
			return FALSE;

		//let the user browse for a directory and try again
		CDirDialog	DirDlg;
		DirDlg.m_strTitle.Format("Unable to find a packer for %s\r\nPlease Select Packer Directory", sFilename);

		if(!DirDlg.DoBrowse())
		{
			return FALSE;
		}

		// dlg.m_strPath has the chosen directory!
		pIPacker = AssociatePacker(sFilename, DirDlg.m_strPath);
		if(pIPacker != NULL)
			sOutPackerDir = DirDlg.m_strPath;
	}

	return TRUE;
}


/////////////////////////////////////////////////////////////////////////////
// CWinpackerApp initialization

int CWinpackerApp::ExitInstance()
{
	CWinApp::ExitInstance();
	return m_nExitCode;
}

BOOL CWinpackerApp::InitInstance()
{
	m_nExitCode = 0;

	if (!TdGuard::Aegis::GetSingleton().Init() ||
		!TdGuard::Aegis::GetSingleton().DoWork())
	{
		ExitProcess(0);
		return FALSE;
	}

	// Standard initialization
	// If you are not using these features and wish to reduce the size
	//  of your final executable, you should remove from the following
	//  the specific initialization routines you do not need.


	AfxInitRichEdit();

	//first off, the command line needs to be searched for the filename of file to be
	//packed, and the directory to search for packers
	CParamList ParamList(m_lpCmdLine);

	const BOOL bSkipPropDlg = (ParamList.FindParam("-SkipPropDlg") != -1) ? TRUE : FALSE;
	const BOOL bNoPauseWhenDone = (ParamList.FindParam("-NoPauseWhenDone") != -1) ? TRUE : FALSE;
	const BOOL bExplicitQueue = (ParamList.FindParam("-Queue") != -1) ? TRUE : FALSE;

	// Check if invoked as a headless batch worker by CBatchQueueDlg
	HWND hBatchParentWnd = NULL;
	const int32 nParentHwndPos = ParamList.FindParam("-BatchParentHwnd");
	const bool bBatchWorkerMode = (nParentHwndPos != -1);
	if(bBatchWorkerMode && ((uint32)(nParentHwndPos + 1) < ParamList.GetNumParams()))
	{
		hBatchParentWnd = (HWND)(uintptr_t)strtoul(ParamList.GetParameter((uint32)(nParentHwndPos + 1)), NULL, 16);
	}

	if(bBatchWorkerMode)
	{
		CBatchChildOutput ChildOutput(hBatchParentWnd);
		std::vector<CString> aFiles;
		if(!GetFilesToPack(ParamList, aFiles, false))
		{
			ChildOutput.LogMessage(MSG_ERROR, "Batch worker could not locate input file.");
			m_nExitCode = 1;
			return FALSE;
		}

		IPackerImpl* pPacker = NULL;
		CString sPackerDir;
		if(!GetPacker(ParamList, aFiles[0], pPacker, sPackerDir, false))
		{
			ChildOutput.LogMessage(MSG_ERROR, "Batch worker could not find a compatible packer DLL.");
			m_nExitCode = 1;
			return FALSE;
		}

		char pszPackerName[MAX_PACKER_NAME_LEN];
		if(!pPacker->GetPackerName(pszPackerName, MAX_PACKER_NAME_LEN))
		{
			ChildOutput.LogMessage(MSG_ERROR, "Batch worker could not query packer name.");
			m_nExitCode = 1;
			return FALSE;
		}

		CPropertyMgr PropMgr;
		pPacker->RequestUserOptions(&PropMgr);
		CString sFinalCmd = BuildFinalCommandString(pszPackerName, m_lpCmdLine);
		LoadPackerUserDefaults(PropMgr, sFinalCmd);
		ApplyAutoOutFilenameToProps(PropMgr, aFiles[0], m_lpCmdLine);

		// Forward batch session log folder context to WorldPacker.dll for this worker process
		const int32 nBatchLogDirPos = ParamList.FindParam("-BatchLogDir");
		if((nBatchLogDirPos != -1) && ((uint32)(nBatchLogDirPos + 1) < ParamList.GetNumParams()))
			SetEnvironmentVariableA("LT_PACKER_BATCH_LOG_DIR", ParamList.GetParameter((uint32)(nBatchLogDirPos + 1)));
		else
			SetEnvironmentVariableA("LT_PACKER_BATCH_LOG_DIR", NULL);

		const int32 nBatchLogPrefixPos = ParamList.FindParam("-BatchLogPrefix");
		if((nBatchLogPrefixPos != -1) && ((uint32)(nBatchLogPrefixPos + 1) < ParamList.GetNumParams()))
			SetEnvironmentVariableA("LT_PACKER_BATCH_ITEM_PREFIX", ParamList.GetParameter((uint32)(nBatchLogPrefixPos + 1)));
		else
			SetEnvironmentVariableA("LT_PACKER_BATCH_ITEM_PREFIX", NULL);

		bool bProcessOk = pPacker->Process(aFiles[0], &PropMgr.GetPropList(), &ChildOutput);
		SetEnvironmentVariableA("LT_PACKER_BATCH_LOG_DIR", NULL);
		SetEnvironmentVariableA("LT_PACKER_BATCH_ITEM_PREFIX", NULL);
		bool bFailed = !bProcessOk || (!ChildOutput.SawDoneSummary() && ChildOutput.HadError());
		m_nExitCode = bFailed ? 2 : 0;
		return FALSE;
	}

	//get the filename(s)
	std::vector<CString> aFilesToPack;
	if(GetFilesToPack(ParamList, aFilesToPack, !bSkipPropDlg) == FALSE)
	{
		if(!bExplicitQueue)
		{
			m_nExitCode = 1;
			return FALSE;
		}
	}

	const CString sProbeFile = aFilesToPack.empty() ? CString("batch_probe.lta") : aFilesToPack[0];

	//now get the packer
	IPackerImpl* pPacker = NULL;
	CString sPackerDir;
	if(GetPacker(ParamList, sProbeFile, pPacker, sPackerDir, true) == FALSE)
	{
		//unable to get a packer
		m_nExitCode = 1;
		return FALSE;
	}

	//get the name of the packer
	char pszPackerName[MAX_PACKER_NAME_LEN];
	if(pPacker->GetPackerName(pszPackerName, MAX_PACKER_NAME_LEN) == false)
	{
		AfxMessageBox("Could not get the name of the packer");
		m_nExitCode = 1;
		return FALSE;
	}

	// Multi-file selection or -Queue goes straight to the Batch Queue Manager
	if(bExplicitQueue || (aFilesToPack.size() >= 2))
	{
		CBatchQueueDlg QueueDlg(pPacker);
		QueueDlg.m_sPackerName = pszPackerName;
		QueueDlg.m_sPackerDir = sPackerDir;
		QueueDlg.m_sInitialCmdLine = m_lpCmdLine;
		QueueDlg.m_aInitialFiles = aFilesToPack;
		QueueDlg.m_bAutoStart = bSkipPropDlg;
		QueueDlg.m_bAutoCloseWhenDone = (bSkipPropDlg && bNoPauseWhenDone);

		QueueDlg.DoModal();
		m_nExitCode = QueueDlg.m_bHadAnyFailure ? 2 : 0;
		return FALSE;
	}

	// Single-file mode: preserve original workflow, plus Batch Queue... transition button
	const CString sFileToPack = aFilesToPack[0];

	CWinpackerDlg UIDlg(pPacker);
	UIDlg.m_sCommandLine	= m_lpCmdLine;
	UIDlg.m_sPackerName		= pszPackerName;
	UIDlg.m_sFileToPack		= sFileToPack;
	UIDlg.m_bSkipDlg		= bSkipPropDlg;

	//do the front end
	int nResponse = UIDlg.DoModal();
	if (nResponse != IDOK)
	{
		//the user cancelled
		return FALSE;
	}

	if(UIDlg.m_bOpenQueueRequested)
	{
		CBatchQueueDlg QueueDlg(pPacker);
		QueueDlg.m_sPackerName = pszPackerName;
		QueueDlg.m_sPackerDir = sPackerDir;
		QueueDlg.m_sInitialCmdLine = m_lpCmdLine;
		QueueDlg.m_aInitialFiles.push_back(sFileToPack);
		QueueDlg.m_sPreloadedSettings = UIDlg.BuildSettingsString(true);
		QueueDlg.m_sCustomOutDir = ExtractCustomOutDirFromSettings(QueueDlg.m_sPreloadedSettings, sFileToPack);

		QueueDlg.DoModal();
		m_nExitCode = QueueDlg.m_bHadAnyFailure ? 2 : 0;
		return FALSE;
	}

	// Ensure single-file mode never inherits batch-session log overrides from environment
	SetEnvironmentVariableA("LT_PACKER_BATCH_LOG_DIR", NULL);
	SetEnvironmentVariableA("LT_PACKER_BATCH_ITEM_PREFIX", NULL);

	//the user hit ok. We need to create our dialog, and have it spawn their thread
	CBackEndDialog BackEnd(pPacker, UIDlg.GetPropList());
	BackEnd.m_sFilename			= sFileToPack;
	BackEnd.m_bPauseWhenDone	= !bNoPauseWhenDone;
	BackEnd.m_sLogRootDir		= ResolveWinpackerLogRoot(UIDlg.GetPropList()->GetString("LogDir", ""));
	BackEnd.m_sLogDir.Format("%s\\Maps\\%s",
		(const char*)BackEnd.m_sLogRootDir,
		(const char*)ExtractLogFileStem(sFileToPack));

	BackEnd.DoModal();

	// Since the dialog has been closed, return FALSE so that we exit the
	//  application, rather than start the application's message pump.
	return FALSE;
}
