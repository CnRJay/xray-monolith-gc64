#include "stdafx.h"

#include "resource.h"
#include "log.h"
#include "TimeUtils.h"

#include "profiler.h"
#include "string_concatenations.h"

static xrLogger* theLogger = nullptr;
XRCORE_API xr_queue <xrLogger::LogRecord>* xrLogger::logData;

xr_string FormatString(LPCSTR fmt, ...)
{
	va_list mark;
	string2048 buf;
	va_start(mark, fmt);
	int sz = _vsnprintf(buf, sizeof(buf) - 1, fmt, mark);
	buf[sizeof(buf) - 1] = 0;
	va_end(mark);
	if (sz) return xr_string(buf);
	return xr_string("");
}

// Timestamp flag and helpers
BOOL logTimestamps = FALSE;
enum Console_mark;
extern bool is_console_mark(Console_mark type);

void Log(const char* s)
{
    theLogger->SimpleMessage(s);
}

void Msg(const char *format, ...)
{
	if (!format)
		return;

	va_list		mark;
	va_start	(mark, format );
	theLogger->Msg(format, mark);
    va_end		(mark);
}

void Log(const char* msg, const char* dop)
{
	if (!msg)
		return;

	if (!dop)
	{
		Log(msg);
		return;
	}

	u32 buffer_size = (xr_strlen(msg) + 1 + xr_strlen(dop) + 1) * sizeof(char);
	PSTR buf = (PSTR)_alloca(buffer_size);
	strconcat(buffer_size, buf, msg, " ", dop);
	Log(buf);
}

void Log(const char* msg, u32 dop)
{
	if (!msg)
		return;

	u32 buffer_size = (xr_strlen(msg) + 1 + 10 + 1) * sizeof(char);
	PSTR buf = (PSTR)_alloca(buffer_size);

	xr_sprintf(buf, buffer_size, "%s %d", msg, dop);
	Log(buf);
}

void Log(const char* msg, int dop)
{
	if (!msg)
		return;

	u32 buffer_size = (xr_strlen(msg) + 1 + 11 + 1) * sizeof(char);
	PSTR buf = (PSTR)_alloca(buffer_size);

	xr_sprintf(buf, buffer_size, "%s %i", msg, dop);
	Log(buf);
}

void Log(const char* msg, float dop)
{
	if (!msg)
		return;

	// actually, float string representation should be no more, than 40 characters,
	// but we will count with slight overhead
	u32 buffer_size = (xr_strlen(msg) + 1 + 64 + 1) * sizeof(char);
	PSTR buf = (PSTR)_alloca(buffer_size);

	xr_sprintf(buf, buffer_size, "%s %f", msg, dop);
	Log(buf);
}

void Log (const char *msg, const Fvector &dop)
{
	if (!msg)
		return;

	u32 buffer_size = (xr_strlen(msg) + 2 + 3 * (64 + 1) + 1) * sizeof(char);
	char* buf = (char*)_alloca(buffer_size);

	xr_sprintf(buf, buffer_size, "%s (%f,%f,%f)", msg, VPUSH(dop));
	Log(buf);
}

void Log(const char* msg, const Fmatrix& dop)
{
	if (!msg)
		return;

	u32	buffer_size = (xr_strlen(msg) + 2 + 4 * (4 * (64 + 1) + 1) + 1) * sizeof(char);
	char* buf = (char*)_alloca(buffer_size);

	xr_sprintf(buf, buffer_size, "%s:\n%f,%f,%f,%f\n%f,%f,%f,%f\n%f,%f,%f,%f\n%f,%f,%f,%f\n",
		msg,
		dop.i.x, dop.i.y, dop.i.z, dop._14_,
		dop.j.x, dop.j.y, dop.j.z, dop._24_,
		dop.k.x, dop.k.y, dop.k.z, dop._34_,
		dop.c.x, dop.c.y, dop.c.z, dop._44_
	);
	Log(buf);
}

void LogWinErr(const char* msg, long err_code)
{
	if (!msg)
		return;

	Msg("%s: %s", msg, Debug.error2string(err_code));
}

void xrLogger::Msg(LPCSTR Msg, va_list argList)
{
	if (!Msg)
		return;

	string4096	formattedMessage;
	int MsgSize = _vsnprintf(formattedMessage, sizeof(formattedMessage) - 1, Msg, argList);

	if (MsgSize < 0)
		return;

	formattedMessage[MsgSize] = 0;

	if (IsDebuggerPresent())
	{
		OutputDebugStringA(formattedMessage);
		OutputDebugStringA("\n");
	}

	SimpleMessage(formattedMessage, MsgSize);
}

