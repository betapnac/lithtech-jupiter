#include "bdefs.h"
#include "PreProcLogger.h"
#include "Processing.h"

#include <algorithm>
#include <ctype.h>
#include <vector>

namespace
{
	void NormalizeSlashes(std::string& sPath)
	{
		for (size_t i = 0; i < sPath.size(); ++i)
		{
			if (sPath[i] == '/')
				sPath[i] = '\\';
		}
	}

	std::string TrimWhitespace(const std::string& sIn)
	{
		size_t start = 0;
		while (start < sIn.size() && isspace((unsigned char)sIn[start]))
			++start;

		size_t end = sIn.size();
		while (end > start && isspace((unsigned char)sIn[end - 1]))
			--end;

		return sIn.substr(start, end - start);
	}

	void StripTrailingSlashes(std::string& sPath)
	{
		while (sPath.size() > 1 && sPath[sPath.size() - 1] == '\\')
		{
			// Preserve drive root like "C:\"
			if (sPath.size() == 3 && isalpha((unsigned char)sPath[0]) && sPath[1] == ':')
				break;
			sPath.erase(sPath.size() - 1);
		}
	}

	std::string JoinPath(const std::string& sDir, const std::string& sChild)
	{
		if (sDir.empty())
			return sChild;
		if (sChild.empty())
			return sDir;

		std::string sOut = sDir;
		if (sOut[sOut.size() - 1] != '\\')
			sOut += '\\';
		sOut += sChild;
		return sOut;
	}

	bool IsAbsolutePath(const char* pszPath)
	{
		if (!pszPath || !pszPath[0])
			return false;

		if (isalpha((unsigned char)pszPath[0]) && pszPath[1] == ':')
			return true;

		if ((pszPath[0] == '\\' && pszPath[1] == '\\') || (pszPath[0] == '/' && pszPath[1] == '/'))
			return true;

		if (pszPath[0] == '\\' || pszPath[0] == '/')
			return true;

		return false;
	}

	static int g_LoggerModuleAnchor = 0;

	std::string GetHostExecutableDirectory()
	{
		char szPath[MAX_PATH] = "";
		DWORD nLen = GetModuleFileNameA(NULL, szPath, sizeof(szPath));
		if (nLen == 0 || nLen >= sizeof(szPath))
		{
			szPath[0] = '\0';
			MEMORY_BASIC_INFORMATION mbi;
			if (VirtualQuery(&g_LoggerModuleAnchor, &mbi, sizeof(mbi)) != 0 && mbi.AllocationBase)
			{
				nLen = GetModuleFileNameA((HMODULE)mbi.AllocationBase, szPath, sizeof(szPath));
				if (nLen >= sizeof(szPath))
					szPath[0] = '\0';
			}
		}

		std::string sDir(szPath);
		NormalizeSlashes(sDir);
		size_t nSlash = sDir.rfind('\\');
		if (nSlash != std::string::npos)
		{
			sDir = sDir.substr(0, nSlash);
			StripTrailingSlashes(sDir);
			return sDir;
		}

		return ".";
	}

	std::string ExtractFileStem(const char* pszPath)
	{
		if (!pszPath || !pszPath[0])
			return "Untitled";

		std::string sPath(pszPath);
		NormalizeSlashes(sPath);
		size_t nSlash = sPath.rfind('\\');
		std::string sName = (nSlash != std::string::npos) ? sPath.substr(nSlash + 1) : sPath;
		size_t nDot = sName.rfind('.');
		if (nDot != std::string::npos && nDot > 0)
			sName = sName.substr(0, nDot);

		return sName.empty() ? std::string("Untitled") : sName;
	}

