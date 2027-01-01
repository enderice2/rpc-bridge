#include <windows.h>
#include <winuser.h>
#include <assert.h>
#include <stdio.h>

#include "bridge.h"

char *(*CDECL wine_get_unix_file_name)(LPCWSTR);
WCHAR *(*CDECL wine_get_dos_file_name)(LPCSTR);
const char *(CDECL *wine_get_version)(void);
const char *(CDECL *wine_get_build_id)(void);
void(CDECL *wine_get_host_version)(const char **sysname, const char **release);

BOOL IsLinux;

/* this because atexit() doesn't work with ExitProcess */
VOID ExitBridge(UINT uExitCode)
{
	LogClose();
	ExitProcess(uExitCode);
}

BRIDGE_VERSION GetFileVersion(LPCSTR Path)
{
	BRIDGE_VERSION v = {0, 0, 0, 0};
	DWORD dwHandle;
	DWORD dwSize = GetFileVersionInfoSize(Path, &dwHandle);
	if (dwSize == 0)
		return v;

	LPVOID pData = HeapAlloc(GetProcessHeap(), LPTR, dwSize);
	if (!pData)
		return v;

	if (GetFileVersionInfo(Path, dwHandle, dwSize, pData))
	{
		VS_FIXEDFILEINFO *pInfo;
		UINT uLen;
		if (VerQueryValue(pData, "\\", (void **)&pInfo, &uLen))
		{
			v.major = HIWORD(pInfo->dwFileVersionMS);
			v.minor = LOWORD(pInfo->dwFileVersionMS);
			v.patch = HIWORD(pInfo->dwFileVersionLS);
			v.build = LOWORD(pInfo->dwFileVersionLS);
		}
	}
	HeapFree(GetProcessHeap(), 0, pData);
	return v;
}

BOOL FileExists(LPCTSTR szPath)
{
	DWORD dwAttrib = GetFileAttributes(szPath);
	return (dwAttrib != INVALID_FILE_ATTRIBUTES &&
			!(dwAttrib & FILE_ATTRIBUTE_DIRECTORY));
}

const char *CustomRPCPath()
{
	static char lpBuffer[MAX_PATH];
	DWORD ret = GetEnvironmentVariable("BRIDGE_RPC_PATH", lpBuffer, sizeof(lpBuffer));
	if (ret != 0)
	{
		BridgeLog("Custom path: %s", lpBuffer);
		return lpBuffer;
	}
	return NULL;
}

LPTSTR GetErrorMessage()
{
	DWORD err = GetLastError();
	if (err == 0)
		return "Error";

	/* keep messages in english */
	WORD wLangID = MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT);

	LPSTR buffer = NULL;
	size_t size = FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER |
									FORMAT_MESSAGE_FROM_SYSTEM |
									FORMAT_MESSAGE_IGNORE_INSERTS,
								NULL, err, wLangID, (LPSTR)&buffer, 0, NULL);

	LPTSTR message = NULL;
	if (size > 0)
	{
		message = (LPTSTR)LocalAlloc(LPTR, (size + 1) * sizeof(TCHAR));
		if (message != NULL)
		{
			memcpy(message, buffer, size * sizeof(TCHAR));
			message[size - 2] = '\0'; /* size - 1 to remove the \n */
		}
		LocalFree(buffer);
	}

	return message;
}

