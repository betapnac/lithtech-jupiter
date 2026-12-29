#include "stdafx.h"
#include "winpacker.h"
#include "BatchQueueDlg.h"
#include "winpackerDlg.h"
#include "IPackerImpl.h"
#include "IPackerOutput.h"
#include "DirDialog.h"
#include "ParamList.h"
#include "LogPathUtil.h"
#include <mmsystem.h>
#include <algorithm>

#ifdef _DEBUG
#define new DEBUG_NEW
#undef THIS_FILE
static char THIS_FILE[] = __FILE__;
#endif

#define BATCH_TIMER_ID				301
#define BATCH_FILE_BROWSE_BUF_SIZE	65536

namespace
{
	bool IsSupportedWorldExt(const CString& sPath)
	{
		int nDot = sPath.ReverseFind('.');
		if(nDot < 0)
			return false;
		CString sExt = sPath.Mid(nDot);
		return (sExt.CompareNoCase(".lta") == 0) || (sExt.CompareNoCase(".ltc") == 0);
	}

	CString FormatStatusText(const SBatchQueueItem& item)
	{
		switch(item.eStatus)
		{
		case BATCH_STATUS_PENDING:
			return "Pending";
		case BATCH_STATUS_RUNNING:
			if(!item.sStatusDetail.IsEmpty())
				return item.sStatusDetail;
			return "Packing...";
		case BATCH_STATUS_DONE:
			if(!item.sStatusDetail.IsEmpty())
				return item.sStatusDetail;
			return "Done";
		case BATCH_STATUS_FAILED:
			if(!item.sStatusDetail.IsEmpty())
				return item.sStatusDetail;
			return "Failed";
		case BATCH_STATUS_CANCELLED:
			return "Cancelled";
		default:
			return "";
		}
	}
}

CBatchQueueDlg::CBatchQueueDlg(IPackerImpl* pIPacker, CWnd* pParent)
	: CDialog(CBatchQueueDlg::IDD, pParent),
	m_pIPacker(pIPacker),
	m_bAutoStart(FALSE),
	m_bAutoCloseWhenDone(FALSE),
	m_bHadAnyFailure(FALSE),
	m_bRunning(FALSE),
	m_bStopAfterCurrent(FALSE),
	m_nRunningIndex(-1),
	m_hChildProcess(NULL),
	m_dwActiveChildPid(0),
	m_dwItemStartTick(0),
	m_dwBatchStartTick(0),
	m_dwLastShownSec(0),
	m_fCurrentFileProgress(0.0f),
	m_nBatchTotalTarget(0),
	m_nBatchCompletedCount(0),
	m_nBatchDoneCount(0),
	m_nBatchFailCount(0),
	m_pBatchLogFile(NULL),
	m_nInitClientW(0),
	m_nInitClientH(0)
{
	ASSERT(m_pIPacker);
	m_hMainIcon = AfxGetApp()->LoadIcon(IDR_MAINFRAME);
}

CBatchQueueDlg::~CBatchQueueDlg()
{
	CloseBatchSessionLog(true);
	CloseActiveChildHandle();
	DeleteTempOptionsFile();
}

void CBatchQueueDlg::DoDataExchange(CDataExchange* pDX)
{
	CDialog::DoDataExchange(pDX);
}

BEGIN_MESSAGE_MAP(CBatchQueueDlg, CDialog)
	ON_WM_SIZE()
	ON_WM_GETMINMAXINFO()
	ON_WM_DROPFILES()
	ON_WM_TIMER()
	ON_WM_DESTROY()
	ON_MESSAGE(WM_COPYDATA, OnBatchCopyData)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_SETTINGS, OnButtonSettings)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_OUTBROWSE, OnButtonOutBrowse)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_OUTAUTO, OnButtonOutAuto)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_ADD, OnButtonAddFiles)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_ADD_FOLDER, OnButtonAddFolder)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_REMOVE, OnButtonRemove)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_UP, OnButtonMoveUp)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_DOWN, OnButtonMoveDown)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_CLEAR_DONE, OnButtonClearDone)
	ON_BN_CLICKED(IDC_BUTTON_QUEUE_RESET_STATUS, OnButtonResetStatus)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_SAVELOG, OnButtonSaveLog)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_CLEARLOG, OnButtonClearLog)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_OPENLOGS, OnButtonOpenLogs)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_STOP_AFTER, OnButtonStopAfter)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_ABORT, OnButtonAbort)
	ON_BN_CLICKED(IDC_BUTTON_BATCH_START, OnButtonStart)
	ON_NOTIFY(LVN_ITEMCHANGED, IDC_LIST_BATCH_QUEUE, OnItemChangedList)
	ON_NOTIFY(NM_DBLCLK, IDC_LIST_BATCH_QUEUE, OnDblClkList)
END_MESSAGE_MAP()

BOOL CBatchQueueDlg::OnInitDialog()
{
	CDialog::OnInitDialog();

	SetIcon(m_hMainIcon, TRUE);
	SetIcon(m_hMainIcon, FALSE);
	DragAcceptFiles(TRUE);

	CString sTitle;
	sTitle.Format("%s - Batch Queue", (const char*)m_sPackerName);
	SetWindowText(sTitle);

	// Setup queue ListCtrl
	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(pList)
	{
		pList->SetExtendedStyle(pList->GetExtendedStyle() | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
		pList->InsertColumn(0, "#", LVCFMT_LEFT, 32);
		pList->InsertColumn(1, "Input (.lta / .ltc)", LVCFMT_LEFT, 230);
		pList->InsertColumn(2, "Output (.dat)", LVCFMT_LEFT, 230);
		pList->InsertColumn(3, "Status", LVCFMT_LEFT, 120);
	}

	// Setup progress controls
	CProgressCtrl* pTotalProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_TOTAL);
	if(pTotalProg)
		pTotalProg->SetRange(0, 1000);

	CProgressCtrl* pFileProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_FILE);
	if(pFileProg)
		pFileProg->SetRange(0, 1000);

	// Setup RichEdit log
	CRichEditCtrl* pLog = (CRichEditCtrl*)GetDlgItem(IDC_EDIT_BATCH_LOG);
	if(pLog)
	{
		pLog->LimitText(2 * 1024 * 1024);
		CHARFORMAT cf;
		ZeroMemory(&cf, sizeof(cf));
		cf.cbSize = sizeof(cf);
		cf.dwMask = CFM_FACE | CFM_SIZE;
		cf.yHeight = 165;
		lstrcpyn(cf.szFaceName, "Consolas", LF_FACESIZE);
		pLog->SetDefaultCharFormat(cf);
	}

	CheckDlgButton(IDC_CHECK_CONTINUE_ON_ERROR, BST_CHECKED);

	// Populate initial files
	for(size_t i = 0; i < m_aInitialFiles.size(); ++i)
	{
		AddQueueFile(m_aInitialFiles[i]);
	}

	InitBatchSettings();
	RefreshOutputPaths();
	RefreshSettingsSummary();
	RefreshQueueList();
	ResizeListColumns();
	UpdateOverallProgress();
	UpdateButtonStates();
	InitLayoutAnchors();

	if(m_bAutoStart && !m_aItems.empty())
	{
		PostMessage(WM_COMMAND, MAKEWPARAM(IDC_BUTTON_BATCH_START, BN_CLICKED), 0);
	}

	return TRUE;
}

