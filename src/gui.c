#include <windows.h>
#include <winuser.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "resource.h"
#include "bridge.h"

#define BRIDGE_EXE "C:\\windows\\bridge.exe"
#define BRIDGE_SERVICE_NAME "rpc-bridge"

#define IDC_START 1
#define IDC_INSTALL 2
#define IDC_REMOVE 3
#define IDC_LABEL 4
#define IDT_REFRESH 1

#define BTN_BASE (WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP)

HWND hwnd = NULL;
HANDLE hBridge = NULL;
BOOL gIsUpdate = FALSE;
static BOOL gLocalRunning = FALSE;
static BRIDGE_UPDATER gInstalled = BRIDGE_NOT_INSTALLED;

typedef struct
{
	BOOL exists;
	BOOL running;
} SERVICE_STATE;

static SERVICE_STATE QueryServiceState()
{
	SERVICE_STATE state;
	state.exists = FALSE;
	state.running = FALSE;

	SC_HANDLE schSCManager = OpenSCManager(NULL, NULL, SC_MANAGER_CONNECT);
	if (schSCManager == NULL)
		return state;

	SC_HANDLE schService = OpenService(schSCManager, BRIDGE_SERVICE_NAME,
									   SERVICE_QUERY_STATUS);
	if (schService != NULL)
	{
		state.exists = TRUE;

		SERVICE_STATUS status;
		if (QueryServiceStatus(schService, &status))
		{
			state.running = status.dwCurrentState == SERVICE_RUNNING ||
							status.dwCurrentState == SERVICE_START_PENDING ||
							status.dwCurrentState == SERVICE_STOP_PENDING;
		}

		CloseServiceHandle(schService);
	}

	CloseServiceHandle(schSCManager);
	return state;
}

static void SetControlText(HWND control, const char *text)
{
	char current[128];

	if (control == NULL)
		return;

	GetWindowText(control, current, sizeof(current));
	if (strcmp(current, text) != 0)
		SetWindowText(control, text);
}

static void SetControlEnabled(HWND control, BOOL enabled)
{
	if (control == NULL)
		return;

	if (IsWindowEnabled(control) != enabled)
		EnableWindow(control, enabled);
}

static void SetLabelText(HWND label, const char *text)
{
	char current[256];

	if (label == NULL)
		return;

	GetWindowText(label, current, sizeof(current));
	if (strcmp(current, text) != 0)
	{
		SetWindowText(label, text);
		InvalidateRect(label, NULL, TRUE);
		UpdateWindow(label);
	}
}

static void RefreshUI(BOOL checkVersion)
{
	BOOL fileExists;
	SERVICE_STATE service;

	if (hwnd == NULL)
		return;

	fileExists = FileExists(BRIDGE_EXE);
	if (checkVersion || !fileExists)
		gInstalled = CheckInstalledVersion();

	service = QueryServiceState();

	HWND btnStart = GetDlgItem(hwnd, IDC_START);
	HWND btnInstall = GetDlgItem(hwnd, IDC_INSTALL);
	HWND btnRemove = GetDlgItem(hwnd, IDC_REMOVE);
	HWND label = GetDlgItem(hwnd, IDC_LABEL);

	BOOL running = service.running || gLocalRunning;

	/* Start / Stop */
	SetControlText(btnStart, running ? "&Stop" : "&Start");
	SetControlEnabled(btnStart, TRUE);

	/* Install / Update / Installed */
	gIsUpdate = FALSE;
	if (gInstalled == BRIDGE_INSTALLED_OLDER)
	{
		gIsUpdate = TRUE;
		SetControlText(btnInstall, "&Update");
		SetControlEnabled(btnInstall, TRUE);
	}
	else if (gInstalled == BRIDGE_INSTALLED || gInstalled == BRIDGE_INSTALLED_NEWER)
	{
		SetControlText(btnInstall, "&Installed");
		SetControlEnabled(btnInstall, FALSE);
	}
	else
	{
		SetControlText(btnInstall, "&Install");
		SetControlEnabled(btnInstall, TRUE);
	}

	/* Remove is available if either the file or the service exists */
	SetControlEnabled(btnRemove, fileExists || service.exists);

	/* Status label */
	if (service.running)
		SetLabelText(label, "Bridge service is running...");
	else if (gLocalRunning)
		SetLabelText(label, "Bridge is running...");
	else if (service.exists)
		SetLabelText(label, "Bridge service is stopped.");
	else if (fileExists)
		SetLabelText(label, "Bridge is installed, but the service is not registered.");
	else
		SetLabelText(label, "Do you want to start, install or remove the bridge?");
}

