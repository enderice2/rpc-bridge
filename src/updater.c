#include <windows.h>

#include "bridge.h"

BRIDGE_UPDATER CheckInstalledVersion()
{
	if (FileExists("C:\\windows\\bridge.exe") == FALSE)
		return BRIDGE_NOT_INSTALLED;

	BRIDGE_VERSION installed = GetFileVersion("C:\\windows\\bridge.exe");
	if (installed.major == 0 && installed.minor == 0)
		return BRIDGE_INSTALLED_OLDER;

	char currentPath[MAX_PATH];
	GetModuleFileName(NULL, currentPath, MAX_PATH);
	BRIDGE_VERSION current = GetFileVersion(currentPath);

	BridgeLog("Installed version: %d.%d.%d.%d", installed.major, installed.minor, installed.patch, installed.build);
	BridgeLog("Current version:   %d.%d.%d.%d", current.major, current.minor, current.patch, current.build);

	ULONGLONG inst = ((ULONGLONG)installed.major << 48) | ((ULONGLONG)installed.minor << 32) | ((ULONGLONG)installed.patch << 16) | (ULONGLONG)installed.build;
	ULONGLONG curr = ((ULONGLONG)current.major << 48) | ((ULONGLONG)current.minor << 32) | ((ULONGLONG)current.patch << 16) | (ULONGLONG)current.build;

	if (inst < curr)
		return BRIDGE_INSTALLED_OLDER;
	else if (inst > curr)
		return BRIDGE_INSTALLED_NEWER;
	return BRIDGE_INSTALLED;
}
