/*
 * limbus_update.c — framework (launcher) self-update: version, manifest, download,
 * extraction, verification and the exit-then-apply helper.
 *
 * See limbus_update.h for the shape of the pipeline. Everything that touches the
 * network or the file system runs on a worker thread; the UI only reads a snapshot,
 * so a slow release server can never freeze the start page.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32 + vendored yyjson.
 */
#include "vendor/yyjson/yyjson.h" /* first: it must see the plain C names, not our macros */

#include "limbus_update.h"

#include "limbus_hash.h"
#include "limbus_http.h"
#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_update_ui.h"
#include "limbus_zip.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"

#include <windows.h>

#define JSON_CAP 65536
#define MANIFEST_CAP 262144
/* the installed pack manifest is ~80 KB (it lists every file with its sha256), so it does
 * not fit in JSON_CAP: reading it with the small cap made the version read as "unknown" */
#define VERSION_FILE_CAP 1048576
#define URL_CAP 1024
#define MAX_CANDIDATES 5
#define CACHE_TTL_SECONDS 21600 /* 6 hours */

#define REL_CACHE TEXT("PortableLethe\\state\\fw-check.json")
#define REL_SKIP TEXT("PortableLethe\\state\\fw-skip.json")
#define REL_STAGED TEXT("PortableLethe\\state\\fw-staged.json")
#define REL_MANIFEST TEXT("PortableLethe\\state\\fw-manifest.json")
#define REL_FAILED TEXT("PortableLethe\\state\\fw-apply-failed.txt")
#define REL_LOCK TEXT("PortableLethe\\state\\fw-running.lock")
#define REL_LOG TEXT("PortableLethe\\logs\\update.log")
#define REL_UPDATES TEXT("PortableLethe\\updates")

/* ---- shared state ---- */
static limb_fw_state g_state;
static CRITICAL_SECTION g_lock;
static int g_lock_ready;
static HWND g_page;
static HANDLE g_thread;
static volatile LONG g_cancel;
static int g_dismissed;   /* "later" pressed in this session */
static int g_prompt_now;  /* the page should open the window on its next tick */
static HANDLE g_running_lock; /* held open so the apply helper can tell we are alive */
static HANDLE g_apply_proc;   /* the apply helper, so it is never spawned twice */

static wchar_t g_current[32] = L"unknown";
static wchar_t g_manifest_url[URL_CAP];
static int g_auto_check = 1;
static int g_accel_direct_only;
static int g_accel_proxy_first;
static wchar_t g_prefixes[3][URL_CAP];
static int g_prefix_count;

/* ------------------------------------------------------------------ */
/* tiny narrow helpers (no CRT: strcmp is not available)               */
/* ------------------------------------------------------------------ */

static int ascii_eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    int i = 0;
    for (; a[i] && b[i]; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return a[i] == 0 && b[i] == 0;
}

static int ascii_eq(const char *a, const char *b) {
    int i = 0;
    for (; a[i] && b[i]; i++)
        if (a[i] != b[i]) return 0;
    return a[i] == 0 && b[i] == 0;
}

/* ------------------------------------------------------------------ */
/* state access                                                        */
/* ------------------------------------------------------------------ */

static void ensure_lock(void) {
    if (g_lock_ready) return;
    InitializeCriticalSection(&g_lock);
    g_lock_ready = 1;
}

static void state_set(limb_fw_phase phase) {
    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.phase = phase;
    LeaveCriticalSection(&g_lock);
}

static void state_fail(limb_fw_error err, const wchar_t *detail, int status) {
    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.phase = LIMB_FW_ERROR;
    g_state.error = err;
    g_state.http_status = status;
    g_state.percent = -1;
    lstrcpynW(g_state.detail, detail ? detail : TEXT(""), 256);
    LeaveCriticalSection(&g_lock);
    LOG("update: 失败 err=%d status=%d detail=%s", (int)err, status, detail ? detail : TEXT(""));
}

void limbus_fw_snapshot(limb_fw_state *out) {
    ensure_lock();
    EnterCriticalSection(&g_lock);
    *out = g_state;
    LeaveCriticalSection(&g_lock);
}

/* ------------------------------------------------------------------ */
/* launcher.json keys                                                  */
/* ------------------------------------------------------------------ */

static void load_settings(void) {
    lstrcpynW(g_manifest_url,
              TEXT("https://github.com/HZBHZB1234/PortableLethe/releases/latest/download/"
                   "framework-manifest.json"),
              URL_CAP);
    g_auto_check = 1;
    g_accel_direct_only = 0;
    g_accel_proxy_first = 0;
    g_prefix_count = 0;

    int len = 0;
    char *text = limbus_read_text(TEXT("PortableLethe\\launcher.json"), JSON_CAP, &len);
    if (!text) return;

    yyjson_doc *doc = yyjson_read_opts((char *)text, (size_t)len,
                                       YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_ALLOW_BOM | YYJSON_READ_ALLOW_BOM,
                                       NULL, NULL);
    free(text);
    if (!doc) return;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (root && yyjson_is_obj(root)) {
        yyjson_val *v = yyjson_obj_get(root, "FrameworkManifestUrl");
        if (v && yyjson_is_str(v) && yyjson_get_str(v)[0])
            MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, g_manifest_url, URL_CAP);

        v = yyjson_obj_get(root, "FrameworkUpdateMode");
        if (v && yyjson_is_str(v)) g_auto_check = ascii_eq_ci(yyjson_get_str(v), "off") ? 0 : 1;

        v = yyjson_obj_get(root, "AccelMode");
        if (v && yyjson_is_str(v)) {
            const char *mode = yyjson_get_str(v);
            if (ascii_eq_ci(mode, "direct")) g_accel_direct_only = 1;
            else if (ascii_eq_ci(mode, "proxy")) g_accel_proxy_first = 1;
        }

        yyjson_val *prefixes = yyjson_obj_get(root, "AccelPrefixes");
        if (prefixes && yyjson_is_arr(prefixes)) {
            yyjson_arr_iter iter = yyjson_arr_iter_with(prefixes);
            yyjson_val *item;
            while ((item = yyjson_arr_iter_next(&iter)) != NULL && g_prefix_count < 3) {
                if (!yyjson_is_str(item)) continue;
                const char *s = yyjson_get_str(item);
                if (!s || !s[0]) continue;
                if (MultiByteToWideChar(CP_UTF8, 0, s, -1, g_prefixes[g_prefix_count], URL_CAP) > 0)
                    g_prefix_count++;
            }
        }
    }
    yyjson_doc_free(doc);
}