	std::string SanitizePathComponent(const std::string& sIn)
	{
		std::string sOut;
		sOut.reserve(sIn.size());

		for (size_t i = 0; i < sIn.size(); ++i)
		{
			unsigned char ch = (unsigned char)sIn[i];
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

		while (!sOut.empty() && (sOut[sOut.size() - 1] == ' ' || sOut[sOut.size() - 1] == '.'))
			sOut.erase(sOut.size() - 1);

		return sOut.empty() ? std::string("Untitled") : sOut;
	}

	bool EnsureDirectoryTreeExists(const std::string& sDirPath)
	{
		if (sDirPath.empty())
			return true;

		std::string sNorm = sDirPath;
		NormalizeSlashes(sNorm);
		StripTrailingSlashes(sNorm);
		if (sNorm.empty())
			return true;

		DWORD dwAttr = GetFileAttributesA(sNorm.c_str());
		if (dwAttr != INVALID_FILE_ATTRIBUTES && (dwAttr & FILE_ATTRIBUTE_DIRECTORY))
			return true;

		size_t nPos = 0;
		if (sNorm.size() >= 2 && sNorm[1] == ':')
		{
			nPos = 3;
		}
		else if (sNorm.size() >= 2 && sNorm[0] == '\\' && sNorm[1] == '\\')
		{
			// Skip UNC \\server\share prefix
			size_t nServerSlash = sNorm.find('\\', 2);
			if (nServerSlash != std::string::npos)
			{
				size_t nShareSlash = sNorm.find('\\', nServerSlash + 1);
				nPos = (nShareSlash != std::string::npos) ? (nShareSlash + 1) : sNorm.size();
			}
		}

		while (nPos <= sNorm.size())
		{
			size_t nSlash = sNorm.find('\\', nPos);
			std::string sSub = (nSlash != std::string::npos) ? sNorm.substr(0, nSlash) : sNorm;
			if (!sSub.empty())
			{
				DWORD dwSubAttr = GetFileAttributesA(sSub.c_str());
				if (dwSubAttr == INVALID_FILE_ATTRIBUTES)
				{
					if (!CreateDirectoryA(sSub.c_str(), NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
						return false;
				}
			}
			if (nSlash == std::string::npos)
				break;
			nPos = nSlash + 1;
		}

		return true;
	}

	bool FileExistsNoOpen(const std::string& sPath)
	{
		return GetFileAttributesA(sPath.c_str()) != INVALID_FILE_ATTRIBUTES;
	}

	bool EndsWithNoCase(const std::string& sValue, const std::string& sSuffix)
	{
		if (sValue.size() < sSuffix.size())
			return false;
		return _stricmp(sValue.c_str() + (sValue.size() - sSuffix.size()), sSuffix.c_str()) == 0;
	}

	struct SLogRunEntry
	{
		std::string sBaseName;
		ULONGLONG	uWriteTime;
	};

	void PruneOldMapLogRuns(const std::string& sMapLogDir, uint32 nMaxToKeep)
	{
		if (nMaxToKeep == 0)
			return;

		std::string sPattern = JoinPath(sMapLogDir, "*.log");
		WIN32_FIND_DATAA fd;
		HANDLE hFind = FindFirstFileA(sPattern.c_str(), &fd);
		if (hFind == INVALID_HANDLE_VALUE)
			return;

		std::vector<SLogRunEntry> aRuns;
		do
		{
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				continue;

			std::string sFileName(fd.cFileName);
			std::string sBase;
			if (EndsWithNoCase(sFileName, "_error.log"))
				sBase = sFileName.substr(0, sFileName.size() - strlen("_error.log"));
			else if (EndsWithNoCase(sFileName, ".log"))
				sBase = sFileName.substr(0, sFileName.size() - strlen(".log"));
			else
				continue;

			ULONGLONG uTime = ((ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
			bool bMerged = false;
			for (size_t i = 0; i < aRuns.size(); ++i)
			{
				if (_stricmp(aRuns[i].sBaseName.c_str(), sBase.c_str()) == 0)
				{
					if (uTime > aRuns[i].uWriteTime)
						aRuns[i].uWriteTime = uTime;
					bMerged = true;
					break;
				}
			}
			if (!bMerged)
			{
				SLogRunEntry entry;
				entry.sBaseName = sBase;
				entry.uWriteTime = uTime;
				aRuns.push_back(entry);
			}
		} while (FindNextFileA(hFind, &fd));

		FindClose(hFind);

		if (aRuns.size() < (size_t)nMaxToKeep)
			return;

		std::sort(aRuns.begin(), aRuns.end(), [](const SLogRunEntry& a, const SLogRunEntry& b) {
			if (a.uWriteTime != b.uWriteTime)
				return a.uWriteTime > b.uWriteTime;
			return _stricmp(a.sBaseName.c_str(), b.sBaseName.c_str()) > 0;
		});

		const size_t nKeepExisting = (size_t)(nMaxToKeep - 1);
		for (size_t i = nKeepExisting; i < aRuns.size(); ++i)
		{
			std::string sMain = JoinPath(sMapLogDir, aRuns[i].sBaseName + ".log");
			std::string sErr = JoinPath(sMapLogDir, aRuns[i].sBaseName + "_error.log");
			DeleteFileA(sMain.c_str());
			DeleteFileA(sErr.c_str());
		}
	}

	std::string ResolveUniqueLogBase(const std::string& sDir, const std::string& sBaseStem)
	{
		std::string sCandidate = JoinPath(sDir, sBaseStem);
		if (!FileExistsNoOpen(sCandidate + ".log") && !FileExistsNoOpen(sCandidate + "_error.log"))
			return sCandidate;

		char szSuffix[32];
		for (uint32 i = 1; i < 5000; ++i)
		{
			LTSNPrintF(szSuffix, sizeof(szSuffix), "_%u", i);
			std::string sTry = sCandidate + szSuffix;
			if (!FileExistsNoOpen(sTry + ".log") && !FileExistsNoOpen(sTry + "_error.log"))
				return sTry;
		}

		return sCandidate;
	}

	std::string FormatDateTimeCompact()
	{
		SYSTEMTIME st;
		GetLocalTime(&st);
		char szBuf[64];
		LTSNPrintF(szBuf, sizeof(szBuf), "%04u-%02u-%02u_%02u-%02u-%02u",
			(unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
			(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
		return std::string(szBuf);
	}

	std::string FormatDateTimeHuman()
	{
		SYSTEMTIME st;
		GetLocalTime(&st);
		char szBuf[64];
		LTSNPrintF(szBuf, sizeof(szBuf), "%04u-%02u-%02u %02u:%02u:%02u",
			(unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
			(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
		return std::string(szBuf);
	}

	std::string FormatTimeMillis()
	{
		SYSTEMTIME st;
		GetLocalTime(&st);
		char szBuf[32];
		LTSNPrintF(szBuf, sizeof(szBuf), "%02u:%02u:%02u.%03u",
			(unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond, (unsigned)st.wMilliseconds);
		return std::string(szBuf);
	}

	std::string BuildOptionsSummary(const CProcessorGlobs* pGlobs)
	{
		if (!pGlobs)
			return "";

		char szBuf[512];
		if (pGlobs->m_bObjectsOnly)
		{
			LTSNPrintF(szBuf, sizeof(szBuf),
				"ObjectsOnly=Yes | IgnoreHidden=%s | IgnoreFrozen=%s | Threads=%u",
				pGlobs->m_bIgnoreHidden ? "Yes" : "No",
				pGlobs->m_bIgnoreFrozen ? "Yes" : "No",
				pGlobs->m_nThreads);
		}
		else if (!pGlobs->m_bLight)
		{
			LTSNPrintF(szBuf, sizeof(szBuf),
				"Lighting=Off | IgnoreHidden=%s | IgnoreFrozen=%s | CenterWorld=%s | Threads=%u",
				pGlobs->m_bIgnoreHidden ? "Yes" : "No",
				pGlobs->m_bIgnoreFrozen ? "Yes" : "No",
				pGlobs->m_bCenterWorldAroundOrigin ? "Yes" : "No",
				pGlobs->m_nThreads);
		}
		else
		{
			LTSNPrintF(szBuf, sizeof(szBuf),
				"Lighting=On | GPU=%s | Shadows=%s | VertexOnly=%s | SuperSample=%s (%ux) | Threads=%u",
				pGlobs->m_bUseGPU ? "Yes" : "No",
				pGlobs->m_bShadows ? "Yes" : "No",
				pGlobs->m_bVerticesOnly ? "Yes" : "No",
				pGlobs->m_bLMSuperSample ? "Yes" : "No",
				pGlobs->m_nLMNumSamplesOnSide,
				pGlobs->m_nThreads);
		}

		return std::string(szBuf);
	}
}

CPreProcLogger::CPreProcLogger() :
	m_bCSReady(false),
	m_bOpened(false),
	m_bLogFile(false),
	m_bErrorLog(false),
	m_bBatchMode(false),
	m_nMaxLogsPerMap(20),
	m_pLogFile(NULL),
	m_pErrorLogFile(NULL),
	m_nWarningCount(0),
	m_nErrorCount(0)
{
	InitializeCriticalSection(&m_CS);
	m_bCSReady = true;
}

CPreProcLogger::~CPreProcLogger()
{
	if (m_bOpened)
	{
		Close(false, 0.0f, NULL);
	}

	if (m_bCSReady)
	{
		DeleteCriticalSection(&m_CS);
		m_bCSReady = false;
	}
}

bool CPreProcLogger::Open(const CProcessorGlobs* pGlobs)
{
	if (!pGlobs)
		return false;

	if (m_bCSReady)
		EnterCriticalSection(&m_CS);

	if (m_pLogFile)
	{
		fclose(m_pLogFile);
		m_pLogFile = NULL;
	}
	if (m_pErrorLogFile)
	{
		fclose(m_pErrorLogFile);
		m_pErrorLogFile = NULL;
	}

	m_bOpened = true;
	m_bLogFile = pGlobs->m_bLogFile;
	m_bErrorLog = pGlobs->m_bErrorLog;
	m_nMaxLogsPerMap = pGlobs->m_nMaxLogsPerMap;
	m_nWarningCount = 0;
	m_nErrorCount = 0;
	m_sCurrentTask.clear();
	m_sCurrentSubTask.clear();
	m_sErrorLogLastTask.clear();

	m_sInputFile = pGlobs->m_InputFile;
	m_sOutputFile = pGlobs->m_OutputFile;
	m_sProjectDir = pGlobs->m_ProjectDir;
	m_sOptionsLine = BuildOptionsSummary(pGlobs);

	const std::string sMapStem = SanitizePathComponent(ExtractFileStem(pGlobs->m_InputFile));

	// Check if invoked inside a Batch Queue worker session
	char szBatchDir[MAX_PATH] = "";
	DWORD nBatchDirLen = GetEnvironmentVariableA("LT_PACKER_BATCH_LOG_DIR", szBatchDir, sizeof(szBatchDir));
	if (nBatchDirLen > 0 && nBatchDirLen < sizeof(szBatchDir))
	{
		m_bBatchMode = true;
		std::string sBatchDir = TrimWhitespace(szBatchDir);
		NormalizeSlashes(sBatchDir);
		StripTrailingSlashes(sBatchDir);
		m_sLogDir = sBatchDir;

		char szBatchPrefix[64] = "";
		DWORD nPrefixLen = GetEnvironmentVariableA("LT_PACKER_BATCH_ITEM_PREFIX", szBatchPrefix, sizeof(szBatchPrefix));
		std::string sPrefix = (nPrefixLen > 0 && nPrefixLen < sizeof(szBatchPrefix))
			? SanitizePathComponent(TrimWhitespace(szBatchPrefix))
			: std::string("");

		std::string sStem = sPrefix + sMapStem;
		m_sLogBasePath = ResolveUniqueLogBase(m_sLogDir, sStem);
	}
	else
	{
		m_bBatchMode = false;
		const std::string sExeDir = GetHostExecutableDirectory();
		std::string sConfiguredRoot = TrimWhitespace(pGlobs->m_LogDir);
		NormalizeSlashes(sConfiguredRoot);
		StripTrailingSlashes(sConfiguredRoot);

		std::string sLogRoot;
		if (sConfiguredRoot.empty())
		{
			sLogRoot = JoinPath(sExeDir, "Logs");
		}
		else if (IsAbsolutePath(sConfiguredRoot.c_str()))
		{
			sLogRoot = sConfiguredRoot;
		}
		else
		{
			sLogRoot = JoinPath(sExeDir, sConfiguredRoot);
		}

		m_sLogDir = JoinPath(JoinPath(sLogRoot, "Maps"), sMapStem);
		const std::string sStamp = FormatDateTimeCompact();
		m_sLogBasePath = ResolveUniqueLogBase(m_sLogDir, sStamp);
	}

	m_sLogFilePath = m_sLogBasePath + ".log";
	m_sErrorLogPath = m_sLogBasePath + "_error.log";

	bool bMainOpened = true;
	if (m_bLogFile)
	{
		if (EnsureDirectoryTreeExists(m_sLogDir))
		{
			if (!m_bBatchMode)
				PruneOldMapLogRuns(m_sLogDir, m_nMaxLogsPerMap);

			// Re-resolve in case pruning didn't touch anything or ensure uniqueness
			m_pLogFile = fopen(m_sLogFilePath.c_str(), "wb");
			if (m_pLogFile)
			{
				WriteHeader(m_pLogFile, "Compile Log", m_sLogFilePath.c_str());
			}
			else
			{
				bMainOpened = false;
			}
		}
		else
		{
			bMainOpened = false;
		}
	}

	if (m_bCSReady)
		LeaveCriticalSection(&m_CS);

	return bMainOpened;
}

void CPreProcLogger::EnsureInitializedPaths()
{
	if (!m_sLogDir.empty())
		EnsureDirectoryTreeExists(m_sLogDir);
}

bool CPreProcLogger::OpenErrorLogIfNeeded()
{
	if (!m_bErrorLog)
		return false;

	if (m_pErrorLogFile)
		return true;

	EnsureInitializedPaths();
	if (!m_bBatchMode && !m_bLogFile)
		PruneOldMapLogRuns(m_sLogDir, m_nMaxLogsPerMap);

	m_pErrorLogFile = fopen(m_sErrorLogPath.c_str(), "wb");
	if (!m_pErrorLogFile)
		return false;

	WriteHeader(m_pErrorLogFile, "Error & Warning Log", m_sErrorLogPath.c_str());
	return true;
}

void CPreProcLogger::WriteRawLine(FILE* fp, const char* pszText)
{
	if (!fp || !pszText)
		return;

	fwrite(pszText, 1, strlen(pszText), fp);
	fwrite("\r\n", 1, 2, fp);
}

void CPreProcLogger::WriteHeader(FILE* fp, const char* pszTitle, const char* pszFilePath)
{
	if (!fp)
		return;

	char szLine[1024];
	WriteRawLine(fp, "========================================================================");
	LTSNPrintF(szLine, sizeof(szLine), "LithTech WorldPacker - %s", pszTitle ? pszTitle : "Log");
	WriteRawLine(fp, szLine);
	WriteRawLine(fp, "========================================================================");

	LTSNPrintF(szLine, sizeof(szLine), "Started     : %s", FormatDateTimeHuman().c_str());
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Input File  : %s", m_sInputFile.c_str());
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Output File : %s", m_sOutputFile.c_str());
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Project Dir : %s", m_sProjectDir.c_str());
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Mode        : %s", m_bBatchMode ? "Batch Queue Worker" : "Single Map");
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Log File    : %s", pszFilePath ? pszFilePath : "");
	WriteRawLine(fp, szLine);
	if (!m_sOptionsLine.empty())
	{
		LTSNPrintF(szLine, sizeof(szLine), "Options     : %s", m_sOptionsLine.c_str());
		WriteRawLine(fp, szLine);
	}
	WriteRawLine(fp, "========================================================================");
	fflush(fp);
}

void CPreProcLogger::WriteFooter(FILE* fp, bool bSucceeded, float fElapsedSec, const CProcessorGlobs* pGlobs)
{
	if (!fp)
		return;

	char szLine[512];
	WriteRawLine(fp, "========================================================================");
	WriteRawLine(fp, "Compile Summary");
	WriteRawLine(fp, "========================================================================");
	LTSNPrintF(szLine, sizeof(szLine), "Result      : %s", bSucceeded ? "SUCCEEDED" : "FAILED");
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Duration    : %.2f s (%.2f min)", fElapsedSec, fElapsedSec / 60.0f);
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Warnings    : %u", m_nWarningCount);
	WriteRawLine(fp, szLine);
	LTSNPrintF(szLine, sizeof(szLine), "Errors      : %u", m_nErrorCount);
	WriteRawLine(fp, szLine);

	if (pGlobs && bSucceeded)
	{
		LTSNPrintF(szLine, sizeof(szLine), "Geometry In : %u polies, %u vertices, %u objects",
			pGlobs->m_nInputPolies, pGlobs->m_nInputVertices, pGlobs->m_nInputObjects);
		WriteRawLine(fp, szLine);
		LTSNPrintF(szLine, sizeof(szLine), "Geometry Out: %u polies, %u vertices, tree depth %u",
			pGlobs->m_nOutputPolies, pGlobs->m_nOutputVertices, pGlobs->m_TreeDepth);
		WriteRawLine(fp, szLine);
		LTSNPrintF(szLine, sizeof(szLine), "Lightmap Mem: %u KB",
			(pGlobs->m_LMDataSize + 512) / 1024);
		WriteRawLine(fp, szLine);
	}

	LTSNPrintF(szLine, sizeof(szLine), "Finished    : %s", FormatDateTimeHuman().c_str());
	WriteRawLine(fp, szLine);
	WriteRawLine(fp, "========================================================================");
	fflush(fp);
}

void CPreProcLogger::SetTask(const char* pszTaskName)
{
	if (!pszTaskName)
		return;

	if (m_bCSReady)
		EnterCriticalSection(&m_CS);

	if (m_bOpened && _stricmp(m_sCurrentTask.c_str(), pszTaskName) != 0)
	{
		m_sCurrentTask = pszTaskName;
		m_sCurrentSubTask = pszTaskName;

		char szLine[512];
		LTSNPrintF(szLine, sizeof(szLine), "[%s] --- [Task: %s] ---",
			FormatTimeMillis().c_str(), pszTaskName);

		if (m_pLogFile)
		{
			WriteRawLine(m_pLogFile, szLine);
			fflush(m_pLogFile);
		}
	}

	if (m_bCSReady)
		LeaveCriticalSection(&m_CS);
}

void CPreProcLogger::SetSubTask(const char* pszSubTaskName)
{
	if (!pszSubTaskName)
		return;

	if (m_bCSReady)
		EnterCriticalSection(&m_CS);

	if (m_bOpened && _stricmp(m_sCurrentSubTask.c_str(), pszSubTaskName) != 0)
	{
		m_sCurrentSubTask = pszSubTaskName;

		if (m_pLogFile)
		{
			char szLine[512];
			LTSNPrintF(szLine, sizeof(szLine), "[%s] [SUBTASK] %s",
				FormatTimeMillis().c_str(), pszSubTaskName);
			WriteRawLine(m_pLogFile, szLine);
			fflush(m_pLogFile);
		}
	}

	if (m_bCSReady)
		LeaveCriticalSection(&m_CS);
}

void CPreProcLogger::Log(EStatusTextType eType, const char* pszRawMessage)
{
	if (!pszRawMessage)
		return;

	if (m_bCSReady)
		EnterCriticalSection(&m_CS);

	if (m_bOpened)
	{
		const char* pszTag = "INFO ";
		bool bIsIssue = false;

		switch (eType)
		{
		case eST_Error:
			pszTag = "ERROR";
			bIsIssue = true;
			++m_nErrorCount;
			break;
		case eST_Warning:
			pszTag = "WARN ";
			bIsIssue = true;
			++m_nWarningCount;
			break;
		default:
			pszTag = "INFO ";
			break;
		}

		if (m_pLogFile || (bIsIssue && m_bErrorLog))
		{
			const std::string sTime = FormatTimeMillis();
			char szFormatted[1280];
			LTSNPrintF(szFormatted, sizeof(szFormatted), "[%s] [%s] %s",
				sTime.c_str(), pszTag, pszRawMessage);

			if (m_pLogFile)
			{
				WriteRawLine(m_pLogFile, szFormatted);
				fflush(m_pLogFile);
			}

			if (bIsIssue && OpenErrorLogIfNeeded())
			{
				if (!m_sCurrentTask.empty() && _stricmp(m_sErrorLogLastTask.c_str(), m_sCurrentTask.c_str()) != 0)
				{
					m_sErrorLogLastTask = m_sCurrentTask;
					char szTaskLine[512];
					LTSNPrintF(szTaskLine, sizeof(szTaskLine), "[%s] --- [Task: %s] ---",
						sTime.c_str(), m_sCurrentTask.c_str());
					WriteRawLine(m_pErrorLogFile, szTaskLine);
				}
				WriteRawLine(m_pErrorLogFile, szFormatted);
				fflush(m_pErrorLogFile);
			}
		}
	}

	if (m_bCSReady)
		LeaveCriticalSection(&m_CS);
}

void CPreProcLogger::Close(bool bSucceeded, float fElapsedSec, const CProcessorGlobs* pGlobs)
{
	if (m_bCSReady)
		EnterCriticalSection(&m_CS);

	if (m_pLogFile)
	{
		WriteFooter(m_pLogFile, bSucceeded, fElapsedSec, pGlobs);
		fclose(m_pLogFile);
		m_pLogFile = NULL;
	}

	if (m_pErrorLogFile)
	{
		WriteFooter(m_pErrorLogFile, bSucceeded, fElapsedSec, pGlobs);
		fclose(m_pErrorLogFile);
		m_pErrorLogFile = NULL;
	}

	m_bOpened = false;

	if (m_bCSReady)
		LeaveCriticalSection(&m_CS);
}

bool CPreProcLogger::HasLogFile() const
{
	return m_pLogFile != NULL;
}

bool CPreProcLogger::HasErrorLogFile() const
{
	return m_pErrorLogFile != NULL;
}
