/*
 * limbus_settings.c — settings dialog of the PortableLethe start page.
 *
 * Writes PortableLethe/launcher.json in place: only the four keys owned by this
 * dialog are touched, everything else in the file survives.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_settings.h"
#include "limbus_uninstall.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/paths.h"
#include "../util/util.h"

#include <windows.h>

#define SETTINGS_CLASS TEXT("PortableLetheSettingsClass")

#define IDC_PORT 3001
#define IDC_ACCEL 3002
#define IDC_MODS 3003
#define IDC_MANIFEST 3004
#define IDC_SAVE 3005
#define IDC_CANCEL 3006
#define IDC_ASSET 3007
#define IDC_NET 3008
#define IDC_CATALOG 3009
#define IDC_UNINSTALL 3010
#define IDC_MODPOLICY 3011

/* per-mod update policy dialog */
#define MODPOLICY_CLASS TEXT("PortableLetheModPolicyClass")
#define IDC_MP_BASE 3101
#define IDC_MP_SAVE 3110
#define IDC_MP_CANCEL 3111
#define MP_COUNT 3

#define JSON_CAP 8192

static wchar_t g_json[JSON_CAP];
static int g_json_len;
static int g_scale = 1;
static HWND g_hwnd;

static HFONT g_font_label;
static HFONT g_font_edit;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_field;
static HBRUSH g_brush_line;
static wchar_t g_accel[16];
static wchar_t g_asset[16];
static wchar_t g_catalog[16];
static wchar_t g_net[16];
static HWND g_edit_port;
static HWND g_edit_mods;
static HWND g_edit_manifest;
static HWND g_btn_accel;
static HWND g_btn_asset;
static HWND g_btn_catalog;
static HWND g_btn_net;

/* --- per-mod update policy dialog ------------------------------------------------ */

/* Fixed list: the common mods the launcher syncs. A mod that is not in launcher.json's "Mods"
 * has no effect here; the file stays the escape hatch for extra names. */
static const wchar_t *MOD_FILES[MP_COUNT] = {
    TEXT("Lethe.dll"),
    TEXT("ModularSkillScripts.dll"),
    TEXT("motions.dll"),
};

/* index 0 = auto, 1 = hold, 2 = untracked */
static const wchar_t *MOD_POLICIES[MP_COUNT] = {TEXT("auto"), TEXT("hold"), TEXT("untracked")};

static wchar_t mp_policy[MP_COUNT][16];
static HWND mp_hwnd;
static HWND mp_btn[MP_COUNT];

static int S(int v) { return v * g_scale; }

/* ------------------------------------------------------------------ */
/* tiny string helpers (no CRT)                                        */
/* ------------------------------------------------------------------ */