/* ------------------------------------------------------------------ */
/* version                                                             */
/* ------------------------------------------------------------------ */

/* Parses "x.y.z" (a trailing -suffix or +meta is ignored). Returns the part count,
 * or 0 when the string does not start with a number. */
static int parse_version(const wchar_t *text, int parts[4]) {
    parts[0] = parts[1] = parts[2] = parts[3] = 0;
    if (!text || !text[0]) return 0;

    int part = 0;
    int digits = 0;
    for (int i = 0; text[i] && part < 4; i++) {
        wchar_t c = text[i];
        if (c >= L'0' && c <= L'9') {
            parts[part] = parts[part] * 10 + (int)(c - L'0');
            digits = 1;
        } else if (c == L'.') {
            if (!digits) return 0;
            part++;
            digits = 0;
        } else {
            break;
        }
    }
    if (!digits) return 0;
    return part + 1;
}

int limbus_version_compare(const wchar_t *candidate, const wchar_t *installed) {
    int a[4], b[4];
    int na = parse_version(candidate, a);
    int nb = parse_version(installed, b);
    if (na == 0 || nb == 0) {
        LOG("update: 版本号无法比较（清单 \"%s\" / 本机 \"%s\"），按不更新处理",
            candidate ? candidate : TEXT(""), installed ? installed : TEXT(""));
        return 0;
    }
    for (int i = 0; i < 4; i++)
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

void limbus_fw_load_version(void) {
    int len = 0;
    char *text = limbus_read_text(TEXT("framework-manifest.json"), VERSION_FILE_CAP, &len);
    if (text) {
        yyjson_doc *doc = yyjson_read(text, (size_t)len, YYJSON_READ_ALLOW_BOM);
        free(text);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *v = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "version") : NULL;
            if (v && yyjson_is_str(v)) {
                wchar_t version[32];
                if (MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, version, 32) > 0) {
                    lstrcpynW(g_current, version, 32);
                    yyjson_doc_free(doc);
                    LOG("update: 本机框架版本 %s", g_current);
                    return;
                }
            }
            yyjson_doc_free(doc);
        }
    }

    lstrcpynW(g_current, L"unknown", 32);
    LOG("update: 未找到 framework-manifest.json，版本未知");
}

const wchar_t *limbus_fw_version(void) { return g_current; }

/* ------------------------------------------------------------------ */
/* state files                                                         */
/* ------------------------------------------------------------------ */

static void write_state_json(const wchar_t *rel, const wchar_t *json) {
    int bytes = WideCharToMultiByte(CP_UTF8, 0, json, -1, NULL, 0, NULL, NULL);
    if (bytes <= 0) return;
    char *u8 = (char *)malloc((size_t)bytes);
    if (!u8) return;
    WideCharToMultiByte(CP_UTF8, 0, json, -1, u8, bytes, NULL, NULL);
    limbus_write_text(rel, u8, bytes - 1);
    free(u8);
}

/* Escapes a value for a JSON string. Windows paths are full of backslashes, and an
 * unescaped one ("C:\Program Files") makes the whole state file unparsable. */
static void json_escape(const wchar_t *in, wchar_t *out, int cap) {
    int o = 0;
    if (cap <= 0) return;
    for (int i = 0; in[i] && o < cap - 8; i++) {
        wchar_t c = in[i];
        if (c == L'\\' || c == L'"') {
            out[o++] = L'\\';
            out[o++] = c;
        } else if (c == L'\n') {
            out[o++] = L'\\';
            out[o++] = L'n';
        } else if (c == L'\r') {
            out[o++] = L'\\';
            out[o++] = L'r';
        } else if (c == L'\t') {
            out[o++] = L'\\';
            out[o++] = L't';
        } else if (c < 0x20) {
            out[o++] = L' ';
        } else {
            out[o++] = c;
        }
    }
    out[o] = 0;
}

/* Lowercase hex (char) -> wide, for the log macros, which take wide strings. */
static void hex_to_wide(const char *hex, wchar_t *out, int cap) {
    int i = 0;
    for (; hex[i] && i < cap - 1; i++) out[i] = (wchar_t)hex[i];
    out[i] = 0;
}

static long long now_seconds(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    unsigned long long value = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (long long)((value - 116444736000000000ULL) / 10000000ULL);
}

typedef struct {
    wchar_t version[32];
    wchar_t url[URL_CAP];
    wchar_t sha256[72];
    wchar_t notes[URL_CAP];      /* release page (notesUrl) */
    wchar_t notes_text[4096];    /* release notes body, rendered in the update window */
    long long size;
} manifest_info;

/* Fills `info` from a manifest document. Returns 1 when it carries a version and a url. */
static int manifest_parse(const char *text, int len, manifest_info *info) {
    memset(info, 0, sizeof(*info));
    info->size = -1;

    yyjson_doc *doc = yyjson_read_opts((char *)text, (size_t)len,
                                       YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_ALLOW_BOM | YYJSON_READ_ALLOW_BOM,
                                       NULL, NULL);
    if (!doc) return 0;

    yyjson_val *root = yyjson_doc_get_root(doc);
    int ok = 0;
    if (root && yyjson_is_obj(root)) {
        yyjson_val *v = yyjson_obj_get(root, "version");
        if (v && yyjson_is_str(v) && yyjson_get_str(v)[0]) {
            MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->version, 32);

            v = yyjson_obj_get(root, "url");
            if (v && yyjson_is_str(v) && yyjson_get_str(v)[0]) {
                MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->url, URL_CAP);

                v = yyjson_obj_get(root, "sha256");
                if (v && yyjson_is_str(v))
                    MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->sha256, 72);

                v = yyjson_obj_get(root, "notesUrl");
                if (v && yyjson_is_str(v))
                    MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->notes, URL_CAP);

                v = yyjson_obj_get(root, "notes");
                if (v && yyjson_is_str(v) && yyjson_get_str(v)[0])
                    MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->notes_text, 4096);

                v = yyjson_obj_get(root, "size");
                if (v && yyjson_is_int(v)) info->size = (long long)yyjson_get_int(v);
                else if (v && yyjson_is_uint(v)) info->size = (long long)yyjson_get_uint(v);

                ok = 1;
            }
        }
    }

    yyjson_doc_free(doc);
    return ok;
}