void CBatchQueueDlg::InitLayoutAnchors()
{
	CRect rWnd, rClient;
	GetWindowRect(&rWnd);
	GetClientRect(&rClient);
	m_szMinWindow = rWnd.Size();
	m_nInitClientW = rClient.Width();
	m_nInitClientH = rClient.Height();

	struct SEntry
	{
		UINT id;
		bool moveX, sizeX, topHalfMoveY, topHalfSizeY, botHalfMoveY, botHalfSizeY, botPinY;
	};
	static const SEntry k_Entries[] =
	{
		{ IDC_STATIC_BATCH_GROUP,        false, true,  false, false, false, false, false },
		{ IDC_STATIC_BATCH_SETTINGS,     false, true,  false, false, false, false, false },
		{ IDC_BUTTON_BATCH_SETTINGS,     true,  false, false, false, false, false, false },
		{ IDC_STATIC_BATCH_OUTLBL,       false, false, false, false, false, false, false },
		{ IDC_EDIT_BATCH_OUTDIR,         false, true,  false, false, false, false, false },
		{ IDC_BUTTON_BATCH_OUTBROWSE,    true,  false, false, false, false, false, false },
		{ IDC_BUTTON_BATCH_OUTAUTO,      true,  false, false, false, false, false, false },
		{ IDC_CHECK_CONTINUE_ON_ERROR,   true,  false, false, false, false, false, false },

		{ IDC_STATIC_QUEUE_GROUP,        false, true,  false, true,  false, false, false },
		{ IDC_LIST_BATCH_QUEUE,          false, true,  false, true,  false, false, false },
		{ IDC_BUTTON_QUEUE_ADD,          true,  false, false, false, false, false, false },
		{ IDC_BUTTON_QUEUE_ADD_FOLDER,   true,  false, false, false, false, false, false },
		{ IDC_BUTTON_QUEUE_REMOVE,       true,  false, false, false, false, false, false },
		{ IDC_BUTTON_QUEUE_UP,           true,  false, false, false, false, false, false },
		{ IDC_BUTTON_QUEUE_DOWN,         true,  false, false, false, false, false, false },
		{ IDC_BUTTON_QUEUE_CLEAR_DONE,   true,  false, false, false, false, false, false },
		{ IDC_BUTTON_QUEUE_RESET_STATUS, true,  false, false, false, false, false, false },

		{ IDC_STATIC_BATCH_TASK,         false, true,  false, false, true,  true,  false },
		{ IDC_STATIC_BATCH_OVERALL,      false, false, false, false, true,  false, false },
		{ IDC_STATIC_BATCH_CUR_TASK,     false, true,  false, false, true,  false, false },
		{ IDC_STATIC_BATCH_TOTLBL,       false, false, false, false, true,  false, false },
		{ IDC_PROGRESS_BATCH_TOTAL,      false, false, false, false, true,  false, false },
		{ IDC_STATIC_BATCH_FILLBL,       false, false, false, false, true,  false, false },
		{ IDC_PROGRESS_BATCH_FILE,       false, true,  false, false, true,  false, false },
		{ IDC_EDIT_BATCH_LOG,            false, true,  false, false, true,  true,  false },

		{ IDC_BUTTON_BATCH_SAVELOG,      false, false, false, false, false, false, true  },
		{ IDC_BUTTON_BATCH_CLEARLOG,     false, false, false, false, false, false, true  },
		{ IDC_BUTTON_BATCH_OPENLOGS,     false, false, false, false, false, false, true  },
		{ IDC_BUTTON_BATCH_STOP_AFTER,   true,  false, false, false, false, false, true  },
		{ IDC_BUTTON_BATCH_ABORT,        true,  false, false, false, false, false, true  },
		{ IDC_BUTTON_BATCH_START,        true,  false, false, false, false, false, true  },
		{ IDCANCEL,                      true,  false, false, false, false, false, true  }
	};

	m_aLayout.clear();
	for(size_t i = 0; i < sizeof(k_Entries) / sizeof(k_Entries[0]); ++i)
	{
		CWnd* pCtrl = GetDlgItem(k_Entries[i].id);
		if(!pCtrl)
			continue;

		SAnchorLayout al;
		al.nCtrlID = k_Entries[i].id;
		pCtrl->GetWindowRect(&al.rInit);
		ScreenToClient(&al.rInit);
		al.bMoveX = k_Entries[i].moveX;
		al.bSizeX = k_Entries[i].sizeX;
		al.bTopHalfMoveY = k_Entries[i].topHalfMoveY;
		al.bTopHalfSizeY = k_Entries[i].topHalfSizeY;
		al.bBottomHalfMoveY = k_Entries[i].botHalfMoveY;
		al.bBottomHalfSizeY = k_Entries[i].botHalfSizeY;
		al.bBottomPinY = k_Entries[i].botPinY;
		m_aLayout.push_back(al);
	}
}

void CBatchQueueDlg::OnGetMinMaxInfo(MINMAXINFO* lpMMI)
{
	if(m_szMinWindow.cx > 0 && m_szMinWindow.cy > 0)
	{
		lpMMI->ptMinTrackSize.x = m_szMinWindow.cx;
		lpMMI->ptMinTrackSize.y = m_szMinWindow.cy;
	}
	CDialog::OnGetMinMaxInfo(lpMMI);
}

void CBatchQueueDlg::OnSize(UINT nType, int cx, int cy)
{
	CDialog::OnSize(nType, cx, cy);
	if(nType == SIZE_MINIMIZED || m_aLayout.empty())
		return;

	const int dx = cx - m_nInitClientW;
	const int dy = cy - m_nInitClientH;
	const int dyTop = (dy >= 0) ? (dy / 2) : 0;
	const int dyBot = (dy >= 0) ? (dy - dyTop) : 0;

	HDWP hdwp = ::BeginDeferWindowPos((int)m_aLayout.size());
	for(size_t i = 0; i < m_aLayout.size(); ++i)
	{
		const SAnchorLayout& al = m_aLayout[i];
		CWnd* pCtrl = GetDlgItem(al.nCtrlID);
		if(!pCtrl)
			continue;

		CRect r = al.rInit;
		if(al.bMoveX)
			r.OffsetRect(dx, 0);
		if(al.bSizeX)
			r.right += dx;
		if(al.bTopHalfSizeY)
			r.bottom += dyTop;
		if(al.bBottomHalfMoveY)
			r.OffsetRect(0, dyTop);
		if(al.bBottomHalfSizeY)
			r.bottom += dyBot;
		if(al.bBottomPinY)
			r.OffsetRect(0, dy);

		if(hdwp)
			hdwp = ::DeferWindowPos(hdwp, pCtrl->GetSafeHwnd(), NULL, r.left, r.top, r.Width(), r.Height(), SWP_NOZORDER | SWP_NOACTIVATE);
		else
			pCtrl->MoveWindow(&r, FALSE);
	}
	if(hdwp)
		::EndDeferWindowPos(hdwp);

	ResizeListColumns();
	Invalidate(FALSE);
}

void CBatchQueueDlg::ResizeListColumns()
{
	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(!pList || !::IsWindow(pList->GetSafeHwnd()))
		return;

	CRect rClient;
	pList->GetClientRect(&rClient);
	const int nAvail = max(240, rClient.Width() - GetSystemMetrics(SM_CXVSCROLL) - 4);
	const int nColIdx = 32;
	const int nColStatus = 126;
	const int nRem = max(120, nAvail - nColIdx - nColStatus);
	const int nColIn = nRem / 2;
	const int nColOut = nRem - nColIn;

	pList->SetColumnWidth(0, nColIdx);
	pList->SetColumnWidth(1, nColIn);
	pList->SetColumnWidth(2, nColOut);
	pList->SetColumnWidth(3, nColStatus);
}

void CBatchQueueDlg::InitBatchSettings()
{
	CString sRefFile = m_aItems.empty() ? CString("") : m_aItems[0].sInputPath;

	if(!m_sPreloadedSettings.IsEmpty())
	{
		m_sBatchSettings = m_sPreloadedSettings;
		if(m_sCustomOutDir.IsEmpty())
			m_sCustomOutDir = ExtractCustomOutDirFromSettings(m_sBatchSettings, sRefFile);
		return;
	}

	CPropertyMgr PropMgr;
	m_pIPacker->RequestUserOptions(&PropMgr);
	CString sFinalCmd = BuildFinalCommandString(m_sPackerName, m_sInitialCmdLine);
	LoadPackerUserDefaults(PropMgr, sFinalCmd);

	CParamList InitCmdParams(m_sInitialCmdLine);
	if(InitCmdParams.FindParam("-OutFile") != -1)
		m_sCustomOutDir = ExtractCustomOutDirFromSettings(m_sInitialCmdLine, "");
	else
		m_sCustomOutDir = ExtractCustomOutDirFromSettings(sFinalCmd, sRefFile);
	ApplyAutoOutFilenameToProps(PropMgr, sRefFile, m_sInitialCmdLine);
	m_sBatchSettings = BuildPackerSettingsString(PropMgr, sRefFile, true, m_sCustomOutDir);
}

