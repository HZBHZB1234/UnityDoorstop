/*
 * limbus_str.c — bounded formatting, see limbus_str.h.
 *
 * Freestanding build: no CRT, only Win32 (and ntdll's own formatter, resolved by
 * name at runtime).
 */
#include "limbus_str.h"

#include <windows.h>

typedef int(__cdecl *vsnwprintf_fn)(wchar_t *, size_t, const wchar_t *, va_list);

/* ntdll.dll is mapped into every process and carries the CRT formatter the OS itself
 * formats with; msvcrt.dll is the fallback for images that hide it. Both are looked up
 * once — this runs on the update path, not in a hot loop. */
static vsnwprintf_fn resolve_formatter(void) {
    static vsnwprintf_fn formatter;

    if (formatter) return formatter;

    HMODULE module = GetModuleHandleW(TEXT("ntdll.dll"));
    if (module)
        formatter = (vsnwprintf_fn)(void *)GetProcAddress(module, "_vsnwprintf");

    if (!formatter) {
        module = GetModuleHandleW(TEXT("msvcrt.dll"));
        if (!module) module = LoadLibraryW(TEXT("msvcrt.dll"));
        if (module)
            formatter = (vsnwprintf_fn)(void *)GetProcAddress(module, "_vsnwprintf");
    }

    return formatter;
}

int StringCchVPrintfW(wchar_t *pszDest, size_t cchDest, const wchar_t *pszFormat,
                      va_list argList) {
    if (!pszDest || cchDest == 0) return -1;

    pszDest[0] = TEXT('\0');
    if (!pszFormat) return -1;

    vsnwprintf_fn formatter = resolve_formatter();
    if (!formatter) return -1;

    /* _vsnwprintf writes at most cchDest characters and, when the text does not fit,
     * leaves no terminator at all — cap it and terminate ourselves. */
    const int written = formatter(pszDest, cchDest, pszFormat, argList);
    pszDest[cchDest - 1] = TEXT('\0');
    return written;
}

int StringCchPrintfW(wchar_t *pszDest, size_t cchDest, const wchar_t *pszFormat, ...) {
    va_list args;
    va_start(args, pszFormat);
    const int written = StringCchVPrintfW(pszDest, cchDest, pszFormat, args);
    va_end(args);
    return written;
}