static void StopLocalBridge(void)
{
	if (!gLocalRunning)
		return;

	BridgeLog("Stopping local bridge");
	StopBridge();

	if (hBridge != NULL)
	{
		if (WaitForSingleObject(hBridge, 5000) == WAIT_TIMEOUT)
		{
			BridgeLog("Local bridge did not stop in time, terminating it");
			TerminateThread(hBridge, 0);
		}
		CloseHandle(hBridge);
		hBridge = NULL;
	}

	gLocalRunning = FALSE;
}

VOID HandleStartButton()
{
	SERVICE_STATE service = QueryServiceState();

	if (service.running)
	{
		if (!StopBridgeService())
			MessageBox(hwnd, "Failed to stop service", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	if (gLocalRunning)
	{
		StopLocalBridge();
		if (!service.exists)
			return;
	}

	if (service.exists)
	{
		if (!StartBridgeService())
			MessageBox(hwnd, "Failed to start service", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	BridgeLog("Service doesn't exist, running bridge locally");

	hBridge = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)CreateBridge,
						   NULL, 0, NULL);
	if (hBridge == NULL)
	{
		MessageBox(hwnd, "Failed to start bridge", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	gLocalRunning = TRUE;
	ShowWindow(hwnd, SW_MINIMIZE);
}

VOID HandleInstallButton()
{
	SERVICE_STATE service = QueryServiceState();
	BOOL isUpdate = gInstalled == BRIDGE_INSTALLED_OLDER;

	/* a local bridge also creates the discord-ipc-0 pipe, so the service
	   could not start while it is running */
	if (gLocalRunning)
		StopLocalBridge();

	if (service.running && !StopBridgeService())
	{
		BridgeLog("StopBridgeService: %s", GetErrorMessage());
		MessageBox(hwnd, "Failed to stop service", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	char currentPath[MAX_PATH];
	GetModuleFileName(NULL, currentPath, MAX_PATH);
	if (!CopyFile(currentPath, BRIDGE_EXE, FALSE))
	{
		BridgeLog("CopyFile: %s", GetErrorMessage());
		if (GetLastError() == ERROR_SHARING_VIOLATION)
		{
			MessageBox(hwnd,
					   "Failed to copy bridge executable because it is in use.\n"
					   "Please close the bridge and try again.",
					   "Error", MB_OK | MB_ICONSTOP);
			return;
		}

		MessageBox(hwnd, "Failed to copy bridge executable", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	if (!service.exists &&
		!InstallService(SERVICE_AUTO_START, BRIDGE_EXE " --service"))
	{
		MessageBox(hwnd, "Failed to install service", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	if (!StartBridgeService())
	{
		MessageBox(hwnd, "Failed to start service", "Error", MB_OK | MB_ICONSTOP);
		return;
	}

	if (isUpdate)
		MessageBox(hwnd, "Bridge updated successfully", "Info", MB_OK);
	else
		MessageBox(hwnd, "Bridge installed successfully", "Info", MB_OK);
}

VOID HandleRemoveButton()
{
	SERVICE_STATE service = QueryServiceState();

	if (service.exists && !RemoveService())
	{
		BridgeLog("Failed to remove service: %s", GetErrorMessage());
	}

	if (DeleteFile(BRIDGE_EXE))
	{
		MessageBox(hwnd, "Bridge removed successfully", "Info", MB_OK);
		return;
	}
	else if (GetLastError() == ERROR_FILE_NOT_FOUND)
		return;

	BridgeLog("DeleteFile failed (%s), trying delayed delete", GetErrorMessage());

	if (MoveFileEx(BRIDGE_EXE, NULL, MOVEFILE_DELAY_UNTIL_REBOOT))
	{
		MessageBox(hwnd,
				   "Bridge service removed successfully.\n"
				   "The bridge executable will be deleted on prefix restart.",
				   "Info", MB_OK);
		return;
	}

	BridgeLog("MoveFileEx failed: %s", GetErrorMessage());
	LPSTR unixPath = wine_get_unix_file_name
						 ? wine_get_unix_file_name(L"C:\\windows\\bridge.exe")
						 : NULL;
	char msg[1024];
	snprintf(msg, sizeof(msg),
			 "Bridge service was removed, but the executable could not be removed.\n"
			 "Please manually delete: \"%s\"\n"
			 "\nWhy it failed: %s",
			 unixPath ? unixPath : "C:\\windows\\bridge.exe", GetErrorMessage());
	if (unixPath)
		HeapFree(GetProcessHeap(), 0, unixPath);

	MessageBox(hwnd, msg, "Warning", MB_OK | MB_ICONWARNING);
}

void ShowLicenseDialog()
{
	HMODULE hModule = GetModuleHandle(NULL);
	HRSRC hRes = FindResource(hModule, MAKEINTRESOURCE(IDR_LICENSE_TXT), RT_RCDATA);
	if (!hRes)
	{
		MessageBox(hwnd, "Resource not found", "Error", MB_OK | MB_ICONERROR);
		return;
	}

	HGLOBAL hResData = LoadResource(NULL, hRes);
	if (!hResData)
	{
		MessageBox(hwnd, "Resource failed to load", "Error", MB_OK | MB_ICONERROR);
		return;
	}

	DWORD resSize = SizeofResource(NULL, hRes);
	void *pRes = LockResource(hResData);
	if (!pRes)
	{
		MessageBox(hwnd, "Resource failed to lock", "Error", MB_OK | MB_ICONERROR);
		return;
	}

	char *licenseText = (char *)malloc(resSize + 1);
	if (!licenseText)
	{
		MessageBox(hwnd, "Memory allocation failed", "Error", MB_OK | MB_ICONERROR);
		return;
	}

	memcpy(licenseText, pRes, resSize);
	licenseText[resSize] = '\0';
	MessageBoxA(hwnd, licenseText, "About", MB_OK);
	free(licenseText);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	switch (msg)
	{
	case WM_COMMAND:
	{
		switch (LOWORD(wParam))
		{
		case IDC_START:
			HandleStartButton();
			RefreshUI(FALSE);
			break;
		case IDC_INSTALL:
			HandleInstallButton();
			RefreshUI(TRUE);
			break;
		case IDC_REMOVE:
			HandleRemoveButton();
			RefreshUI(TRUE);
			break;
		case IDM_VIEW_LOG:
			ShellExecute(NULL, "open", "C:\\windows\\notepad.exe", "C:\\windows\\logs\\bridge.log", NULL, SW_SHOW);
			break;
		case IDM_HELP_DOCUMENTATION:
			ShellExecute(NULL, "open", "https://enderice2.github.io/rpc-bridge/index.html", NULL, NULL, SW_SHOWNORMAL);
			break;
		case IDM_HELP_LICENSE:
			ShowLicenseDialog();
			break;
		case IDM_HELP_ABOUT:
		{
			char msg[256];
			snprintf(msg, sizeof(msg),
					 "rpc-bridge v%s\n"
					 "  branch: %s\n"
					 "  commit: %s\n\n"
					 "Simple bridge that allows you to use Discord Rich Presence with Wine games/software.\n\n"
					 "Created by EnderIce2\n\n"
					 "Licensed under the MIT License",
					 VER_VERSION_STR, GIT_BRANCH, GIT_COMMIT);
			MessageBox(hwnd, msg, "About", MB_OK);
			break;
		}
		default:
			break;
		}
		break;
	}
	case WM_TIMER:
		if (wParam == IDT_REFRESH)
			RefreshUI(FALSE);
		break;
	case WM_CLOSE:
		DestroyWindow(hwnd);
		break;
	case WM_DESTROY:
		PostQuitMessage(0);
		ExitBridge(0);
		break;
	case WM_CTLCOLORSTATIC:
	{
		/* return a real brush so the label erases its previous text */
		HDC hdcStatic = (HDC)wParam;
		SetBkMode(hdcStatic, TRANSPARENT);
		return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
	}
	default:
		return DefWindowProc(hwnd, msg, wParam, lParam);
	}
	return 0;
}

int WINAPI __WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
	const char szClassName[] = "BridgeWindowClass";

	WNDCLASSEX wc;
	wc.cbSize = sizeof(WNDCLASSEX);
	wc.style = 0;
	wc.lpfnWndProc = WndProc;
	wc.cbClsExtra = 0;
	wc.cbWndExtra = 0;
	wc.hInstance = hInstance;
	wc.hIcon = LoadIcon(NULL, IDI_WINLOGO);
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
	wc.lpszMenuName = NULL;
	wc.lpszClassName = szClassName;
	wc.hIconSm = LoadIcon(NULL, IDI_WINLOGO);

	assert(RegisterClassEx(&wc));

	hwnd = CreateWindowEx(WS_EX_WINDOWEDGE,
						  szClassName,
						  "Discord RPC Bridge",
						  WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME,
						  (GetSystemMetrics(SM_CXSCREEN) - 400) / 2,
						  (GetSystemMetrics(SM_CYSCREEN) - 150) / 2,
						  400, 150,
						  NULL, NULL, hInstance, NULL);

	HICON hIcon = LoadIcon(hInstance, "IDI_ICON_128");
	SendMessage(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIcon);

	HWND hLbl4 = CreateWindowEx(0,
								"STATIC", "Do you want to start, install or remove the bridge?",
								WS_CHILD | WS_VISIBLE | SS_CENTER,
								0, 15, 400, 25,
								hwnd, (HMENU)IDC_LABEL, hInstance, NULL);

	HWND hbtn1 = CreateWindow("BUTTON", "&Start",
							  BTN_BASE,
							  40, 60, 100, 30,
							  hwnd, (HMENU)IDC_START, hInstance, NULL);

	HWND hbtn2 = CreateWindow("BUTTON", "&Install",
							  BTN_BASE,
							  150, 60, 100, 30,
							  hwnd, (HMENU)IDC_INSTALL, hInstance, NULL);

	HWND hbtn3 = CreateWindow("BUTTON", "&Remove",
							  BTN_BASE,
							  260, 60, 100, 30,
							  hwnd, (HMENU)IDC_REMOVE, hInstance, NULL);

	HMENU hMenu = LoadMenu(hInstance, MAKEINTRESOURCE(IDR_MAINMENU));
	SetMenu(hwnd, hMenu);

	HDC hDC = GetDC(hwnd);
	int nHeight = -MulDiv(11, GetDeviceCaps(hDC, LOGPIXELSY), 72);

	HFONT hFont = CreateFont(nHeight, 0, 0, 0, FW_DONTCARE, FALSE, FALSE, FALSE, ANSI_CHARSET,
							 OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
							 DEFAULT_PITCH | FF_DONTCARE, TEXT("Segoe UI"));
	ReleaseDC(hwnd, hDC);

	SendMessage(hwnd, WM_SETFONT, hFont, TRUE);
	SendMessage(hLbl4, WM_SETFONT, hFont, TRUE);
	SendMessage(hbtn1, WM_SETFONT, hFont, TRUE);
	SendMessage(hbtn2, WM_SETFONT, hFont, TRUE);
	SendMessage(hbtn3, WM_SETFONT, hFont, TRUE);

	RefreshUI(TRUE); /* initial state: buttons, texts and label */

	SetTimer(hwnd, IDT_REFRESH, 1000, NULL);

	ShowWindow(hwnd, nCmdShow);
	UpdateWindow(hwnd);

	MSG msg;
	while (GetMessage(&msg, NULL, 0, 0) > 0)
	{
		if (!IsDialogMessage(hwnd, &msg))
		{
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}
	}
	return msg.wParam;
}

void CreateGUI()
{
	if (GetConsoleWindow() != NULL)
		ShowWindow(GetConsoleWindow(), SW_MINIMIZE);
	ExitBridge(__WinMain(GetModuleHandle(NULL), NULL, GetCommandLine(), SW_SHOWNORMAL));
}