void DetectWine()
{
	HMODULE hNTdll = GetModuleHandle("ntdll.dll");
	HMODULE hKernel32 = GetModuleHandle("kernel32.dll");
	if (!hNTdll)
	{
		BridgeLog("Failed to load ntdll.dll: %s", GetErrorMessage());
		ExitBridge(1);
	}

	if (!GetProcAddress(hNTdll, "wine_get_version"))
	{
		BridgeLog("rpc-bridge is intended to run only on Wine.");
		MessageBox(hwnd, "rpc-bridge is intended to run only on Wine.",
				   "Error", MB_OK | MB_ICONERROR);
		ExitBridge(1);
	}

	/* https://gitlab.winehq.org/wine/wine/-/blob/master/dlls/ntdll/version.c#L215-248 */
	/* https://gitlab.winehq.org/wine/wine/-/blob/master/dlls/kernel32/path.c#L379-533 */
	wine_get_unix_file_name = GetProcAddress(hKernel32, "wine_get_unix_file_name");
	wine_get_dos_file_name = GetProcAddress(hKernel32, "wine_get_dos_file_name");
	wine_get_version = GetProcAddress(hNTdll, "wine_get_version");
	wine_get_build_id = GetProcAddress(hNTdll, "wine_get_build_id");
	wine_get_host_version = GetProcAddress(hNTdll, "wine_get_host_version");
	assert(wine_get_unix_file_name);
	assert(wine_get_dos_file_name);
	assert(wine_get_version);
	assert(wine_get_build_id);
	assert(wine_get_host_version);

	const char *__sysname;
	const char *__release;
	wine_get_host_version(&__sysname, &__release);

	/* the BSDs use the same socket layout as Linux (XDG_RUNTIME_DIR / TMPDIR) */
	IsLinux = strcmp(__sysname, "Linux") == 0 ||
			  strcmp(__sysname, "FreeBSD") == 0 ||
			  strcmp(__sysname, "NetBSD") == 0 ||
			  strcmp(__sysname, "OpenBSD") == 0;

	if (!IsLinux && strcmp(__sysname, "Darwin") != 0)
	{
		BridgeLog("Running on unsupported platform \"%s\" \"%s\"", __sysname, __release);
		int result = MessageBox(hwnd, "This program is designed for Linux, *BSD and macOS only!\nDo you want to proceed?",
								NULL, MB_YESNO | MB_ICONQUESTION);
		if (result == IDNO)
			ExitBridge(1);
	}
}

/**
 * https://gitlab.winehq.org/wine/wine/-/merge_requests/2786 (abandoned)
 * https://gitlab.winehq.org/wine/wine/-/merge_requests/7650
 * After years, AF_UNIX is still implemented only on staging.
 */
BRIDGE_AFUNIX CheckAFUNIXSupport()
{
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);

	SOCKET probe = socket(AF_UNIX, SOCK_STREAM, 0);
	int probeError = (probe == INVALID_SOCKET) ? WSAGetLastError() : 0;

	/**
	 * This function is only a probe: it starts Winsock, checks, and always
	 * releases it again. The transport that actually uses sockets calls
	 * WSAStartup() for real in IpcInit(). */
	if (probe == INVALID_SOCKET && probeError == WSAEAFNOSUPPORT)
	{
		/* Wine 11.5+ traps raw syscalls (Syscall User Dispatch), so the fallback only
		 * works on older Wine and Proton; newer Wine needs Staging's AF_UNIX support. */
		HMODULE hNTdll = GetModuleHandle("ntdll.dll");
		const char *(CDECL * wine_get_version)(void) = (void *)GetProcAddress(hNTdll, "wine_get_version");
		const char *(CDECL * wine_get_build_id)(void) = (void *)GetProcAddress(hNTdll, "wine_get_build_id");
		const char *version = wine_get_version ? wine_get_version() : "0.0";
		const char *build_id = wine_get_build_id ? wine_get_build_id() : "";
		int major = 0, minor = 0;
		sscanf(version, "%d.%d", &major, &minor);
		BOOL syscallsTrapped = major > 11 || (major == 11 && minor >= 5);

		WSACleanup();
		if (syscallsTrapped && strstr(build_id, "Staging") == NULL)
			return BRIDGE_AFUNIX_NOT_SUPPORTED;
		return BRIDGE_AFUNIX_SYSCALL_FALLBACK;
	}
	else if (probe != INVALID_SOCKET)
	{
		closesocket(probe);
		WSACleanup();
		return BRIDGE_AFUNIX_SUPPORTED;
	}
	else
	{
		BridgeLog("socket: %d", probeError);
		WSACleanup();
		if (!RunningAsService)
		{
			char message[128];
			snprintf(message, sizeof(message),
					 "Failed to create socket: %d", probeError);
			MessageBox(hwnd, message,
					   "Failed to create socket",
					   MB_OK | MB_ICONSTOP);
		}
		ExitBridge(1);
		return BRIDGE_AFUNIX_NOT_SUPPORTED;
	}
}
