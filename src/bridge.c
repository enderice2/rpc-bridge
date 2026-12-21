#include <namedpipeapi.h>
#include <windows.h>
#include <winuser.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "bridge.h"
#include "ipc.h"

#define BUFFER_LENGTH 2048

/* One Wine pipe per Discord client socket. Discord uses at most 10 slots. */
#define MAX_IPC_INSTANCES 10
#define MAX_DISCORD_SOCKETS 64
#define IPC_SCAN_INTERVAL_MS 1000

typedef struct
{
	char path[512];
	int preferredIndex;
} IPC_SOCKET;

typedef struct
{
	BOOL active;
	int index;
	char unixPath[512];
	HANDLE hPipe;
	HANDLE hThread;
	IPC_CONNECTION connection;
	HANDLE hIn;
	HANDLE hOut;
	BRIDGE_THREAD bt;
	volatile LONG stop;
	volatile LONG threadExited;
} IPC_INSTANCE;

static IPC_INSTANCE g_instances[MAX_IPC_INSTANCES];
static volatile LONG g_bridgeStop = FALSE;

static const char *discordSocketDirs[] = {
	"%s",
	"%s/app/com.discordapp.Discord",
	"%s/.flatpak/dev.vencord.Vesktop/xdg-run",
	"%s/.flatpak/com.discordapp.Discord/xdg-run",
	"%s/snap.discord",
	"%s/snap.discord-canary",
};

char *getenv_custom(const char *name)
{
	static char lpBuffer[512];
	/* if "BRIDGE_RPC_PATH" is set, return it instead */
	DWORD ret = GetEnvironmentVariable("BRIDGE_RPC_PATH", lpBuffer, sizeof(lpBuffer));
	if (ret != 0)
	{
		BridgeLog("Custom path: %s", lpBuffer);
		return lpBuffer;
	}

	char *value = getenv(name);
	if (value != NULL)
	{
		BridgeLog("getenv(\"%s\") -> \"%s\"", name, value);
		return value;
	}

	if (IsLinux)
	{
		FILE *f = fopen("/proc/self/environ", "rb");
		if (f != NULL)
		{
			static char envBuf[8192];
			size_t totalRead = 0;
			size_t n;
			while ((n = fread(envBuf + totalRead, 1, sizeof(envBuf) - totalRead - 1, f)) > 0)
				totalRead += n;

			fclose(f);
			envBuf[totalRead] = '\0';

			/* /proc/self/environ is null-delimited KEY=VALUE\0KEY=VALUE\0... */
			size_t nameLen = strlen(name);
			char *entry = envBuf;
			while (entry < envBuf + totalRead)
			{
				if (strncmp(entry, name, nameLen) == 0 && entry[nameLen] == '=')
				{
					BridgeLog("/proc/self/environ \"%s\" -> \"%s\"",
							  name, entry + nameLen + 1);
					return entry + nameLen + 1;
				}
				entry += strlen(entry) + 1;
			}
		}
		else
		{
			BridgeLog("Failed to open /proc/self/environ");
			return NULL;
		}

		BridgeLog("Reading \"%s\" from /proc/self/environ failed", name);
	}

	/* Use GetEnvironmentVariable as a last resort */
	ret = GetEnvironmentVariable(name, lpBuffer, sizeof(lpBuffer));
	if (ret != 0)
	{
		BridgeLog("GetEnvironmentVariable(\"%s\", ...) -> \"%s\"", name, lpBuffer);
		return lpBuffer;
	}
	BridgeLog("GetEnvironmentVariable(\"%s\", ...) failed: %d", name, GetLastError());

	/**
	 * Since ver 10.19, Wine prefixes some host variables (PATH, HOME, XDG_*, ...)
	 * with "WINE_HOST_" when it imports them into the Windows environment.
	 *
	 * https://gitlab.winehq.org/wine/wine/-/blob/master/dlls/ntdll/unix/env.c#L327-342
	 */
	{
		char hostedName[64];
		snprintf(hostedName, sizeof(hostedName), "WINE_HOST_%s", name);
		ret = GetEnvironmentVariable(hostedName, lpBuffer, sizeof(lpBuffer));
		if (ret != 0)
		{
			BridgeLog("GetEnvironmentVariable(\"%s\", ...) -> \"%s\"", hostedName, lpBuffer);
			return lpBuffer;
		}
		BridgeLog("GetEnvironmentVariable(\"%s\", ...) failed: %d", hostedName, GetLastError());
	}

	/* if the name is "XDG_RUNTIME_DIR", return "/run/user/1000", not ideal but it should work */
	if (IsLinux)
	{
		if (strcmp(name, "XDG_RUNTIME_DIR") == 0)
		{
			BridgeLog("warning: getenv(\"XDG_RUNTIME_DIR\") failed, falling back to hardcoded path");
			BridgeLog("getenv_custom(\"%s\")! -> \"/run/user/1000\"", name);
			return "/run/user/1000";
		}
	}

	return NULL;
}

