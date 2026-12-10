/*
 * limbus_dashboard.h — the save dashboard ("存档面板") window and server lifecycle.
 *
 * The framework normally starts the local server from the preloader patcher, i.e. only while
 * the game boots. This module is the other entry point: a window that runs the same server
 * without the game (through PortableLethe\host\PortableLethe.Host.dll), so a save can be
 * edited before the game is launched.
 *
 * It also owns the "one server at a time" rule, which is why the shared helper for killing a
 * leftover server lives here rather than in the start page: the page and this window are the
 * only two places that start or stop a server, and both go through this file.
 */
#ifndef LIMBUS_DASHBOARD_H
#define LIMBUS_DASHBOARD_H

#include <windows.h>

/* Opens the window (starting the host process) or raises it when it is already open.
 * `owner` is only a hint for placement; the window is deliberately NOT owned by it, so
 * closing the settings dialog does not take the running server down with it. */
void limbus_dashboard_open(HWND owner);

/* Stops the host process (and with it the server) and destroys the window. Idempotent, and
 * safe to call when nothing was opened. Has no message loop of its own: the window is pumped
 * by whichever loop is running (settings dialog or start page). */
void limbus_dashboard_close(void);

/* True while the window exists. */
int limbus_dashboard_is_open(void);

/* Applies launcher.json "WindowTopMost" to a window that is already open, so saving the
 * setting takes effect without closing it. No-op when nothing was opened. */
void limbus_dashboard_apply_topmost(int on);

/* Terminates the process recorded in PortableLethe\state\server.pid, if any. Used before a
 * vanilla launch (a leftover server would keep holding the port) and by the dashboard's own
 * shutdown path. */
void limbus_server_stop_stale(void);

#endif
