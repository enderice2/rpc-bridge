#ifndef _IPC_H
#define _IPC_H

#include <windows.h>

#include "bridge.h"

/* One connection to a host Discord socket. Depending on the Wine version this
 * is either an AF_UNIX SOCKET (Staging / patched Wine) or a raw file
 * descriptor driven through the syscall fallback (older Wine / Proton). */
typedef struct
{
	SOCKET socket;
	int fd;
} IPC_CONNECTION;

/* Shared by both pump threads. */
typedef struct
{
	IPC_CONNECTION *connection;
	HANDLE hPipe;
	int index;
} BRIDGE_THREAD;

/* IpcRead()/IpcWrite() results. Anything greater than zero is a byte count. */
#define IPC_IO_EOF 0
#define IPC_IO_RETRY (-1)
#define IPC_IO_FATAL (-2)

/* Select the transport. IpcShutdown() must be paired with it. Returns FALSE
 * if the underlying socket system could not be initialized. */
BOOL IpcInit(BRIDGE_AFUNIX support);
void IpcShutdown(void);

void IpcConnectionInit(IPC_CONNECTION *connection);
BOOL IpcConnect(IPC_CONNECTION *connection, const char *unixPath);
void IpcClose(IPC_CONNECTION *connection);

int IpcRead(IPC_CONNECTION *connection, void *buffer, int length);
int IpcWrite(IPC_CONNECTION *connection, const void *buffer, int length);

/* Pump data between one Wine pipe and one Discord connection. */
DWORD WINAPI PipeBufferInThread(LPVOID lpParam);
DWORD WINAPI PipeBufferOutThread(LPVOID lpParam);

#endif
