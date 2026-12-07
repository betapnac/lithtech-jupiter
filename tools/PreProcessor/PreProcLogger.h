#ifndef __PREPROCLOGGER_H__
#define __PREPROCLOGGER_H__

#include <stdio.h>
#include <string>

class CProcessorGlobs;
enum EStatusTextType;

// Thread-safe structured file logger for WorldPacker.dll.
// Organizes logs into <LogRoot>\Maps\<MapName>\<Timestamp>.log (single compiles)
// or <BatchSessionDir>\<Prefix><MapName>.log (batch queue workers), with optional
// lazy error/warning logs and per-map log rotation.
class CPreProcLogger
{
public:
	CPreProcLogger();
	~CPreProcLogger();

	// Configures log paths for this compile run and opens the main compile log if enabled.
	bool Open(const CProcessorGlobs* pGlobs);

	// Writes the compile summary footer and closes any open log streams.
	void Close(bool bSucceeded, float fElapsedSec, const CProcessorGlobs* pGlobs);

	// Tracks the active processing task/subtask and emits section markers to open logs.
	void SetTask(const char* pszTaskName);
	void SetSubTask(const char* pszSubTaskName);

	// Thread-safely formats and writes a status line to the main log and (if warning/error) error log.
	void Log(EStatusTextType eType, const char* pszRawMessage);

	bool HasLogFile() const;
	bool HasErrorLogFile() const;
	const char* GetLogFilePath() const { return m_sLogFilePath.c_str(); }
	const char* GetErrorLogPath() const { return m_sErrorLogPath.c_str(); }
	const char* GetLogDirectory() const { return m_sLogDir.c_str(); }

private:
	CPreProcLogger(const CPreProcLogger&);
	CPreProcLogger& operator=(const CPreProcLogger&);

	void EnsureInitializedPaths();
	void WriteHeader(FILE* fp, const char* pszTitle, const char* pszFilePath);
	void WriteFooter(FILE* fp, bool bSucceeded, float fElapsedSec, const CProcessorGlobs* pGlobs);
	void WriteRawLine(FILE* fp, const char* pszText);
	bool OpenErrorLogIfNeeded();

	CRITICAL_SECTION	m_CS;
	bool				m_bCSReady;
	bool				m_bOpened;

	bool				m_bLogFile;
	bool				m_bErrorLog;
	bool				m_bBatchMode;
	uint32				m_nMaxLogsPerMap;

	FILE*				m_pLogFile;
	FILE*				m_pErrorLogFile;

	std::string			m_sLogDir;
	std::string			m_sLogBasePath;
	std::string			m_sLogFilePath;
	std::string			m_sErrorLogPath;

	std::string			m_sInputFile;
	std::string			m_sOutputFile;
	std::string			m_sProjectDir;
	std::string			m_sOptionsLine;

	std::string			m_sCurrentTask;
	std::string			m_sCurrentSubTask;
	std::string			m_sErrorLogLastTask;

	uint32				m_nWarningCount;
	uint32				m_nErrorCount;
};

#endif // __PREPROCLOGGER_H__
