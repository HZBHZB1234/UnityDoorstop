/*
 * limbus_json.c — launcher.json access for the native dialogs (yyjson-backed).
 *
 * See limbus_json.h for why this exists. Freestanding build: no CRT, only the shims
 * from ../crt.h, Win32 and the vendored yyjson.
 */
#include "vendor/yyjson/yyjson.h" /* first: it must see the plain C names, not our macros */

#include "limbus_json.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"

#include <windows.h>

#define JSON_CAP 65536

/* Written when the file is missing or unreadable, and used to seed the in-memory
 * document in that case. Mirrors the keys the managed core models. */
static const char *JSON_DEFAULT =
    "{\n"
    "  \"ServerPort\": 5180,\n"
    "  \"ServerManifestUrl\": "
    "\"https://github.com/HZBHZB1234/OpenLethe/releases/latest/download/server-manifest.json\",\n"
    "  \"ServerUpdateMode\": \"on\",\n"
    "  \"ModsBaseUrl\": \"https://api.lethelc.site/\",\n"
    "  \"Mods\": [\"Lethe.dll\", \"ModularSkillScripts.dll\", \"motions.dll\"],\n"
    "  \"RequiredMods\": [\"Lethe.dll\"],\n"
    "  \"AccelMode\": \"auto\",\n"
    "  \"AccelPrefixes\": [\"https://gh-proxy.org/\", \"https://ghfast.top/\"],\n"
    "  \"RuntimeVersion\": \"9.0.11\",\n"
    "  \"HealthTimeoutSeconds\": 120,\n"
    "  \"AssetFetchMode\": \"cdn\",\n"
    "  \"AssetCatalogSource\": \"cdn\",\n"
    "  \"AssetCatalogSourceMigrated\": true,\n"
    "  \"AssetBundleProxy\": true,\n"
    "  \"BlockUnknownHosts\": true,\n"
    "  \"SkipServerStart\": false,\n"
    "  \"FrameworkManifestUrl\": "
    "\"https://github.com/HZBHZB1234/PortableLethe/releases/latest/download/framework-manifest.json\",\n"
    "  \"FrameworkUpdateMode\": \"on\",\n"
    "  \"Language\": \"auto\",\n"
    "  \"WindowTopMost\": false\n"
    "}\n";

static yyjson_mut_doc *g_doc;
static char g_bytes[JSON_CAP];   /* file content / UTF-8 staging */
static char g_wide_to_utf8[JSON_CAP];

void limbus_game_dir(wchar_t *out, int cap) {
    char_t *app = program_path();
    char_t *dir = get_folder_name(app);
    out[0] = 0;
    if (dir) lstrcpynW(out, dir, cap);
    free(app);
    free(dir);
}

static void config_path(wchar_t *out, int cap) {
    limbus_game_dir(out, cap);
    lstrcatW(out, TEXT("\\PortableLethe\\launcher.json"));
}

static void ensure_dir(void) {
    wchar_t path[MAX_PATH];
    limbus_game_dir(path, MAX_PATH);
    lstrcatW(path, TEXT("\\PortableLethe"));
    CreateDirectoryW(path, NULL);
}

/* Creates every directory component of `path` (inclusive). */
static void ensure_tree(const wchar_t *path) {
    wchar_t buf[MAX_PATH];
    lstrcpynW(buf, path, MAX_PATH);

    for (int i = 1; buf[i]; i++) {
        if (buf[i] != L'\\') continue;
        buf[i] = 0;
        CreateDirectoryW(buf, NULL);
        buf[i] = L'\\';
    }
    CreateDirectoryW(buf, NULL);
}

/* Expands <relpath> to <game>\<relpath>. */
static void full_path(const wchar_t *relpath, wchar_t *out, int cap) {
    wchar_t base[MAX_PATH];
    limbus_game_dir(base, MAX_PATH);
    StringCchPrintfW(out, (size_t)cap, TEXT("%s\\%s"), base, relpath);
}

