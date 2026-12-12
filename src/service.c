#include <windows.h>

#include "bridge.h"

static SERVICE_STATUS g_ServiceStatus;
static SERVICE_STATUS_HANDLE g_StatusHandle = NULL;

/* Exiting from inside the control handler tears down the control pipe before
   the service dispatcher can acknowledge SERVICE_CONTROL_STOP, which makes
   ControlService fail with ERROR_BROKEN_PIPE. Give the dispatcher a moment to
   reply, then exit. */
static DWORD WINAPI DelayedExitThread(LPVOID lpParam)
{
	Sleep(250);
	ExitBridge(0);
	return 0;
}

void WINAPI ServiceCtrlHandler(DWORD CtrlCode)
{
	switch (CtrlCode)
	{
	case SERVICE_CONTROL_STOP:
	case SERVICE_CONTROL_SHUTDOWN:
	{
		g_ServiceStatus.dwControlsAccepted = 0;
		g_ServiceStatus.dwCurrentState = SERVICE_STOP_PENDING;
		g_ServiceStatus.dwWin32ExitCode = 0;
		g_ServiceStatus.dwCheckPoint = 0;
		SetServiceStatus(g_StatusHandle, &g_ServiceStatus);

		BridgeLog("Stopping service");

		g_ServiceStatus.dwCurrentState = SERVICE_STOPPED;
		SetServiceStatus(g_StatusHandle, &g_ServiceStatus);

		/* The worker thread has no cooperative stop path and keeps the
		   \\\\.\\pipe\\discord-ipc-0 pipe open, so the next start would fail with
		   "hPipe already exists". Exit once the dispatcher has acknowledged
		   the stop, otherwise Wine force-kills it only after 60s. */
		HANDLE hExit = CreateThread(NULL, 0, DelayedExitThread, NULL, 0, NULL);
		if (hExit != NULL)
			CloseHandle(hExit);
		else
			ExitBridge(0);
		break;
	}
	default:
	{
		BridgeLog("Unrecognized service control code %d", CtrlCode);
	}
	}
}

DWORD WINAPI ServiceWorkerThread(LPVOID lpParam)
{
	BridgeLog("Service started");
	CreateBridge();
	return ERROR_SUCCESS;
}

void ServiceMain(DWORD argc, LPTSTR *argv)
{
	BridgeLog("Starting service");
	g_StatusHandle = RegisterServiceCtrlHandler("rpc-bridge", ServiceCtrlHandler);
	if (g_StatusHandle == NULL)
	{
		BridgeLog("Failed to register service control handler");
		return;
	}

	ZeroMemory(&g_ServiceStatus, sizeof(g_ServiceStatus));

	g_ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
	g_ServiceStatus.dwCurrentState = SERVICE_START_PENDING;
	SetServiceStatus(g_StatusHandle, &g_ServiceStatus);

	g_ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
	g_ServiceStatus.dwCurrentState = SERVICE_START_PENDING;
	SetServiceStatus(g_StatusHandle, &g_ServiceStatus);

	g_ServiceStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP |
										 SERVICE_ACCEPT_SHUTDOWN;
	g_ServiceStatus.dwCurrentState = SERVICE_RUNNING;
	g_ServiceStatus.dwWin32ExitCode = 0;
	g_ServiceStatus.dwCheckPoint = 0;
	SetServiceStatus(g_StatusHandle, &g_ServiceStatus);

	HANDLE hThread = CreateThread(NULL, 0, ServiceWorkerThread,
								  NULL, 0, NULL);
	WaitForSingleObject(hThread, INFINITE);

	g_ServiceStatus.dwControlsAccepted = 0;
	g_ServiceStatus.dwCurrentState = SERVICE_STOPPED;
	g_ServiceStatus.dwWin32ExitCode = 0;
	g_ServiceStatus.dwCheckPoint = 3;
	SetServiceStatus(g_StatusHandle, &g_ServiceStatus);

	BridgeLog("Service stopped.");
	return;
}

