#include "il2cpp_map.h"

#include <windows.h>

/* Raised well above the real entry count (Limbus Company ships ~234
 * standard=obfuscated il2cpp pairs). The previous cap of 96 silently dropped
 * the majority of mappings, which would leave many standard il2cpp_* names
 * untranslated. */
#define MAX_MAP_ENTRIES 1024

static char g_std[MAX_MAP_ENTRIES][64];
static char g_obf[MAX_MAP_ENTRIES][64];
static int g_count = 0;
static char_t g_last_err[64] = TEXT("empty");

/* Minimal narrow string helpers (host CRT's strlen/strcmp are not guaranteed
 * available under the no-defaultlib build). */
static size_t str_len(const char *s) {
    if (!s)
        return 0;
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static int str_eq(const char *a, const char *b) {
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b);
}

/* Minimal wide string length (for the wide file PATH). */
static size_t wlen(const char_t *s) {
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static void set_err(const char_t *m) {
    size_t n = wlen(m);
    size_t cap = (sizeof(g_last_err) / sizeof(char_t)) - 1;
    if (n > cap)
        n = cap;
    memcpy(g_last_err, m, n * sizeof(char_t));
    g_last_err[n] = 0;
}

void il2cpp_map_reset(void) {
    g_count = 0;
    set_err(TEXT("empty"));
}

int il2cpp_map_set(const char *standard, const char *obfuscated) {
    if (!standard || !obfuscated || g_count >= MAX_MAP_ENTRIES)
        return 0;
    size_t sl = str_len(standard);
    size_t ol = str_len(obfuscated);
    if (sl == 0 || sl >= 64 || ol == 0 || ol >= 64)
        return 0;
    memcpy(g_std[g_count], standard, sl + 1);
    memcpy(g_obf[g_count], obfuscated, ol + 1);
    g_count++;
    return 1;
}

const char *il2cpp_map_obfuscated(const char *standard) {
    if (!standard)
        return 0;
    for (int k = 0; k < g_count; k++) {
        if (str_eq(g_std[k], standard))
            return g_obf[k];
    }
    return 0;
}

int il2cpp_map_count(void) { return g_count; }

const char *il2cpp_map_standard_at(int index) {
    return (index >= 0 && index < g_count) ? g_std[index] : 0;
}

const char *il2cpp_map_obfuscated_at(int index) {
    return (index >= 0 && index < g_count) ? g_obf[index] : 0;
}

const char_t *il2cpp_map_last_error(void) { return g_last_err; }

/* Write the recovered mapping to <dir>\il2cpp_mappings.txt so the managed
 * side (Il2CppInterop.Runtime Il2CppExportResolver) can use it. The file is
 * an OUTPUT of the runtime self-analysis, never an input. */
int il2cpp_map_write_file(const char_t *dir) {
    if (!dir || g_count <= 0) {
        set_err(TEXT("nothing to write"));
        return 0;
    }
    size_t dl = wlen(dir);
    if (dl == 0 || dl + 32 >= 2048) {
        set_err(TEXT("dir too long"));
        return 0;
    }

    char_t *path = (char_t *)malloc(2048 * sizeof(char_t));
    if (!path) {
        set_err(TEXT("malloc failed"));
        return 0;
    }
    memcpy(path, dir, dl * sizeof(char_t));
    size_t n = dl;
    if (path[n - 1] != TEXT('/') && path[n - 1] != TEXT('\\'))
        path[n++] = TEXT('\\');
    static const char_t fn[] = TEXT("il2cpp_mappings.txt");
    size_t fl = wlen(fn);
    memcpy(path + n, fn, fl * sizeof(char_t));
    path[n + fl] = 0;

    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(path);
    if (file == INVALID_HANDLE_VALUE) {
        set_err(TEXT("create failed"));
        return 0;
    }

    /* 234 行 "std=obf\n" 大约 30KB；一次性拼进缓冲区写。 */
    static char buf[256 * 1024];
    size_t used = 0;
    for (int k = 0; k < g_count && used + 132 < sizeof(buf); k++) {
        size_t sl = str_len(g_std[k]);
        size_t ol = str_len(g_obf[k]);
        memcpy(buf + used, g_std[k], sl);
        used += sl;
        buf[used++] = '=';
        memcpy(buf + used, g_obf[k], ol);
        used += ol;
        buf[used++] = '\n';
    }

    DWORD written = 0;
    int ok = WriteFile(file, buf, (DWORD)used, &written, NULL) &&
             written == (DWORD)used && FlushFileBuffers(file);
    CloseHandle(file);
    set_err(ok ? TEXT("ok") : TEXT("write failed"));
    return ok;
}
