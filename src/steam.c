#include "bridge.h"

static SC_HANDLE CreateAndOpenService(SC_HANDLE hSCManager)
{
	SC_HANDLE schService;

	BridgeLog("Service does not exist, registering...");

	/* TODO: is this really required? afaik wine does this by default */

	WCHAR *(CDECL * wine_get_dos_file_name)(LPCSTR str) =
		(void *)GetProcAddress(GetModuleHandleA("KERNEL32"),
							   "wine_get_dos_file_name");

	char *unixPath = getenv_custom("BRIDGE_PATH");
	if (unixPath == NULL)
	{
		BridgeLog("BRIDGE_PATH not set");
		ExitBridge(1);
	}
	WCHAR *dosPath = wine_get_dos_file_name(unixPath);
	LPSTR asciiPath = (LPSTR)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, MAX_PATH);
	if (asciiPath == NULL)
	{
		BridgeLog("HeapAlloc: %s", GetErrorMessage());
		ExitBridge(1);
	}

	WideCharToMultiByte(CP_ACP, 0, dosPath, -1, asciiPath, MAX_PATH, NULL, NULL);

	strcat_s(asciiPath, MAX_PATH, " --service");
	BridgeLog("Binary path: %s", asciiPath);

	InstallService(SERVICE_DEMAND_START, asciiPath);
	HeapFree(GetProcessHeap(), 0, asciiPath);

	/* Create handle for StartService below */
	BridgeLog("Service registered, opening handle...");
	/* FIXME: For some reason here it freezes??? */
	schService = OpenService(hSCManager, "rpc-bridge", SERVICE_START);
	if (schService == NULL)
	{
		BridgeLog("Cannot open service after creation: %s", GetErrorMessage());
		ExitBridge(1);
	}

	return schService;
}

static void UpdateServicePath(SC_HANDLE schService)
{
	DWORD dwBytesNeeded;
	QueryServiceConfig(schService, NULL, 0, &dwBytesNeeded);
	LPQUERY_SERVICE_CONFIG lpqsc = (LPQUERY_SERVICE_CONFIG)HeapAlloc(GetProcessHeap(), LPTR, dwBytesNeeded);
	if (lpqsc == NULL)
	{
		BridgeLog("HeapAlloc: %s", GetErrorMessage());
		ExitBridge(1);
	}

	if (!QueryServiceConfig(schService, lpqsc, dwBytesNeeded, &dwBytesNeeded))
	{
		BridgeLog("QueryServiceConfig: %s", GetErrorMessage());
		HeapFree(GetProcessHeap(), 0, lpqsc);
		ExitBridge(1);
	}

	WCHAR *(CDECL * wine_get_dos_file_name)(LPCSTR str) =
		(void *)GetProcAddress(GetModuleHandleA("KERNEL32"),
							   "wine_get_dos_file_name");

	char *unixPath = getenv_custom("BRIDGE_PATH");
	if (unixPath == NULL)
	{
		BridgeLog("BRIDGE_PATH not set");
		HeapFree(GetProcessHeap(), 0, lpqsc);
		ExitBridge(1);
	}

	WCHAR *dosPath = wine_get_dos_file_name(unixPath);
	LPSTR asciiPath = (LPSTR)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, MAX_PATH);
	if (asciiPath == NULL)
	{
		BridgeLog("HeapAlloc: %s", GetErrorMessage());
		HeapFree(GetProcessHeap(), 0, lpqsc);
		ExitBridge(1);
	}

	WideCharToMultiByte(CP_ACP, 0, dosPath, -1, asciiPath, MAX_PATH, NULL, NULL);

	strcat_s(asciiPath, MAX_PATH, " --service");
	BridgeLog("Binary path: %s", asciiPath);

	if (strcmp(lpqsc->lpBinaryPathName, asciiPath) != 0)
	{
		BridgeLog("Service binary path is not correct, updating...");
		ChangeServiceConfig(schService, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE,
							asciiPath, NULL, NULL, NULL, NULL, NULL, NULL);
	}
	else
		BridgeLog("Service binary path is correct");
	HeapFree(GetProcessHeap(), 0, asciiPath);
	HeapFree(GetProcessHeap(), 0, lpqsc);
}

void HandleSteam(int argc, char *argv[])
{
	/** All this mess just so when you close the game,
	 * it automatically closes the bridge and Steam
	 * will not say that the game is still running.
	 */

	BridgeLog("Launched inside Steam");

	if (argc > 2)
	{
		if (strcmp(argv[2], "--no-service") == 0)
			CreateBridge();
	}

	SC_HANDLE hSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_ALL_ACCESS);
	if (hSCManager == NULL)
	{
		BridgeLog("OpenSCManager: %s", GetErrorMessage());
		ExitBridge(1);
	}

	SC_HANDLE schService = OpenService(hSCManager, "rpc-bridge",
									   SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG | SERVICE_START);
	if (schService == NULL)
	{
		if (GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST)
		{
			BridgeLog("OpenService: %s", GetErrorMessage());
			ExitBridge(1);
		}

		schService = CreateAndOpenService(hSCManager);
	}
	else
		UpdateServicePath(schService);

	BridgeLog("Starting service and then exit...");

	if (StartService(schService, 0, NULL) != 0)
	{
		CloseServiceHandle(schService);
		CloseServiceHandle(hSCManager);
		ExitBridge(0);
	}
	else if (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING)
	{
		CloseServiceHandle(schService);
		CloseServiceHandle(hSCManager);
		ExitBridge(0);
	}

	BridgeLog("StartService: %s", GetErrorMessage());
	ExitBridge(1);
}