BOOL InstallService(int ServiceStartType, LPCSTR Path)
{
	BOOL bSuccess = FALSE;

	BridgeLog("Registering service");

	SC_HANDLE schSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_CREATE_SERVICE);
	if (schSCManager == NULL)
	{
		BridgeLog("OpenSCManager: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	DWORD dwTagId;
	SC_HANDLE schService = CreateService(schSCManager,
										 "rpc-bridge", "Wine RPC Bridge",
										 SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
										 ServiceStartType, SERVICE_ERROR_NORMAL,
										 Path, NULL, &dwTagId, NULL, NULL, NULL);

	if (schService == NULL)
	{
		BridgeLog("Failed to create service");
		if (GetLastError() == ERROR_SERVICE_EXISTS)
		{
			BridgeLog("Service already exists, updating path");
			schService = OpenService(schSCManager, "rpc-bridge",
									 SERVICE_CHANGE_CONFIG);
			if (schService == NULL)
			{
				BridgeLog("OpenService: %s", GetErrorMessage());
				bSuccess = FALSE;
				goto cleanup;
			}

			if (!ChangeServiceConfig(schService,
									 SERVICE_NO_CHANGE, ServiceStartType,
									 SERVICE_NO_CHANGE, Path,
									 NULL, NULL, NULL, NULL, NULL, NULL))
			{
				BridgeLog("ChangeServiceConfig: %s", GetErrorMessage());
				bSuccess = FALSE;
				goto cleanup;
			}
		}
		else
		{
			bSuccess = FALSE;
			goto cleanup;
		}
	}

	BridgeLog("Service installed successfully");
	bSuccess = TRUE;
cleanup:
	if (schService != NULL)
		CloseServiceHandle(schService);
	if (schSCManager != NULL)
		CloseServiceHandle(schSCManager);
	return bSuccess;
}

/* Wine force-terminates a service process only 60 seconds after it reports
   SERVICE_STOPPED. Wait for the process to actually exit and terminate it if
   it lingers, so the discord pipe and the executable are released before a
   restart/update. Must only be called when the service is stopped. */
static void WaitForServiceExit(SC_HANDLE schService)
{
	SERVICE_STATUS_PROCESS ssp;
	DWORD needed;
	HANDLE hProcess;

	if (!QueryServiceStatusEx(schService, SC_STATUS_PROCESS_INFO,
							  (LPBYTE)&ssp, sizeof(ssp), &needed))
		return;

	if (ssp.dwCurrentState != SERVICE_STOPPED || ssp.dwProcessId == 0)
		return;

	hProcess = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE,
						   ssp.dwProcessId);
	if (hProcess == NULL)
		return;

	if (WaitForSingleObject(hProcess, 3000) == WAIT_TIMEOUT)
	{
		BridgeLog("Service process did not exit, terminating it");
		TerminateProcess(hProcess, 0);
		WaitForSingleObject(hProcess, 3000);
	}

	CloseHandle(hProcess);
}

