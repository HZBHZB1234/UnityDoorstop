/*
 * limbus_uninstall.h — "卸载框架并清除所有数据" entry, called from the settings dialog.
 *
 * Deletes the framework from the game folder and exits the game. Two groups of files:
 * the ones this process has not mapped yet go immediately; winhttp.dll, baselib.dll and
 * dotnet\ stay locked by the running process, so a small cmd helper removes them once the
 * game has closed. Never returns: the process exits so the game cannot start half-removed.
 */
#ifndef LIMBUS_UNINSTALL_H
#define LIMBUS_UNINSTALL_H

#include <windows.h>

/* Asks for confirmation, then uninstalls. Returns only when the user declines. */
void limbus_uninstall_run(HWND owner);

#endif
