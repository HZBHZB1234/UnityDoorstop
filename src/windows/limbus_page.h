/*
 * limbus_page.h — PortableLethe start page (vanilla / private server gate).
 *
 * Shown once per game launch, right after GameAssembly resolved il2cpp_init and
 * before CoreCLR/BepInEx is loaded. Must NOT be called from DllEntry (loader
 * lock).
 */
#ifndef LIMBUS_PAGE_H
#define LIMBUS_PAGE_H

#include "../util/util.h"

/* Return value of limbus_page_choice(). */
#define LIMBUS_PAGE_CHOICE_VANILLA 0 /* boot vanilla: no CoreCLR, no BepInEx */
#define LIMBUS_PAGE_CHOICE_PRIVATE 1 /* boot the private server stack */
#define LIMBUS_PAGE_CHOICE_ABORT 2   /* user cancelled: do not start the game */

/*
 * @brief Ask the user which mode to boot.
 *
 * Blocks until the user answers. Closing the window, Alt+F4 and Esc all mean
 * ABORT — the caller must quit the process, because falling back to vanilla
 * would start the official client behind the user's back.
 *
 * Caches the answer: repeated calls return the first answer.
 *
 * @return LIMBUS_PAGE_CHOICE_VANILLA / _PRIVATE / _ABORT
 */
int limbus_page_choice(void);

/* @brief Reset the cached answer (no-op in production, used by tests). */
void limbus_page_reset(void);

#endif
