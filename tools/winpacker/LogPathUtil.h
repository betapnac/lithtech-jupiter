#ifndef __LOGPATHUTIL_H__
#define __LOGPATHUTIL_H__

// Shared log path resolution, directory creation, rotation, and Explorer helpers for winpacker.exe.
CString GetWinpackerExeDirectory();
CString ResolveWinpackerLogRoot(const CString& sConfiguredLogDir);
CString SanitizeLogPathComponent(const CString& sName);
CString ExtractLogFileStem(const CString& sPath);
CString BuildLogTimestampStamp();
CString BuildLogTimestampHuman();
CString BuildLogTimeHMS();

bool	EnsureLogDirectoryExists(const CString& sDirPath);
CString	CreateUniqueLogSubdir(const CString& sParentDir, const CString& sBaseName);
void	PruneOldLogSubdirs(const CString& sParentDir, int nMaxKeep);
void	OpenLogFolderInExplorer(HWND hWnd, const CString& sPreferredDir, const CString& sFallbackDir);
bool	LaunchDatViewer(HWND hWnd, const CString& sDatPath, const CString& sProjectDir);

#endif // __LOGPATHUTIL_H__