/**
 * Check that an IPC directory exists and is safe to connect into: it must be
 * a directory owned by the current user and, optionally, not writable by
 * anybody else.
 */
static BOOL IsIpcDirectoryUsable(const char *path, BOOL requirePrivate)
{
#ifdef BRIDGE_DEBUG
	BridgeLog("Checking IPC directory %s (requirePrivate=%d)", path, requirePrivate);
#endif

	DWORD dwAttrib = GetFileAttributes(path);
	if (dwAttrib == INVALID_FILE_ATTRIBUTES || !(dwAttrib & FILE_ATTRIBUTE_DIRECTORY))
	{
		BridgeLog("IPC directory does not exist: %s", path);
		return FALSE;
	}

	if (!PathIsOwnedByCurrentUser(path))
	{
		BridgeLog("Refusing IPC directory %s: it is not owned by the current user", path);
		return FALSE;
	}

	if (requirePrivate && !PathIsSafeDirectory(path))
	{
		BridgeLog("Refusing IPC directory %s: it is writable by other users", path);
		return FALSE;
	}

#ifdef BRIDGE_DEBUG
	BridgeLog("IPC directory %s is usable", path);
#endif
	return TRUE;
}

/**
 * Check that a path and its parent directory are safe to connect into: they
 * must be owned by the current user and not writable by anybody else.
 */
static BOOL IsIpcPathUsable(const char *path)
{
	if (!IsIpcDirectoryUsable(path, TRUE))
		return FALSE;

	char parent[512];
	snprintf(parent, sizeof(parent), "%s", path);
	char *slash = strrchr(parent, '/');
	if (slash != NULL)
	{
		if (slash == parent)
			slash[1] = '\0';
		else
			*slash = '\0';
		if (!IsIpcDirectoryUsable(parent, TRUE))
			return FALSE;
	}

	return TRUE;
}