void xrLogger::PauseLogging()
{
	if (hLogThread)
		ResetEvent(hLogThread);
}

void xrLogger::UnpauseLogging()
{
	if (bImmediateMode.load(std::memory_order_acquire))
		InternalPrintAllRecords();
	else if (hLogThread)
		SetEvent(hLogThread);
}

void xrLogger::SimpleMessage(LPCSTR Message, u32 MessageSize /*= 0*/)
{
	if (!Message)
		return;

	switch (MessageSize)
	{
	case (u32(-1)): return;
	case 0:			MessageSize = xr_strlen(Message); break;
	default:		break;
	}

	xr_string msgToLog = Message;
	if (logTimestamps)
	{
		xr_string t = msgToLog;
		xr_string c = "";
		if (!t.empty() && is_console_mark((Console_mark)t[0]))
		{
            c += t[0];
			c += " ";
			t.erase(0, 1);
		}
		msgToLog = c + "[" + timeInHMSMMM() + "] " + t;
	}

	bool shouldWake = false;
	{
		xrCriticalSectionGuard guard(&logDataGuard);
		if (bIsAlive.load(std::memory_order_acquire))
		{
			logData->emplace(LogRecord(msgToLog.c_str(), (u32)msgToLog.size()));
			shouldWake = true;
		}
	}
	if (shouldWake)
		UnpauseLogging();
}

void xrLogger::OpenLogFile()
{
	static bool isLogOpened = false;
	if (!isLogOpened) {
		theLogger->InternalOpenLogFile();
		isLogOpened = true;
	}
}

const string_path& xrLogger::GetLogPath()
{
	return theLogger->logFileName;
}

void xrLogger::EnableFastDebugLog()
{
	theLogger->bFastDebugLog = true;
}

void LogThreadEntryStartup(void* nullParam)
{
	PROF_THREAD("Logger Thread");
	theLogger->UnpauseLogging();
	theLogger->LogThreadEntry();
}

void xrLogger::InitLog()
{
	if (theLogger == nullptr)
	{
		theLogger = new xrLogger;
		xrLogger::logData = new xr_queue <xrLogger::LogRecord>;
		thread_spawn(LogThreadEntryStartup, "X-Ray Log Thread", 0, nullptr);
	}	
}

void xrLogger::InternalFlushLog()
{
	xrCriticalSectionGuard g(logFlushGuard);
	PROF_EVENT("Log Flush", PROF_CAT(IO))
	if (logFile != nullptr)
	{
		logFile->flush();
	}
}

void xrLogger::FlushLog()
{
	theLogger->bFlushRequested.store(true, std::memory_order_release);
	theLogger->UnpauseLogging();
}

void xrLogger::SetImmediateMode(bool enable)
{
	if (theLogger == nullptr)
		return;

	theLogger->bImmediateMode.store(enable, std::memory_order_release);
}

void xrLogger::CloseLog()
{
	theLogger->InternalCloseLog();
}

void xrLogger::AddLogCallback(LogCallback logCb)
{
	if (logCb == nullptr)
		return;

	xrCriticalSectionGuard guard(&theLogger->logCallbackGuard);
	theLogger->logCallbackList.push_back(logCb);
}

void xrLogger::RemoveLogCallback(LogCallback logCb)
{
	xrCriticalSectionGuard guard(&theLogger->logCallbackGuard);
	theLogger->logCallbackList.remove(logCb);
}

void xrLogger::InternalCloseLog()
{
	if (!bIsAlive.load(std::memory_order_acquire))
		return;

	SimpleMessage("[xrLogger] InternalCloseLog called, terminating thread");
	if (!bIsAlive.exchange(false, std::memory_order_acq_rel))
		return;

	if (hLogThread)
		SetEvent(hLogThread);

	// Wait for the background logger thread to finish draining before closing logFile.
	if (bLogThreadStarted.load(std::memory_order_acquire) && hLogThreadDone && GetCurrentThreadId() != logThreadId)
	{
		WaitForSingleObject(hLogThreadDone, 5000);
	}

	InternalPrintAllRecords();
	InternalFlushLog();

	IWriter* tempCopy = nullptr;
	{
		xrCriticalSectionGuard g(logFlushGuard);
		tempCopy = logFile;
		logFile = nullptr;
	}

	if (tempCopy != nullptr)
		FS.w_close(tempCopy);
}