static int w_len(const wchar_t *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void w_cpy(wchar_t *dst, const wchar_t *src, int cap) {
    int i = 0;
    if (cap <= 0) return;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

/* returns index of needle in hay[0..len) or -1 */
static int w_find(const wchar_t *hay, int len, const wchar_t *needle) {
    int n = w_len(needle);
    if (n == 0 || len < n) return -1;
    for (int i = 0; i + n <= len; i++) {
        int j = 0;
        while (j < n && hay[i + j] == needle[j]) j++;
        if (j == n) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* launcher.json access                                                */
/* ------------------------------------------------------------------ */

static const wchar_t *JSON_DEFAULT =
    L"{\r\n"
    L"  \"ServerPort\": 5180,\r\n"
    L"  \"ServerManifestUrl\": "
    L"\"https://github.com/HZBHZB1234/OpenLethe/releases/latest/download/server-manifest.json\",\r\n"
    L"  \"ModsBaseUrl\": \"https://api.lethelc.site/\",\r\n"
    L"  \"Mods\": [\r\n    \"Lethe.dll\",\r\n    \"ModularSkillScripts.dll\",\r\n"
    L"    \"motions.dll\"\r\n  ],\r\n"
    L"  \"AccelMode\": \"auto\",\r\n"
    L"  \"AccelPrefixes\": [\r\n    \"https://gh-proxy.org/\",\r\n    \"https://ghfast.top/\"\r\n  ],\r\n"
    L"  \"RuntimeVersion\": \"9.0.11\",\r\n"
    L"  \"HealthTimeoutSeconds\": 120,\r\n"
    L"  \"AssetFetchMode\": \"cdn\",\r\n"
    L"  \"AssetCatalogSource\": \"bundled\",\r\n"
    L"  \"AssetBundleProxy\": true,\r\n"
    L"  \"BlockUnknownHosts\": true,\r\n"
    L"  \"SkipServerStart\": false\r\n"
    L"}\r\n";

static void config_path(wchar_t *out, int cap) {
    char_t *app = program_path();
    char_t *dir = get_folder_name(app);
    out[0] = 0;
    if (dir) {
        w_cpy(out, dir, cap);
        w_cpy(out + w_len(out), TEXT("\\PortableLethe\\launcher.json"), cap - w_len(out));
    }
    free(app);
    free(dir);
}

static void ensure_dir(void) {
    char_t *app = program_path();
    char_t *dir = get_folder_name(app);
    if (dir) {
        wchar_t path[MAX_PATH];
        w_cpy(path, dir, MAX_PATH);
        w_cpy(path + w_len(path), TEXT("\\PortableLethe"), MAX_PATH - w_len(path));
        CreateDirectoryW(path, NULL);
    }
    free(app);
    free(dir);
}

static void load_json(void) {
    wchar_t path[MAX_PATH];
    config_path(path, MAX_PATH);
    g_json_len = 0;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        /* read raw bytes; the managed core writes UTF-8, old builds wrote UTF-16LE */
        static BYTE raw[JSON_CAP * 2 + 2];
        DWORD read = 0;
        ReadFile(h, raw, (DWORD)sizeof(raw), &read, NULL);
        CloseHandle(h);

        if (read >= 2 && raw[0] == (BYTE)'{' && raw[1] == 0) {
            int chars = (int)(read / 2);
            if (chars > JSON_CAP - 1) chars = JSON_CAP - 1;
            for (int i = 0; i < chars; i++) g_json[i] = (wchar_t)(raw[i * 2] | (raw[i * 2 + 1] << 8));
            g_json[chars] = 0;
            g_json_len = chars;
            return;
        }

        if (read > 0 && raw[0] == '{') {
            int chars = MultiByteToWideChar(CP_UTF8, 0, (const char *)raw, (int)read, g_json,
                                            JSON_CAP - 1);
            if (chars > 0) {
                g_json[chars] = 0;
                g_json_len = chars;
                return;
            }
        }
    }

    w_cpy(g_json, JSON_DEFAULT, JSON_CAP);
    g_json_len = w_len(g_json);
}

static int json_value_span(const wchar_t *key, int *value_start, int *value_end) {
    wchar_t pattern[96];
    wsprintfW(pattern, TEXT("\"%s\""), key);
    int k = w_find(g_json, g_json_len, pattern);
    if (k < 0) return 0;

    int i = k + w_len(pattern);
    while (i < g_json_len && (g_json[i] == L' ' || g_json[i] == L'\t' || g_json[i] == L'\r' ||
                             g_json[i] == L'\n'))
        i++;
    if (i >= g_json_len || g_json[i] != L':') return 0;
    i++;
    while (i < g_json_len && (g_json[i] == L' ' || g_json[i] == L'\t' || g_json[i] == L'\r' ||
                             g_json[i] == L'\n'))
        i++;

    int start = i;
    int end;
    if (i < g_json_len && g_json[i] == L'"') {
        i++;
        while (i < g_json_len && g_json[i] != L'"') {
            if (g_json[i] == L'\\' && i + 1 < g_json_len) i++;
            i++;
        }
        end = (i < g_json_len) ? i + 1 : i;
    } else {
        while (i < g_json_len && g_json[i] != L',' && g_json[i] != L'}' && g_json[i] != L'\r' &&
               g_json[i] != L'\n')
            i++;
        end = i;
        while (end > start && (g_json[end - 1] == L' ' || g_json[end - 1] == L'\t')) end--;
    }

    *value_start = start;
    *value_end = end;
    return 1;
}

static int json_get_int(const wchar_t *key, int def) {
    int s, e;
    if (!json_value_span(key, &s, &e)) return def;
    int value = 0, any = 0, neg = 0;
    int i = s;
    if (i < e && g_json[i] == L'-') {
        neg = 1;
        i++;
    }
    for (; i < e; i++) {
        if (g_json[i] < L'0' || g_json[i] > L'9') break;
        value = value * 10 + (g_json[i] - L'0');
        any = 1;
    }
    if (!any) return def;
    return neg ? -value : value;
}

static int json_get_bool(const wchar_t *key, int def) {
    int s, e;
    if (!json_value_span(key, &s, &e) || e <= s) return def;
    if (g_json[s] == L't' || g_json[s] == L'T' || g_json[s] == L'1') return 1;
    if (g_json[s] == L'f' || g_json[s] == L'F' || g_json[s] == L'0') return 0;
    return def;
}

static void json_get_str(const wchar_t *key, wchar_t *out, int cap, const wchar_t *def) {
    int s, e;
    if (!json_value_span(key, &s, &e) || e <= s || g_json[s] != L'"') {
        w_cpy(out, def, cap);
        return;
    }
    int j = 0;
    for (int i = s + 1; i < e - 1 && j < cap - 1; i++) out[j++] = g_json[i];
    out[j] = 0;
}

/* Replaces g_json[value_start..value_end) with replacement text. */
static void json_set_raw(int value_start, int value_end, const wchar_t *replacement) {
    wchar_t buffer[JSON_CAP];
    int rl = w_len(replacement);
    int prefix = value_start;
    int suffix_len = g_json_len - value_end;
    if (prefix + rl + suffix_len >= JSON_CAP) return;

    int o = 0;
    for (int i = 0; i < prefix; i++) buffer[o++] = g_json[i];
    for (int i = 0; i < rl; i++) buffer[o++] = replacement[i];
    for (int i = 0; i < suffix_len; i++) buffer[o++] = g_json[value_end + i];
    buffer[o] = 0;

    w_cpy(g_json, buffer, JSON_CAP);
    g_json_len = o;
}

/* Sets key to a pre-rendered JSON literal (number, true/false), appending it if absent. */
static void json_set_literal(const wchar_t *key, const wchar_t *literal) {
    int s, e;
    if (json_value_span(key, &s, &e)) {
        json_set_raw(s, e, literal);
        return;
    }
    /* append missing key before the final brace */
    if (g_json_len < 3) return;
    int close = g_json_len - 1;
    while (close > 0 && g_json[close] != L'}') close--;
    wchar_t buffer[JSON_CAP];
    int o = 0;
    for (int i = 0; i < close; i++) buffer[o++] = g_json[i];
    if (o > 0 && buffer[o - 1] != L'\n') {
        buffer[o++] = L',';
        buffer[o++] = L'\r';
        buffer[o++] = L'\n';
    }
    buffer[o++] = L'"';
    for (int i = 0; key[i]; i++) buffer[o++] = key[i];
    buffer[o++] = L'"';
    buffer[o++] = L':';
    buffer[o++] = L' ';
    for (int i = 0; literal[i]; i++) buffer[o++] = literal[i];
    buffer[o++] = L'\r';
    buffer[o++] = L'\n';
    buffer[o++] = L'}';
    buffer[o] = 0;
    w_cpy(g_json, buffer, JSON_CAP);
    g_json_len = o;
}

static void json_set_int(const wchar_t *key, int value) {
    wchar_t text[32];
    wsprintfW(text, TEXT("%d"), value);
    json_set_literal(key, text);
}

static void json_set_bool(const wchar_t *key, int value) {
    json_set_literal(key, value ? L"true" : L"false");
}

static void json_set_str(const wchar_t *key, const wchar_t *value) {
    int s, e;
    wchar_t quoted[512];
    int o = 0;
    quoted[o++] = L'"';
    for (int i = 0; value[i] && o < 500; i++) quoted[o++] = value[i];
    quoted[o++] = L'"';
    quoted[o] = 0;

    if (json_value_span(key, &s, &e)) {
        json_set_raw(s, e, quoted);
        return;
    }

    wchar_t buffer[JSON_CAP];
    int close = g_json_len - 1;
    while (close > 0 && g_json[close] != L'}') close--;
    int o2 = 0;
    for (int i = 0; i < close; i++) buffer[o2++] = g_json[i];
    if (o2 > 0 && buffer[o2 - 1] != L'\n') {
        buffer[o2++] = L',';
        buffer[o2++] = L'\r';
        buffer[o2++] = L'\n';
    }
    buffer[o2++] = L'"';
    for (int i = 0; key[i]; i++) buffer[o2++] = key[i];
    buffer[o2++] = L'"';
    buffer[o2++] = L':';
    buffer[o2++] = L' ';
    for (int i = 0; quoted[i]; i++) buffer[o2++] = quoted[i];
    buffer[o2++] = L'\r';
    buffer[o2++] = L'\n';
    buffer[o2++] = L'}';
    buffer[o2] = 0;
    w_cpy(g_json, buffer, JSON_CAP);
    g_json_len = o2;
}

static void save_json(void) {
    ensure_dir();
    wchar_t path[MAX_PATH];
    config_path(path, MAX_PATH);

    static char utf8[JSON_CAP * 3];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, g_json, g_json_len, utf8, (int)sizeof(utf8), NULL,
                                    NULL);
    if (bytes <= 0) {
        LOG("settings: encode failed");
        return;
    }

    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        LOG("settings: cannot write %s", path);
        return;
    }
    DWORD written = 0;
    WriteFile(h, utf8, (DWORD)bytes, &written, NULL);
    CloseHandle(h);
    LOG("settings: saved %s", path);
}

/* ------------------------------------------------------------------ */
/* dialog                                                              */
/* ------------------------------------------------------------------ */

static HFONT make_font(int pt, int weight, int dpi_y) {
    return CreateFontW(-MulDiv(pt, dpi_y, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, TEXT("Microsoft YaHei UI"));
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    FillRect(dc, &rc, g_brush_bg);

    RECT bar = rc;
    bar.right = S(6);
    FillRect(dc, &bar, CreateSolidBrush(RGB(0xC0, 0x39, 0x2B)));

    HGDIOBJ old = SelectObject(dc, g_font_label);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0xE6, 0xE7, 0xEB));

    RECT title = {S(28), S(18), rc.right - S(20), S(48)};
    DrawTextW(dc, TEXT("\u8BBE\u7F6E"), -1, &title, DT_LEFT | DT_SINGLELINE);

    SetTextColor(dc, RGB(0x8A, 0x8F, 0x98));
    RECT f1 = {S(28), S(56), S(160), S(80)};
    DrawTextW(dc, TEXT("\u670D\u52A1\u7AEF\u7AEF\u53E3"), -1, &f1, DT_LEFT | DT_SINGLELINE);
    RECT f2 = {S(28), S(96), S(160), S(120)};
    DrawTextW(dc, TEXT("\u52A0\u901F\u6A21\u5F0F"), -1, &f2, DT_LEFT | DT_SINGLELINE);
    RECT f3 = {S(28), S(136), S(160), S(160)};
    DrawTextW(dc, TEXT("\u6A21\u7EC4\u5730\u5740"), -1, &f3, DT_LEFT | DT_SINGLELINE);
    RECT f4 = {S(28), S(176), S(160), S(200)};
    DrawTextW(dc, TEXT("\u670D\u52A1\u7AEF\u6E05\u5355"), -1, &f4, DT_LEFT | DT_SINGLELINE);
    RECT f5 = {S(28), S(216), S(160), S(240)};
    DrawTextW(dc, TEXT("\u7F3A\u5C11\u8D44\u6E90\u65F6"), -1, &f5, DT_LEFT | DT_SINGLELINE);
    RECT f6 = {S(28), S(256), S(160), S(280)};
    DrawTextW(dc, TEXT("\u5176\u5B83\u5916\u7F51\u8BF7\u6C42"), -1, &f6, DT_LEFT | DT_SINGLELINE);
    RECT f7 = {S(28), S(296), S(160), S(320)};
    DrawTextW(dc, TEXT("\u8D44\u6E90\u6E05\u5355\u6765\u6E90"), -1, &f7, DT_LEFT | DT_SINGLELINE);
    RECT f8 = {S(28), S(336), S(160), S(360)};
    DrawTextW(dc, TEXT("\u6A21\u7EC4\u66F4\u65B0\u7B56\u7565"), -1, &f8, DT_LEFT | DT_SINGLELINE);

    RECT hint = {S(28), S(424), rc.right - S(24), S(444)};
    SelectObject(dc, g_font_edit);
    SetTextColor(dc, RGB(0x6E, 0x74, 0x80));
    DrawTextW(dc,
              TEXT("\u4FEE\u6539\u540E\u70B9\u300C\u4FDD\u5B58\u300D\u751F\u6548\uFF1B"
                   "\u4E0B\u6B21\u542F\u52A8\u751F\u6548"),
              -1, &hint, DT_LEFT | DT_SINGLELINE);

    SelectObject(dc, old);
    EndPaint(hwnd, &ps);
}