const char *FindIPC()
{
	/* if "BRIDGE_RPC_PATH" is set, return it instead */
	const char *path = CustomRPCPath();
	if (path != NULL)
		return path;

	if (IsLinux)
	{
		const char *runtime = getenv_custom("XDG_RUNTIME_DIR");
#ifdef BRIDGE_DEBUG
		BridgeLog("XDG_RUNTIME_DIR: %s", runtime ? runtime : "(not set)");
#endif
		if (runtime != NULL && IsIpcDirectoryUsable(runtime, TRUE))
			return runtime;

		BridgeLog("XDG_RUNTIME_DIR is missing or unsafe: %s", runtime ? runtime : "(not set)");
		if (!RunningAsService)
			MessageBox(hwnd, "XDG_RUNTIME_DIR is not set or is not safe.",
					   "Directory not found", MB_OK | MB_ICONSTOP);
		ExitBridge(1);
	}

	/**
	 * The LaunchAgent links the per-user TMPDIR into the user's home
	 * directory, so that the bridge never has to trust a shared path such
	 * as /tmp (GHSA-q46r-579g-65p4).
	 */
	static char homeIpc[512];
	const char *home = getenv_custom("HOME");
#ifdef BRIDGE_DEBUG
	BridgeLog("HOME: %s", home ? home : "(not set)");
#endif
	if (home != NULL && home[0] == '/')
	{
		snprintf(homeIpc, sizeof(homeIpc), "%s/Library/Application Support/rpc-bridge/tmpdir", home);
		if (IsIpcPathUsable(homeIpc))
		{
#ifdef BRIDGE_DEBUG
			BridgeLog("Using LaunchAgent IPC directory: %s", homeIpc);
#endif
			return homeIpc;
		}
	}
	else
		BridgeLog("HOME is not set or not an absolute path, skipping LaunchAgent IPC directory");

	const char *runtime = getenv_custom("TMPDIR");
#ifdef BRIDGE_DEBUG
	BridgeLog("TMPDIR: %s", runtime ? runtime : "(not set)");
#endif
	if (runtime != NULL)
		return runtime;

	/* Legacy location used by older LaunchAgent installations. */
	runtime = "/tmp/rpc-bridge/tmpdir";
	BridgeLog("IPC directory not set, fallback to /tmp/rpc-bridge/tmpdir");

	if (!IsIpcPathUsable(runtime))
	{
		BridgeLog("IPC directory is missing or unsafe: %s. Check the github guide on how to install the launchd service.", runtime);

		if (!RunningAsService)
		{
			int result = MessageBox(hwnd, "IPC directory does not exist or is not safe\nDo you want to open the installation guide?",
									"Directory not found",
									MB_YESNO | MB_ICONSTOP);
			if (result == IDYES)
				ShellExecute(NULL, "open", "https://enderice2.github.io/rpc-bridge/macos.html", NULL, NULL, SW_SHOWNORMAL);
		}
		ExitBridge(1);
	}

	return runtime;
}

/* Return the index of a "discord-ipc-N" file name, or -1. */
static int ParseIpcIndex(const WCHAR *name)
{
	static const WCHAR prefix[] = L"discord-ipc-";
	const size_t prefixLen = (sizeof(prefix) / sizeof(prefix[0])) - 1;

	if (wcsncmp(name, prefix, prefixLen) != 0)
		return -1;

	const WCHAR *p = name + prefixLen;
	if (*p == L'\0')
		return -1;

	int value = 0;
	for (; *p != L'\0'; p++)
	{
		if (*p < L'0' || *p > L'9')
			return -1;
		value = value * 10 + (int)(*p - L'0');
		if (value > 999)
			return -1;
	}
	return value;
}

/**
 * Enumerate the host's discord-ipc-* sockets. This deliberately lists the
 * directories instead of stat()ing each socket: Wine reports Unix socket
 * files as invalid in NtQueryAttributesFile, but they are still returned by
 * a directory scan.
 */
static int CollectDiscordSockets(const char *runtime, IPC_SOCKET *sockets, int max)
{
	int count = 0;
	const size_t dirCount = sizeof(discordSocketDirs) / sizeof(discordSocketDirs[0]);

	for (size_t i = 0; i < dirCount && count < max; i++)
	{
		char dir[512];
		snprintf(dir, sizeof(dir), discordSocketDirs[i], runtime);

		WCHAR *dosDir = wine_get_dos_file_name(dir);
		if (dosDir == NULL)
			continue;

		size_t len = wcslen(dosDir);
		while (len > 0 && dosDir[len - 1] == L'\\')
			dosDir[--len] = L'\0';

		WCHAR pattern[1024];
		_snwprintf(pattern, sizeof(pattern) / sizeof(pattern[0]),
				   L"%s\\discord-ipc-*", dosDir);
		HeapFree(GetProcessHeap(), 0, dosDir);

		WIN32_FIND_DATAW findData;
		HANDLE hFind = FindFirstFileW(pattern, &findData);
		if (hFind == INVALID_HANDLE_VALUE)
			continue;

		do
		{
			if (count >= max)
				break;

			int index = ParseIpcIndex(findData.cFileName);
			if (index < 0)
				continue;

			char name[256];
			if (WideCharToMultiByte(CP_UTF8, 0, findData.cFileName, -1,
									name, sizeof(name), NULL, NULL) == 0)
				continue;

			snprintf(sockets[count].path, sizeof(sockets[count].path),
					 "%s/%s", dir, name);
			sockets[count].preferredIndex = index;
			count++;
		} while (FindNextFileW(hFind, &findData));

		FindClose(hFind);
	}

	return count;
}

