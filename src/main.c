#include <windows.h>
#include <stdio.h>

#include "resource.h"
#include "bridge.h"

BOOL RunningAsService = FALSE;

void HandleArguments(int argc, char *argv[])
{
	if (argc <= 1)
		return;

	if (strcmp(argv[1], "--service") == 0)
	{
		RunningAsService = TRUE;
		BridgeLog("Running as service");

		SERVICE_TABLE_ENTRY ServiceTable[] = {
			{"rpc-bridge", (LPSERVICE_MAIN_FUNCTION)ServiceMain},
			{NULL, NULL},
		};

		if (StartServiceCtrlDispatcher(ServiceTable) == FALSE)
		{
			BridgeLog("Service failed to start");
			ExitBridge(1);
		}

		/* the dispatcher only returns once the service has stopped; do not
		   fall through into the GUI/local bridge code */
		ExitBridge(0);
	}
	else if (strcmp(argv[1], "--steam") == 0)
	{
		HandleSteam(argc, argv);
	}
	else if (strcmp(argv[1], "--install") == 0)
	{
		char filename[MAX_PATH];
		GetModuleFileName(NULL, filename, MAX_PATH);
		CopyFile(filename, "C:\\windows\\bridge.exe", FALSE);

		InstallService(SERVICE_AUTO_START, "C:\\windows\\bridge.exe --service");
		ExitBridge(0);
	}
	else if (strcmp(argv[1], "--uninstall") == 0)
	{
		RemoveService();
		ExitBridge(0);
	}
	else if (strcmp(argv[1], "--rpc") == 0)
	{
		if (argc < 3)
		{
			BridgeLog("No directory provided");
			ExitBridge(1);
		}

		SetEnvironmentVariable("BRIDGE_RPC_PATH", argv[2]);
		BridgeLog("BRIDGE_RPC_PATH has been set to \"%s\"", argv[2]);
		CreateBridge();
		ExitBridge(0);
	}
	else if (strcmp(argv[1], "--help") == 0)
	{
		BridgeLogRaw("Usage:\n"
					 "  %s [args]\n"
					 "\n"
					 "Arguments:\n"
					 "  --help         Show this help\n"
					 "\n"
					 "  --version      Show version\n"
					 "\n"
					 "  --install      Install service\n"
					 "        Copy the binary to C:\\windows\\bridge.exe and register it as a service\n"
					 "\n"
					 "  --uninstall    Uninstall service\n"
					 "        Remove the service and delete C:\\windows\\bridge.exe\n"
					 "\n"
					 "  --steam        Reserved for Steam\n"
					 "        Start the service and exit (used with bridge.sh)\n"
					 "\n"
					 "  --no-service   Do not run as service\n"
					 "        (only after \"--steam\")\n"
					 "\n"
					 "  --service      Reserved for service\n"
					 "\n"
					 "  --rpc <dir>    Set RPC_PATH environment variable\n"
					 "        Used to specify the directory where 'discord-ipc-0' is located\n"
					 "\n"
					 "Note: If no arguments are provided, the GUI will be shown instead\n",
					 argv[0]);
		ExitBridge(0);
	}
}

int main(int argc, char *argv[])
{
	if (argc > 1 && strcmp(argv[1], "--version") == 0)
	{
		printf("%s-%s\n", VER_VERSION_STR, GIT_COMMIT);
		ExitBridge(0);
	}

	LogInit();
	DetectWine();

	const char *__sysname;
	wine_get_host_version(&__sysname, NULL);
	BridgeLog("rpc-bridge v%s %s-%s %s %s",
			  VER_VERSION_STR, GIT_BRANCH, GIT_COMMIT,
			  __sysname, wine_get_build_id());

	HandleArguments(argc, argv);
	CreateGUI();

	CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)CreateBridge,
				 NULL, 0, NULL);
	Sleep(500);
	LaunchGame(argc, argv);
	ExitBridge(0);
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
	return main(__argc, __argv);
}