CString CBatchQueueDlg::ComputeOutputPathForInput(const CString& sInputPath) const
{
	CString sInDir, sInStem;
	SplitPathDirAndStem(sInputPath, sInDir, sInStem);
	if(sInStem.IsEmpty())
		return CString("");

	if(!m_sCustomOutDir.IsEmpty())
	{
		CString sDir = m_sCustomOutDir;
		const char chTail = sDir[sDir.GetLength() - 1];
		if(chTail != '\\' && chTail != '/')
			sDir += "\\";
		return sDir + sInStem + ".dat";
	}

	return sInDir + sInStem + ".dat";
}

void CBatchQueueDlg::RefreshOutputPaths()
{
	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		m_aItems[i].sOutputPath = ComputeOutputPathForInput(m_aItems[i].sInputPath);
		UpdateQueueRow((int)i);
	}

	SetDlgItemText(IDC_EDIT_BATCH_OUTDIR,
		m_sCustomOutDir.IsEmpty() ? "<Same folder as each .lta>" : (const char*)m_sCustomOutDir);
}

void CBatchQueueDlg::RefreshSettingsSummary()
{
	CPropertyMgr PropMgr;
	m_pIPacker->RequestUserOptions(&PropMgr);
	LoadPackerUserDefaults(PropMgr, m_sBatchSettings);

	CString sSummary = BuildBatchSettingsSummary(PropMgr, m_sCustomOutDir);
	SetDlgItemText(IDC_STATIC_BATCH_SETTINGS, sSummary);
}

void CBatchQueueDlg::RefreshQueueList()
{
	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(!pList)
		return;

	pList->SetRedraw(FALSE);
	pList->DeleteAllItems();

	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		CString sNum;
		sNum.Format("%d", (int)(i + 1));
		int nRow = pList->InsertItem((int)i, sNum);
		pList->SetItemText(nRow, 1, m_aItems[i].sInputPath);
		pList->SetItemText(nRow, 2, m_aItems[i].sOutputPath);
		pList->SetItemText(nRow, 3, FormatStatusText(m_aItems[i]));
	}

	pList->SetRedraw(TRUE);
	pList->Invalidate();
}

void CBatchQueueDlg::UpdateQueueRow(int nIndex)
{
	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(!pList || nIndex < 0 || nIndex >= (int)m_aItems.size() || nIndex >= pList->GetItemCount())
		return;

	CString sNum;
	sNum.Format("%d", nIndex + 1);
	pList->SetItemText(nIndex, 0, sNum);
	pList->SetItemText(nIndex, 1, m_aItems[nIndex].sInputPath);
	pList->SetItemText(nIndex, 2, m_aItems[nIndex].sOutputPath);
	pList->SetItemText(nIndex, 3, FormatStatusText(m_aItems[nIndex]));
}

void CBatchQueueDlg::UpdateOverallProgress()
{
	int nPending = 0;
	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		if(m_aItems[i].eStatus == BATCH_STATUS_PENDING)
			++nPending;
	}

	CString sText;
	if(m_bRunning)
	{
		sText.Format("Overall: %d / %d (Done: %d, Failed: %d)",
			m_nBatchCompletedCount, m_nBatchTotalTarget, m_nBatchDoneCount, m_nBatchFailCount);
	}
	else
	{
		sText.Format("Queue: %d files (%d pending)", (int)m_aItems.size(), nPending);
	}
	SetDlgItemText(IDC_STATIC_BATCH_OVERALL, sText);

	CProgressCtrl* pTotalProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_TOTAL);
	if(pTotalProg)
	{
		int nPos = 0;
		if(m_bRunning && m_nBatchTotalTarget > 0)
		{
			double fDoneUnits = (double)m_nBatchCompletedCount + (double)m_fCurrentFileProgress / 100.0;
			nPos = (int)((fDoneUnits / (double)m_nBatchTotalTarget) * 1000.0);
			if(nPos < 0) nPos = 0;
			if(nPos > 1000) nPos = 1000;
		}
		else if(!m_bRunning && m_nBatchTotalTarget > 0 && m_nBatchCompletedCount >= m_nBatchTotalTarget)
		{
			nPos = 1000;
		}
		pTotalProg->SetPos(nPos);
	}
}

void CBatchQueueDlg::UpdateButtonStates()
{
	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	const int nSelCount = pList ? (int)pList->GetSelectedCount() : 0;

	bool bHasPending = false;
	bool bHasDone = false;
	bool bHasResettable = false;
	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		if(m_aItems[i].eStatus == BATCH_STATUS_PENDING)
			bHasPending = true;
		if(m_aItems[i].eStatus == BATCH_STATUS_DONE)
			bHasDone = true;
		if(m_aItems[i].eStatus != BATCH_STATUS_PENDING && m_aItems[i].eStatus != BATCH_STATUS_RUNNING)
			bHasResettable = true;
	}

	const BOOL bIdle = !m_bRunning;
	GetDlgItem(IDC_BUTTON_BATCH_SETTINGS)->EnableWindow(bIdle);
	GetDlgItem(IDC_BUTTON_BATCH_OUTBROWSE)->EnableWindow(bIdle);
	GetDlgItem(IDC_BUTTON_BATCH_OUTAUTO)->EnableWindow(bIdle && !m_sCustomOutDir.IsEmpty());
	GetDlgItem(IDC_CHECK_CONTINUE_ON_ERROR)->EnableWindow(bIdle);

	GetDlgItem(IDC_BUTTON_QUEUE_ADD)->EnableWindow(TRUE);
	GetDlgItem(IDC_BUTTON_QUEUE_ADD_FOLDER)->EnableWindow(TRUE);
	GetDlgItem(IDC_BUTTON_QUEUE_REMOVE)->EnableWindow(bIdle && nSelCount > 0);
	GetDlgItem(IDC_BUTTON_QUEUE_UP)->EnableWindow(bIdle && nSelCount == 1);
	GetDlgItem(IDC_BUTTON_QUEUE_DOWN)->EnableWindow(bIdle && nSelCount == 1);
	GetDlgItem(IDC_BUTTON_QUEUE_CLEAR_DONE)->EnableWindow(bIdle && bHasDone);
	GetDlgItem(IDC_BUTTON_QUEUE_RESET_STATUS)->EnableWindow(bIdle && (bHasResettable || nSelCount > 0));

	GetDlgItem(IDC_BUTTON_BATCH_START)->EnableWindow(bIdle && bHasPending);
	GetDlgItem(IDC_BUTTON_BATCH_STOP_AFTER)->EnableWindow(m_bRunning && !m_bStopAfterCurrent);
	GetDlgItem(IDC_BUTTON_BATCH_ABORT)->EnableWindow(m_bRunning);
}

bool CBatchQueueDlg::AddQueueFile(const CString& sPath)
{
	CString sClean = sPath;
	sClean.TrimLeft();
	sClean.TrimRight();
	if(sClean.IsEmpty())
		return false;

	CFileStatus fs;
	if(!CFile::GetStatus(sClean, fs) || (fs.m_attribute & CFile::directory))
		return false;

	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		if(m_aItems[i].sInputPath.CompareNoCase(sClean) == 0)
			return false;
	}

	SBatchQueueItem item;
	item.sInputPath = sClean;
	item.sOutputPath = ComputeOutputPathForInput(sClean);
	item.eStatus = BATCH_STATUS_PENDING;
	m_aItems.push_back(item);

	if(m_bRunning)
		++m_nBatchTotalTarget;

	return true;
}