/* The cached check: a relaunch shows the result instantly and stays offline for a while. */
static int read_cache(manifest_info *info, long long *checked_at) {
    *checked_at = 0;
    int len = 0;
    char *text = limbus_read_text(REL_CACHE, JSON_CAP, &len);
    if (!text) return 0;

    int ok = 0;
    yyjson_doc *doc = yyjson_read(text, (size_t)len, YYJSON_READ_ALLOW_BOM);
    if (doc) {
        yyjson_val *root = yyjson_doc_get_root(doc);
        yyjson_val *v = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "latest") : NULL;
        if (v && yyjson_is_str(v) && yyjson_get_str(v)[0]) {
            MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->version, 32);

            v = yyjson_obj_get(root, "url");
            if (v && yyjson_is_str(v))
                MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->url, URL_CAP);

            v = yyjson_obj_get(root, "sha256");
            if (v && yyjson_is_str(v))
                MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->sha256, 72);

            v = yyjson_obj_get(root, "notesUrl");
            if (v && yyjson_is_str(v))
                MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->notes, URL_CAP);

            v = yyjson_obj_get(root, "notes");
            if (v && yyjson_is_str(v))
                MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, info->notes_text, 4096);

            v = yyjson_obj_get(root, "size");
            info->size = (v && yyjson_is_int(v)) ? (long long)yyjson_get_int(v) : -1;

            v = yyjson_obj_get(root, "checkedAt");
            if (v && yyjson_is_int(v)) *checked_at = (long long)yyjson_get_int(v);
            else if (v && yyjson_is_uint(v)) *checked_at = (long long)yyjson_get_uint(v);

            ok = 1;
        }
        yyjson_doc_free(doc);
    }
    free(text);
    return ok;
}

static void write_cache(const manifest_info *info) {
    /* the notes body makes this document far too long for one format call, so the pieces
     * are concatenated and only the numbers go through a format string */
    wchar_t *json = (wchar_t *)malloc(sizeof(wchar_t) * 24576);
    wchar_t *notes = (wchar_t *)malloc(sizeof(wchar_t) * 12288);
    wchar_t tmp[64];
    if (!json) {
        free(notes);
        return;
    }
    json[0] = 0;

    wchar_t current[64], version[64], url[URL_CAP * 2], sha[160], notes_url[URL_CAP * 2];
    json_escape(g_current, current, 64);
    json_escape(info->version, version, 64);
    json_escape(info->url, url, URL_CAP * 2);
    json_escape(info->sha256, sha, 160);
    json_escape(info->notes, notes_url, URL_CAP * 2);
    if (notes) json_escape(info->notes_text, notes, 12288);

    lstrcatW(json, TEXT("{\n  \"checkedAt\": "));
    StringCchPrintfW(tmp, STR_LEN(tmp), TEXT("%d"), (int)now_seconds());
    lstrcatW(json, tmp);
    lstrcatW(json, TEXT(",\n  \"current\": \""));
    lstrcatW(json, current);
    lstrcatW(json, TEXT("\",\n  \"latest\": \""));
    lstrcatW(json, version);
    lstrcatW(json, TEXT("\",\n  \"url\": \""));
    lstrcatW(json, url);
    lstrcatW(json, TEXT("\",\n  \"sha256\": \""));
    lstrcatW(json, sha);
    lstrcatW(json, TEXT("\",\n  \"size\": "));
    StringCchPrintfW(tmp, STR_LEN(tmp), TEXT("%d"), (int)info->size);
    lstrcatW(json, tmp);
    lstrcatW(json, TEXT(",\n  \"notesUrl\": \""));
    lstrcatW(json, notes_url);
    lstrcatW(json, TEXT("\",\n  \"notes\": \""));
    lstrcatW(json, notes ? notes : L"");
    lstrcatW(json, TEXT("\"\n}\n"));

    write_state_json(REL_CACHE, json);
    free(notes);
    free(json);
}
/* "skip this version" remembers the exact version string. */
static int is_skipped(const wchar_t *version) {
    int len = 0;
    char *text = limbus_read_text(REL_SKIP, 4096, &len);
    if (!text) return 0;

    int skipped = 0;
    yyjson_doc *doc = yyjson_read(text, (size_t)len, YYJSON_READ_ALLOW_BOM);
    free(text);
    if (!doc) return 0;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *v = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "version") : NULL;
    if (v && yyjson_is_str(v)) {
        wchar_t tag[32];
        if (MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, tag, 32) > 0)
            skipped = lstrcmpiW(tag, version) == 0;
    }
    yyjson_doc_free(doc);
    return skipped;
}

static void write_skip(const wchar_t *version) {
    wchar_t json[128];
    StringCchPrintfW(json, STR_LEN(json), TEXT("{\n  \"version\": \"%s\"\n}\n"), version);
    write_state_json(REL_SKIP, json);
}

static int state_file_exists(const wchar_t *rel) {
    wchar_t path[MAX_PATH];
    limbus_game_dir(path, MAX_PATH);
    lstrcatW(path, TEXT("\\"));
    lstrcatW(path, rel);
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

/* The staged tree of a previous run (used to offer a retry after an apply failure). */
static int read_staged(wchar_t *version, int cap) {
    int len = 0;
    char *text = limbus_read_text(REL_STAGED, 4096, &len);
    if (!text) return 0;

    int ok = 0;
    yyjson_doc *doc = yyjson_read(text, (size_t)len, YYJSON_READ_ALLOW_BOM);
    free(text);
    if (!doc) return 0;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *v = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "version") : NULL;
    if (v && yyjson_is_str(v)
        && MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(v), -1, version, cap) > 0)
        ok = 1;
    yyjson_doc_free(doc);
    return ok;
}

