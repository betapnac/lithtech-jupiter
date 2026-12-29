#include "stdafx.h"
#include "LogPathUtil.h"
#include <shellapi.h>
#include <algorithm>
#include <vector>

namespace
{
	CString NormalizeAndTrimSlashes(const CString& sIn)
	{
		CString s = sIn;
		s.TrimLeft();
		s.TrimRight();
		s.Replace('/', '\\');
		while (s.GetLength() > 1 && s[s.GetLength() - 1] == '\\')
		{
			if (s.GetLength() == 3 && isalpha((unsigned char)s[0]) && s[1] == ':')
				break;
			s = s.Left(s.GetLength() - 1);
		}
		return s;
	}

	CString JoinPathStrings(const CString& sDir, const CString& sChild)
	{
		if (sDir.IsEmpty())
			return sChild;
		if (sChild.IsEmpty())
			return sDir;

		CString sOut = sDir;
		if (sOut[sOut.GetLength() - 1] != '\\')
			sOut += '\\';
		sOut += sChild;
		return sOut;
	}

	bool IsAbsPath(const CString& sPath)
	{
		if (sPath.IsEmpty())
			return false;
		if (sPath.GetLength() >= 2 && isalpha((unsigned char)sPath[0]) && sPath[1] == ':')
			return true;
		if (sPath.GetLength() >= 2 && sPath[0] == '\\' && sPath[1] == '\\')
			return true;
		if (sPath[0] == '\\' || sPath[0] == '/')
			return true;
		return false;
	}

	void DeleteDirectoryTree(const CString& sDir)
	{
		CString sNorm = NormalizeAndTrimSlashes(sDir);
		if (sNorm.IsEmpty())
			return;

		WIN32_FIND_DATAA fd;
		HANDLE hFind = FindFirstFileA(JoinPathStrings(sNorm, "*"), &fd);
		if (hFind != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
					continue;

				CString sItem = JoinPathStrings(sNorm, fd.cFileName);
				if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				{
					DeleteDirectoryTree(sItem);
				}
				else
				{
					SetFileAttributesA(sItem, FILE_ATTRIBUTE_NORMAL);
					DeleteFileA(sItem);
				}
			} while (FindNextFileA(hFind, &fd));

			FindClose(hFind);
		}

		RemoveDirectoryA(sNorm);
	}
}

CString GetWinpackerExeDirectory()
{
	char szExePath[MAX_PATH] = "";
	DWORD nLen = GetModuleFileNameA(NULL, szExePath, sizeof(szExePath));
	if (nLen == 0 || nLen >= sizeof(szExePath))
		return CString(".");

	CString sPath(szExePath);
	sPath.Replace('/', '\\');
	int nSlash = sPath.ReverseFind('\\');
	if (nSlash < 0)
		return CString(".");

	return NormalizeAndTrimSlashes(sPath.Left(nSlash));
}

CString ResolveWinpackerLogRoot(const CString& sConfiguredLogDir)
{
	CString sExeDir = GetWinpackerExeDirectory();
	CString sNorm = NormalizeAndTrimSlashes(sConfiguredLogDir);
	if (sNorm.IsEmpty())
		return JoinPathStrings(sExeDir, "Logs");

	if (IsAbsPath(sNorm))
		return sNorm;

	return JoinPathStrings(sExeDir, sNorm);
}

