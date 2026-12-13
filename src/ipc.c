#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#include "ipc.h"

#define unlikely(expr) (__builtin_expect(!!(expr), 0))

#define BUFFER_LENGTH 2048

/* Linux syscall numbers */
#define __linux_read 3
#define __linux_write 4
#define __linux_close 6
#define __linux_mmap2 192
#define __linux_socket 359
#define __linux_connect 362

/* Darwin syscall numbers */
#define __darwin_read 0x2000003
#define __darwin_write 0x2000004
#define __darwin_close 0x2000006
#define __darwin_socket 0x2000061
#define __darwin_connect 0x2000062
#define __darwin_mmap 0x20000C5

/* macos & linux are the same for PROT_READ, PROT_WRITE, MAP_FIXED & MAP_PRIVATE */
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANON 0x20
#define MAP_FAILED ((void *)-1)

#define __darwin_MAP_ANON 0x1000

#define force_inline \
	__inline__       \
		__attribute__((__always_inline__, __gnu_inline__))
#define naked __attribute__((naked))

typedef unsigned short sa_family_t;
typedef char *caddr_t;
typedef unsigned socklen_t;
struct sockaddr_un
{
	sa_family_t sun_family; /* AF_UNIX */
	char sun_path[108];		/* Pathname */
};

static BOOL g_useSyscalls = FALSE;
static BOOL g_wsaStarted = FALSE;
static CRITICAL_SECTION g_connectLock;
static BOOL g_connectLockReady = FALSE;
static struct sockaddr_un *g_socketAddr = NULL;

static force_inline int linux_syscall(int num,
									  int arg1, int arg2, int arg3,
									  int arg4, int arg5, int arg6)
{
	(void)arg6;
	int ret;
	__asm__ __volatile__(
		"int $0x80\n"
		: "=a"(ret)
		: "0"(num), "b"(arg1), "c"(arg2),
		  "d"(arg3), "S"(arg4), "D"(arg5)
		: "memory");
	return ret;
}

static naked int darwin_syscall(int num,
								long arg1, long arg2, long arg3,
								long arg4, long arg5, long arg6)
{
	register long r10 __asm__("r10") = arg4;
	register long r8 __asm__("r8") = arg5;
	register long r9 __asm__("r9") = arg6;
	__asm__ __volatile__(
		"syscall\n"
		"jae noerror\n"
		"negq %%rax\n"
		"noerror:\n"
		"ret\n"
		: "=a"(num)
		: "a"(num), "D"(arg1), "S"(arg2), "d"(arg3), "r"(r10), "r"(r8), "r"(r9)
		: "memory");
}

static inline int sys_read(int fd, void *buf, size_t count)
{
	if (IsLinux)
		return linux_syscall(__linux_read, fd, buf, count, 0, 0, 0);
	else
		return darwin_syscall(__darwin_read, fd, buf, count, 0, 0, 0);
}

static inline int sys_write(int fd, const void *buf, size_t count)
{
	if (IsLinux)
		return linux_syscall(__linux_write, fd, buf, count, 0, 0, 0);
	else
		return darwin_syscall(__darwin_write, fd, buf, count, 0, 0, 0);
}

static inline int sys_close(int fd)
{
	if (IsLinux)
		return linux_syscall(__linux_close, fd, 0, 0, 0, 0, 0);
	else
		return darwin_syscall(__darwin_close, fd, 0, 0, 0, 0, 0);
}

static inline unsigned int *sys_mmap(unsigned int *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
	if (IsLinux)
		return linux_syscall(__linux_mmap2, addr, length, prot, flags, fd, offset);
	else
	{
		if (flags & MAP_ANON)
		{
			flags &= ~MAP_ANON;
			flags |= __darwin_MAP_ANON;
		}
		return darwin_syscall(__darwin_mmap, addr, length, prot, flags, fd, offset);
	}
}