/* Recursive delete of a staging tree (leaves the directory itself gone). */
static void delete_tree(const wchar_t *path) {
    wchar_t pattern[MAX_PATH];
    StringCchPrintfW(pattern, STR_LEN(pattern), TEXT("%s\\*"), path);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (lstrcmpW(fd.cFileName, TEXT(".")) == 0 || lstrcmpW(fd.cFileName, TEXT("..")) == 0)
                continue;

            wchar_t child[MAX_PATH];
            StringCchPrintfW(child, STR_LEN(child), TEXT("%s\\%s"), path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                delete_tree(child);
            } else {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
                    SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(path);
}

/* ------------------------------------------------------------------ */
/* url candidates (direct / acceleration prefixes)                     */
/* ------------------------------------------------------------------ */

static int build_candidates(const wchar_t *url, wchar_t list[][URL_CAP]) {
    int n = 0;

    if (!g_accel_direct_only && g_accel_proxy_first) {
        for (int i = 0; i < g_prefix_count && n < MAX_CANDIDATES; i++)
            StringCchPrintfW(list[n++], URL_CAP, TEXT("%s%s"), g_prefixes[i], url);
    }

    lstrcpynW(list[n++], url, URL_CAP);

    if (!g_accel_direct_only && !g_accel_proxy_first) {
        for (int i = 0; i < g_prefix_count && n < MAX_CANDIDATES; i++)
            StringCchPrintfW(list[n++], URL_CAP, TEXT("%s%s"), g_prefixes[i], url);
    }

    return n;
}

/* ------------------------------------------------------------------ */
/* manifest fetch (worker)                                             */
/* ------------------------------------------------------------------ */

static char g_manifest_text[MANIFEST_CAP];

/* Fetches the manifest, saving the body so the download worker can verify files
 * against it. Returns 1 on success. */
static int fetch_manifest(manifest_info *info) {
    wchar_t candidates[MAX_CANDIDATES][URL_CAP];
    int count = build_candidates(g_manifest_url, candidates);

    int last_status = 0;
    wchar_t err[256];
    err[0] = 0;

    for (int i = 0; i < count; i++) {
        if (g_cancel) return 0;

        int len = 0;
        int status = 0;
        LOG("update: 读取清单 %s", candidates[i]);
        int r = limb_http_get(candidates[i], g_manifest_text, MANIFEST_CAP, &len, &status, err, 256);
        last_status = status;

        if (r != LIMB_HTTP_OK) {
            LOG("update: 清单获取失败 %s（%s）", candidates[i], err);
            continue;
        }

        if (!manifest_parse(g_manifest_text, len, info)) {
            LOG("update: 清单解析失败 %s", candidates[i]);
            continue;
        }

        /* keep the body: the download worker verifies every extracted file against it */
        limbus_write_text(REL_MANIFEST, g_manifest_text, len);
        LOG("update: 清单 %s -> 最新 %s（%d 字节）", candidates[i], info->version, (int)info->size);
        return 1;
    }

    state_fail(last_status > 0 ? LIMB_FW_ERR_HTTP : LIMB_FW_ERR_NET, err, last_status);
    return 0;
}

/* ------------------------------------------------------------------ */
/* worker: check                                                       */
/* ------------------------------------------------------------------ */

/* wininet 初始化失败的统一出口：detail 带上 Win32 错误码（日志里有，UI 第二行也显示） */
static void fail_wininet(void) {
    unsigned long code = limb_http_last_error();
    wchar_t detail[64];
    if (code)
        StringCchPrintfW(detail, STR_LEN(detail), TEXT("wininet 不可用 (%lu)"), code);
    else
        lstrcpynW(detail, TEXT("wininet 不可用"), STR_LEN(detail));
    state_fail(LIMB_FW_ERR_NET, detail, 0);
}

static DWORD WINAPI worker_check(void *unused) {
    (void)unused;

    if (!limb_http_init(TEXT("PortableLethe"))) {
        fail_wininet();
        return 0;
    }

    state_set(LIMB_FW_CHECKING);

    manifest_info info;
    if (!fetch_manifest(&info)) return 0;
    if (g_cancel) {
        state_set(LIMB_FW_IDLE);
        return 0;
    }

    write_cache(&info);

    ensure_lock();
    EnterCriticalSection(&g_lock);
    lstrcpynW(g_state.latest, info.version, 32);
    lstrcpynW(g_state.notes_url, info.notes, URL_CAP);
    lstrcpynW(g_state.manual_url, info.url, URL_CAP);
    lstrcpynW(g_state.notes, info.notes_text, 4096);
    g_state.total = info.size;
    g_state.error = LIMB_FW_ERR_NONE;
    LeaveCriticalSection(&g_lock);

    int cmp = limbus_version_compare(info.version, g_current);
    if (cmp > 0 && !is_skipped(info.version)) {
        LOG("update: 发现新版本 %s（当前 %s）", info.version, g_current);
        state_set(LIMB_FW_AVAILABLE);
    } else {
        LOG("update: 已是最新或已忽略（清单 %s / 当前 %s）", info.version, g_current);
        state_set(LIMB_FW_LATEST);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* worker: download -> extract -> verify                               */
/* ------------------------------------------------------------------ */

static int verify_staged(const wchar_t *staging, const char *manifest_text, int manifest_len);

static int download_progress(long long got, long long total, void *user) {
    (void)user;
    if (g_cancel) return 0;

    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.got = got;
    g_state.total = total;
    g_state.percent = (total > 0) ? (int)((got * 100) / total) : -1;
    LeaveCriticalSection(&g_lock);
    return 1;
}

static int extract_progress(const wchar_t *name, int index, int count, void *user) {
    (void)name;
    (void)user;
    if (g_cancel) return 0;

    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.index = index;
    g_state.count = count;
    LeaveCriticalSection(&g_lock);
    return 1;
}

/* Rejects a manifest path that could escape the staging directory. */
static int safe_rel_path(const char *raw, wchar_t *out, int cap) {
    if (!raw || !raw[0]) return 0;
    if (raw[0] == '/' || raw[0] == '\\') return 0;
    for (int i = 0; raw[i]; i++) {
        if (raw[i] != '.') continue;
        if (raw[i + 1] != '.') continue;
        int before = (i == 0) || raw[i - 1] == '/' || raw[i - 1] == '\\';
        int after = (raw[i + 2] == 0) || raw[i + 2] == '/' || raw[i + 2] == '\\';
        if (before && after) return 0;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, raw, -1, out, cap) <= 0) return 0;
    for (int i = 0; out[i]; i++)
        if (out[i] == L'/') out[i] = L'\\';
    return 1;
}

/* Compares every file the manifest lists against what was extracted. */
static int verify_staged(const wchar_t *staging, const char *manifest_text, int manifest_len) {
    yyjson_doc *doc = yyjson_read((char *)manifest_text, (size_t)manifest_len, 0);
    if (!doc) return 0;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *files = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "files") : NULL;
    if (!files || !yyjson_is_arr(files)) {
        /* a manifest without a file list cannot prove integrity: refuse to apply */
        LOG("update: 清单没有 files 列表，拒绝应用");
        yyjson_doc_free(doc);
        return 0;
    }

    int count = (int)yyjson_arr_size(files);
    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.count = count;
    g_state.index = 0;
    LeaveCriticalSection(&g_lock);

    int ok = 1;
    int index = 0;
    yyjson_arr_iter iter = yyjson_arr_iter_with(files);
    yyjson_val *item;
    while ((item = yyjson_arr_iter_next(&iter)) != NULL) {
        index++;
        if (g_cancel) {
            ok = -1;
            break;
        }
        if (!yyjson_is_obj(item)) continue;

        yyjson_val *p = yyjson_obj_get(item, "path");
        yyjson_val *s = yyjson_obj_get(item, "sha256");
        if (!p || !yyjson_is_str(p) || !s || !yyjson_is_str(s)) continue;

        wchar_t rel[MAX_PATH];
        if (!safe_rel_path(yyjson_get_str(p), rel, MAX_PATH)) {
            LOG("update: 清单里有不安全的路径 %s", yyjson_get_str(p));
            ok = 0;
            break;
        }

        wchar_t full[MAX_PATH];
        StringCchPrintfW(full, STR_LEN(full), TEXT("%s\\%s"), staging, rel);

        wchar_t expect[72];
        if (MultiByteToWideChar(CP_UTF8, 0, yyjson_get_str(s), -1, expect, 72) <= 0) continue;

        char actual[65];
        if (!limb_sha256_file(full, actual)) {
            LOG("update: 缺少解压出的文件 %s", rel);
            ok = 0;
            break;
        }
        int same = 1;
        for (int k = 0; expect[k] || actual[k]; k++) {
            wchar_t a = (wchar_t)actual[k];
            wchar_t b = expect[k];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a + 32);
            if (b >= L'A' && b <= L'Z') b = (wchar_t)(b + 32);
            if (a != b) {
                same = 0;
                break;
            }
        }
        if (!same) {
            wchar_t wide_actual[80];
            hex_to_wide(actual, wide_actual, 80);
            LOG("update: 校验不符 %s（期望 %s，实际 %s）", rel, expect, wide_actual);
            ok = 0;
            break;
        }

        ensure_lock();
        EnterCriticalSection(&g_lock);
        g_state.index = index;
        LeaveCriticalSection(&g_lock);
    }

    yyjson_doc_free(doc);
    return ok;
}

