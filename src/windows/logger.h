#ifndef LOGGER_WIN_H
#define LOGGER_WIN_H
#if VERBOSE

#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"
#include <windows.h>

extern HANDLE log_handle;
extern char_t buffer[4096];

/* wsprintfW never sees the destination size and cuts every message at 1024 characters;
 * limbus_str.h formats into the buffer it is given instead. */

/* Doorstop's own log lives NEXT to the launcher state, not in the game root:
 * <game>\PortableLethe\logs\doorstop_<pid>.log. The directory is created here because
 * this runs before any managed code has had a chance to. */
static inline void init_logger() {
    CreateDirectoryW(TEXT("PortableLethe"), NULL);
    CreateDirectoryW(TEXT("PortableLethe\\logs"), NULL);

    StringCchPrintfW(buffer, STR_LEN(buffer), TEXT("PortableLethe\\logs\\doorstop_%lx.log"),
                     GetCurrentProcessId());
    log_handle = CreateFile(buffer, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log_handle == INVALID_HANDLE_VALUE) {
        /* the folder is not writable: fall back to the game root rather than losing the log */
        StringCchPrintfW(buffer, STR_LEN(buffer), TEXT("doorstop_%lx.log"), GetCurrentProcessId());
        log_handle = CreateFile(buffer, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
}

static inline void free_logger() { CloseHandle(log_handle); }

#if !defined(_MSVC_TRADITIONAL) || _MSVC_TRADITIONAL

/* the log line takes UTF-8 BYTES: wsprintf-style formatters return CHARACTERS, and
 * writing that count truncates every message that is not pure ASCII (all the CJK
 * ones). Count the narrowed bytes instead. */
static inline size_t log_bytes(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

#define LOG(message, ...)                                                      \
    {                                                                          \
        StringCchPrintfW(buffer, STR_LEN(buffer), TEXT(message) TEXT("\n"),    \
                         ##__VA_ARGS__);                                       \
        char *log_data = narrow(buffer);                                       \
        if (log_data) {                                                        \
            WriteFile(log_handle, log_data, (DWORD)log_bytes(log_data), NULL, NULL); \
            free(log_data);                                                    \
        }                                                                      \
    }
#else
#define LOG(message, ...)                                                      \
    {                                                                          \
        StringCchPrintfW(buffer, STR_LEN(buffer),                              \
                         TEXT(message) TEXT("\n") __VA_OPT__(, ) __VA_ARGS__); \
        char *log_data = narrow(buffer);                                       \
        if (log_data) {                                                        \
            WriteFile(log_handle, log_data, (DWORD)log_bytes(log_data), NULL, NULL); \
            free(log_data);                                                    \
        }                                                                      \
    }
#endif

#define ASSERT_F(test, message, ...)                                           \
    if (!(test)) {                                                             \
        char_t *buff = (char_t *)malloc(sizeof(char_t) * 1024);                \
        StringCchPrintfW(buff, 1024, TEXT(message) TEXT("\n"), __VA_ARGS__);   \
        MessageBox(NULL, buff, TEXT("Doorstop: Fatal"), MB_OK | MB_ICONERROR); \
        free(buff);                                                            \
        ExitProcess(EXIT_FAILURE);                                             \
    }

#define ASSERT(test, message)                                                  \
    if (!(test)) {                                                             \
        MessageBox(NULL, TEXT(message) TEXT("\n"), TEXT("Doorstop: Fatal"),               \
                   MB_OK | MB_ICONERROR);                                      \
        ExitProcess(EXIT_FAILURE);                                             \
    }

#define ASSERT_SOFT(test, ...)                                                 \
    if (!(test)) {                                                             \
        return __VA_ARGS__;                                                    \
    }

#endif
#endif