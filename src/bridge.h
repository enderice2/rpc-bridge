#ifndef _BRIDGE_H
#define _BRIDGE_H

#include <windows.h>

typedef struct
{
	WORD major, minor, patch, build;
} BRIDGE_VERSION;

typedef enum
{
	BRIDGE_NOT_INSTALLED = 0,
	BRIDGE_INSTALLED,
	BRIDGE_INSTALLED_NEWER,
	BRIDGE_INSTALLED_OLDER,
} BRIDGE_UPDATER;

typedef enum
{
	/* no AF_UNIX & no syscall fallback */
	BRIDGE_AFUNIX_NOT_SUPPORTED = 0,
	/* no AF_UNIX but syscall fallback */
	BRIDGE_AFUNIX_SYSCALL_FALLBACK,
	/* AF_UNIX is supported */
	BRIDGE_AFUNIX_SUPPORTED,
} BRIDGE_AFUNIX;

extern BOOL IsLinux;
extern BOOL RunningAsService;
extern HWND hwnd;

/* Returned buffer must be freed by caller. */
extern char *(*CDECL wine_get_unix_file_name)(LPCWSTR);
/* Returned buffer must be freed by caller. */
extern WCHAR *(*CDECL wine_get_dos_file_name)(LPCSTR);
extern const char *(CDECL *wine_get_version)(void);
extern const char *(CDECL *wine_get_build_id)(void);
extern void(CDECL *wine_get_host_version)(const char **sysname, const char **release);

/* ====== Game ====== */
void LaunchGame(int argc, char **argv);

/* ====== Steam ====== */
void HandleSteam(int argc, char *argv[]);

/* ====== Bridge ====== */
char *getenv_custom(const char *name);
void CreateBridge();
void StopBridge();

/* ====== Service ====== */
BOOL StartBridgeService();
BOOL StopBridgeService();
void ServiceMain(DWORD argc, LPTSTR *argv);
BOOL InstallService(int ServiceStartType, LPCSTR Path);
BOOL RemoveService();

/* ====== Updater ====== */
BRIDGE_UPDATER CheckInstalledVersion();

/* ====== GUI ====== */
void CreateGUI();

/* ====== Util ====== */
VOID ExitBridge(UINT uExitCode);
BRIDGE_VERSION GetFileVersion(LPCSTR Path);
BOOL FileExists(LPCTSTR szPath);
BOOL PathIsOwnedByCurrentUser(const char *path);
BOOL PathIsSafeDirectory(const char *path);
const char *CustomRPCPath();
LPTSTR GetErrorMessage();
void DetectWine();
BRIDGE_AFUNIX CheckAFUNIXSupport();

/* ====== Logging ====== */
void BridgeLogPrefix(char *prefix, size_t len);
void BridgeLog(char const *fmt, ...);
void BridgeLogRaw(char const *fmt, ...);
void LogInit();
void LogClose();

#endif