static void layout(HWND hwnd) {
    MoveWindow(g_edit_port, S(170), S(52), S(100), S(26), TRUE);
    MoveWindow(g_btn_accel, S(170), S(92), S(160), S(26), TRUE);
    MoveWindow(g_edit_mods, S(170), S(132), S(330), S(26), TRUE);
    MoveWindow(g_edit_manifest, S(170), S(172), S(330), S(26), TRUE);
    MoveWindow(g_btn_asset, S(170), S(212), S(240), S(26), TRUE);
    MoveWindow(g_btn_net, S(170), S(252), S(240), S(26), TRUE);
    MoveWindow(g_btn_catalog, S(170), S(292), S(240), S(26), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_MODPOLICY), S(170), S(332), S(240), S(26), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_UNINSTALL), S(28), S(380), S(240), S(32), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_SAVE), S(300), S(380), S(90), S(32), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_CANCEL), S(402), S(380), S(90), S(32), TRUE);
}

static void accel_label(void) {
    wchar_t text[64];
    if (lstrcmpiW(g_accel, TEXT("auto")) == 0) w_cpy(text, TEXT("\u81EA\u52A8\uFF08\u6309\u5F52\u5C5E\uFF09"), 64);
    else if (lstrcmpiW(g_accel, TEXT("proxy")) == 0) w_cpy(text, TEXT("\u5F3A\u5236\u52A0\u901F"), 64);
    else w_cpy(text, TEXT("\u76F4\u8FDE"), 64);
    SetWindowTextW(g_btn_accel, text);
}