char *limbus_read_text(const wchar_t *relpath, int max_bytes, int *out_len) {
    wchar_t path[MAX_PATH];
    full_path(relpath, path, MAX_PATH);
    if (out_len) *out_len = 0;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER size;
    size.QuadPart = 0;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > max_bytes) {
        CloseHandle(h);
        return NULL;
    }

    char *raw = (char *)malloc((size_t)size.QuadPart + 4);
    if (!raw) {
        CloseHandle(h);
        return NULL;
    }
    DWORD read = 0;
    BOOL ok = ReadFile(h, raw, (DWORD)size.QuadPart, &read, NULL);
    CloseHandle(h);
    if (!ok || read == 0) {
        free(raw);
        return NULL;
    }
    raw[read] = 0;
    raw[read + 1] = 0;
    raw[read + 2] = 0;

    /* UTF-16LE from an old build or a Notepad "Unicode" save */
    int utf16 = 0;
    DWORD skip = 0;
    if (read >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
        utf16 = 1;
        skip = 2;
    } else if (read > 2 && raw[0] == '{' && raw[1] == 0) {
        utf16 = 1;
    } else if (read >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB
               && (unsigned char)raw[2] == 0xBF) {
        /* UTF-8 BOM: Windows PowerShell 5.1's -Encoding UTF8 writes one, and our JSON
         * parsers reject it unless the caller passes YYJSON_READ_ALLOW_BOM */
        skip = 3;
    }

    if (!utf16) {
        /* keep ownership simple for the caller: move the text to the buffer start */
        if (skip > 0)
            for (DWORD i = 0; i + skip <= read + 1; i++) raw[i] = raw[i + skip];
        if (out_len) *out_len = (int)(read - skip);
        return raw;
    }

    int chars = (int)((read - skip) / sizeof(wchar_t));
    char *converted = (char *)malloc((size_t)chars * 3 + 4);
    if (!converted) {
        free(raw);
        return NULL;
    }
    int bytes = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t *)(raw + skip), chars, converted,
                                    chars * 3 + 1, NULL, NULL);
    free(raw);
    if (bytes <= 0) {
        free(converted);
        return NULL;
    }
    converted[bytes] = 0;
    if (out_len) *out_len = bytes;
    return converted;
}

int limbus_write_text(const wchar_t *relpath, const char *data, int len) {
    wchar_t path[MAX_PATH];
    wchar_t temp[MAX_PATH];
    wchar_t dir[MAX_PATH];
    full_path(relpath, path, MAX_PATH);

    lstrcpynW(dir, path, MAX_PATH);
    for (int i = (int)lstrlenW(dir) - 1; i > 0; i--) {
        if (dir[i] != L'\\') continue;
        dir[i] = 0;
        ensure_tree(dir);
        break;
    }

    StringCchPrintfW(temp, STR_LEN(temp), TEXT("%s.tmp"), path);
    HANDLE h = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        LOG("write %s: CreateFile failed (%lu)", temp, GetLastError());
        return 0;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &written, NULL) && written == (DWORD)len;
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(temp);
        return 0;
    }
    if (!MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING)) {
        LOG("write %s: MoveFileEx failed (%lu)", path, GetLastError());
        DeleteFileW(temp);
        return 0;
    }
    return 1;
}

int limbus_delete_file(const wchar_t *relpath) {
    wchar_t path[MAX_PATH];
    full_path(relpath, path, MAX_PATH);
    if (DeleteFileW(path)) return 1;
    return GetLastError() == ERROR_FILE_NOT_FOUND ? 1 : 0;
}

