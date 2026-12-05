/*
 * limbus_http.h — HTTPS for the framework self-update.
 *
 * Why WinINet and not WinHTTP: this DLL *is* winhttp.dll. Loading "winhttp.dll" by
 * name would resolve to ourselves, so the update path uses WinINet, loaded from the
 * system directory only (never from the game folder) and only at runtime, which also
 * keeps the proxy's own import table untouched.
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

/* GET into memory (manifest-sized documents). Returns LIMB_HTTP_*; `status` gets the
 * HTTP status code when a response was received. */
int limb_http_get(const wchar_t *url, char *out, int cap, int *out_len, int *status, wchar_t *err,
                  int err_cap);

/* GET into a file (the release zip), streaming with progress. */
int limb_http_download(const wchar_t *url, const wchar_t *path, limb_http_progress cb, void *user,
                       int *status, long long *total_out, wchar_t *err, int err_cap);

#endif
