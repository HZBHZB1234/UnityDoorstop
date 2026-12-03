/*
 * limbus_settings.h — settings dialog for the LimbusPrivate start page.
 *
 * Edits LimbusPrivate/launcher.json in place: only the keys it owns are
 * rewritten, everything else in the file is preserved.
 */
#ifndef LIMBUS_SETTINGS_H
#define LIMBUS_SETTINGS_H

#include "../util/util.h"
#include <windows.h>

/* Shows the modal settings dialog; returns when it is closed. */
void limbus_settings_run(HWND owner);

#endif