/* Seeds the document from JSON_DEFAULT. */
static size_t narrow_len(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void seed_defaults(void) {
    g_doc = yyjson_mut_doc_new(NULL);
    if (!g_doc) return;
    yyjson_doc *src = yyjson_read(JSON_DEFAULT, narrow_len(JSON_DEFAULT), 0);
    if (!src) {
        LOG("limbus json: 内置默认配置无法解析（构建错误）");
        return;
    }
    yyjson_mut_val *root = yyjson_val_mut_copy(g_doc, yyjson_doc_get_root(src));
    yyjson_doc_free(src);
    yyjson_mut_doc_set_root(g_doc, root);
}

void limbus_json_free(void) {
    if (g_doc) {
        yyjson_mut_doc_free(g_doc);
        g_doc = NULL;
    }
}

/* Copies the current file next to itself so a broken file is never lost. */
static void backup_broken(void) {
    wchar_t path[MAX_PATH];
    wchar_t backup[MAX_PATH];
    config_path(path, MAX_PATH);
    lstrcpynW(backup, path, MAX_PATH);
    lstrcatW(backup, TEXT(".bad"));
    if (CopyFileW(path, backup, FALSE)) {
        LOG("limbus json: 已备份损坏的配置 -> %s", backup);
    } else {
        LOG("limbus json: 备份失败 (%lu)", GetLastError());
    }
}

int limbus_json_load(void) {
    limbus_json_free();

    wchar_t path[MAX_PATH];
    config_path(path, MAX_PATH);

    g_bytes[0] = 0;
    DWORD read = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ReadFile(h, g_bytes, (DWORD)sizeof(g_bytes) - 1, &read, NULL);
        CloseHandle(h);
        g_bytes[read] = 0;
    }

    if (read == 0) {
        LOG("limbus json: 未找到 %s，使用默认配置", path);
        seed_defaults();
        return 0;
    }

    const char *json = g_bytes;
    size_t json_len = read;

    /* old builds wrote UTF-16LE (with or without a BOM); convert through a wide view */
    int utf16 = 0;
    int skip = 0;
    if (read >= 2 && g_bytes[0] == (char)0xFF && g_bytes[1] == (char)0xFE) {
        utf16 = 1;
        skip = 2;
    } else if (read > 2 && g_bytes[0] == '{' && g_bytes[1] == 0) {
        utf16 = 1;
    }
    if (utf16) {
        int chars = (int)((read - skip) / sizeof(wchar_t));
        if (chars >= JSON_CAP) chars = JSON_CAP - 1;
        int bytes = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t *)(g_bytes + skip), chars,
                                        g_wide_to_utf8, (int)sizeof(g_wide_to_utf8) - 1, NULL, NULL);
        if (bytes > 0) {
            g_wide_to_utf8[bytes] = 0;
            json = g_wide_to_utf8;
            json_len = (size_t)bytes;
        }
    }

    yyjson_read_err err;
    yyjson_doc *doc = yyjson_read_opts((char *)json, json_len,
                                       YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS
                                           | YYJSON_READ_ALLOW_BOM,
                                       NULL, &err);
    if (!doc) {
        /* point at the offending line instead of just "parse failed" */
        int line = 1;
        for (size_t i = 0; i < err.pos && i < json_len; i++)
            if (json[i] == '\n') line++;
        LOG("limbus json: 解析失败（第 %d 行，字节 %u）: %S", line, (unsigned)err.pos, err.msg);
        backup_broken();
        seed_defaults();
        return 0;
    }

    g_doc = yyjson_mut_doc_new(NULL);
    if (!g_doc) {
        yyjson_doc_free(doc);
        LOG("limbus json: 内存不足");
        return 0;
    }
    yyjson_mut_val *root = yyjson_val_mut_copy(g_doc, yyjson_doc_get_root(doc));
    yyjson_doc_free(doc);
    if (!root || !yyjson_mut_is_obj(root)) {
        LOG("limbus json: 顶层不是对象，使用默认配置");
        limbus_json_free();
        seed_defaults();
        return 0;
    }
    yyjson_mut_doc_set_root(g_doc, root);
    return 1;
}