static inline int sys_socket(int domain, int type, int protocol)
{
	if (IsLinux)
		return linux_syscall(__linux_socket, domain, type, protocol, 0, 0, 0);
	else
		return darwin_syscall(__darwin_socket, domain, type, protocol, 0, 0, 0);
}

static inline int sys_connect(int s, caddr_t name, socklen_t namelen)
{
	if (IsLinux)
		return linux_syscall(__linux_connect, s, name, namelen, 0, 0, 0);
	else
		return darwin_syscall(__darwin_connect, s, name, namelen, 0, 0, 0);
}

BOOL IpcInit(BRIDGE_AFUNIX support)
{
	g_useSyscalls = (support == BRIDGE_AFUNIX_SYSCALL_FALLBACK);

	if (!g_useSyscalls)
	{
		WSADATA wsa;
		int startup = WSAStartup(MAKEWORD(2, 2), &wsa);
		if (startup != 0)
		{
			BridgeLog("WSAStartup failed: %d", startup);
			return FALSE;
		}
		g_wsaStarted = TRUE;
	}

	if (g_useSyscalls && !g_connectLockReady)
	{
		InitializeCriticalSection(&g_connectLock);
		g_connectLockReady = TRUE;
	}

	BridgeLog("IPC transport: %s", g_useSyscalls ? "raw syscalls" : "AF_UNIX sockets");
	return TRUE;
}

void IpcShutdown(void)
{
	if (g_wsaStarted)
	{
		WSACleanup();
		g_wsaStarted = FALSE;
	}

	if (g_connectLockReady)
	{
		DeleteCriticalSection(&g_connectLock);
		g_connectLockReady = FALSE;
	}

	g_useSyscalls = FALSE;
}

void IpcConnectionInit(IPC_CONNECTION *connection)
{
	connection->socket = INVALID_SOCKET;
	connection->fd = -1;
}

static BOOL ConnectWithSocket(IPC_CONNECTION *connection, const char *unixPath)
{
	SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
	if (s == INVALID_SOCKET)
	{
		BridgeLog("AF_UNIX socket() failed: %d", WSAGetLastError());
		return FALSE;
	}

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, unixPath, sizeof(addr.sun_path) - 1);

	if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0)
	{
		BridgeLog("failed to connect to Discord socket %s: %d",
				  unixPath, WSAGetLastError());
		closesocket(s);
		return FALSE;
	}

	connection->socket = s;
	return TRUE;
}