static void cycle_accel(void) {
    if (lstrcmpiW(g_accel, TEXT("auto")) == 0) w_cpy(g_accel, TEXT("proxy"), 16);
    else if (lstrcmpiW(g_accel, TEXT("proxy")) == 0) w_cpy(g_accel, TEXT("direct"), 16);
    else w_cpy(g_accel, TEXT("auto"), 16);
    accel_label();
}

/* "\u56DE\u6E90\u5B98\u65B9 CDN" = 回源官方 CDN */
static void asset_label(void) {
    wchar_t text[64];
    if (lstrcmpiW(g_asset, TEXT("local")) == 0)
        w_cpy(text,
              TEXT("\u4EC5\u672C\u5730\uFF08\u7F3A\u5931\u5373\u62A5\u9519\uFF09"),
              64);
    else
        w_cpy(text, TEXT("\u56DE\u6E90\u5B98\u65B9 CDN"), 64);
    SetWindowTextW(g_btn_asset, text);
}

/* "\u968F\u6E38\u620F\u5185\u7F6E" = 随游戏内置 */
static void catalog_label(void) {
    wchar_t text[64];
    if (lstrcmpiW(g_asset, TEXT("local")) == 0)
        w_cpy(text, TEXT("\u968F\u6E38\u620F\u5185\u7F6E\uFF08\u9700\u56DE\u6E90\uFF09"), 64);
    else if (lstrcmpiW(g_catalog, TEXT("cdn")) == 0)
        w_cpy(text, TEXT("\u5B98\u65B9 CDN\uFF08\u4F1A\u63D0\u793A\u66F4\u65B0\uFF09"), 64);
    else
        w_cpy(text, TEXT("\u968F\u6E38\u620F\u5185\u7F6E"), 64);
    SetWindowTextW(g_btn_catalog, text);
}

