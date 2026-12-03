/*
 * limbus_page.h — LimbusPrivate start page (vanilla / private server gate).
 *
 * Shown once per game launch, right after GameAssembly resolved il2cpp_init and
 * before CoreCLR/BepInEx is loaded. Must NOT be called from DllEntry (loader
 * lock).
 */
#ifndef LIMBUS_PAGE_H
#define LIMBUS_PAGE_H

#include "../util/util.h"

/*
 * @brief Ask the user which mode to boot.
 *
 * Blocks until the user picks a mode (or the window is closed, which counts as
 * vanilla). Caches the answer: repeated calls return the first answer.
 *
 * @return TRUE  = private server mode (load CoreCLR / BepInEx)
 *         FALSE = vanilla (skip injection entirely)
 */
bool_t limbus_page_wants_injection(void);

/* @brief Reset the cached answer (no-op in production, used by tests). */
void limbus_page_reset(void);

#endif
