/*
 * limbus_update.h — framework (launcher) self-update.
 *
 * The whole pipeline lives in the native page: version discovery, manifest fetch
 * (WinINet), download (WinINet), extraction (vendored miniz) and sha256 verification.
 * Only "copy the staged tree over the game directory" needs another process, because
 * winhttp.dll — this very DLL — is mapped into the running game and cannot replace
 * itself; a small cmd helper waits for this process to exit and then applies it (the
 * same technique the uninstall path already uses).
 *
 * Verified before use: the zip's sha256 against the manifest, and every extracted
 * file's sha256 against the manifest file list. A bad download can therefore never
 * be applied.
 */
#ifndef LIMBUS_UPDATE_H
#define LIMBUS_UPDATE_H

#include <windows.h>
#include <wchar.h>

typedef enum {
    LIMB_FW_IDLE = 0,
    LIMB_FW_CHECKING,
    LIMB_FW_LATEST,
    LIMB_FW_AVAILABLE,
    LIMB_FW_DOWNLOADING,
    LIMB_FW_EXTRACTING,
    LIMB_FW_VERIFYING,
    LIMB_FW_STAGED,
    LIMB_FW_ERROR
} limb_fw_phase;

typedef enum {
    LIMB_FW_ERR_NONE = 0,
    LIMB_FW_ERR_NET,
    LIMB_FW_ERR_HTTP,
    LIMB_FW_ERR_MANIFEST,
    LIMB_FW_ERR_SHA,
    LIMB_FW_ERR_ZIP,
    LIMB_FW_ERR_DISK,
    LIMB_FW_ERR_APPLY,
    LIMB_FW_ERR_UNKNOWN
} limb_fw_error;

typedef struct {
    limb_fw_phase phase;
    limb_fw_error error;
    int percent;     /* 0..100, -1 when the server did not report a size */
    long long got;   /* downloaded bytes */
    long long total; /* expected bytes, -1 when unknown */
    int index;       /* extraction / verification progress */
    int count;
    int http_status;
    wchar_t current[32];
    wchar_t latest[32];
    wchar_t notes_url[512];
    wchar_t manual_url[512]; /* the zip itself, for "download manually" */
    wchar_t notes[4096];     /* release notes text from the manifest (shown in the window) */
    wchar_t detail[256];     /* technical detail for the log / tooltip */
} limb_fw_state;

/* ---- version ------------------------------------------------------------------ */

/* Reads <game>\framework-manifest.json. Call once before the page paints. */
void limbus_fw_load_version(void);
const wchar_t *limbus_fw_version(void);

/* >0 when `candidate` is newer than `installed`; 0 when equal or unparsable (a typo in
 * a manifest must never replace a working install). */
int limbus_version_compare(const wchar_t *candidate, const wchar_t *installed);

/* ---- lifecycle ---------------------------------------------------------------- */

/* Called once by the start page: remembers the owner window, honours
 * FrameworkUpdateMode, and either starts a background check or uses the cached result. */
void limbus_fw_boot(HWND page);

/* Page timer tick (500 ms): pops the update window when a new version is known. */
void limbus_fw_poll(HWND page);

/* Settings "check for updates": starts a fresh check (no-op while one is running). */
void limbus_fw_check_now(void);

/* ---- window actions ----------------------------------------------------------- */

void limbus_fw_start_download(void);
void limbus_fw_cancel_download(void);
void limbus_fw_skip_version(void); /* "skip this version": remembered on disk */
void limbus_fw_dismiss(void);      /* "later": don't pop again in this session */
int limbus_fw_apply(void);         /* start the exit-then-copy helper; 1 when spawned */

/* Whether an update is available/actionable (the page uses it to decide on prompting). */
int limbus_fw_should_prompt(void);

void limbus_fw_snapshot(limb_fw_state *out);

/* Waits for a running worker (bounded) and releases WinINet. */
void limbus_fw_shutdown(void);

#endif