static void cycle_asset(void) {
    if (lstrcmpiW(g_asset, TEXT("local")) == 0) w_cpy(g_asset, TEXT("cdn"), 16);
    else w_cpy(g_asset, TEXT("local"), 16);
    asset_label();
    catalog_label(); /* the catalog switch is only meaningful when a fetch is allowed */
}

/* The catalog source is only meaningful when missing assets may be fetched at all. */
static void cycle_catalog(void) {
    if (lstrcmpiW(g_asset, TEXT("local")) == 0) {
        MessageBeep(MB_ICONWARNING);
        return;
    }

    if (lstrcmpiW(g_catalog, TEXT("cdn")) == 0) w_cpy(g_catalog, TEXT("bundled"), 16);
    else w_cpy(g_catalog, TEXT("cdn"), 16);
    catalog_label();
}

/* "\u963B\u65AD" = 阻断, "\u653E\u884C" = 放行 */
static void net_label(void) {
    SetWindowTextW(g_btn_net, lstrcmpiW(g_net, TEXT("allow")) == 0
                                  ? TEXT("\u653E\u884C")
                                  : TEXT("\u963B\u65AD"));
}

static void cycle_net(void) {
    if (lstrcmpiW(g_net, TEXT("allow")) == 0) w_cpy(g_net, TEXT("block"), 16);
    else w_cpy(g_net, TEXT("allow"), 16);
    net_label();
}

/* ------------------------------------------------------------------ */
/* per-mod update policy dialog                                        */
/* ------------------------------------------------------------------ */

/* "\u81EA\u52A8" 自动 / "\u4FDD\u6301\u6301\u6709" 保持持有 / "\u4E0D\u8FFD\u8E2A" 不追踪 */
static int mp_policy_index(int i) {
    if (lstrcmpiW(mp_policy[i], TEXT("untracked")) == 0) return 2;
    if (lstrcmpiW(mp_policy[i], TEXT("hold")) == 0) return 1;
    return 0;
}

static void mp_policy_label(int i) {
    wchar_t text[64];
    const wchar_t *policy = TEXT("\u81EA\u52A8");
    if (lstrcmpiW(mp_policy[i], TEXT("untracked")) == 0) policy = TEXT("\u4E0D\u8FFD\u8E2A");
    else if (lstrcmpiW(mp_policy[i], TEXT("hold")) == 0) policy = TEXT("\u4FDD\u6301\u6301\u6709");

    wsprintfW(text, TEXT("%s\uFF1A%s"), MOD_FILES[i], policy);
    SetWindowTextW(mp_btn[i], text);
}

/* Lethe.dll is required for the private server (the client cannot log in without it), so its row
 * only offers auto <-> hold. The launcher coerces an untracked value back to auto as well, which
 * covers a hand-edited launcher.json. */
static void mp_cycle(int i) {
    int idx = mp_policy_index(i) + 1;
    int last = (i == 0) ? 1 : 2;
    if (idx > last) idx = 0;
    w_cpy(mp_policy[i], MOD_POLICIES[idx], 16);
    mp_policy_label(i);
}