static DWORD WINAPI worker_download(void *unused) {
    (void)unused;

    g_cancel = 0;

    limb_fw_state snap;
    limbus_fw_snapshot(&snap);
    if (snap.latest[0] == 0 || snap.manual_url[0] == 0) {
        state_fail(LIMB_FW_ERR_MANIFEST, TEXT("没有可用的更新信息"), 0);
        return 0;
    }

    if (!limb_http_init(TEXT("PortableLethe"))) {
        fail_wininet();
        return 0;
    }

    /* make sure the updates directory exists */
    wchar_t updates[MAX_PATH];
    wchar_t game[MAX_PATH];
    limbus_game_dir(game, MAX_PATH);
    StringCchPrintfW(updates, STR_LEN(updates), TEXT("%s\\PortableLethe\\updates"), game);
    CreateDirectoryW(updates, NULL);

    wchar_t zip[MAX_PATH];
    StringCchPrintfW(zip, STR_LEN(zip), TEXT("%s\\PortableLethe-%s-win-x64.zip"), updates, snap.latest);

    wchar_t staging[MAX_PATH];
    StringCchPrintfW(staging, STR_LEN(staging), TEXT("%s\\%s"), updates, snap.latest);

    state_set(LIMB_FW_DOWNLOADING);
    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.percent = -1;
    g_state.got = 0;
    g_state.total = snap.total;
    LeaveCriticalSection(&g_lock);

    /* download (with the same direct/accelerated retry list as the manifest) */
    wchar_t candidates[MAX_CANDIDATES][URL_CAP];
    int count = build_candidates(snap.manual_url, candidates);
    int downloaded = 0;
    int last_status = 0;
    wchar_t err[256];
    err[0] = 0;

    for (int i = 0; i < count && !downloaded; i++) {
        if (g_cancel) break;
        LOG("update: 下载 %s", candidates[i]);
        int r = limb_http_download(candidates[i], zip, download_progress, NULL, &last_status, NULL,
                                   err, 256);
        if (r == LIMB_HTTP_OK) {
            downloaded = 1;
            break;
        }
        if (r == LIMB_HTTP_CANCEL) break;
        LOG("update: 下载失败 %s（%s）", candidates[i], err);
    }

    if (g_cancel) {
        DeleteFileW(zip);
        state_set(LIMB_FW_IDLE);
        return 0;
    }
    if (!downloaded) {
        state_fail(last_status > 0 ? LIMB_FW_ERR_HTTP : LIMB_FW_ERR_NET, err, last_status);
        return 0;
    }

    /* zip hash: the manifest is the authority, a mismatch is thrown away */
    wchar_t expected_zip_hash[72];
    int len = 0;
    char *manifest_text = limbus_read_text(REL_MANIFEST, MANIFEST_CAP, &len);
    if (!manifest_text) {
        DeleteFileW(zip);
        state_fail(LIMB_FW_ERR_MANIFEST, TEXT("清单缓存丢失"), 0);
        return 0;
    }

    manifest_info info;
    if (!manifest_parse(manifest_text, len, &info)) {
        free(manifest_text);
        DeleteFileW(zip);
        state_fail(LIMB_FW_ERR_MANIFEST, TEXT("清单缓存无法解析"), 0);
        return 0;
    }
    lstrcpynW(expected_zip_hash, info.sha256, 72);

    if (expected_zip_hash[0]) {
        char actual[65];
        if (!limb_sha256_file(zip, actual)) {
            free(manifest_text);
            DeleteFileW(zip);
            state_fail(LIMB_FW_ERR_DISK, TEXT("无法计算下载文件哈希"), 0);
            return 0;
        }
        int same = 1;
        for (int k = 0; expected_zip_hash[k] || actual[k]; k++) {
            wchar_t a = (wchar_t)actual[k];
            wchar_t b = expected_zip_hash[k];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a + 32);
            if (b >= L'A' && b <= L'Z') b = (wchar_t)(b + 32);
            if (a != b) {
                same = 0;
                break;
            }
        }
        if (!same) {
            wchar_t wide_actual[80];
            hex_to_wide(actual, wide_actual, 80);
            LOG("update: 下载文件校验不符（期望 %s，实际 %s）", expected_zip_hash, wide_actual);
            free(manifest_text);
            DeleteFileW(zip);
            state_fail(LIMB_FW_ERR_SHA, TEXT("zip sha256 不匹配"), 0);
            return 0;
        }
        wchar_t wide_actual[80];
        hex_to_wide(actual, wide_actual, 80);
        LOG("update: 下载文件校验通过（%s）", wide_actual);
    }

    /* extract */
    if (g_cancel) {
        free(manifest_text);
        DeleteFileW(zip);
        state_set(LIMB_FW_IDLE);
        return 0;
    }

    state_set(LIMB_FW_EXTRACTING);
    ensure_lock();
    EnterCriticalSection(&g_lock);
    g_state.index = 0;
    g_state.count = 0;
    g_state.percent = -1;
    LeaveCriticalSection(&g_lock);

    delete_tree(staging);

    char err_a[256];
    int r = limb_zip_extract(zip, staging, extract_progress, NULL, err_a, 256);
    if (r == -2 || g_cancel) {
        free(manifest_text);
        DeleteFileW(zip);
        state_set(LIMB_FW_IDLE);
        return 0;
    }
    if (r != 1) {
        free(manifest_text);
        DeleteFileW(zip);
        wchar_t werr[256];
        MultiByteToWideChar(CP_UTF8, 0, err_a, -1, werr, 256);
        state_fail(LIMB_FW_ERR_ZIP, werr, 0);
        return 0;
    }

    /* verify every file against the manifest */
    state_set(LIMB_FW_VERIFYING);
    int verified = verify_staged(staging, manifest_text, len);
    free(manifest_text);

    if (verified == -1 || g_cancel) {
        DeleteFileW(zip);
        state_set(LIMB_FW_IDLE);
        return 0;
    }
    if (verified != 1) {
        delete_tree(staging);
        DeleteFileW(zip);
        state_fail(LIMB_FW_ERR_SHA, TEXT("解压文件校验失败"), 0);
        return 0;
    }

    /* remember it, so a later session can retry without downloading again */
    wchar_t json[MAX_PATH * 4];
    wchar_t dir_json[MAX_PATH * 2], zip_json[MAX_PATH * 2], version_json[128];
    json_escape(staging, dir_json, MAX_PATH * 2);
    json_escape(zip, zip_json, MAX_PATH * 2);
    json_escape(snap.latest, version_json, 128);
    StringCchPrintfW(json, STR_LEN(json), TEXT("{\n  \"version\": \"%s\",\n  \"dir\": \"%s\",\n  \"zip\": \"%s\"\n}\n"),
              version_json, dir_json, zip_json);
    write_state_json(REL_STAGED, json);

    limbus_delete_file(REL_FAILED);

    LOG("update: v%s 已就绪（%s）", snap.latest, staging);
    state_set(LIMB_FW_STAGED);

    /* apply on exit right away: the user may just start playing */
    limbus_fw_apply();
    return 0;
}