bool CBatchQueueDlg::HasSubfolders(const CString& sFolder) const
{
	CString sSearch = sFolder;
	if(!sSearch.IsEmpty() && sSearch[sSearch.GetLength() - 1] != '\\')
		sSearch += "\\";
	sSearch += "*";

	WIN32_FIND_DATA fd;
	HANDLE hFind = FindFirstFile(sSearch, &fd);
	if(hFind == INVALID_HANDLE_VALUE)
		return false;

	bool bFoundSub = false;
	do
	{
		if((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
			strcmp(fd.cFileName, ".") != 0 &&
			strcmp(fd.cFileName, "..") != 0)
		{
			bFoundSub = true;
			break;
		}
	} while(FindNextFile(hFind, &fd));

	FindClose(hFind);
	return bFoundSub;
}

void CBatchQueueDlg::CollectWorldFilesInFolder(const CString& sFolder, bool bRecursive, std::vector<CString>& outFiles)
{
	CString sDir = sFolder;
	if(!sDir.IsEmpty() && sDir[sDir.GetLength() - 1] != '\\')
		sDir += "\\";

	WIN32_FIND_DATA fd;
	HANDLE hFind = FindFirstFile(sDir + "*", &fd);
	if(hFind == INVALID_HANDLE_VALUE)
		return;

	std::vector<CString> aSubDirs;
	std::vector<CString> aLocalFiles;

	do
	{
		if(strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
			continue;

		CString sFull = sDir + fd.cFileName;
		if(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			if(bRecursive)
				aSubDirs.push_back(sFull);
		}
		else if(IsSupportedWorldExt(sFull))
		{
			aLocalFiles.push_back(sFull);
		}
	} while(FindNextFile(hFind, &fd));

	FindClose(hFind);

	std::sort(aLocalFiles.begin(), aLocalFiles.end(), [](const CString& a, const CString& b) {
		return a.CompareNoCase(b) < 0;
	});
	std::sort(aSubDirs.begin(), aSubDirs.end(), [](const CString& a, const CString& b) {
		return a.CompareNoCase(b) < 0;
	});

	for(size_t i = 0; i < aLocalFiles.size(); ++i)
		outFiles.push_back(aLocalFiles[i]);

	for(size_t i = 0; i < aSubDirs.size(); ++i)
		CollectWorldFilesInFolder(aSubDirs[i], bRecursive, outFiles);
}

void CBatchQueueDlg::OnDropFiles(HDROP hDropInfo)
{
	const UINT nCount = DragQueryFile(hDropInfo, 0xFFFFFFFF, NULL, 0);
	int nAdded = 0;
	bool bAskedSubfolders = false;
	bool bRecursiveChoice = false;

	for(UINT i = 0; i < nCount; ++i)
	{
		char szPath[MAX_PATH] = "";
		if(DragQueryFile(hDropInfo, i, szPath, MAX_PATH) == 0)
			continue;

		DWORD dwAttr = GetFileAttributes(szPath);
		if(dwAttr == INVALID_FILE_ATTRIBUTES)
			continue;

		if(dwAttr & FILE_ATTRIBUTE_DIRECTORY)
		{
			bool bRecursive = false;
			if(HasSubfolders(szPath))
			{
				if(!bAskedSubfolders)
				{
					int nAns = MessageBox("Dropped folder contains subfolders. Include subfolders too?",
						"Add Dropped Folder", MB_YESNOCANCEL | MB_ICONQUESTION);
					if(nAns == IDCANCEL)
						break;
					bRecursiveChoice = (nAns == IDYES);
					bAskedSubfolders = true;
				}
				bRecursive = bRecursiveChoice;
			}
			std::vector<CString> aFound;
			CollectWorldFilesInFolder(szPath, bRecursive, aFound);
			for(size_t k = 0; k < aFound.size(); ++k)
			{
				if(AddQueueFile(aFound[k]))
					++nAdded;
			}
		}
		else if(IsSupportedWorldExt(szPath))
		{
			if(AddQueueFile(szPath))
				++nAdded;
		}
	}
	DragFinish(hDropInfo);

	if(nAdded > 0)
	{
		RefreshQueueList();
		UpdateOverallProgress();
		UpdateButtonStates();
	}
}

void CBatchQueueDlg::OnButtonAddFiles()
{
	char szCwd[MAX_PATH] = "";
	GetCurrentDirectory(sizeof(szCwd), szCwd);

	CString sFilter;
	sFilter.LoadString(IDS_BROWSE_PACK_FILTER);

	std::vector<char> aBuf(BATCH_FILE_BROWSE_BUF_SIZE, 0);
	CFileDialog Dlg(TRUE, NULL, NULL,
		OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_HIDEREADONLY | OFN_EXPLORER,
		sFilter, this);
	Dlg.m_ofn.lpstrTitle = "Add File(s) to Batch Queue";
	Dlg.m_ofn.lpstrFile = &aBuf[0];
	Dlg.m_ofn.nMaxFile = (DWORD)aBuf.size();

	INT_PTR nRes = Dlg.DoModal();
	SetCurrentDirectory(szCwd);

	if(nRes != IDOK)
		return;

	int nAdded = 0;
	POSITION pos = Dlg.GetStartPosition();
	while(pos != NULL)
	{
		CString sFile = Dlg.GetNextPathName(pos);
		if(AddQueueFile(sFile))
			++nAdded;
	}

	if(nAdded > 0)
	{
		RefreshQueueList();
		UpdateOverallProgress();
		UpdateButtonStates();
	}
}

void CBatchQueueDlg::OnButtonAddFolder()
{
	CDirDialog DirDlg;
	DirDlg.m_strTitle = "Select Folder Containing .lta / .ltc World Files";
	if(!DirDlg.DoBrowse())
		return;

	bool bRecursive = false;
	if(HasSubfolders(DirDlg.m_strPath))
	{
		int nAns = MessageBox("Include subfolders inside this folder?",
			"Add Folder", MB_YESNOCANCEL | MB_ICONQUESTION);
		if(nAns == IDCANCEL)
			return;
		bRecursive = (nAns == IDYES);
	}

	std::vector<CString> aFiles;
	CollectWorldFilesInFolder(DirDlg.m_strPath, bRecursive, aFiles);

	int nAdded = 0;
	for(size_t i = 0; i < aFiles.size(); ++i)
	{
		if(AddQueueFile(aFiles[i]))
			++nAdded;
	}

	if(nAdded == 0)
	{
		MessageBox("No new .lta or .ltc files were added from that folder.", "Add Folder", MB_ICONINFORMATION | MB_OK);
		return;
	}

	RefreshQueueList();
	UpdateOverallProgress();
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonRemove()
{
	if(m_bRunning)
		return;

	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(!pList)
		return;

	std::vector<int> aSelected;
	POSITION pos = pList->GetFirstSelectedItemPosition();
	while(pos != NULL)
		aSelected.push_back(pList->GetNextSelectedItem(pos));

	if(aSelected.empty())
		return;

	for(int i = (int)aSelected.size() - 1; i >= 0; --i)
	{
		const int nIdx = aSelected[i];
		if(nIdx >= 0 && nIdx < (int)m_aItems.size())
			m_aItems.erase(m_aItems.begin() + nIdx);
	}

	RefreshQueueList();
	UpdateOverallProgress();
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonMoveUp()
{
	if(m_bRunning)
		return;

	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(!pList || pList->GetSelectedCount() != 1)
		return;

	POSITION pos = pList->GetFirstSelectedItemPosition();
	int nIdx = pList->GetNextSelectedItem(pos);
	if(nIdx <= 0 || nIdx >= (int)m_aItems.size())
		return;

	std::swap(m_aItems[nIdx - 1], m_aItems[nIdx]);
	RefreshQueueList();
	pList->SetItemState(nIdx - 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
	pList->EnsureVisible(nIdx - 1, FALSE);
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonMoveDown()
{
	if(m_bRunning)
		return;

	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(!pList || pList->GetSelectedCount() != 1)
		return;

	POSITION pos = pList->GetFirstSelectedItemPosition();
	int nIdx = pList->GetNextSelectedItem(pos);
	if(nIdx < 0 || nIdx + 1 >= (int)m_aItems.size())
		return;

	std::swap(m_aItems[nIdx], m_aItems[nIdx + 1]);
	RefreshQueueList();
	pList->SetItemState(nIdx + 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
	pList->EnsureVisible(nIdx + 1, FALSE);
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonClearDone()
{
	if(m_bRunning)
		return;

	for(int i = (int)m_aItems.size() - 1; i >= 0; --i)
	{
		if(m_aItems[i].eStatus == BATCH_STATUS_DONE)
			m_aItems.erase(m_aItems.begin() + i);
	}

	RefreshQueueList();
	UpdateOverallProgress();
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonResetStatus()
{
	if(m_bRunning)
		return;

	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	bool bAnyChanged = false;

	if(pList && pList->GetSelectedCount() > 0)
	{
		POSITION pos = pList->GetFirstSelectedItemPosition();
		while(pos != NULL)
		{
			int nIdx = pList->GetNextSelectedItem(pos);
			if(nIdx >= 0 && nIdx < (int)m_aItems.size() && m_aItems[nIdx].eStatus != BATCH_STATUS_PENDING)
			{
				m_aItems[nIdx].eStatus = BATCH_STATUS_PENDING;
				m_aItems[nIdx].sStatusDetail.Empty();
				m_aItems[nIdx].dwElapsedMs = 0;
				m_aItems[nIdx].dwExitCode = 0;
				UpdateQueueRow(nIdx);
				bAnyChanged = true;
			}
		}
	}
	else
	{
		// When nothing is selected, prioritize retrying failed/cancelled items; if none, reset all Done items.
		bool bHasFailedOrCancelled = false;
		for(size_t i = 0; i < m_aItems.size(); ++i)
		{
			if(m_aItems[i].eStatus == BATCH_STATUS_FAILED || m_aItems[i].eStatus == BATCH_STATUS_CANCELLED)
			{
				bHasFailedOrCancelled = true;
				break;
			}
		}

		for(size_t i = 0; i < m_aItems.size(); ++i)
		{
			bool bReset = bHasFailedOrCancelled
				? (m_aItems[i].eStatus == BATCH_STATUS_FAILED || m_aItems[i].eStatus == BATCH_STATUS_CANCELLED)
				: (m_aItems[i].eStatus != BATCH_STATUS_PENDING);
			if(bReset)
			{
				m_aItems[i].eStatus = BATCH_STATUS_PENDING;
				m_aItems[i].sStatusDetail.Empty();
				m_aItems[i].dwElapsedMs = 0;
				m_aItems[i].dwExitCode = 0;
				UpdateQueueRow((int)i);
				bAnyChanged = true;
			}
		}
	}

	if(bAnyChanged)
	{
		UpdateOverallProgress();
		UpdateButtonStates();
	}
}

void CBatchQueueDlg::OnButtonSettings()
{
	if(m_bRunning)
		return;

	CString sRefFile = m_aItems.empty() ? CString("") : m_aItems[0].sInputPath;

	// Build command override reflecting current batch settings and explicit output folder
	CString sCmdForDlg = m_sBatchSettings;
	if(!m_sCustomOutDir.IsEmpty())
	{
		sCmdForDlg += " -OutFile ";
		sCmdForDlg += FormatEscapedCommandArg(m_sCustomOutDir);
	}
	else
	{
		sCmdForDlg += " -OutFile \"\"";
	}

	CWinpackerDlg SettingsDlg(m_pIPacker, this);
	SettingsDlg.m_bQueueSettingsMode = TRUE;
	SettingsDlg.m_sPackerName = m_sPackerName;
	SettingsDlg.m_sFileToPack = sRefFile;
	SettingsDlg.m_sCommandLine = sCmdForDlg;
	SettingsDlg.m_sQueueCustomOutDir = m_sCustomOutDir;

	if(SettingsDlg.DoModal() == IDOK)
	{
		m_sBatchSettings = SettingsDlg.BuildSettingsString(true);
		m_sCustomOutDir = ExtractCustomOutDirFromSettings(m_sBatchSettings);
		RefreshOutputPaths();
		RefreshSettingsSummary();
		UpdateButtonStates();
	}
}

void CBatchQueueDlg::OnButtonOutBrowse()
{
	if(m_bRunning)
		return;

	CDirDialog DirDlg;
	DirDlg.m_strTitle = "Select Output Folder for All Compiled .dat Files";
	if(!m_sCustomOutDir.IsEmpty())
	{
		CString sTrim = m_sCustomOutDir;
		while(!sTrim.IsEmpty() && (sTrim[sTrim.GetLength() - 1] == '\\' || sTrim[sTrim.GetLength() - 1] == '/'))
			sTrim = sTrim.Left(sTrim.GetLength() - 1);
		DirDlg.m_strSelDir = sTrim;
	}

	if(!DirDlg.DoBrowse())
		return;

	CString sChosen = DirDlg.m_strPath;
	if(!sChosen.IsEmpty())
	{
		const char chTail = sChosen[sChosen.GetLength() - 1];
		if(chTail != '\\' && chTail != '/')
			sChosen += "\\";
	}
	m_sCustomOutDir = sChosen;
	RefreshOutputPaths();
	RefreshSettingsSummary();
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonOutAuto()
{
	if(m_bRunning)
		return;

	m_sCustomOutDir.Empty();
	RefreshOutputPaths();
	RefreshSettingsSummary();
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonSaveLog()
{
	CFileDialog Dlg(FALSE, "txt", "batch_pack_log.txt", OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT,
		"Text Files (*.txt)|*.txt|Log Files (*.log)|*.log|All Files (*.*)|*.*||", this);
	CString sInitDir = m_sLastBatchLogDir;
	if(sInitDir.IsEmpty() || GetFileAttributesA(sInitDir) == INVALID_FILE_ATTRIBUTES)
		sInitDir = ResolveBatchLogRoot();
	if(!sInitDir.IsEmpty() && GetFileAttributesA(sInitDir) != INVALID_FILE_ATTRIBUTES)
		Dlg.m_ofn.lpstrInitialDir = (const char*)sInitDir;

	if(Dlg.DoModal() != IDOK)
		return;

	CFile File;
	if(!File.Open(Dlg.GetPathName(), CFile::modeCreate | CFile::modeWrite))
	{
		MessageBox("Unable to save log file.", "Error", MB_ICONERROR | MB_OK);
		return;
	}
	File.Write((const char*)m_sFullLogText, m_sFullLogText.GetLength());
	File.Close();
}

void CBatchQueueDlg::OnButtonClearLog()
{
	m_sFullLogText.Empty();
	CRichEditCtrl* pLog = (CRichEditCtrl*)GetDlgItem(IDC_EDIT_BATCH_LOG);
	if(pLog)
	{
		pLog->SetSel(0, -1);
		pLog->ReplaceSel("");
	}
}

void CBatchQueueDlg::OnButtonOpenLogs()
{
	CString sBatchParent = ResolveBatchLogRoot() + "\\Batch";
	OpenLogFolderInExplorer(GetSafeHwnd(), m_sLastBatchLogDir, sBatchParent);
}

void CBatchQueueDlg::OnItemChangedList(NMHDR* pNMHDR, LRESULT* pResult)
{
	UpdateButtonStates();
	*pResult = 0;
}

void CBatchQueueDlg::OnDblClkList(NMHDR* pNMHDR, LRESULT* pResult)
{
	*pResult = 0;
	NMITEMACTIVATE* pAct = reinterpret_cast<NMITEMACTIVATE*>(pNMHDR);
	if(!pAct || pAct->iItem < 0 || pAct->iItem >= (int)m_aItems.size())
		return;

	const SBatchQueueItem& item = m_aItems[pAct->iItem];
	if(item.sOutputPath.IsEmpty() || GetFileAttributesA(item.sOutputPath) == INVALID_FILE_ATTRIBUTES)
		return;

	CPropertyMgr PropMgr;
	m_pIPacker->RequestUserOptions(&PropMgr);
	LoadPackerUserDefaults(PropMgr, m_sBatchSettings);
	CString sProjectDir = PropMgr.GetPropList().GetString("ProjectPath", "");
	LaunchDatViewer(GetSafeHwnd(), item.sOutputPath, sProjectDir);
}

bool CBatchQueueDlg::WriteTempOptionsFile()
{
	DeleteTempOptionsFile();

	char szTempDir[MAX_PATH] = "";
	if(GetTempPath(sizeof(szTempDir), szTempDir) == 0)
		return false;

	m_sTempOptPath.Format("%swinpacker_queue_%lu.opt", szTempDir, (unsigned long)GetCurrentProcessId());

	CFile File;
	if(!File.Open(m_sTempOptPath, CFile::modeCreate | CFile::modeWrite))
	{
		m_sTempOptPath.Empty();
		return false;
	}
	File.Write((const char*)m_sBatchSettings, m_sBatchSettings.GetLength());
	File.Close();
	return true;
}

void CBatchQueueDlg::DeleteTempOptionsFile()
{
	if(!m_sTempOptPath.IsEmpty())
	{
		::DeleteFile(m_sTempOptPath);
		m_sTempOptPath.Empty();
	}
}

void CBatchQueueDlg::CloseActiveChildHandle()
{
	if(m_hChildProcess != NULL)
	{
		CloseHandle(m_hChildProcess);
		m_hChildProcess = NULL;
	}
	m_dwActiveChildPid = 0;
}

void CBatchQueueDlg::OnButtonStart()
{
	if(m_bRunning)
		return;

	int nPending = 0;
	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		if(m_aItems[i].eStatus == BATCH_STATUS_PENDING)
			++nPending;
	}
	if(nPending == 0)
		return;

	if(!WriteTempOptionsFile())
	{
		MessageBox("Failed to write temporary batch options file.", "Batch Queue", MB_ICONERROR | MB_OK);
		return;
	}

	m_bRunning = TRUE;
	m_bStopAfterCurrent = FALSE;
	m_nRunningIndex = -1;
	m_nBatchTotalTarget = nPending;
	m_nBatchCompletedCount = 0;
	m_nBatchDoneCount = 0;
	m_nBatchFailCount = 0;
	m_bHadAnyFailure = FALSE;
	m_dwBatchStartTick = GetTickCount();

	OpenBatchSessionLog();

	AppendLogLine("========================================", RGB(80, 80, 80));
	CString sHeader;
	sHeader.Format("Starting batch compile: %d map(s)", m_nBatchTotalTarget);
	AppendLogLine(sHeader, RGB(0, 60, 140));
	if(!m_sActiveBatchLogDir.IsEmpty())
	{
		CString sLogNote;
		sLogNote.Format("Batch log folder: %s", (const char*)m_sActiveBatchLogDir);
		AppendLogLine(sLogNote, RGB(80, 80, 80));
	}

	UpdateButtonStates();
	UpdateOverallProgress();

	if(!LaunchNextPendingItem())
	{
		FinishBatchRun(true);
	}
}

void CBatchQueueDlg::OnButtonStopAfter()
{
	if(!m_bRunning || m_bStopAfterCurrent)
		return;

	m_bStopAfterCurrent = TRUE;
	AppendLogLine("Stop requested: will pause queue after current map finishes.", RGB(180, 100, 0));
	UpdateButtonStates();
}

void CBatchQueueDlg::OnButtonAbort()
{
	if(!m_bRunning)
		return;

	KillTimer(BATCH_TIMER_ID);

	if(m_hChildProcess != NULL)
	{
		::TerminateProcess(m_hChildProcess, 1);
		::WaitForSingleObject(m_hChildProcess, 2000);
		CloseActiveChildHandle();
	}

	if(m_nRunningIndex >= 0 && m_nRunningIndex < (int)m_aItems.size())
	{
		m_aItems[m_nRunningIndex].eStatus = BATCH_STATUS_CANCELLED;
		m_aItems[m_nRunningIndex].dwElapsedMs = GetTickCount() - m_dwItemStartTick;
		m_aItems[m_nRunningIndex].sStatusDetail = "Cancelled";
		UpdateQueueRow(m_nRunningIndex);
	}

	AppendLogLine("Queue aborted by user.", RGB(180, 0, 0));
	FinishBatchRun(true);
}

bool CBatchQueueDlg::LaunchNextPendingItem()
{
	int nNextIdx = -1;
	for(size_t i = 0; i < m_aItems.size(); ++i)
	{
		if(m_aItems[i].eStatus == BATCH_STATUS_PENDING)
		{
			nNextIdx = (int)i;
			break;
		}
	}

	if(nNextIdx == -1)
		return false;

	SBatchQueueItem& item = m_aItems[nNextIdx];
	CString sOutDir, sOutStem;
	SplitPathDirAndStem(item.sOutputPath, sOutDir, sOutStem);
	EnsureLogDirectoryExists(sOutDir);

	char szExePath[MAX_PATH] = "";
	if(GetModuleFileName(NULL, szExePath, sizeof(szExePath)) == 0)
		return false;

	char szWorkDir[MAX_PATH] = "";
	GetCurrentDirectory(sizeof(szWorkDir), szWorkDir);

	CString sCmdLine;
	sCmdLine.Format("%s -SkipPropDlg -NoPauseWhenDone -BatchParentHwnd 0x%08lX -LoadOptions %s -file %s -OutFile %s",
		(const char*)FormatEscapedCommandArg(szExePath),
		(unsigned long)(uintptr_t)GetSafeHwnd(),
		(const char*)FormatEscapedCommandArg(m_sTempOptPath),
		(const char*)FormatEscapedCommandArg(item.sInputPath),
		(const char*)FormatEscapedCommandArg(item.sOutputPath));

	if(!m_sActiveBatchLogDir.IsEmpty())
	{
		CString sPrefix;
		sPrefix.Format("%02d_", nNextIdx + 1);
		sCmdLine += " -BatchLogDir ";
		sCmdLine += FormatEscapedCommandArg(m_sActiveBatchLogDir);
		sCmdLine += " -BatchLogPrefix ";
		sCmdLine += FormatEscapedCommandArg(sPrefix);
	}

	if(!m_sPackerDir.IsEmpty())
	{
		sCmdLine += " -PackerDir ";
		sCmdLine += FormatEscapedCommandArg(m_sPackerDir);
	}

	STARTUPINFO si;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;

	PROCESS_INFORMATION pi;
	ZeroMemory(&pi, sizeof(pi));

	std::vector<char> aCmdBuf(sCmdLine.GetLength() + 1, 0);
	memcpy(&aCmdBuf[0], (const char*)sCmdLine, sCmdLine.GetLength());

	if(!CreateProcess(szExePath, &aCmdBuf[0], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, szWorkDir, &si, &pi))
	{
		DWORD dwErr = GetLastError();
		item.eStatus = BATCH_STATUS_FAILED;
		item.dwExitCode = dwErr;
		item.sStatusDetail.Format("Launch err %lu", (unsigned long)dwErr);
		UpdateQueueRow(nNextIdx);
		++m_nBatchCompletedCount;
		++m_nBatchFailCount;
		m_bHadAnyFailure = TRUE;

		CString sErrMsg;
		sErrMsg.Format("[ERROR] Failed to launch worker for %s (Win32 error %lu)",
			(const char*)item.sInputPath, (unsigned long)dwErr);
		AppendLogLine(sErrMsg, RGB(190, 0, 0));
		return false;
	}

	CloseHandle(pi.hThread);
	m_hChildProcess = pi.hProcess;
	m_dwActiveChildPid = pi.dwProcessId;
	m_nRunningIndex = nNextIdx;
	m_dwItemStartTick = GetTickCount();
	m_dwLastShownSec = 0;
	m_sCurrentTask = "Initializing";
	m_sCurrentSubTask.Empty();
	m_fCurrentFileProgress = 0.0f;

	item.eStatus = BATCH_STATUS_RUNNING;
	item.sStatusDetail = "Packing... (0s)";
	UpdateQueueRow(nNextIdx);

	CListCtrl* pList = (CListCtrl*)GetDlgItem(IDC_LIST_BATCH_QUEUE);
	if(pList)
		pList->EnsureVisible(nNextIdx, FALSE);

	CProgressCtrl* pFileProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_FILE);
	if(pFileProg)
		pFileProg->SetPos(0);

	CString sInDir, sInStem;
	SplitPathDirAndStem(item.sInputPath, sInDir, sInStem);
	CString sTaskText;
	sTaskText.Format("Current: %s - Initializing", (const char*)sInStem);
	SetDlgItemText(IDC_STATIC_BATCH_CUR_TASK, sTaskText);

	CString sStartMsg;
	sStartMsg.Format("[%d/%d] %s -> %s",
		m_nBatchCompletedCount + 1,
		m_nBatchTotalTarget,
		(const char*)item.sInputPath,
		(const char*)item.sOutputPath);
	AppendLogLine(sStartMsg, RGB(0, 70, 160));

	UpdateOverallProgress();
	SetTimer(BATCH_TIMER_ID, 50, NULL);
	return true;
}

void CBatchQueueDlg::OnTimer(UINT nIDEvent)
{
	if(nIDEvent == BATCH_TIMER_ID)
	{
		KillTimer(BATCH_TIMER_ID);

		if(!m_bRunning || m_hChildProcess == NULL)
			return;

		DWORD dwWait = ::WaitForSingleObject(m_hChildProcess, 0);
		if(dwWait == WAIT_OBJECT_0)
		{
			DWORD dwExitCode = 0;
			GetExitCodeProcess(m_hChildProcess, &dwExitCode);
			CloseActiveChildHandle();

			const DWORD dwElapsed = GetTickCount() - m_dwItemStartTick;
			if(m_nRunningIndex >= 0 && m_nRunningIndex < (int)m_aItems.size())
			{
				SBatchQueueItem& item = m_aItems[m_nRunningIndex];
				item.dwElapsedMs = dwElapsed;
				item.dwExitCode = dwExitCode;

				if(dwExitCode == 0)
				{
					item.eStatus = BATCH_STATUS_DONE;
					item.sStatusDetail.Format("Done (%s)", (const char*)FormatDuration(dwElapsed));
					++m_nBatchDoneCount;

					CString sOkLine;
					sOkLine.Format("[DONE] %s (%s)", (const char*)item.sOutputPath, (const char*)FormatDuration(dwElapsed));
					AppendLogLine(sOkLine, RGB(0, 128, 0));
				}
				else
				{
					item.eStatus = BATCH_STATUS_FAILED;
					item.sStatusDetail.Format("Failed (code %lu)", (unsigned long)dwExitCode);
					++m_nBatchFailCount;
					m_bHadAnyFailure = TRUE;

					CString sFailLine;
					sFailLine.Format("[FAILED] %s (exit code %lu, %s)",
						(const char*)item.sInputPath, (unsigned long)dwExitCode, (const char*)FormatDuration(dwElapsed));
					AppendLogLine(sFailLine, RGB(190, 0, 0));
				}

				UpdateQueueRow(m_nRunningIndex);
			}

			++m_nBatchCompletedCount;
			m_fCurrentFileProgress = 0.0f;
			m_nRunningIndex = -1;
			UpdateOverallProgress();

			const bool bContinueOnError = (IsDlgButtonChecked(IDC_CHECK_CONTINUE_ON_ERROR) == BST_CHECKED);
			if(m_bStopAfterCurrent || (dwExitCode != 0 && !bContinueOnError))
			{
				if(dwExitCode != 0 && !bContinueOnError)
					AppendLogLine("Batch stopped due to error ('Skip errors' is unchecked).", RGB(190, 0, 0));
				FinishBatchRun(false);
				return;
			}

			// Start next pending item (keep trying if one fails to launch and Skip errors is checked)
			while(true)
			{
				if(LaunchNextPendingItem())
					return;

				if(!bContinueOnError)
				{
					FinishBatchRun(false);
					return;
				}

				bool bAnyMorePending = false;
				for(size_t i = 0; i < m_aItems.size(); ++i)
				{
					if(m_aItems[i].eStatus == BATCH_STATUS_PENDING)
					{
						bAnyMorePending = true;
						break;
					}
				}
				if(!bAnyMorePending)
				{
					FinishBatchRun(false);
					return;
				}
			}
		}
		else
		{
			const DWORD dwSec = (GetTickCount() - m_dwItemStartTick) / 1000;
			if(dwSec != m_dwLastShownSec && m_nRunningIndex >= 0 && m_nRunningIndex < (int)m_aItems.size())
			{
				m_dwLastShownSec = dwSec;
				m_aItems[m_nRunningIndex].sStatusDetail.Format("Packing... (%lus)", (unsigned long)dwSec);
				UpdateQueueRow(m_nRunningIndex);
			}
			SetTimer(BATCH_TIMER_ID, 50, NULL);
		}
	}

	CDialog::OnTimer(nIDEvent);
}

void CBatchQueueDlg::FinishBatchRun(bool bAborted)
{
	m_bRunning = FALSE;
	m_bStopAfterCurrent = FALSE;
	m_nRunningIndex = -1;
	m_fCurrentFileProgress = 0.0f;
	CloseActiveChildHandle();
	DeleteTempOptionsFile();

	CProgressCtrl* pFileProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_FILE);
	if(pFileProg)
		pFileProg->SetPos(bAborted ? 0 : 1000);

	const DWORD dwTotalMs = GetTickCount() - m_dwBatchStartTick;
	CString sDoneTitle;
	sDoneTitle.Format("%s - Batch Queue (Done: %d, Failed: %d)",
		(const char*)m_sPackerName, m_nBatchDoneCount, m_nBatchFailCount);
	SetWindowText(sDoneTitle);
	SetDlgItemText(IDC_STATIC_BATCH_CUR_TASK, bAborted ? "Current: Stopped" : "Current: Finished");

	CString sSummary;
	sSummary.Format("Batch %s: %d succeeded, %d failed, total time %s.",
		bAborted ? "stopped" : "completed",
		m_nBatchDoneCount, m_nBatchFailCount, (const char*)FormatDuration(dwTotalMs));
	AppendLogLine(sSummary, (m_nBatchFailCount > 0 || bAborted) ? RGB(180, 90, 0) : RGB(0, 128, 0));

	CloseBatchSessionLog(bAborted);

	UpdateOverallProgress();
	UpdateButtonStates();

	if(!bAborted)
	{
		PlaySound("Default", NULL, SND_ASYNC | SND_NOWAIT | SND_NOSTOP);
		if(m_bAutoCloseWhenDone)
			EndDialog(IDOK);
	}
}

LRESULT CBatchQueueDlg::OnBatchCopyData(WPARAM wParam, LPARAM lParam)
{
	if(!m_bRunning || m_hChildProcess == NULL || (DWORD)wParam != m_dwActiveChildPid)
		return FALSE;

	const COPYDATASTRUCT* pCds = (const COPYDATASTRUCT*)lParam;
	if(!pCds || !pCds->lpData || pCds->cbData == 0)
		return TRUE;

	CString sMapStem = "Map";
	if(m_nRunningIndex >= 0 && m_nRunningIndex < (int)m_aItems.size())
	{
		CString sDir;
		SplitPathDirAndStem(m_aItems[m_nRunningIndex].sInputPath, sDir, sMapStem);
	}

	switch(pCds->dwData)
	{
	case BATCH_COPYDATA_TASK:
		{
			CString sTask((const char*)pCds->lpData, (int)strnlen((const char*)pCds->lpData, pCds->cbData));
			m_sCurrentTask = sTask;
			m_sCurrentSubTask = sTask;
			m_fCurrentFileProgress = 0.0f;

			CString sLabel;
			sLabel.Format("Current: %s - %s", (const char*)sMapStem, (const char*)m_sCurrentTask);
			SetDlgItemText(IDC_STATIC_BATCH_CUR_TASK, sLabel);
			CProgressCtrl* pFileProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_FILE);
			if(pFileProg)
				pFileProg->SetPos(0);
			UpdateOverallProgress();
		}
		break;

	case BATCH_COPYDATA_SUBTASK:
		{
			CString sSub((const char*)pCds->lpData, (int)strnlen((const char*)pCds->lpData, pCds->cbData));
			m_sCurrentSubTask = sSub;
			CString sLabel;
			sLabel.Format("Current: %s - %s", (const char*)sMapStem, (const char*)m_sCurrentSubTask);
			SetDlgItemText(IDC_STATIC_BATCH_CUR_TASK, sLabel);
		}
		break;

	case BATCH_COPYDATA_PROGRESS:
		if(pCds->cbData >= sizeof(float))
		{
			float fProg = *(const float*)pCds->lpData;
			if(fProg < 0.0f) fProg = 0.0f;
			if(fProg > 100.0f) fProg = 100.0f;
			m_fCurrentFileProgress = fProg;
			CProgressCtrl* pFileProg = (CProgressCtrl*)GetDlgItem(IDC_PROGRESS_BATCH_FILE);
			if(pFileProg)
				pFileProg->SetPos((int)(fProg * 10.0f));
			UpdateOverallProgress();
		}
		break;

	case BATCH_COPYDATA_LOG:
		if(pCds->cbData >= sizeof(SBatchLogPayload))
		{
			const SBatchLogPayload* pPayload = (const SBatchLogPayload*)pCds->lpData;
			char szBuf[sizeof(pPayload->szText) + 1];
			memcpy(szBuf, pPayload->szText, sizeof(pPayload->szText));
			szBuf[sizeof(pPayload->szText)] = '\0';

			COLORREF cr = RGB(30, 30, 30);
			if(pPayload->nSeverity == MSG_CRITICAL || pPayload->nSeverity == MSG_ERROR)
				cr = RGB(190, 0, 0);
			else if(pPayload->nSeverity == MSG_WARNING)
				cr = RGB(180, 100, 0);
			else if(pPayload->nSeverity >= MSG_VERBOSE)
				cr = RGB(110, 110, 110);

			AppendLogLine(CString("  ") + szBuf, cr);
		}
		break;
	}

	return TRUE;
}

void CBatchQueueDlg::AppendLogLine(const CString& sLine, COLORREF crColor)
{
	CString sTrimmed = sLine;
	while(!sTrimmed.IsEmpty() && (sTrimmed[sTrimmed.GetLength() - 1] == '\r' || sTrimmed[sTrimmed.GetLength() - 1] == '\n'))
		sTrimmed = sTrimmed.Left(sTrimmed.GetLength() - 1);

	CString sWithNewline = sTrimmed + "\r\n";
	m_sFullLogText += sWithNewline;

	if(m_pBatchLogFile)
	{
		CString sDiskLine;
		sDiskLine.Format("[%s] %s\r\n", (const char*)BuildLogTimeHMS(), (const char*)sTrimmed);
		fwrite((const char*)sDiskLine, 1, (size_t)sDiskLine.GetLength(), m_pBatchLogFile);
		fflush(m_pBatchLogFile);
	}

	CRichEditCtrl* pLog = (CRichEditCtrl*)GetDlgItem(IDC_EDIT_BATCH_LOG);
	if(!pLog || !::IsWindow(pLog->GetSafeHwnd()))
		return;

	pLog->SetRedraw(FALSE);
	pLog->SetSel(-1, -1);
	long nStart = 0, nEnd = 0;
	pLog->GetSel(nStart, nEnd);
	pLog->ReplaceSel(sWithNewline);
	pLog->SetSel(nStart, -1);

	CHARFORMAT cf;
	ZeroMemory(&cf, sizeof(cf));
	cf.cbSize = sizeof(cf);
	cf.dwMask = CFM_COLOR;
	cf.dwEffects = 0;
	cf.crTextColor = crColor;
	pLog->SetSelectionCharFormat(cf);

	pLog->SetSel(-1, -1);
	pLog->SetRedraw(TRUE);
	pLog->Invalidate(FALSE);
	pLog->SendMessage(WM_VSCROLL, SB_BOTTOM, 0);
}

CString CBatchQueueDlg::FormatDuration(DWORD dwMs) const
{
	const double fSec = (double)dwMs / 1000.0;
	CString sOut;
	if(fSec >= 60.0)
	{
		const int nMin = (int)(fSec / 60.0);
		const double fRem = fSec - (double)nMin * 60.0;
		sOut.Format("%dm %.1fs", nMin, fRem);
	}
	else
	{
		sOut.Format("%.1fs", fSec);
	}
	return sOut;
}

void CBatchQueueDlg::OnOK()
{
	if(!m_bRunning)
		OnButtonStart();
}

void CBatchQueueDlg::OnCancel()
{
	if(m_bRunning)
	{
		int nAns = MessageBox("A batch compile is currently running. Abort the active compile and close?",
			"Batch Queue", MB_YESNO | MB_ICONWARNING);
		if(nAns != IDYES)
			return;

		KillTimer(BATCH_TIMER_ID);
		if(m_hChildProcess != NULL)
		{
			::TerminateProcess(m_hChildProcess, 1);
			::WaitForSingleObject(m_hChildProcess, 2000);
			CloseActiveChildHandle();
		}
		m_bRunning = FALSE;
	}

	CloseBatchSessionLog(true);
	DeleteTempOptionsFile();
	CDialog::OnCancel();
}

void CBatchQueueDlg::OnDestroy()
{
	KillTimer(BATCH_TIMER_ID);
	CloseBatchSessionLog(true);
	CloseActiveChildHandle();
	DeleteTempOptionsFile();
	CDialog::OnDestroy();
}

CString CBatchQueueDlg::ResolveBatchLogRoot() const
{
	CPropertyMgr PropMgr;
	m_pIPacker->RequestUserOptions(&PropMgr);
	LoadPackerUserDefaults(PropMgr, m_sBatchSettings);
	CString sConfigured = PropMgr.GetPropList().GetString("LogDir", "");
	return ResolveWinpackerLogRoot(sConfigured);
}

int CBatchQueueDlg::GetBatchMaxLogs() const
{
	CPropertyMgr PropMgr;
	m_pIPacker->RequestUserOptions(&PropMgr);
	LoadPackerUserDefaults(PropMgr, m_sBatchSettings);
	return (int)(PropMgr.GetPropList().GetReal("MaxLogsPerMap", 20.0f) + 0.5f);
}

void CBatchQueueDlg::OpenBatchSessionLog()
{
	CloseBatchSessionLog(true);

	CString sBatchParent = ResolveBatchLogRoot() + "\\Batch";
	if(!EnsureLogDirectoryExists(sBatchParent))
		return;

	const int nMaxKeep = GetBatchMaxLogs();
	if(nMaxKeep > 0)
		PruneOldLogSubdirs(sBatchParent, nMaxKeep);

	m_sActiveBatchLogDir = CreateUniqueLogSubdir(sBatchParent, BuildLogTimestampStamp());
	if(m_sActiveBatchLogDir.IsEmpty())
		return;

	m_sLastBatchLogDir = m_sActiveBatchLogDir;
	m_sBatchLogFilePath = m_sActiveBatchLogDir + "\\batch_summary.log";

	m_pBatchLogFile = fopen(m_sBatchLogFilePath, "wb");
	if(!m_pBatchLogFile)
		return;

	CString sSummarySettings;
	{
		CPropertyMgr PropMgr;
		m_pIPacker->RequestUserOptions(&PropMgr);
		LoadPackerUserDefaults(PropMgr, m_sBatchSettings);
		sSummarySettings = BuildBatchSettingsSummary(PropMgr, m_sCustomOutDir);
	}

	CString sHeader;
	sHeader.Format(
		"========================================================================\r\n"
		"LithTech WinPacker - Batch Queue Compile Log\r\n"
		"========================================================================\r\n"
		"Started     : %s\r\n"
		"Packer      : %s\r\n"
		"Session Dir : %s\r\n"
		"Output Mode : %s\r\n"
		"Settings    : %s\r\n"
		"Queued Maps : %d\r\n"
		"========================================================================\r\n",
		(const char*)BuildLogTimestampHuman(),
		(const char*)m_sPackerName,
		(const char*)m_sActiveBatchLogDir,
		m_sCustomOutDir.IsEmpty() ? "Auto (.lta dir)" : (const char*)m_sCustomOutDir,
		(const char*)sSummarySettings,
		m_nBatchTotalTarget);

	fwrite((const char*)sHeader, 1, (size_t)sHeader.GetLength(), m_pBatchLogFile);
	fflush(m_pBatchLogFile);
}

void CBatchQueueDlg::CloseBatchSessionLog(bool bAborted)
{
	if(m_pBatchLogFile)
	{
		CString sFooter;
		sFooter.Format(
			"\r\n========================================================================\r\n"
			"Batch Results (%s)\r\n"
			"========================================================================\r\n",
			bAborted ? "STOPPED / ABORTED" : "COMPLETED");
		fwrite((const char*)sFooter, 1, (size_t)sFooter.GetLength(), m_pBatchLogFile);

		for(size_t i = 0; i < m_aItems.size(); ++i)
		{
			const SBatchQueueItem& item = m_aItems[i];
			CString sRow;
			sRow.Format("  [%02d] %-18s | %s -> %s (code %lu)\r\n",
				(int)(i + 1),
				(const char*)FormatStatusText(item),
				(const char*)item.sInputPath,
				(const char*)item.sOutputPath,
				(unsigned long)item.dwExitCode);
			fwrite((const char*)sRow, 1, (size_t)sRow.GetLength(), m_pBatchLogFile);
		}

		CString sTail;
		sTail.Format("Finished    : %s\r\n========================================================================\r\n",
			(const char*)BuildLogTimestampHuman());
		fwrite((const char*)sTail, 1, (size_t)sTail.GetLength(), m_pBatchLogFile);

		fclose(m_pBatchLogFile);
		m_pBatchLogFile = NULL;
	}

	m_sActiveBatchLogDir.Empty();
}
