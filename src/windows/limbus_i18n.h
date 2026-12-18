/*
 * limbus_i18n.h — localization for the native start page and its dialogs.
 *
 * Scope: the native UI only (start page, settings, mod policy, uninstall and the
 * framework update window). The managed core's console output is not localized.
 *
 * Resolution: launcher.json "Language" (default "auto") -> system UI language ->
 * built-in table (zh-Hans / en-US) -> optional
 * <game>\PortableLethe\i18n\<tag>.json override. Override keys are exactly the
 * LIMB_S_* names in this header (see i18n\README.md in the pack); "_name" renames
 * the language in the settings list, "_font" switches the UI font face.
 *
 * Switching language: call limb_i18n_init() again, then repaint the dialogs (the
 * owner-drawn controls read limb_str() when they paint, they never cache text).
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#ifndef LIMBUS_I18N_H
#define LIMBUS_I18N_H

#include <wchar.h>

typedef enum {
    /* start page */
    LIMB_S_PAGE_TITLE = 0,
    LIMB_S_PAGE_SUBTITLE,
    LIMB_S_PAGE_BTN_VANILLA,
    LIMB_S_PAGE_BTN_PRIVATE,
    LIMB_S_PAGE_BTN_OFFICIAL,
    LIMB_S_PAGE_DESC_VANILLA,
    LIMB_S_PAGE_DESC_PRIVATE,
    LIMB_S_PAGE_DESC_OFFICIAL,
    /* Only drawn when PortableLethe\official actually holds mods (the card is hidden otherwise),
     * so it is allowed to be one line of explanation for people who opted in. */
    LIMB_S_PAGE_HINT_OFFICIAL,
    LIMB_S_PAGE_BTN_SETTINGS,

    /* settings: labels */
    LIMB_S_SET_TITLE,
    LIMB_S_SET_NAV_GENERAL,
    LIMB_S_SET_NAV_NETWORK,
    LIMB_S_SET_NAV_MODS,
    LIMB_S_SET_NAV_ABOUT,
    LIMB_S_SET_MAINTENANCE,
    LIMB_S_SET_SERVER_PORT,
    LIMB_S_SET_ACCEL,
    LIMB_S_SET_MODS,
    LIMB_S_SET_MANIFEST,
    LIMB_S_SET_ASSET,
    LIMB_S_SET_NET,
    LIMB_S_SET_CATALOG,
    LIMB_S_SET_MODPOLICY,
    LIMB_S_SET_SERVER_AUTO,
    LIMB_S_SET_FW_AUTO,
    LIMB_S_SET_FW_VERSION,
    LIMB_S_SET_LANGUAGE,
    LIMB_S_SET_TOPMOST,
    LIMB_S_SET_CHECK_NOW,

    /* settings: hints and buttons */
    LIMB_S_SET_HINT_SAVE,
    LIMB_S_SET_HINT_SERVER,
    LIMB_S_SET_HINT_FW,
    LIMB_S_BTN_SAVE,
    LIMB_S_BTN_CANCEL,
    LIMB_S_BTN_MODPOLICY,
    LIMB_S_BTN_UNINSTALL,

    /* value labels */
    LIMB_S_ACCEL_AUTO,
    LIMB_S_ACCEL_PROXY,
    LIMB_S_ACCEL_DIRECT,
    LIMB_S_ASSET_LOCAL,
    LIMB_S_ASSET_CDN,
    LIMB_S_CATALOG_LOCAL,
    LIMB_S_CATALOG_CDN,
    LIMB_S_CATALOG_BUNDLED,
    LIMB_S_NET_ALLOW,
    LIMB_S_NET_BLOCK,
    LIMB_S_TOGGLE_ON,
    LIMB_S_TOGGLE_OFF,

    /* per-mod policy dialog */
    LIMB_S_MP_TITLE,
    LIMB_S_MP_HINT,
    LIMB_S_MP_NOTE,
    LIMB_S_POLICY_AUTO,
    LIMB_S_POLICY_HOLD,
    LIMB_S_POLICY_UNTRACKED,

    /* uninstall */
    LIMB_S_UNINSTALL_TITLE,
    LIMB_S_UNINSTALL_CONFIRM,
    LIMB_S_UNINSTALL_DONE,
    LIMB_S_UNINSTALL_DONE_LATE,

    /* framework update window */
    LIMB_S_UPD_TITLE,
    LIMB_S_UPD_CHECKING,
    LIMB_S_UPD_LATEST,
    LIMB_S_UPD_AVAILABLE,
    LIMB_S_UPD_DOWNLOADING,
    LIMB_S_UPD_BYTES,
    LIMB_S_UPD_EXTRACTING,
    LIMB_S_UPD_VERIFYING,
    LIMB_S_UPD_STAGED,
    LIMB_S_UPD_SIZE,
    LIMB_S_UPD_CURRENT,
    LIMB_S_UPD_ERR_NET,
    LIMB_S_UPD_ERR_HTTP,
    LIMB_S_UPD_ERR_MANIFEST,
    LIMB_S_UPD_ERR_SHA,
    LIMB_S_UPD_ERR_ZIP,
    LIMB_S_UPD_ERR_DISK,
    LIMB_S_UPD_ERR_APPLY,
    LIMB_S_UPD_ERR_UNKNOWN,
    LIMB_S_UPD_BTN_UPDATE,
    LIMB_S_UPD_BTN_LATER,
    LIMB_S_UPD_BTN_IGNORE,
    LIMB_S_UPD_BTN_RESTART,
    LIMB_S_UPD_BTN_RETRY,
    LIMB_S_UPD_BTN_CLOSE,
    LIMB_S_UPD_BTN_NOTES,
    LIMB_S_UPD_BTN_MANUAL,
    LIMB_S_UPD_BTN_CANCEL,

    /* language list */
    LIMB_S_LANG_AUTO_FORMAT,
    LIMB_S_LANG_NAME_ZH_HANS,
    LIMB_S_LANG_NAME_EN_US,

    /* save dashboard window (settings button + the window it opens) */
    LIMB_S_SET_BTN_DASHBOARD,
    LIMB_S_DASH_TITLE,
    LIMB_S_DASH_STAGE_RUNTIME,
    LIMB_S_DASH_STAGE_SERVER,
    /* The server rewrites the game's static tables before it can answer /health (first launch
     * after a game update). The sentence has to say "this takes a while": while it runs there
     * is nothing else for the window to show, and "starting the server" for a minute reads as
     * a hang. */
    LIMB_S_DASH_STAGE_STATIC_DATA,
    LIMB_S_DASH_READY,
    LIMB_S_DASH_STOPPED,
    LIMB_S_DASH_BTN_OPEN,
    LIMB_S_DASH_BTN_STOP,
    /* Format (%d = seconds): how long this window has been waiting. Shown only while starting;
     * it is the one signal that separates "working" from "hung" when a stage can take a minute. */
    LIMB_S_DASH_ELAPSED,
    LIMB_S_DASH_HINT,
    LIMB_S_DASH_ERR_NO_RUNTIME,
    LIMB_S_DASH_ERR_NO_SERVER,
    LIMB_S_DASH_ERR_NO_HEALTH,
    LIMB_S_DASH_ERR_DUPLICATE,
    LIMB_S_DASH_ERR_SKIP_SERVER,
    LIMB_S_DASH_ERR_SERVER_EXITED,
    LIMB_S_DASH_ERR_NO_HOST,
    LIMB_S_DASH_ERR_LAUNCH,
    LIMB_S_DASH_ERR_HOST_EXITED,
    LIMB_S_DASH_ERR_EXCEPTION,
    LIMB_S_DASH_ERR_UNKNOWN,

    /* about page: GitHub link */
    LIMB_S_SET_GITHUB,
    LIMB_S_BTN_GITHUB,

    LIMB_S_COUNT
} limb_str_id;

/* (Re)reads launcher.json's Language key, resolves the system language when it says
 * "auto", loads the built-in table and then an optional override file. Safe to call
 * more than once (that is how a language change is applied). */
void limb_i18n_init(void);

/* Localized string; never NULL, falls back to English and then to an empty string. */
const wchar_t *limb_str(int id);

/* Resolved language tag ("zh-Hans" / "en-US" / an external tag). */
const wchar_t *limb_i18n_tag(void);

/* UI font face (override files may set "_font"; defaults to Microsoft YaHei UI). */
const wchar_t *limb_i18n_font(void);

/* Language cycle for the settings dialog: index 0 is always "auto". */
int limb_i18n_language_count(void);
const wchar_t *limb_i18n_language_tag(int index);  /* value stored in launcher.json */
const wchar_t *limb_i18n_language_name(int index); /* display text */
int limb_i18n_language_index(void);                /* index of the current setting */

#endif