/* Close one of our own pump thread handles. Null the field first so a
 * concurrent destroy() leaks it instead of closing it twice. */
static void ClosePump(HANDLE *handle, BOOL terminate)
{
	HANDLE h = *handle;
	if (h == NULL)
		return;

	*handle = NULL;

	if (terminate)
	{
		TerminateThread(h, 0);
		WaitForSingleObject(h, 2000);
	}

	CloseHandle(h);
}

/* Serves one Wine pipe: waits for a game, then connects to this client's
 * socket and pumps until either side disconnects. */
static DWORD WINAPI IpcInstanceThread(LPVOID lpParam)
{
	IPC_INSTANCE *inst = (IPC_INSTANCE *)lpParam;
	BridgeLog("discord-ipc-%d: serving %s", inst->index, inst->unixPath);

	while (!inst->stop && !g_bridgeStop)
	{
		BridgeLog("discord-ipc-%d: waiting for client", inst->index);
		if (!ConnectNamedPipe(inst->hPipe, NULL) &&
			GetLastError() != ERROR_PIPE_CONNECTED)
		{
			if (!inst->stop && !g_bridgeStop)
				BridgeLog("discord-ipc-%d: ConnectNamedPipe failed: %d",
						  inst->index, GetLastError());
			break;
		}

		if (inst->stop || g_bridgeStop)
			break;

		BridgeLog("discord-ipc-%d: client connected", inst->index);

		if (!IpcConnect(&inst->connection, inst->unixPath))
		{
			/* The client went away between the scan and the game connecting.
			 * Disconnect the game; the manager will drop the pipe on its next
			 * scan if the socket is really gone. */
			BridgeLog("discord-ipc-%d: client is gone", inst->index);
			IpcClose(&inst->connection);
			DisconnectNamedPipe(inst->hPipe);
			Sleep(200);
			continue;
		}

		inst->bt.connection = &inst->connection;
		inst->bt.hPipe = inst->hPipe;
		inst->bt.index = inst->index;

		inst->hIn = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)PipeBufferInThread, &inst->bt, 0, NULL);
		inst->hOut = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)PipeBufferOutThread, &inst->bt, 0, NULL);

		if (inst->hIn == NULL || inst->hOut == NULL)
		{
			BridgeLog("discord-ipc-%d: failed to create threads: %s",
					  inst->index, GetErrorMessage());

			ClosePump(&inst->hIn, TRUE);
			ClosePump(&inst->hOut, TRUE);
			IpcClose(&inst->connection);
			DisconnectNamedPipe(inst->hPipe);
			Sleep(200);
			continue;
		}

		HANDLE pumps[2] = {inst->hIn, inst->hOut};
		DWORD wait = WaitForMultipleObjects(2, pumps, FALSE, INFINITE);

		if (wait == WAIT_OBJECT_0)
		{
			ClosePump(&inst->hIn, FALSE);
			ClosePump(&inst->hOut, TRUE);
		}
		else if (wait == WAIT_OBJECT_0 + 1)
		{
			ClosePump(&inst->hIn, TRUE);
			ClosePump(&inst->hOut, FALSE);
		}
		else
		{
			ClosePump(&inst->hIn, TRUE);
			ClosePump(&inst->hOut, TRUE);
		}

		IpcClose(&inst->connection);
		DisconnectNamedPipe(inst->hPipe);
	}

	BridgeLog("discord-ipc-%d: thread exiting", inst->index);
	InterlockedExchange(&inst->threadExited, TRUE);
	return 0;
}

static HANDLE CreateIpcPipe(int index)
{
	char name[64];
	snprintf(name, sizeof(name), "\\\\.\\pipe\\discord-ipc-%d", index);

	return CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX,
							PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
							PIPE_UNLIMITED_INSTANCES,
							BUFFER_LENGTH, BUFFER_LENGTH, 0, NULL);
}

