#include "../util/util.h"
#include "wincrt.h"
#include <windows.h>
#include <shlwapi.h>

char *narrow(const char_t *str) {
#ifndef UNICODE
    char *result = (char *)malloc(strlen(str) + 1);
    strcpy(result, str);
    return result;
#else
    const int req_size =
        WideCharToMultiByte(CP_UTF8, 0, str, -1, NULL, 0, NULL, NULL);
    char *result = malloc(req_size * sizeof(char));
    WideCharToMultiByte(CP_UTF8, 0, str, -1, result, req_size, NULL, NULL);
    return result;
#endif
}

char_t *widen(const char *str) {
#ifndef UNICODE
    char_t *result = (char_t *)malloc(strlen(str) + 1);
    strcpy(result, str);
    return result;
#else
    const int req_size = MultiByteToWideChar(CP_UTF8, 0, str, -1, NULL, 0);
    wchar_t *result = malloc(req_size * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, str, -1, result, req_size);
    return result;
#endif
}

size_t get_module_path(void *module, char_t **result, size_t *size,
                       size_t free_space) {
    DWORD s = 0;
    DWORD len = 0;
    *result = NULL;

    /* GetModuleFileName truncates silently when the buffer is too small, and a SUCCESSFUL
     * call leaves the thread's last-error untouched — so testing GetLastError() (as the
     * upstream code does) can spin forever on a stale ERROR_INSUFFICIENT_BUFFER. Grow
     * while the returned length fills the buffer instead. */
    for (int attempt = 0; attempt < 16; attempt++) {
        if (*result != NULL)
            free(*result);
        s = (DWORD)((attempt + 1) * MAX_PATH + 1);
        *result = malloc(sizeof(char_t) * s);
        if (*result == NULL)
            return 0;

        len = GetModuleFileName(module, *result, s);
        if (len == 0)
            break;
        if (len + free_space < s)
            break;
    }

    if (size != NULL)
        *size = s;
    return len;
}

char_t *get_full_path(char_t *path) {
    const DWORD needed = GetFullPathName(path, 0, NULL, NULL);
    char_t *res = malloc(sizeof(char_t) * needed);
    GetFullPathName(path, needed, res, NULL);
    return res;
}

bool_t file_exists(char_t *file) {
    DWORD ab = GetFileAttributes(file);
    return ab != INVALID_FILE_ATTRIBUTES &&
           (ab & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool_t folder_exists(char_t *folder) {
    DWORD ab = GetFileAttributes(folder);
    return ab != INVALID_FILE_ATTRIBUTES &&
           (ab & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

char_t *program_path() {
    char_t *app_path = NULL;
    get_module_path(NULL, &app_path, NULL, 0);
    return app_path;
}

/* Path splitting is shlwapi's: PathRemoveFileSpec/PathFindFileName know about drive
 * roots, UNC prefixes and dots inside directory names, and never walk past the start
 * of the string the way the old hand-rolled scanner did on an empty path. */

char_t *get_folder_name(char_t *path) {
    const size_t len = strlen(path);
    char_t *result = malloc((len + 1) * sizeof(char_t));
    if (result == NULL)
        return NULL;
    strncpy(result, path, len);
    result[len] = TEXT('\0');

    PathRemoveFileSpec(result);

    /* The callers append their own separator, and PathRemoveFileSpec keeps the one of
     * a root ("C:\x.exe" -> "C:\"), so drop it: the directory part carries none. */
    const size_t parent_len = strlen(result);
    if (parent_len > 0 && result[parent_len - 1] == TEXT('\\'))
        result[parent_len - 1] = TEXT('\0');
    return result;
}

char_t *get_file_name(char_t *path, bool_t with_ext) {
    const char_t *name = PathFindFileName(path);
    size_t len = strlen(name);
    if (!with_ext) {
        /* returns the terminator itself when the name has no extension */
        const char_t *ext = PathFindExtension(name);
        if (ext != NULL)
            len = (size_t)(ext - name);
    }

    char_t *result = malloc((len + 1) * sizeof(char_t));
    if (result == NULL)
        return NULL;
    strncpy(result, name, len);
    result[len] = TEXT('\0');
    return result;
}

char_t *get_working_dir() {
    DWORD len = GetCurrentDirectory(0, NULL);
    char_t *result = malloc(sizeof(char_t) * len);
    GetCurrentDirectory(len, result);
    return result;
}

size_t get_file_size(void *file) { return (size_t)GetFileSize(file, NULL); }