static void mp_load(void) {
    for (int i = 0; i < MP_COUNT; i++) {
        wchar_t key[128];
        wsprintfW(key, TEXT("ModPolicy.%s"), MOD_FILES[i]);
        json_get_str(key, mp_policy[i], 16, TEXT("auto"));

        int idx = mp_policy_index(i);
        if (idx == 2 && i == 0) idx = 0; /* forbidden */
        w_cpy(mp_policy[i], MOD_POLICIES[idx], 16);
    }
}

static void mp_save(void) {
    for (int i = 0; i < MP_COUNT; i++) {
        wchar_t key[128];
        wsprintfW(key, TEXT("ModPolicy.%s"), MOD_FILES[i]);
        json_set_str(key, mp_policy[i]);
    }
    save_json();
}

static void mp_paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    FillRect(dc, &rc, g_brush_bg);

    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, g_font_edit);
    SetTextColor(dc, RGB(0x8A, 0x8F, 0x98));
    RECT hint = {S(28), S(16), rc.right - S(24), S(68)};
    DrawTextW(dc, TEXT("\u81EA\u52A8\uFF1A\u6BCF\u6B21\u542F\u52A8\u68C0\u67E5\u5E76"
                       "\u4E0B\u8F7D\u66F4\u65B0\r\n"
                       "\u4FDD\u6301\u6301\u6709\uFF1A\u4FDD\u7559\u5F53\u524D\u6587\u4EF6"
                       "\uFF0C\u4E0D\u518D\u68C0\u67E5\uFF1B\u7F3A\u5931\u65F6\u8865\u4E00\u6B21\r\n"
                       "\u4E0D\u8FFD\u8E2A\uFF1A\u6846\u67B6\u5B8C\u5168\u4E0D\u78B0\u8FD9"
                       "\u4E2A\u6587\u4EF6"),
               -1, &hint, DT_LEFT | DT_WORDBREAK);

    SetTextColor(dc, RGB(0xC0, 0x6A, 0x3A));
    RECT note = {S(28), S(196), rc.right - S(24), S(216)};
    DrawTextW(dc, TEXT("Lethe.dll \u662F\u5FC5\u9700\u6A21\u7EC4\uFF0C\u53EA\u80FD\u9009"
                       "\u300C\u81EA\u52A8\u300D\u6216\u300C\u4FDD\u6301\u6301\u6709\u300D"),
               -1, &note, DT_LEFT | DT_SINGLELINE);

    EndPaint(hwnd, &ps);
}

static int mp_alive;

