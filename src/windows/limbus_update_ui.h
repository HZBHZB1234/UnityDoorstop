/*
 * limbus_update_ui.h — the framework update window.
 *
 * A separate top-level window (modal over the start page) instead of a banner, per
 * the product decision: it only appears when there really is something to say — a new
 * version, an update in progress, or a failure. It drives limbus_update.h's state
 * machine through its buttons and repaints from its snapshot.
 */
#ifndef LIMBUS_UPDATE_UI_H
#define LIMBUS_UPDATE_UI_H

#include <windows.h>

/* Opens the window and runs it modally over `owner` (like the settings dialog).
 * `manual` = 1 means the user asked for this check from the settings dialog, so the
 * window also reports "already up to date"; 0 means it was popped for a known update.
 * Returns immediately when the window is already open. */
void limbus_update_window_open(HWND owner, int manual);

int limbus_update_window_is_open(void);

#endif