static BOOL ConnectWithSyscalls(IPC_CONNECTION *connection, const char *unixPath)
{
	int fd = sys_socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
	{
		BridgeLog("AF_UNIX socket() failed (syscall): %d", fd);
		return FALSE;
	}

	BOOL connected = FALSE;
	EnterCriticalSection(&g_connectLock);

	if (g_socketAddr == NULL)
	{
		g_socketAddr = sys_mmap((void *)0x24000, 0x1000,
								PROT_READ | PROT_WRITE,
								MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	}

	if (g_socketAddr != NULL && g_socketAddr != MAP_FAILED)
	{
		g_socketAddr->sun_family = AF_UNIX;
		strncpy(g_socketAddr->sun_path, unixPath, sizeof(g_socketAddr->sun_path) - 1);
		g_socketAddr->sun_path[sizeof(g_socketAddr->sun_path) - 1] = '\0';

		connected = sys_connect(fd, (caddr_t)g_socketAddr, sizeof(*g_socketAddr)) == 0;
	}

	LeaveCriticalSection(&g_connectLock);

	if (!connected)
	{
		BridgeLog("failed to connect to Discord socket %s (syscall)", unixPath);
		sys_close(fd);
		return FALSE;
	}

	connection->fd = fd;
	return TRUE;
}

BOOL IpcConnect(IPC_CONNECTION *connection, const char *unixPath)
{
	BridgeLog("connecting to Discord socket %s", unixPath);

	BOOL ok = g_useSyscalls
				  ? ConnectWithSyscalls(connection, unixPath)
				  : ConnectWithSocket(connection, unixPath);

	if (ok)
		BridgeLog("connected to Discord socket %s", unixPath);

	return ok;
}

void IpcClose(IPC_CONNECTION *connection)
{
	if (g_useSyscalls)
	{
		if (connection->fd >= 0)
			sys_close(connection->fd);
		connection->fd = -1;
	}
	else
	{
		if (connection->socket != INVALID_SOCKET)
			closesocket(connection->socket);
		connection->socket = INVALID_SOCKET;
	}
}

int IpcRead(IPC_CONNECTION *connection, void *buffer, int length)
{
	if (g_useSyscalls)
	{
		int r = sys_read(connection->fd, buffer, (size_t)length);
		if (r < 0)
		{
			BridgeLog("Discord socket read failed (syscall): %d", r);
			return IPC_IO_FATAL;
		}
		return r;
	}

	int r = recv(connection->socket, buffer, length, 0);
	if (r == SOCKET_ERROR)
	{
		int err = WSAGetLastError();
		if (err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAESHUTDOWN)
		{
			BridgeLog("Discord socket disconnected: %d", err);
			return IPC_IO_FATAL;
		}

		BridgeLog("Discord socket read failed: %d (retrying)", err);
		return IPC_IO_RETRY;
	}

	return r;
}

int IpcWrite(IPC_CONNECTION *connection, const void *buffer, int length)
{
	if (g_useSyscalls)
	{
		int w = sys_write(connection->fd, buffer, (size_t)length);
		if (w < 0)
		{
			BridgeLog("Discord socket write failed (syscall): %d", w);
			return IPC_IO_FATAL;
		}
		if (w == 0)
			return IPC_IO_RETRY;
		return w;
	}

	int w = send(connection->socket, buffer, length, 0);
	if (w == SOCKET_ERROR)
	{
		int err = WSAGetLastError();
		if (err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAESHUTDOWN)
		{
			BridgeLog("Discord socket disconnected: %d", err);
			return IPC_IO_FATAL;
		}

		BridgeLog("Discord socket write failed: %d (retrying)", err);
		return IPC_IO_RETRY;
	}

	return w;
}

static void LogPayload(int index, const char *direction,
					   const char *buffer, DWORD length)
{
	(void)buffer;
#ifdef BRIDGE_DEBUG
	char prefix[48];
	BridgeLogPrefix(prefix, sizeof(prefix));
	BridgeLogRaw("%sdiscord-ipc-%d: %s: %lu bytes: \"",
				 prefix, index, direction, (unsigned long)length);
	for (DWORD i = 0; i < length; i++)
		BridgeLogRaw("%c", buffer[i]);
	BridgeLogRaw("\"\n");
#else
	BridgeLog("discord-ipc-%d: %s: %lu bytes",
			  index, direction, (unsigned long)length);
#endif
}

DWORD WINAPI PipeBufferInThread(LPVOID lpParam)
{
	BRIDGE_THREAD *bt = (BRIDGE_THREAD *)lpParam;
	BridgeLog("discord-ipc-%d: IN pump started", bt->index);
	int EOFCount = 0;

	while (TRUE)
	{
		char buffer[BUFFER_LENGTH];
		int recvRet = IpcRead(bt->connection, buffer, BUFFER_LENGTH);

		if (unlikely(recvRet == IPC_IO_FATAL))
			break;

		if (unlikely(recvRet == IPC_IO_RETRY))
		{
			Sleep(1000);
			continue;
		}

		if (unlikely(recvRet == IPC_IO_EOF))
		{
			BridgeLog("discord-ipc-%d: IN: Discord closed the socket (EOF), retrying",
					  bt->index);
			Sleep(1000);

			if (EOFCount > 4)
			{
				BridgeLog("discord-ipc-%d: IN: too many EOFs from Discord, stopping pump",
						  bt->index);
				break;
			}
			EOFCount++;
			continue;
		}
		EOFCount = 0;

		DWORD dwRead = (DWORD)recvRet;

		LogPayload(bt->index, "Discord -> game", buffer, dwRead);

		DWORD dwWritten;
		WINBOOL bResult = WriteFile(bt->hPipe, buffer, dwRead, &dwWritten, NULL);
		if (unlikely(bResult == FALSE))
		{
			if (GetLastError() == ERROR_BROKEN_PIPE)
			{
				BridgeLog("discord-ipc-%d: IN: game disconnected (broken pipe)",
						  bt->index);
				break;
			}

			BridgeLog("discord-ipc-%d: IN: Wine pipe write failed: %d",
					  bt->index, GetLastError());
			Sleep(1000);
			continue;
		}

		if (unlikely(dwWritten == 0))
		{
			BridgeLog("discord-ipc-%d: IN: Wine pipe write returned 0 bytes: %d",
					  bt->index, GetLastError());
			Sleep(1000);
			continue;
		}

		DWORD dwTotalWritten = dwWritten;
		BOOL broken = FALSE;
		while (dwTotalWritten < dwRead)
		{
			bResult = WriteFile(bt->hPipe, buffer + dwTotalWritten, dwRead - dwTotalWritten, &dwWritten, NULL);
			if (unlikely(bResult == FALSE))
			{
				if (GetLastError() == ERROR_BROKEN_PIPE)
				{
					BridgeLog("discord-ipc-%d: IN: game disconnected (broken pipe)",
							  bt->index);
					broken = TRUE;
					break;
				}

				BridgeLog("discord-ipc-%d: IN: Wine pipe write failed: %d",
						  bt->index, GetLastError());
				Sleep(1000);
				continue;
			}

			if (unlikely(dwWritten == 0))
			{
				BridgeLog("discord-ipc-%d: IN: Wine pipe write returned 0 bytes: %d",
						  bt->index, GetLastError());
				Sleep(1000);
				continue;
			}
			dwTotalWritten += dwWritten;
		}
		if (unlikely(broken))
			break;
	}

	return 0;
}

DWORD WINAPI PipeBufferOutThread(LPVOID lpParam)
{
	BRIDGE_THREAD *bt = (BRIDGE_THREAD *)lpParam;
	BridgeLog("discord-ipc-%d: OUT pump started", bt->index);

	while (TRUE)
	{
		char buffer[BUFFER_LENGTH];
		DWORD dwRead;
		WINBOOL bResult = ReadFile(bt->hPipe, buffer, BUFFER_LENGTH, &dwRead, NULL);
		if (unlikely(bResult == FALSE))
		{
			if (GetLastError() == ERROR_BROKEN_PIPE)
			{
				BridgeLog("discord-ipc-%d: OUT: game disconnected (broken pipe)",
						  bt->index);
				break;
			}

			BridgeLog("discord-ipc-%d: OUT: Wine pipe read failed: %d",
					  bt->index, GetLastError());
			Sleep(1000);
			continue;
		}

		LogPayload(bt->index, "game -> Discord", buffer, dwRead);

		int sendRet = IpcWrite(bt->connection, buffer, (int)dwRead);
		if (unlikely(sendRet == IPC_IO_FATAL))
			break;

		if (unlikely(sendRet == IPC_IO_RETRY))
		{
			Sleep(1000);
			continue;
		}

		DWORD totalWritten = (DWORD)sendRet;
		BOOL broken = FALSE;
		while (totalWritten < dwRead)
		{
			int w = IpcWrite(bt->connection, buffer + totalWritten, (int)(dwRead - totalWritten));
			if (unlikely(w == IPC_IO_FATAL))
			{
				broken = TRUE;
				break;
			}
			if (unlikely(w == IPC_IO_RETRY))
			{
				Sleep(1000);
				continue;
			}
			totalWritten += (DWORD)w;
		}
		if (unlikely(broken))
			break;
	}

	return 0;
}