CString SanitizeLogPathComponent(const CString& sName)
{
	CString sOut;
	for (int i = 0; i < sName.GetLength(); ++i)
	{
		unsigned char ch = (unsigned char)sName[i];
		if (ch < 32 || ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
			ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*')
		{
			sOut += '_';
		}
		else
		{
			sOut += (char)ch;
		}
	}

	while (!sOut.IsEmpty() && (sOut[sOut.GetLength() - 1] == ' ' || sOut[sOut.GetLength() - 1] == '.'))
		sOut = sOut.Left(sOut.GetLength() - 1);

	return sOut.IsEmpty() ? CString("Untitled") : sOut;
}

CString ExtractLogFileStem(const CString& sPath)
{
	CString sNorm = sPath;
	sNorm.Replace('/', '\\');
	int nSlash = sNorm.ReverseFind('\\');
	CString sName = (nSlash >= 0) ? sNorm.Mid(nSlash + 1) : sNorm;
	int nDot = sName.ReverseFind('.');
	if (nDot > 0)
		sName = sName.Left(nDot);
	return SanitizeLogPathComponent(sName);
}

CString BuildLogTimestampStamp()
{
	SYSTEMTIME st;
	GetLocalTime(&st);
	CString s;
	s.Format("%04u-%02u-%02u_%02u-%02u-%02u",
		(unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
		(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
	return s;
}

CString BuildLogTimestampHuman()
{
	SYSTEMTIME st;
	GetLocalTime(&st);
	CString s;
	s.Format("%04u-%02u-%02u %02u:%02u:%02u",
		(unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
		(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
	return s;
}

CString BuildLogTimeHMS()
{
	SYSTEMTIME st;
	GetLocalTime(&st);
	CString s;
	s.Format("%02u:%02u:%02u",
		(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
	return s;
}

bool EnsureLogDirectoryExists(const CString& sDirPath)
{
	if (sDirPath.IsEmpty())
		return true;

	CString sNorm = NormalizeAndTrimSlashes(sDirPath);
	if (sNorm.IsEmpty())
		return true;

	DWORD dwAttr = GetFileAttributesA(sNorm);
	if (dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY))
		return true;

	int nPos = 0;
	if (sNorm.GetLength() >= 2 && sNorm[1] == ':')
	{
		nPos = 3;
	}
	else if (sNorm.GetLength() >= 2 && sNorm[0] == '\\' && sNorm[1] == '\\')
	{
		int nServerSlash = sNorm.Find('\\', 2);
		if (nServerSlash >= 0)
		{
			int nShareSlash = sNorm.Find('\\', nServerSlash + 1);
			nPos = (nShareSlash >= 0) ? (nShareSlash + 1) : sNorm.GetLength();
		}
	}

	while (nPos <= sNorm.GetLength())
	{
		int nSlash = sNorm.Find('\\', nPos);
		CString sSub = (nSlash >= 0) ? sNorm.Left(nSlash) : sNorm;
		if (!sSub.IsEmpty())
		{
			DWORD dwSubAttr = GetFileAttributesA(sSub);
			if (dwSubAttr == INVALID_FILE_ATTRIBUTES)
			{
				if (!CreateDirectoryA(sSub, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
					return false;
			}
		}
		if (nSlash < 0)
			break;
		nPos = nSlash + 1;
	}

	return true;
}

CString CreateUniqueLogSubdir(const CString& sParentDir, const CString& sBaseName)
{
	if (!EnsureLogDirectoryExists(sParentDir))
		return CString("");

	CString sCleanBase = SanitizeLogPathComponent(sBaseName);
	CString sCandidate = JoinPathStrings(sParentDir, sCleanBase);
	if (GetFileAttributesA(sCandidate) == INVALID_FILE_ATTRIBUTES)
	{
		if (EnsureLogDirectoryExists(sCandidate))
			return sCandidate;
		return CString("");
	}

	for (int i = 1; i < 5000; ++i)
	{
		CString sTry;
		sTry.Format("%s_%d", (const char*)sCandidate, i);
		if (GetFileAttributesA(sTry) == INVALID_FILE_ATTRIBUTES)
		{
			if (EnsureLogDirectoryExists(sTry))
				return sTry;
			return CString("");
		}
	}

	return CString("");
}

void PruneOldLogSubdirs(const CString& sParentDir, int nMaxKeep)
{
	if (nMaxKeep <= 0 || sParentDir.IsEmpty())
		return;

	struct SSubDirEntry
	{
		CString		sPath;
		ULONGLONG	uTime;
	};

	WIN32_FIND_DATAA fd;
	HANDLE hFind = FindFirstFileA(JoinPathStrings(sParentDir, "*"), &fd);
	if (hFind == INVALID_HANDLE_VALUE)
		return;

	std::vector<SSubDirEntry> aDirs;
	do
	{
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			continue;
		if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
			continue;

		SSubDirEntry entry;
		entry.sPath = JoinPathStrings(sParentDir, fd.cFileName);
		entry.uTime = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
		aDirs.push_back(entry);
	} while (FindNextFileA(hFind, &fd));

	FindClose(hFind);

	if ((int)aDirs.size() < nMaxKeep)
		return;

	std::sort(aDirs.begin(), aDirs.end(), [](const SSubDirEntry& a, const SSubDirEntry& b) {
		if (a.uTime != b.uTime)
			return a.uTime > b.uTime;
		return a.sPath.CompareNoCase(b.sPath) > 0;
	});

	for (size_t i = (size_t)(nMaxKeep - 1); i < aDirs.size(); ++i)
	{
		DeleteDirectoryTree(aDirs[i].sPath);
	}
}

void OpenLogFolderInExplorer(HWND hWnd, const CString& sPreferredDir, const CString& sFallbackDir)
{
	CString sTarget;
	if (!sPreferredDir.IsEmpty())
	{
		DWORD dwAttr = GetFileAttributesA(sPreferredDir);
		if (dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY))
			sTarget = sPreferredDir;
	}

	if (sTarget.IsEmpty() && !sFallbackDir.IsEmpty())
	{
		EnsureLogDirectoryExists(sFallbackDir);
		DWORD dwAttr = GetFileAttributesA(sFallbackDir);
		if (dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY))
			sTarget = sFallbackDir;
	}

	if (sTarget.IsEmpty())
	{
		CString sDefaultRoot = ResolveWinpackerLogRoot("");
		EnsureLogDirectoryExists(sDefaultRoot);
		sTarget = sDefaultRoot;
	}

	ShellExecuteA(hWnd, "explore", sTarget, NULL, NULL, SW_SHOWNORMAL);
}

bool LaunchDatViewer(HWND hWnd, const CString& sDatPath, const CString& sProjectDir)
{
	if (sDatPath.IsEmpty() || GetFileAttributesA(sDatPath) == INVALID_FILE_ATTRIBUTES)
	{
		MessageBoxA(hWnd, "Compiled .dat file not found yet.", "Preview .dat", MB_OK | MB_ICONWARNING);
		return false;
	}

	CString sExeDir = GetWinpackerExeDirectory();
	CString sViewerExe = JoinPathStrings(sExeDir, "DatViewer.exe");
	if (GetFileAttributesA(sViewerExe) == INVALID_FILE_ATTRIBUTES)
	{
		CString sMsg;
		sMsg.Format("DatViewer.exe was not found in:\r\n%s", (const char*)sExeDir);
		MessageBoxA(hWnd, sMsg, "Preview .dat", MB_OK | MB_ICONERROR);
		return false;
	}

	CString sCmd;
	sCmd.Format("\"%s\" \"%s\"", (const char*)sViewerExe, (const char*)sDatPath);
	if (!sProjectDir.IsEmpty() && GetFileAttributesA(sProjectDir) != INVALID_FILE_ATTRIBUTES)
	{
		CString sProjArg;
		sProjArg.Format(" -proj \"%s\"", (const char*)sProjectDir);
		sCmd += sProjArg;
	}

	STARTUPINFOA si;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi;
	ZeroMemory(&pi, sizeof(pi));

	std::vector<char> cmdBuf((size_t)sCmd.GetLength() + 1u, 0);
	memcpy(&cmdBuf[0], (const char*)sCmd, (size_t)sCmd.GetLength());

	if (!CreateProcessA(sViewerExe, &cmdBuf[0], NULL, NULL, FALSE, 0, NULL, sExeDir, &si, &pi))
	{
		MessageBoxA(hWnd, "Failed to launch DatViewer.exe.", "Preview .dat", MB_OK | MB_ICONERROR);
		return false;
	}

	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}