/* ------------------------------------------------------------------ */
/* apply helper (exit -> copy)                                         */
/* ------------------------------------------------------------------ */

/* Keeps a file handle open for as long as this process lives; the helper deletes that
 * file to learn the game is gone (deleting an open file fails with a sharing violation,
 * so waiting for it is safe and never leaves the DLL renamed or deleted). */
static void create_running_lock(void) {
    if (g_running_lock) return;

    wchar_t path[MAX_PATH];
    limbus_game_dir(path, MAX_PATH);
    lstrcatW(path, TEXT("\\"));
    lstrcatW(path, REL_LOCK);

    g_running_lock = CreateFileW(path, GENERIC_WRITE, 0 /* no sharing */, NULL, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_running_lock == INVALID_HANDLE_VALUE) g_running_lock = NULL;
}

int limbus_fw_apply(void) {
    /* The worker spawns the helper as soon as the tree is staged, so the user can just
     * play. Clicking "restart and finish" must not start a second copy that would race
     * the first one. */
    if (g_apply_proc && WaitForSingleObject(g_apply_proc, 0) == WAIT_TIMEOUT) return 1;

    wchar_t version[32];
    if (!read_staged(version, 32)) {
        LOG("update: 没有已暂存版本，无法应用");
        return 0;
    }

    wchar_t game[MAX_PATH];
    limbus_game_dir(game, MAX_PATH);

    wchar_t staging[MAX_PATH];
    wchar_t zip[MAX_PATH];
    StringCchPrintfW(staging, STR_LEN(staging), TEXT("%s\\PortableLethe\\updates\\%s"), game, version);
    StringCchPrintfW(zip, STR_LEN(zip), TEXT("%s\\PortableLethe\\updates\\PortableLethe-%s-win-x64.zip"), game, version);

    create_running_lock();

    /* Each chunk is formatted into its own buffer and then appended, so no single format
     * call has to hold the whole script (the first version of this wrote one big format
     * string and cmd.exe got a file cut in the middle of a line: the copy ran, the
     * cleanup never did).
     *
     * Paths live in batch variables because the game directory is long; %%n%% in a C
     * format string is the literal %n% of the batch script. */
    wchar_t *script = (wchar_t *)malloc(sizeof(wchar_t) * 8192);
    wchar_t chunk[4096];
    if (!script) return 0;
    script[0] = 0;

#define FW_APPEND(...)                                                                             \
    do {                                                                                           \
        StringCchPrintfW(chunk, STR_LEN(chunk), __VA_ARGS__);                                 \
        lstrcatW(script, chunk);                                                                   \
    } while (0)

    FW_APPEND(TEXT("@echo off\r\n"
                   "setlocal\r\n"
                   "set G=%s\r\n"
                   "set S=%%G%%\\PortableLethe\\state\r\n"
                   "set U=%s\r\n"
                   "set Z=%s\r\n"
                   "set V=%s\r\n"
                   "set n=0\r\n"
                   ":wait\r\n"
                   "del /f /q \"%%S%%\\fw-running.lock\" >nul 2>&1\r\n"
                   "if not exist \"%%S%%\\fw-running.lock\" goto gone\r\n"
                   "set /a n+=1\r\n"
                   "if %%n%% GEQ 18000 exit\r\n"
                   "ping -n 3 127.0.0.1 >nul\r\n"
                   "goto wait\r\n"),
              game, staging, zip, version);

    /* A half-finished copy must never be reported as applied. The old script's success
     * check was `find <version> framework-manifest.json`, so a copy that landed the
     * manifest but not some other file (locked DLL, antivirus, permissions) still counted
     * as success, deleted the staged tree, and left the install permanently mixed: the
     * version file then says "up to date" and no later check ever repairs it.
     *
     * Now: the copy is verified against the staged tree (robocopy in list mode: same size
     * and timestamp, and exit 2 only means the destination has extra files, which the game
     * directory always does), and a failure keeps the zip + staged tree and writes
     * fw-apply-failed.txt so the next start offers a retry. Only the verified path
     * deletes anything. */
    FW_APPEND(TEXT(":gone\r\n"
                   "if exist \"%%S%%\\server.pid\" for /f \"usebackq\" %%%%p in (\"%%S%%\\server.pid\") "
                   "do taskkill /f /pid %%%%p >nul 2>&1\r\n"
                   "set rc=none\r\n"
                   "set t=0\r\n"
                   ":copy\r\n"
                   "xcopy \"%%U%%\\*\" \"%%G%%\\\" /E /Y /I /H /K >nul 2>&1\r\n"
                   "if not errorlevel 1 goto verify\r\n"
                   "set /a t+=1\r\n"
                   "if %%t%% GEQ 30 goto copy_failed\r\n"
                   "ping -n 3 127.0.0.1 >nul\r\n"
                   "goto copy\r\n"
                   ":copy_failed\r\n"
                   "set rc=xcopy\r\n"
                   "goto failed\r\n"));

    FW_APPEND(TEXT(":verify\r\n"
                   "where robocopy >nul 2>&1\r\n"
                   "if not errorlevel 1 goto verify_copy\r\n"
                   "echo verify skipped: robocopy not found >> \"%%G%%\\PortableLethe\\logs\\update.log\"\r\n"
                   "goto done\r\n"
                   ":verify_copy\r\n"
                   "robocopy \"%%U%%\" \"%%G%%\" /E /L /NJH /NJS /NP /NDL /NC /NS /NFL >nul\r\n"
                   "set rc=%%errorlevel%%\r\n"
                   "if \"%%rc%%\"==\"0\" goto done\r\n"
                   "if \"%%rc%%\"==\"2\" goto done\r\n"
                   "goto failed\r\n"));

    FW_APPEND(TEXT(":done\r\n"
                   "find \"%%V%%\" \"%%G%%\\framework-manifest.json\" >nul 2>&1\r\n"
                   "if not errorlevel 1 goto applied\r\n"
                   "set rc=manifest\r\n"
                   "goto failed\r\n"
                   ":applied\r\n"
                   "echo applied %%V%% >> \"%%G%%\\PortableLethe\\logs\\update.log\"\r\n"
                   "del /f /q \"%%Z%%\" >nul 2>&1\r\n"
                   "rmdir /s /q \"%%U%%\" >nul 2>&1\r\n"
                   "del /f /q \"%%S%%\\fw-staged.json\" >nul 2>&1\r\n"
                   "del /f /q \"%%S%%\\fw-apply-failed.txt\" >nul 2>&1\r\n"
                   "del /f /q \"%%~f0\" >nul 2>&1\r\n"
                   "exit\r\n"
                   /* The staged tree and the zip stay: the next start reads fw-staged.json
                    * and fw-apply-failed.txt and offers the retry again. */
                   ":failed\r\n"
                   "echo failed rc=%%rc%% >> \"%%G%%\\PortableLethe\\logs\\update.log\"\r\n"
                   "> \"%%S%%\\fw-apply-failed.txt\" echo failed rc=%%rc%%\r\n"
                   "exit\r\n"));

#undef FW_APPEND

    wchar_t bat[MAX_PATH];
    wchar_t temp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, temp);
    if (n == 0 || n >= MAX_PATH) {
        free(script);
        return 0;
    }
    StringCchPrintfW(bat, STR_LEN(bat), TEXT("%slp_fw_update_%lx.bat"), temp, GetCurrentProcessId());

    int ok = 0;
    HANDLE out = CreateFileW(bat, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out != INVALID_HANDLE_VALUE) {
        int bytes = WideCharToMultiByte(CP_OEMCP, 0, script, -1, NULL, 0, NULL, NULL);
        if (bytes > 0) {
            char *ansi = (char *)malloc((size_t)bytes);
            if (ansi) {
                WideCharToMultiByte(CP_OEMCP, 0, script, -1, ansi, bytes, NULL, NULL);
                DWORD written = 0;
                ok = WriteFile(out, ansi, (DWORD)(bytes - 1), &written, NULL) != 0;
                free(ansi);
            }
        }
        CloseHandle(out);
    }
    free(script);
    if (!ok) {
        LOG("update: 无法写入应用脚本");
        return 0;
    }

    wchar_t cmd[MAX_PATH * 2];
    StringCchPrintfW(cmd, STR_LEN(cmd), TEXT("cmd.exe /d /s /c \"\"%s\"\""), bat);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                        NULL, NULL, &si, &pi)
         != 0;
    if (ok) {
        CloseHandle(pi.hThread);
        if (g_apply_proc) CloseHandle(g_apply_proc);
        g_apply_proc = pi.hProcess;
        LOG("update: 应用助手已启动（退出游戏后覆盖安装）");
    } else {
        LOG("update: 应用助手启动失败 (%lu)", GetLastError());
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* worker plumbing                                                     */
/* ------------------------------------------------------------------ */

static void join_worker(void) {
    if (!g_thread) return;
    WaitForSingleObject(g_thread, 30000);
    CloseHandle(g_thread);
    g_thread = NULL;
}

static void start_worker(LPTHREAD_START_ROUTINE fn) {
    join_worker();
    g_cancel = 0;
    g_thread = CreateThread(NULL, 0, fn, NULL, 0, NULL);
    if (!g_thread) {
        LOG("update: 无法创建工作线程 (%lu)", GetLastError());
        state_fail(LIMB_FW_ERR_UNKNOWN, TEXT("无法创建工作线程"), 0);
    }
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

void limbus_fw_boot(HWND page) {
    ensure_lock();
    g_page = page;

    load_settings();
    limbus_fw_load_version();

    memset(&g_state, 0, sizeof(g_state));
    g_state.phase = LIMB_FW_IDLE;
    g_state.percent = -1;
    g_state.total = -1;
    lstrcpynW(g_state.current, g_current, 32);

    /* A failed apply from the previous run: keep the staged tree and offer a retry.
     * fw-apply-failed.txt is deliberately NOT deleted here: it is the only marker that the
     * install is still mixed, and the apply helper is the one that removes it (on success).
     * Deleting it after showing the prompt once meant that a dismissed prompt left the
     * install half-updated with nothing ever pointing at it again. */
    if (state_file_exists(REL_FAILED)) {
        wchar_t version[32];
        if (read_staged(version, 32)) {
            lstrcpynW(g_state.latest, version, 32);
            g_state.phase = LIMB_FW_STAGED;
            g_state.error = LIMB_FW_ERR_APPLY;
            lstrcpynW(g_state.detail, TEXT("上次退出时未能覆盖安装"), 256);
            g_prompt_now = 1;
            LOG("update: 上次应用未完成，保留 v%s 待重试", version);
            return;
        }
        limbus_delete_file(REL_FAILED);
    }

    if (!g_auto_check) {
        LOG("update: 自动检查已关闭（FrameworkUpdateMode=off）");
        return;
    }

    /* Use the cached result while it is fresh: no network needed on every launch. */
    manifest_info info;
    long long checked_at = 0;
    if (read_cache(&info, &checked_at)) {
        long long age = now_seconds() - checked_at;
        if (age >= 0 && age < CACHE_TTL_SECONDS) {
            lstrcpynW(g_state.latest, info.version, 32);
            lstrcpynW(g_state.notes_url, info.notes, URL_CAP);
            lstrcpynW(g_state.manual_url, info.url, URL_CAP);
            lstrcpynW(g_state.notes, info.notes_text, 4096);
            g_state.total = info.size;

            if (limbus_version_compare(info.version, g_current) > 0 && !is_skipped(info.version)) {
                g_state.phase = LIMB_FW_AVAILABLE;
                g_prompt_now = 1;
                LOG("update: 使用缓存结果，发现新版本 %s", info.version);
            } else {
                g_state.phase = LIMB_FW_LATEST;
                LOG("update: 使用缓存结果，当前已是最新（%s）", g_current);
            }
            return;
        }
    }

    start_worker(worker_check);
}

void limbus_fw_poll(HWND page) {
    if (!page) return;
    if (!IsWindowEnabled(page)) return; /* a dialog owns the page right now */

    ensure_lock();
    EnterCriticalSection(&g_lock);
    int phase = (int)g_state.phase;
    int should = g_prompt_now;
    g_prompt_now = 0;
    LeaveCriticalSection(&g_lock);

    if (limbus_update_window_is_open()) return;
    if (g_dismissed) return;

    if (should || phase == LIMB_FW_AVAILABLE) {
        if (phase == LIMB_FW_AVAILABLE || phase == LIMB_FW_STAGED || phase == LIMB_FW_LATEST)
            limbus_update_window_open(page, 0);
    }
}

int limbus_fw_should_prompt(void) {
    limb_fw_state snap;
    limbus_fw_snapshot(&snap);
    return !g_dismissed && (snap.phase == LIMB_FW_AVAILABLE || snap.phase == LIMB_FW_STAGED);
}

void limbus_fw_check_now(void) {
    ensure_lock();
    limb_fw_state snap;
    limbus_fw_snapshot(&snap);
    if (snap.phase == LIMB_FW_CHECKING || snap.phase == LIMB_FW_DOWNLOADING
        || snap.phase == LIMB_FW_EXTRACTING || snap.phase == LIMB_FW_VERIFYING)
        return;

    g_dismissed = 0;
    limbus_delete_file(REL_CACHE); /* a manual check must really ask the server */
    start_worker(worker_check);
}

void limbus_fw_start_download(void) {
    ensure_lock();
    limb_fw_state snap;
    limbus_fw_snapshot(&snap);
    if (snap.phase == LIMB_FW_DOWNLOADING || snap.phase == LIMB_FW_EXTRACTING
        || snap.phase == LIMB_FW_VERIFYING)
        return;

    if (snap.phase == LIMB_FW_STAGED) {
        /* already staged: just (re)start the helper */
        limbus_fw_apply();
        return;
    }

    start_worker(worker_download);
}

void limbus_fw_cancel_download(void) {
    g_cancel = 1;
    join_worker();
    limb_fw_state snap;
    limbus_fw_snapshot(&snap);
    if (snap.phase == LIMB_FW_DOWNLOADING || snap.phase == LIMB_FW_EXTRACTING
        || snap.phase == LIMB_FW_VERIFYING)
        state_set(LIMB_FW_IDLE);
}

void limbus_fw_skip_version(void) {
    limb_fw_state snap;
    limbus_fw_snapshot(&snap);
    if (snap.latest[0]) write_skip(snap.latest);
    g_dismissed = 1;
    LOG("update: 已忽略版本 %s", snap.latest);
}

void limbus_fw_dismiss(void) { g_dismissed = 1; }

void limbus_fw_shutdown(void) {
    g_cancel = 1;

    /* never block the launch for long; the HTTP/zip callbacks abort on g_cancel */
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }

    limb_http_free();

    /* The "process is alive" lock is deliberately NOT closed here: the apply helper
     * deletes that file to detect exit, so releasing it early would let the helper
     * copy over a running game. The OS closes it when this process ends. */
}