void limbus_json_save(void) {
    if (!g_doc) return;

    size_t len = 0;
    char *out = yyjson_mut_write(g_doc, YYJSON_WRITE_PRETTY | YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
    if (!out) {
        LOG("limbus json: 序列化失败，未写入");
        return;
    }

    /* Prove the bytes are parseable before they touch the disk: the failure this
     * whole rewrite exists for was a file that could no longer be loaded. */
    yyjson_doc *check = yyjson_read(out, len, 0);
    if (!check) {
        LOG("limbus json: 生成的 JSON 无法解析，未写入");
        free(out);
        return;
    }
    yyjson_doc_free(check);

    /* Same atomic path as every other file this DLL writes: temp file + MoveFileEx, so a
     * crash or a full disk can never leave a half-written launcher.json behind. */
    ensure_dir();
    const int written = limbus_write_text(TEXT("PortableLethe\\launcher.json"), out, (int)len);
    free(out);

    wchar_t path[MAX_PATH];
    config_path(path, MAX_PATH);
    /* LOG expands to a block, so both branches need braces of their own */
    if (written) {
        LOG("limbus json: 已保存 %s", path);
    } else {
        LOG("limbus json: 写入失败 %s", path);
    }
}

/* ---- key access ------------------------------------------------------------- */

static yyjson_mut_val *root_obj(void) {
    return g_doc ? yyjson_mut_doc_get_root(g_doc) : NULL;
}

/* Keys are ASCII in practice, but the dialogs hold them as wchar_t. */
static const char *key_utf8(const wchar_t *key, char *buf, int cap) {
    int n = WideCharToMultiByte(CP_UTF8, 0, key, -1, buf, cap, NULL, NULL);
    if (n <= 0) {
        buf[0] = 0;
    }
    return buf;
}

static yyjson_mut_val *find_key(const wchar_t *key, char *buf, int cap) {
    yyjson_mut_val *root = root_obj();
    if (!root) return NULL;
    return yyjson_mut_obj_get(root, key_utf8(key, buf, cap));
}

int limbus_json_get_int(const wchar_t *key, int def) {
    char kb[256];
    yyjson_mut_val *v = find_key(key, kb, sizeof(kb));
    if (!v) return def;
    if (yyjson_mut_is_int(v)) return (int)yyjson_mut_get_int(v);
    if (yyjson_mut_is_uint(v)) return (int)yyjson_mut_get_uint(v);
    if (yyjson_mut_is_real(v)) return (int)yyjson_mut_get_real(v);
    /* a hand-edited file may hold the number as a string */
    if (yyjson_mut_is_str(v)) {
        const char *s = yyjson_mut_get_str(v);
        int value = 0, any = 0, neg = 0;
        if (s && *s == '-') {
            neg = 1;
            s++;
        }
        while (s && *s >= '0' && *s <= '9') {
            value = value * 10 + (*s - '0');
            any = 1;
            s++;
        }
        if (any) return neg ? -value : value;
    }
    return def;
}

int limbus_json_get_bool(const wchar_t *key, int def) {
    char kb[256];
    yyjson_mut_val *v = find_key(key, kb, sizeof(kb));
    if (!v) return def;
    if (yyjson_mut_is_bool(v)) return yyjson_mut_get_bool(v) ? 1 : 0;
    if (yyjson_mut_is_int(v)) return yyjson_mut_get_int(v) != 0;
    if (yyjson_mut_is_str(v)) {
        const char *s = yyjson_mut_get_str(v);
        if (s && (s[0] == 't' || s[0] == 'T' || s[0] == '1')) return 1;
        if (s && (s[0] == 'f' || s[0] == 'F' || s[0] == '0')) return 0;
    }
    return def;
}

void limbus_json_get_str(const wchar_t *key, wchar_t *out, int cap, const wchar_t *def) {
    if (cap <= 0) return;
    char kb[256];
    yyjson_mut_val *v = find_key(key, kb, sizeof(kb));
    out[0] = 0;
    if (v && yyjson_mut_is_str(v)) {
        const char *s = yyjson_mut_get_str(v);
        if (s && MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) > 0) return;
    }
    lstrcpynW(out, def ? def : TEXT(""), cap);
}

static void put_value(const wchar_t *key, yyjson_mut_val *value) {
    if (!g_doc || !value) return;
    yyjson_mut_val *root = root_obj();
    if (!root) return;
    char kb[256];
    yyjson_mut_val *k = yyjson_mut_strcpy(g_doc, key_utf8(key, kb, sizeof(kb)));
    if (k) yyjson_mut_obj_put(root, k, value);
}

void limbus_json_set_int(const wchar_t *key, int value) {
    if (!g_doc) return;
    put_value(key, yyjson_mut_int(g_doc, value));
}

void limbus_json_set_bool(const wchar_t *key, int value) {
    if (!g_doc) return;
    put_value(key, yyjson_mut_bool(g_doc, value ? true : false));
}

void limbus_json_set_str(const wchar_t *key, const wchar_t *value) {
    if (!g_doc) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, value ? value : L"", -1, g_bytes, (int)sizeof(g_bytes) - 1,
                                NULL, NULL);
    if (n <= 0) return;
    g_bytes[n] = 0;
    put_value(key, yyjson_mut_strcpy(g_doc, g_bytes));
}

/* ---- one-shot reads (never touch the shared document) ----------------------- */

int limbus_json_read_topmost(void) {
    int len = 0;
    char *text = limbus_read_text(TEXT("PortableLethe\\launcher.json"), JSON_CAP, &len);
    if (!text) return 0;

    yyjson_doc *doc = yyjson_read_opts(text, (size_t)len,
                                       YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS
                                           | YYJSON_READ_ALLOW_BOM,
                                       NULL, NULL);
    free(text);
    if (!doc) return 0;

    int on = 0;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (root && yyjson_is_obj(root)) {
        yyjson_val *v = yyjson_obj_get(root, "WindowTopMost");
        if (v && yyjson_is_bool(v)) {
            on = yyjson_get_bool(v) ? 1 : 0;
        } else if (v && yyjson_is_str(v)) {
            /* a hand-edited file may hold the flag as a string */
            const char *s = yyjson_get_str(v);
            if (s && (s[0] == 't' || s[0] == 'T' || s[0] == '1')) on = 1;
        }
    }
    yyjson_doc_free(doc);
    return on;
}
