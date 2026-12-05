/*
 * limbus_str.h — bounded, CRT-free formatting for the freestanding build.
 *
 * wsprintfW (user32) has no idea how large the destination is: it truncates every
 * result at 1024 characters. That is where the uninstall script lost its tail (six
 * %s of a game path) and left winhttp.dll / dotnet\ behind, and why the log buffer
 * could swallow a message silently.
 *
 * The functions below are the strsafe StringCch*W shape the callers use — the length
 * comes from the destination — but the formatting itself is the OS formatter:
 * ntdll.dll exports the CRT's _vsnwprintf on every Windows version, and it is
 * resolved once at runtime so the import table keeps its zero-CRT shape. MinGW's own
 * strsafe.h cannot be used here: it is not header-only (its inline variant is behind
 * __CRT_STRSAFE_IMPL and then pulls fgetwc/getc/__acrt_iob_func from the CRT).
 */
#ifndef LIMBUS_STR_H
#define LIMBUS_STR_H

#include <stdarg.h>
#include <stddef.h> /* size_t, wchar_t: this header is included before <windows.h> in places */

/* Formats into at most `cchDest` characters, terminator included. Returns the number
 * of characters written, or -1 when the text did not fit or the OS formatter is
 * unavailable (the destination is still terminated in that case). */
int StringCchVPrintfW(wchar_t *pszDest, size_t cchDest, const wchar_t *pszFormat,
                      va_list argList);

int StringCchPrintfW(wchar_t *pszDest, size_t cchDest, const wchar_t *pszFormat, ...);

#endif
