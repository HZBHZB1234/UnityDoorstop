/*
 * limbus_http.h — HTTPS for the framework self-update.
 *
 * Why WinINet and not WinHTTP: this DLL *is* winhttp.dll. Loading "winhttp.dll" by
 * name would resolve to ourselves, so the update path uses WinINet, loaded from the
 * system directory only (never from the game folder) and only at runtime, which also
 * keeps the proxy's own import table untouched.
 *
 * Known hazard (issue #1): wininet resolves part of its proxy stack from whatever
 * module owns the name "WINHTTP.dll", i.e. from us. Newer Windows builds added
 * winhttp entry points there; when the proxy does not export them, InternetOpen
 * fails with 127 (ERROR_PROC_NOT_FOUND). The fix is the proxylist, not this file —
 * limb_http_init only logs the diagnostics that make such a report actionable.
 */
#ifndef LIMBUS_HTTP_H
#define LIMBUS_HTTP_H

#include <wchar.h>

#define LIMB_HTTP_OK 1
#define LIMB_HTTP_FAIL 0
#define LIMB_HTTP_CANCEL (-1)

/* `got`/`total` are bytes; `total` is -1 when the server did not say. Return 0 to
 * cancel the transfer. */
typedef int (*limb_http_progress)(long long got, long long total, void *user);

/* Loads wininet.dll from System32. Returns 1 on success. Safe to call twice. */
int limb_http_init(const wchar_t *user_agent);
void limb_http_free(void);

/* Win32 error behind the last limb_http_init failure (0 when it succeeded or the
 * failure carries no code). 127 = ERROR_PROC_NOT_FOUND, i.e. the in-process
 * winhttp.dll proxy is missing an export wininet asked for. */
unsigned long limb_http_last_error(void);

/* GET into memory (manifest-sized documents). Returns LIMB_HTTP_*; `status` gets the
 * HTTP status code when a response was received. */
int limb_http_get(const wchar_t *url, char *out, int cap, int *out_len, int *status, wchar_t *err,
                  int err_cap);

/* GET into a file (the release zip), streaming with progress. */
int limb_http_download(const wchar_t *url, const wchar_t *path, limb_http_progress cb, void *user,
                       int *status, long long *total_out, wchar_t *err, int err_cap);

#endif