static BOOL IsIndexInUse(int index)
{
	for (int i = 0; i < MAX_IPC_INSTANCES; i++)
	{
		if (g_instances[i].active && g_instances[i].index == index)
			return TRUE;
	}
	return FALSE;
}

static IPC_INSTANCE *FindInstanceByPath(const char *path)
{
	for (int i = 0; i < MAX_IPC_INSTANCES; i++)
	{
		if (g_instances[i].active && strcmp(g_instances[i].unixPath, path) == 0)
			return &g_instances[i];
	}
	return NULL;
}

static void DestroyInstance(IPC_INSTANCE *inst, const char *reason)
{
	BridgeLog("discord-ipc-%d: removing (%s)", inst->index, reason);
	inst->stop = 1;

	/* Stop the instance thread first: it is then frozen and cannot create or
	 * close any more handles while we clean up. */
	if (inst->hThread != NULL)
	{
		TerminateThread(inst->hThread, 0);
		WaitForSingleObject(inst->hThread, 2000);
		CloseHandle(inst->hThread);
		inst->hThread = NULL;
	}

	if (inst->hIn != NULL)
	{
		TerminateThread(inst->hIn, 0);
		WaitForSingleObject(inst->hIn, 2000);
		CloseHandle(inst->hIn);
		inst->hIn = NULL;
	}

	if (inst->hOut != NULL)
	{
		TerminateThread(inst->hOut, 0);
		WaitForSingleObject(inst->hOut, 2000);
		CloseHandle(inst->hOut);
		inst->hOut = NULL;
	}

	IpcClose(&inst->connection);

	if (inst->hPipe != NULL)
	{
		CloseHandle(inst->hPipe);
		inst->hPipe = NULL;
	}

	inst->active = FALSE;
}

static BOOL CreateInstance(const IPC_SOCKET *sock)
{
	if (FindInstanceByPath(sock->path) != NULL)
		return TRUE;

	IPC_INSTANCE *inst = NULL;
	for (int i = 0; i < MAX_IPC_INSTANCES; i++)
	{
		if (!g_instances[i].active)
		{
			inst = &g_instances[i];
			break;
		}
	}

	if (inst == NULL)
	{
		BridgeLog("No free instance slot for %s", sock->path);
		return FALSE;
	}

	int index = -1;
	if (sock->preferredIndex >= 0 && sock->preferredIndex < MAX_IPC_INSTANCES &&
		!IsIndexInUse(sock->preferredIndex))
	{
		index = sock->preferredIndex;
	}
	else
	{
		for (int i = 0; i < MAX_IPC_INSTANCES; i++)
		{
			if (!IsIndexInUse(i))
			{
				index = i;
				break;
			}
		}
	}

	if (index < 0)
	{
		BridgeLog("No free discord-ipc index for %s", sock->path);
		return FALSE;
	}

	memset(inst, 0, sizeof(*inst));
	inst->index = index;
	snprintf(inst->unixPath, sizeof(inst->unixPath), "%s", sock->path);
	IpcConnectionInit(&inst->connection);

	inst->hPipe = CreateIpcPipe(index);
	if (inst->hPipe == INVALID_HANDLE_VALUE)
	{
		BridgeLog("Failed to create pipe discord-ipc-%d: %d", index, GetLastError());
		inst->hPipe = NULL;
		return FALSE;
	}

	inst->active = TRUE;
	inst->hThread = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)IpcInstanceThread,
								 inst, 0, NULL);
	if (inst->hThread == NULL)
	{
		BridgeLog("Failed to create thread for discord-ipc-%d: %s",
				  index, GetErrorMessage());
		CloseHandle(inst->hPipe);
		inst->hPipe = NULL;
		inst->active = FALSE;
		return FALSE;
	}

	BridgeLog("Created discord-ipc-%d -> %s", index, sock->path);
	return TRUE;
}

