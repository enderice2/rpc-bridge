#include <windows.h>
#include <stdio.h>

#include "bridge.h"

static FILE *g_logFile = NULL;
static HANDLE g_logMutex = NULL;

static void mutex_lock()
{
	if (g_logMutex)
	{
		/* 1s timeout to prevent deadlocks */
		DWORD result = WaitForSingleObject(g_logMutex, 1000);
		if (result == WAIT_TIMEOUT)
		{
			printf("Log mutex wait timed out\n");
			if (g_logFile)
			{
				fprintf(g_logFile, "Log mutex wait timed out\n");
				fflush(g_logFile);
			}
		}
	}
}

static void mutex_unlock()
{
	if (g_logMutex)
		ReleaseMutex(g_logMutex);
}

void BridgeLogRaw(char const *fmt, ...)
{
	mutex_lock();

	va_list args;

	/* stdout */
	va_start(args, fmt);
	vprintf(fmt, args);
	va_end(args);

	if (g_logFile)
	{
		va_start(args, fmt);
		vfprintf(g_logFile, fmt, args);
		va_end(args);
		fflush(g_logFile); /* flush immediately so log is readable while running */
	}

	mutex_unlock();
}

static ULONGLONG GetElapsedMilliseconds(void)
{
	static ULONGLONG startTick;
	static BOOL initialized;

	ULONGLONG now = GetTickCount64();
	if (!initialized)
	{
		startTick = now;
		initialized = TRUE;
	}
	return now - startTick;
}

void BridgeLogPrefix(char *prefix, size_t len)
{
	ULONGLONG elapsed = GetElapsedMilliseconds();
	snprintf(prefix, len, "[%lu-%lu.%03lu] ",
			 (unsigned long)GetCurrentProcessId(),
			 (unsigned long)(elapsed / 1000),
			 (unsigned long)(elapsed % 1000));
}

void BridgeLog(char const *fmt, ...)
{
	char prefix[48];
	BridgeLogPrefix(prefix, sizeof(prefix));

	mutex_lock();

	va_list args;

	/* stdout */
	va_start(args, fmt);
	printf("%s", prefix);
	vprintf(fmt, args);
	va_end(args);
	putchar('\n');

	if (g_logFile)
	{
		va_start(args, fmt);
		fprintf(g_logFile, "%s", prefix);
		vfprintf(g_logFile, fmt, args);
		va_end(args);
		fputc('\n', g_logFile);
		fflush(g_logFile); /* flush immediately so log is readable while running */
	}

	mutex_unlock();
}

void LogInit()
{
	static const LPCTSTR logPath = "C:\\windows\\logs\\bridge.log";
	static const LPCSTR rotatedLogPath = "C:\\windows\\logs\\bridge.log.1";
	static const LARGE_INTEGER maxLogSize = {.QuadPart = 1LL * 1024 * 1024};

	CreateDirectory("C:\\windows\\logs", NULL);

	WIN32_FILE_ATTRIBUTE_DATA logAttrs;
	if (GetFileAttributesEx(logPath, GetFileExInfoStandard, &logAttrs))
	{
		LARGE_INTEGER logSize;
		logSize.HighPart = (LONG)logAttrs.nFileSizeHigh;
		logSize.LowPart = logAttrs.nFileSizeLow;
		if (logSize.QuadPart >= maxLogSize.QuadPart)
			MoveFileEx(logPath, rotatedLogPath, MOVEFILE_REPLACE_EXISTING);
	}

	g_logFile = fopen(logPath, "a");
	if (g_logFile == NULL)
	{
		printf("Failed to open log file: %ld\n", GetLastError());
		if (!RunningAsService)
			MessageBox(hwnd, "Failed to open log file", "Error", MB_OK | MB_ICONERROR);
		ExitBridge(1);
	}

	g_logMutex = CreateMutex(NULL, FALSE, "rpc-bridge-logger");
	if (g_logMutex == NULL)
	{
		printf("Failed to create log mutex: %ld\n", GetLastError());
		if (!RunningAsService)
			MessageBox(hwnd, "Failed to create log mutex", "Error", MB_OK | MB_ICONERROR);
		ExitBridge(1);
	}

	BridgeLog("------ rpc-bridge started ------");
}

void LogClose()
{
	if (g_logFile)
	{
		BridgeLog("------ rpc-bridge stopped ------");
		fclose(g_logFile);
		g_logFile = NULL;
	}

	if (g_logMutex)
	{
		CloseHandle(g_logMutex);
		g_logMutex = NULL;
	}
}