xrLogger::xrLogger()
	: logFile(nullptr), bFastDebugLog(false),
	bIsAlive(true),
	bLogThreadStarted(false),
	logThreadId(0),
	bFlushRequested(false),
	bImmediateMode(false)
{
	hLogThread = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	hLogThreadDone = CreateEvent(nullptr, TRUE, FALSE, nullptr);
}

xrLogger::~xrLogger()
{
	InternalCloseLog();
	if (hLogThread)
	{
		CloseHandle(hLogThread);
		hLogThread = nullptr;
	}
	if (hLogThreadDone)
	{
		CloseHandle(hLogThreadDone);
		hLogThreadDone = nullptr;
	}
}

void xrLogger::InternalOpenLogFile()
{
	// Vanilla
	xr_strconcat(logFileName, Core.ApplicationName, "_", Core.UserName, ".log");

	// Resolve $logs$ paths BEFORE renaming so previous session .bkp backup actually finds the file.
	string_path backup_logFName;
	xr_strcpy(backup_logFName, sizeof(backup_logFName), EFS.ChangeFileExt(logFileName, ".bkp").c_str());

	if (FS.path_exist("$logs$"))
	{
		FS.update_path(logFileName, "$logs$", logFileName);
		FS.update_path(backup_logFName, "$logs$", backup_logFName);
	}
	FS.file_rename(logFileName, backup_logFName, true);

	IWriter* opened = FS.w_open(logFileName);
	CHECK_OR_EXIT(opened, "Can't create log file");
	{
		xrCriticalSectionGuard g(logFlushGuard);
		logFile = opened;
	}
}

bool xrLogger::InternalPrintRecord()
{
	LogRecord theRecord;

	{
		xrCriticalSectionGuard g(&logDataGuard);
		if (logData->empty())
			return false;
		theRecord = std::move(logData->front());
		logData->pop();
	}

	xr_vector<xr_string> LogLines = theRecord.Message.Split('\n');

	PROF_EVENT("Log: Apply Messages", PROF_CAT(IO))
	for (const xr_string& line : LogLines)
	{
		// Output to MSVC debug output
		if (IsDebuggerPresent() && !bFastDebugLog)
		{
			OutputDebugStringA(line.c_str());
			OutputDebugStringA("\n");
		}

		// demonized: add tempLogData in case the logFile initialization takes time
		{
			xrCriticalSectionGuard flushGuard(logFlushGuard);
			if (logFile != nullptr)
			{
				while (!tempLogData.empty())
				{
					xr_string queuedLine = tempLogData.front();
					tempLogData.pop();
					logFile->w(queuedLine.c_str(), (u32)queuedLine.size());
					logFile->w("\r\n", 2);
				}

				// Write directly without xr_strconcat into fixed string4096 (avoids fatal overflow on long lines).
				logFile->w(line.c_str(), (u32)line.size());
				logFile->w("\r\n", 2);
				if (bImmediateMode.load(std::memory_order_acquire))
					logFile->flush();
			}
			else
			{
				tempLogData.push(line);
			}
		}

		xrCriticalSectionGuard guard(&logCallbackGuard);
		for (const LogCallback& FnCallback : logCallbackList)
		{
			FnCallback(line.c_str());
		}
	}

	return true;
}

void xrLogger::InternalPrintAllRecords()
{
	while (InternalPrintRecord())
	{
	}
}

void xrLogger::LogThreadEntry()
{
	logThreadId = GetCurrentThreadId();
	bLogThreadStarted.store(true, std::memory_order_release);

	auto FlushLogIfRequestedLambda = [this]()
		{
			if (bFlushRequested.exchange(false, std::memory_order_acq_rel))
			{
				InternalFlushLog();
			}
		};

	while (true)
	{
		WaitForSingleObject(hLogThread, INFINITE);
		{
			PROF_EVENT("Log Frame", PROF_CAT(IO));
			InternalPrintAllRecords();
			PauseLogging();
			FlushLogIfRequestedLambda();
		}

		if (!bIsAlive.load(std::memory_order_acquire))
		{
			InternalPrintAllRecords();
			FlushLogIfRequestedLambda();
			if (hLogThreadDone)
				SetEvent(hLogThreadDone);
			return;
		}
	}
}

xrLogger::LogRecord::LogRecord(LPCSTR Msg, u32 sizeMsg)
	: Message(Msg, sizeMsg)
{}
