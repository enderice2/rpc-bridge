#include <windows.h>
#include <winuser.h>
#include <aclapi.h>
#include <sddl.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "bridge.h"

/**
 * Access rights that would let another user tamper with a path: replace or
 * create entries, change its ACL/owner, or delete it. Note that
 * STANDARD_RIGHTS_WRITE is deliberately not listed: like the READ and EXECUTE
 * variants it is only READ_CONTROL, which every ACE carries.
 */
#define UNSAFE_ACCESS_MASK                                            \
	(GENERIC_WRITE | GENERIC_ALL | DELETE | WRITE_DAC | WRITE_OWNER | \
	 FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |             \
	 FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD)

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

/* Returns a heap-allocated copy of the SID of the user running this process, or NULL on failure. */
static PSID GetProcessUserSid(void)
{
	HANDLE tHandle = NULL;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tHandle))
		return NULL;

	DWORD retLength = 0;
	GetTokenInformation(tHandle, TokenUser, NULL, 0, &retLength);

	TOKEN_USER *user = (TOKEN_USER *)malloc(retLength);
	PSID pSid1 = NULL;
	if (user != NULL && GetTokenInformation(tHandle, TokenUser, user, retLength, &retLength))
	{
		DWORD sidSize = GetLengthSid(user->User.Sid);
		pSid1 = malloc(sidSize);
		if (pSid1 != NULL && !CopySid(sidSize, pSid1, user->User.Sid))
		{
			free(pSid1);
			pSid1 = NULL;
		}
	}

	if (user != NULL)
		free(user);
	CloseHandle(tHandle);
	return pSid1;
}

static BOOL IsLocalSystemSid(PSID pSid)
{
	PSID system = NULL;
	BOOL isSystem = FALSE;
	if (ConvertStringSidToSidA("S-1-5-18", &system))
	{
		isSystem = EqualSid(pSid, system);
		LocalFree(system);
	}
	return isSystem;
}

/**
 * A DACL is private when nobody except the current user (and local system)
 * can write to, delete, or re-permission the object.
 */
static BOOL IsPrivateDacl(PACL dacl, PSID user)
{
	if (dacl == NULL)
		return FALSE;

	ACL_SIZE_INFORMATION info;
	if (!GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation))
		return FALSE;

	for (DWORD i = 0; i < info.AceCount; i++)
	{
		ACCESS_ALLOWED_ACE *pAce = NULL;
		if (!GetAce(dacl, i, (LPVOID *)&pAce))
			return FALSE;

		if (pAce->Header.AceType != ACCESS_ALLOWED_ACE_TYPE)
			continue;
		if ((pAce->Mask & UNSAFE_ACCESS_MASK) == 0)
			continue;

		PSID pSid = (PSID)&pAce->SidStart;
		if (EqualSid(pSid, user) || IsLocalSystemSid(pSid))
			continue;

		char *sidString = NULL;
		ConvertSidToStringSidA(pSid, &sidString);
		BridgeLog("Path is writable by another SID: %s", sidString ? sidString : "unknown");
		LocalFree(sidString);
		return FALSE;
	}

	return TRUE;
}

BOOL PathIsOwnedByCurrentUser(const char *path)
{
	PSID user = GetProcessUserSid();
	if (user == NULL)
	{
		BridgeLog("Failed to get the current user SID: %s", GetErrorMessage());
		return FALSE;
	}

	PSID owner = NULL;
	PSECURITY_DESCRIPTOR sd = NULL;
	DWORD err = GetNamedSecurityInfoA((LPSTR)path, SE_FILE_OBJECT,
									  OWNER_SECURITY_INFORMATION,
									  &owner, NULL, NULL, NULL, &sd);
	BOOL owned = (err == ERROR_SUCCESS && owner != NULL && EqualSid(owner, user));

	if (err != ERROR_SUCCESS)
		BridgeLog("Failed to read the owner of %s: %lu", path, err);

	LocalFree(sd);
	free(user);
	BridgeLog("%s: owned by current user = %d", path, owned);
	return owned;
}

BOOL PathIsSafeDirectory(const char *path)
{
	PSID user = GetProcessUserSid();
	if (user == NULL)
	{
		BridgeLog("Failed to get the current user SID: %s", GetErrorMessage());
		return FALSE;
	}

	PSID owner = NULL;
	PACL dacl = NULL;
	PSECURITY_DESCRIPTOR sd = NULL;
	DWORD err = GetNamedSecurityInfoA((LPSTR)path, SE_FILE_OBJECT,
									  OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
									  &owner, NULL, &dacl, NULL, &sd);

	BOOL safe = (err == ERROR_SUCCESS && owner != NULL && EqualSid(owner, user) &&
				 IsPrivateDacl(dacl, user));

	if (err != ERROR_SUCCESS)
		BridgeLog("Failed to read the security descriptor of %s: %lu", path, err);

	LocalFree(sd);
	free(user);
	BridgeLog("%s: safe directory = %d", path, safe);
	return safe;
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
