#ifndef __BATCHQUEUEDLG_H__
#define __BATCHQUEUEDLG_H__

#include <stdio.h>
#include <vector>
#include "propertymgr.h"

class IPackerImpl;

// WM_COPYDATA message IDs sent by headless batch child winpacker.exe instances
#define BATCH_COPYDATA_TASK			1
#define BATCH_COPYDATA_SUBTASK		2
#define BATCH_COPYDATA_PROGRESS		3
#define BATCH_COPYDATA_LOG			4

struct SBatchLogPayload
{
	uint32	nSeverity;
	char	szText[1024];
};

enum EBatchItemStatus
{
	BATCH_STATUS_PENDING = 0,
	BATCH_STATUS_RUNNING,
	BATCH_STATUS_DONE,
	BATCH_STATUS_FAILED,
	BATCH_STATUS_CANCELLED
};

struct SBatchQueueItem
{
	CString				sInputPath;
	CString				sOutputPath;
	EBatchItemStatus	eStatus;
	DWORD				dwElapsedMs;
	DWORD				dwExitCode;
	CString				sStatusDetail;

	SBatchQueueItem() :
		eStatus(BATCH_STATUS_PENDING),
		dwElapsedMs(0),
		dwExitCode(0)
	{
	}
};

class CBatchQueueDlg : public CDialog
{
public:
	CBatchQueueDlg(IPackerImpl* pIPacker, CWnd* pParent = NULL);
	virtual ~CBatchQueueDlg();

	// Configured by CWinpackerApp before DoModal()
	CString					m_sPackerName;
	CString					m_sPackerDir;
	CString					m_sInitialCmdLine;
	CString					m_sPreloadedSettings;
	CString					m_sCustomOutDir;
	std::vector<CString>	m_aInitialFiles;
	BOOL					m_bAutoStart;
	BOOL					m_bAutoCloseWhenDone;
	BOOL					m_bHadAnyFailure;

	enum { IDD = IDD_BATCH_QUEUE_DIALOG };

protected:
	virtual void DoDataExchange(CDataExchange* pDX);
	virtual BOOL OnInitDialog();
	virtual void OnOK();
	virtual void OnCancel();

	afx_msg void OnSize(UINT nType, int cx, int cy);
	afx_msg void OnGetMinMaxInfo(MINMAXINFO* lpMMI);
	afx_msg void OnDropFiles(HDROP hDropInfo);
	afx_msg void OnTimer(UINT nIDEvent);
	afx_msg void OnDestroy();
	afx_msg LRESULT OnBatchCopyData(WPARAM wParam, LPARAM lParam);

	afx_msg void OnButtonSettings();
	afx_msg void OnButtonOutBrowse();
	afx_msg void OnButtonOutAuto();
	afx_msg void OnButtonAddFiles();
	afx_msg void OnButtonAddFolder();
	afx_msg void OnButtonRemove();
	afx_msg void OnButtonMoveUp();
	afx_msg void OnButtonMoveDown();
	afx_msg void OnButtonClearDone();
	afx_msg void OnButtonResetStatus();
	afx_msg void OnButtonSaveLog();
	afx_msg void OnButtonClearLog();
	afx_msg void OnButtonOpenLogs();
	afx_msg void OnButtonStopAfter();
	afx_msg void OnButtonAbort();
	afx_msg void OnButtonStart();
	afx_msg void OnItemChangedList(NMHDR* pNMHDR, LRESULT* pResult);
	afx_msg void OnDblClkList(NMHDR* pNMHDR, LRESULT* pResult);

	DECLARE_MESSAGE_MAP()

private:
	struct SAnchorLayout
	{
		UINT	nCtrlID;
		CRect	rInit;
		bool	bMoveX;
		bool	bSizeX;
		bool	bTopHalfMoveY;
		bool	bTopHalfSizeY;
		bool	bBottomHalfMoveY;
		bool	bBottomHalfSizeY;
		bool	bBottomPinY;
	};

	IPackerImpl*				m_pIPacker;
	HICON						m_hMainIcon;

	CString						m_sBatchSettings;
	std::vector<SBatchQueueItem> m_aItems;

	BOOL						m_bRunning;
	BOOL						m_bStopAfterCurrent;
	int							m_nRunningIndex;
	HANDLE						m_hChildProcess;
	DWORD						m_dwActiveChildPid;
	DWORD						m_dwItemStartTick;
	DWORD						m_dwBatchStartTick;
	DWORD						m_dwLastShownSec;
	CString						m_sTempOptPath;
	CString						m_sCurrentTask;
	CString						m_sCurrentSubTask;
	float						m_fCurrentFileProgress;
	int							m_nBatchTotalTarget;
	int							m_nBatchCompletedCount;
	int							m_nBatchDoneCount;
	int							m_nBatchFailCount;
	CString						m_sFullLogText;

	FILE*						m_pBatchLogFile;
	CString						m_sActiveBatchLogDir;
	CString						m_sLastBatchLogDir;
	CString						m_sBatchLogFilePath;

	CSize						m_szMinWindow;
	int							m_nInitClientW;
	int							m_nInitClientH;
	std::vector<SAnchorLayout>	m_aLayout;

	void	InitLayoutAnchors();
	void	ResizeListColumns();
	void	InitBatchSettings();
	CString	ComputeOutputPathForInput(const CString& sInputPath) const;
	void	RefreshOutputPaths();
	void	RefreshSettingsSummary();
	void	RefreshQueueList();
	void	UpdateQueueRow(int nIndex);
	void	UpdateButtonStates();
	void	UpdateOverallProgress();

	bool	AddQueueFile(const CString& sPath);
	void	CollectWorldFilesInFolder(const CString& sFolder, bool bRecursive, std::vector<CString>& outFiles);
	bool	HasSubfolders(const CString& sFolder) const;

	bool	WriteTempOptionsFile();
	void	DeleteTempOptionsFile();
	bool	LaunchNextPendingItem();
	void	FinishBatchRun(bool bAborted);
	void	CloseActiveChildHandle();

	void	AppendLogLine(const CString& sLine, COLORREF crColor);
	CString	FormatDuration(DWORD dwMs) const;
	CString	ResolveBatchLogRoot() const;
	int		GetBatchMaxLogs() const;
	void	OpenBatchSessionLog();
	void	CloseBatchSessionLog(bool bAborted);
};

#endif