BOOL RemoveService()
{
	BridgeLog("Unregistering from startup");

	SC_HANDLE schSCManager, schService;
	SERVICE_STATUS ssSvcStatus;
	BOOL bSuccess = FALSE;

	schSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_ALL_ACCESS);
	if (schSCManager == NULL)
	{
		BridgeLog("OpenSCManager: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	schService = OpenService(schSCManager, "rpc-bridge",
							 SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);

	if (schService == NULL)
	{
		BridgeLog("OpenService: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	if (ControlService(schService, SERVICE_CONTROL_STOP, &ssSvcStatus))
	{
		BridgeLog("Stopping service");

		for (int i = 0; i < 30 && QueryServiceStatus(schService, &ssSvcStatus); i++)
		{
			if (ssSvcStatus.dwCurrentState == SERVICE_STOP_PENDING ||
				ssSvcStatus.dwCurrentState == SERVICE_RUNNING)
			{
				BridgeLog("Waiting for service to stop");
				Sleep(1000);
			}
			else
				break;
		}

		if (ssSvcStatus.dwCurrentState == SERVICE_STOPPED)
			BridgeLog("Service stopped");
		else
			BridgeLog("Service failed to stop");
	}

	WaitForServiceExit(schService);

	if (!DeleteService(schService))
	{
		BridgeLog("DeleteService: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	BridgeLog("Service removed successfully");
	bSuccess = TRUE;
cleanup:
	if (schService != NULL)
		CloseServiceHandle(schService);
	if (schSCManager != NULL)
		CloseServiceHandle(schSCManager);
	return bSuccess;
}

BOOL StartBridgeService()
{
	SC_HANDLE schSCManager, schService;
	BOOL bSuccess = FALSE;

	schSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_ALL_ACCESS);
	if (schSCManager == NULL)
	{
		BridgeLog("OpenSCManager: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	schService = OpenService(schSCManager, "rpc-bridge",
							 SERVICE_START | SERVICE_QUERY_STATUS);
	if (schService == NULL)
	{
		BridgeLog("OpenService: %s", GetErrorMessage());
		CloseServiceHandle(schSCManager);
		bSuccess = FALSE;
		goto cleanup;
	}

	if (StartService(schService, 0, NULL) == 0)
	{
		if (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING)
		{
			bSuccess = TRUE;
			goto cleanup;
		}

		BridgeLog("StartService failed: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	bSuccess = TRUE;
cleanup:
	if (schService != NULL)
		CloseServiceHandle(schService);
	if (schSCManager != NULL)
		CloseServiceHandle(schSCManager);
	return bSuccess;
}

BOOL StopBridgeService()
{
	SC_HANDLE schSCManager, schService;
	BOOL bSuccess = FALSE;

	schSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_ALL_ACCESS);
	if (schSCManager == NULL)
	{
		BridgeLog("OpenSCManager: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	schService = OpenService(schSCManager, "rpc-bridge",
							 SERVICE_STOP | SERVICE_QUERY_STATUS);
	if (schService == NULL)
	{
		BridgeLog("OpenService: %s", GetErrorMessage());
		bSuccess = FALSE;
		goto cleanup;
	}

	SERVICE_STATUS ssSvcStatus;
	if (!ControlService(schService, SERVICE_CONTROL_STOP, &ssSvcStatus))
	{
		DWORD err = GetLastError();
		if (err == ERROR_SERVICE_NOT_ACTIVE)
		{
			bSuccess = TRUE;
			goto cleanup;
		}

		/* The process may exit before the dispatcher can acknowledge the
		   control message. The stop still happened, so verify the state
		   instead of reporting a failure. */
		if (err != ERROR_BROKEN_PIPE)
		{
			BridgeLog("ControlService failed: %s", GetErrorMessage());
			bSuccess = FALSE;
			goto cleanup;
		}

		BridgeLog("ControlService: %s (service is stopping anyway)", GetErrorMessage());
	}

	for (int i = 0; i < 30 && QueryServiceStatus(schService, &ssSvcStatus); i++)
	{
		if (ssSvcStatus.dwCurrentState == SERVICE_STOP_PENDING ||
			ssSvcStatus.dwCurrentState == SERVICE_RUNNING)
		{
			BridgeLog("Waiting for service to stop");
			Sleep(1000);
		}
		else
			break;
	}

	if (ssSvcStatus.dwCurrentState == SERVICE_STOPPED)
	{
		BridgeLog("Service stopped");
		WaitForServiceExit(schService);
		bSuccess = TRUE;
	}
	else
	{
		BridgeLog("Service failed to stop");
		bSuccess = FALSE;
	}

cleanup:
	if (schService != NULL)
		CloseServiceHandle(schService);
	if (schSCManager != NULL)
		CloseServiceHandle(schSCManager);
	return bSuccess;
}