static LRESULT CALLBACK modpolicy_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        for (int i = 0; i < MP_COUNT; i++) {
            mp_btn[i] = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                        (HMENU)(INT_PTR)(IDC_MP_BASE + i), NULL, NULL);
            SendMessageW(mp_btn[i], WM_SETFONT, (WPARAM)g_font_edit, TRUE);
            MoveWindow(mp_btn[i], S(28), S(78) + S(36) * i, S(464), S(30), TRUE);
            mp_policy_label(i);
        }
        SendMessageW(CreateWindowExW(0, TEXT("BUTTON"), TEXT("\u4FDD\u5B58"),
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                                     (HMENU)(INT_PTR)IDC_MP_SAVE, NULL, NULL),
                     WM_SETFONT, (WPARAM)g_font_edit, TRUE);
        SendMessageW(CreateWindowExW(0, TEXT("BUTTON"), TEXT("\u53D6\u6D88"),
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                                     (HMENU)(INT_PTR)IDC_MP_CANCEL, NULL, NULL),
                     WM_SETFONT, (WPARAM)g_font_edit, TRUE);
        MoveWindow(GetDlgItem(hwnd, IDC_MP_SAVE), S(300), S(228), S(90), S(30), TRUE);
        MoveWindow(GetDlgItem(hwnd, IDC_MP_CANCEL), S(402), S(228), S(90), S(30), TRUE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        mp_paint(hwnd);
        return 0;
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        int id = (int)d->CtlID;
        if (id >= IDC_MP_BASE && id < IDC_MP_BASE + MP_COUNT) {
            FillRect(d->hDC, &d->rcItem, g_brush_field);
            FrameRect(d->hDC, &d->rcItem, g_brush_line);
            wchar_t text[96];
            GetWindowTextW(d->hwndItem, text, 96);
            HGDIOBJ old = SelectObject(d->hDC, g_font_edit);
            SetBkMode(d->hDC, TRANSPARENT);
            SetTextColor(d->hDC, (id == IDC_MP_BASE) ? RGB(0xE6, 0xE7, 0xEB)
                                                     : RGB(0xE6, 0xE7, 0xEB));
            DrawTextW(d->hDC, text, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(d->hDC, old);
            return TRUE;
        }
        return FALSE;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= IDC_MP_BASE && id < IDC_MP_BASE + MP_COUNT) mp_cycle(id - IDC_MP_BASE);
        else if (id == IDC_MP_SAVE) {
            mp_save();
            DestroyWindow(hwnd);
        } else if (id == IDC_MP_CANCEL) DestroyWindow(hwnd);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        mp_alive = 0;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void limbus_modpolicy_run(HWND owner) {
    mp_load();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = modpolicy_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = MODPOLICY_CLASS;
    RegisterClassExW(&wc);

    RECT ownerRect = {0};
    if (owner) GetWindowRect(owner, &ownerRect);
    int x = owner ? ownerRect.left + S(40) : 240;
    int y = owner ? ownerRect.top + S(60) : 240;

    mp_hwnd = CreateWindowExW(WS_EX_TOPMOST, MODPOLICY_CLASS,
                              TEXT("\u6A21\u7EC4\u66F4\u65B0\u7B56\u7565"),
                              WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, S(520), S(300), owner,
                              NULL, GetModuleHandleW(NULL), NULL);
    if (!mp_hwnd) {
        UnregisterClassW(MODPOLICY_CLASS, GetModuleHandleW(NULL));
        return;
    }

    EnableWindow(owner, FALSE);
    ShowWindow(mp_hwnd, SW_SHOW);
    UpdateWindow(mp_hwnd);
    SetForegroundWindow(mp_hwnd);

    mp_alive = 1;
    MSG msg;
    while (mp_alive && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(owner, TRUE);
    if (owner) SetForegroundWindow(owner);
    UnregisterClassW(MODPOLICY_CLASS, GetModuleHandleW(NULL));
}

static void apply_and_save(void) {
    wchar_t buf[512];
    int len = GetWindowTextW(g_edit_port, buf, 512);
    int port = 0;
    for (int i = 0; i < len; i++) {
        if (buf[i] < L'0' || buf[i] > L'9') break;
        port = port * 10 + (buf[i] - L'0');
    }
    if (port < 1024 || port > 65535) port = 5180;

    wchar_t mods[512], manifest[1024];
    GetWindowTextW(g_edit_mods, mods, 512);
    GetWindowTextW(g_edit_manifest, manifest, 1024);

    json_set_int(TEXT("ServerPort"), port);
    json_set_str(TEXT("AccelMode"), g_accel);
    json_set_str(TEXT("AssetFetchMode"), g_asset);
    // the server only honours "cdn" while a fetch is allowed, so store what will actually run
    json_set_str(TEXT("AssetCatalogSource"),
                 lstrcmpiW(g_asset, TEXT("local")) == 0 ? TEXT("bundled") : g_catalog);
    json_set_bool(TEXT("BlockUnknownHosts"), lstrcmpiW(g_net, TEXT("allow")) != 0);
    if (mods[0]) json_set_str(TEXT("ModsBaseUrl"), mods);
    if (manifest[0]) json_set_str(TEXT("ServerManifestUrl"), manifest);
    save_json();
}

static LRESULT CALLBACK settings_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_edit_port = CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), TEXT(""),
                                      WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_AUTOHSCROLL, 0, 0,
                                      0, 0, hwnd, (HMENU)(INT_PTR)IDC_PORT, NULL, NULL);
        g_btn_accel = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                      WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                      (HMENU)(INT_PTR)IDC_ACCEL, NULL, NULL);
        g_btn_asset = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                      WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                      (HMENU)(INT_PTR)IDC_ASSET, NULL, NULL);
        g_btn_net = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                    WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                    (HMENU)(INT_PTR)IDC_NET, NULL, NULL);
        g_btn_catalog = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                        (HMENU)(INT_PTR)IDC_CATALOG, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"),
                        TEXT("\u914D\u7F6E\u5404\u6A21\u7EC4\u2026"),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_MODPOLICY, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"),
                        TEXT("\u5378\u8F7D\u6846\u67B6\u5E76\u6E05\u9664\u6570\u636E\u2026"),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_UNINSTALL, NULL, NULL);
        g_edit_mods = CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), TEXT(""),
                                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
                                      (HMENU)(INT_PTR)IDC_MODS, NULL, NULL);
        g_edit_manifest = CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), TEXT(""),
                                          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0,
                                          hwnd, (HMENU)(INT_PTR)IDC_MANIFEST, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), TEXT("\u4FDD\u5B58"),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_SAVE, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), TEXT("\u53D6\u6D88"),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_CANCEL, NULL, NULL);

        HFONT f = g_font_edit;
        for (int id = IDC_PORT; id <= IDC_MANIFEST; id++) {
            HWND c = GetDlgItem(hwnd, id);
            if (c) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
        }
        SendMessageW(GetDlgItem(hwnd, IDC_SAVE), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_CANCEL), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_MODPOLICY), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_UNINSTALL), WM_SETFONT, (WPARAM)f, TRUE);

        layout(hwnd);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(hwnd);
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(0xE6, 0xE7, 0xEB));
        SetBkColor(dc, RGB(0x1C, 0x1F, 0x26));
        return (LRESULT)g_brush_field;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        if (d->CtlID == IDC_ACCEL || d->CtlID == IDC_ASSET || d->CtlID == IDC_CATALOG
            || d->CtlID == IDC_NET) {
            FillRect(d->hDC, &d->rcItem, g_brush_field);
            FrameRect(d->hDC, &d->rcItem, g_brush_line);
            wchar_t text[64];
            GetWindowTextW(d->hwndItem, text, 64);
            HGDIOBJ old = SelectObject(d->hDC, g_font_edit);
            SetBkMode(d->hDC, TRANSPARENT);
            SetTextColor(d->hDC, RGB(0xE6, 0xE7, 0xEB));
            DrawTextW(d->hDC, text, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(d->hDC, old);
            return TRUE;
        }
        return FALSE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_ACCEL) cycle_accel();
        else if (LOWORD(wp) == IDC_ASSET) cycle_asset();
        else if (LOWORD(wp) == IDC_CATALOG) cycle_catalog();
        else if (LOWORD(wp) == IDC_NET) cycle_net();
        else if (LOWORD(wp) == IDC_UNINSTALL) limbus_uninstall_run(hwnd);
        else if (LOWORD(wp) == IDC_MODPOLICY) {
            // shares the loaded file buffer with this dialog: the policy rows are written into
            // the same in-memory JSON, so a later "save" here cannot drop them
            limbus_modpolicy_run(hwnd);
        }
        else if (LOWORD(wp) == IDC_SAVE) {
            apply_and_save();
            DestroyWindow(hwnd);
        } else if (LOWORD(wp) == IDC_CANCEL) DestroyWindow(hwnd);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void limbus_settings_run(HWND owner) {
    HDC dc = GetDC(NULL);
    int dpi_y = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);

    g_scale = GetDeviceCaps(dc, LOGPIXELSX);
    g_scale = (g_scale <= 0) ? 1 : g_scale / 96;
    if (g_scale < 1) g_scale = 1;
    if (g_scale > 3) g_scale = 3;

    g_font_label = make_font(13, FW_SEMIBOLD, dpi_y);
    g_font_edit = make_font(10, FW_NORMAL, dpi_y);
    g_brush_bg = CreateSolidBrush(RGB(0x14, 0x16, 0x1B));
    g_brush_field = CreateSolidBrush(RGB(0x1C, 0x1F, 0x26));
    g_brush_line = CreateSolidBrush(RGB(0x2A, 0x2E, 0x37));

    load_json();
    json_get_str(TEXT("AccelMode"), g_accel, 16, TEXT("auto"));
    json_get_str(TEXT("AssetFetchMode"), g_asset, 16, TEXT("cdn"));
    json_get_str(TEXT("AssetCatalogSource"), g_catalog, 16, TEXT("bundled"));
    w_cpy(g_net, json_get_bool(TEXT("BlockUnknownHosts"), 1) ? TEXT("block") : TEXT("allow"), 16);
    int port = json_get_int(TEXT("ServerPort"), 5180);
    wchar_t mods[512], manifest[1024];
    json_get_str(TEXT("ModsBaseUrl"), mods, 512, TEXT("https://api.lethelc.site/"));
    json_get_str(TEXT("ServerManifestUrl"), manifest, 1024, TEXT(""));

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = settings_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = SETTINGS_CLASS;
    RegisterClassExW(&wc);

    int w = S(560), h = S(486);
    RECT ownerRect = {0};
    if (owner) GetWindowRect(owner, &ownerRect);
    int x = owner ? ownerRect.left + S(30) : 200;
    int y = owner ? ownerRect.top + S(30) : 200;

    g_hwnd = CreateWindowExW(WS_EX_TOPMOST, SETTINGS_CLASS, TEXT("\u8BBE\u7F6E"),
                             WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, w, h, owner, NULL,
                             GetModuleHandleW(NULL), NULL);
    if (!g_hwnd) {
        LOG("settings: CreateWindowEx failed (%lu)", GetLastError());
        goto cleanup;
    }

    {
        wchar_t text[32];
        wsprintfW(text, TEXT("%d"), port);
        SetWindowTextW(g_edit_port, text);
    }
    SetWindowTextW(g_edit_mods, mods);
    SetWindowTextW(g_edit_manifest, manifest);
    accel_label();
    asset_label();
    catalog_label();
    net_label();

    EnableWindow(owner, FALSE);
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_edit_port);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(owner, TRUE);
    if (owner) SetForegroundWindow(owner);
    UnregisterClassW(SETTINGS_CLASS, GetModuleHandleW(NULL));

cleanup:
    DeleteObject(g_font_label);
    DeleteObject(g_font_edit);
    DeleteObject(g_brush_bg);
    DeleteObject(g_brush_field);
    DeleteObject(g_brush_line);
}