static void ReconcileInstances(const IPC_SOCKET *sockets, int count)
{
	for (int i = 0; i < MAX_IPC_INSTANCES; i++)
	{
		if (!g_instances[i].active)
			continue;

		if (g_instances[i].threadExited)
		{
			DestroyInstance(&g_instances[i], "instance thread exited");
			continue;
		}

		BOOL found = FALSE;
		for (int j = 0; j < count; j++)
		{
			if (strcmp(g_instances[i].unixPath, sockets[j].path) == 0)
			{
				found = TRUE;
				break;
			}
		}

		if (!found)
			DestroyInstance(&g_instances[i], "socket disappeared");
	}

	for (int j = 0; j < count; j++)
		CreateInstance(&sockets[j]);
}

static void RunBridgeManager(const char *runtime)
{
	BridgeLog("Watching for Discord IPC sockets in %s", runtime);

	while (!g_bridgeStop)
	{
		IPC_SOCKET sockets[MAX_DISCORD_SOCKETS];
		int count = CollectDiscordSockets(runtime, sockets, MAX_DISCORD_SOCKETS);
		ReconcileInstances(sockets, count);

		for (int i = 0; i < IPC_SCAN_INTERVAL_MS / 100 && !g_bridgeStop; i++)
			Sleep(100);
	}

	BridgeLog("Stopping Discord IPC bridge");
	for (int i = 0; i < MAX_IPC_INSTANCES; i++)
	{
		if (g_instances[i].active)
			DestroyInstance(&g_instances[i], "bridge stopping");
	}

	IpcShutdown();
}

void StopBridge()
{
	InterlockedExchange(&g_bridgeStop, TRUE);
}

void CreateBridge()
{
	InterlockedExchange(&g_bridgeStop, FALSE);

	BridgeLog("Checking if AF_UNIX sockets are supported");
	BRIDGE_AFUNIX support = CheckAFUNIXSupport();
	switch (support)
	{
	case BRIDGE_AFUNIX_NOT_SUPPORTED:
	{
		BridgeLog("Wine 11.5 and newer need AF_UNIX sockets, which only Wine Staging implements.");
		BridgeLog("Please install \"winehq-staging\" package: https://wiki.winehq.org/Wine-Staging");
		if (!RunningAsService)
			MessageBox(hwnd, "Wine 11.5 and newer need AF_UNIX sockets, which only Wine Staging implements.\nPlease use the Staging branch.",
					   "Error", MB_OK | MB_ICONSTOP);
		ExitBridge(1);
	}
	case BRIDGE_AFUNIX_SYSCALL_FALLBACK:
	{
		BridgeLog("AF_UNIX not supported, using syscall fallback");
		break;
	}
	case BRIDGE_AFUNIX_SUPPORTED:
	{
		BridgeLog("AF_UNIX sockets supported, using AF_UNIX socket code");
		break;
	}
	default:
		ExitBridge(1);
	}

	HANDLE hInstance = CreateMutexA(NULL, FALSE, "rpc-bridge-ipc-bridge");
	if (hInstance != NULL && GetLastError() == ERROR_ALREADY_EXISTS)
	{
		BridgeLog("Another bridge instance is already running");
		if (!RunningAsService)
			MessageBox(hwnd, "Another bridge instance is already running.",
					   "Pipe already exists", MB_OK | MB_ICONSTOP);
		CloseHandle(hInstance);
		ExitBridge(1);
	}

	const char *runtime = FindIPC();
	if (runtime == NULL)
	{
		BridgeLog("Failed to find IPC directory");
		if (!RunningAsService)
			MessageBox(hwnd, "Failed to find IPC directory.",
					   "Directory not found", MB_OK | MB_ICONSTOP);
		ExitBridge(1);
	}

	if (!IpcInit(support))
	{
		BridgeLog("Failed to initialize socket transport");
		if (!RunningAsService)
			MessageBox(hwnd, "Failed to initialize socket transport.",
					   "Error", MB_OK | MB_ICONSTOP);
		ExitBridge(1);
	}

	RunBridgeManager(runtime);

	if (hInstance != NULL)
		CloseHandle(hInstance);
}
