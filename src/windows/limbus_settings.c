/*
 * limbus_settings.c — settings dialog of the PortableLethe start page.
 *
 * launcher.json is read/written through limbus_json (yyjson): the whole file is parsed
 * once and only the keys owned by this dialog are assigned, so every other key — the
 * ModPolicy.* rows, and anything the managed core adds — survives a save untouched.
 *
 * All user-visible text comes from limbus_i18n, so the dialog follows the system
 * language (or the language picked in this very dialog) like the start page.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_settings.h"

#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_dashboard.h"
#include "limbus_uninstall.h"
#include "limbus_update.h"
#include "limbus_update_ui.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/paths.h"
#include "../util/util.h"
#include "limbus_str.h"
#include "limbus_ui.h"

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
#define IDC_AUTOUPDATE 3012
#define IDC_LANGUAGE 3013
#define IDC_FWAUTO 3014
#define IDC_FWCHECK 3015
/* opens the running server's save editor without launching the game (row 0, right of the port) */
#define IDC_DASHBOARD 3016
/* keeps the launcher windows above every other window (launcher.json "WindowTopMost") */
#define IDC_TOPMOST 3017

/* per-mod update policy dialog */
#define MODPOLICY_CLASS TEXT("PortableLetheModPolicyClass")
#define IDC_MP_BASE 3101
#define IDC_MP_SAVE 3110
#define IDC_MP_CANCEL 3111
#define MP_COUNT 3

static int g_scale = 1;
static HWND g_hwnd;

static HFONT g_font_label;
static HFONT g_font_edit;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_field;
static HBRUSH g_brush_line;
static HBRUSH g_brush_accent;
static wchar_t g_accel[16];
static wchar_t g_asset[16];
static wchar_t g_catalog[16];
static wchar_t g_net[16];
static wchar_t g_server_update[16];
static int g_fw_auto;
static int g_topmost;
static int g_language_index;
static HWND g_edit_port;
static HWND g_edit_mods;
static HWND g_edit_manifest;
static HWND g_btn_accel;
static HWND g_btn_asset;
static HWND g_btn_catalog;
static HWND g_btn_net;
static HWND g_btn_auto;
static HWND g_btn_language;
static HWND g_btn_fwauto;
static HWND g_btn_topmost;

static int S(int v) { return v * g_scale; }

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

/* ------------------------------------------------------------------ */
/* dialog                                                              */
/* ------------------------------------------------------------------ */

static HFONT make_font(int pt, int weight, int dpi_y) {
    return CreateFontW(-MulDiv(pt, dpi_y, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, limb_i18n_font());
}

/* one label per settings row; y offsets are the row tops in layout() */
static void paint_labels(HDC dc, const RECT *rc) {
    static const int ids[] = {
        LIMB_S_SET_SERVER_PORT, LIMB_S_SET_ACCEL, LIMB_S_SET_MODS,  LIMB_S_SET_MANIFEST,
        LIMB_S_SET_ASSET,       LIMB_S_SET_NET,   LIMB_S_SET_CATALOG, LIMB_S_SET_MODPOLICY,
        LIMB_S_SET_SERVER_AUTO, LIMB_S_SET_FW_AUTO, LIMB_S_SET_LANGUAGE, LIMB_S_SET_TOPMOST,
        LIMB_S_SET_FW_VERSION,
    };

    for (int i = 0; i < (int)(sizeof(ids) / sizeof(ids[0])); i++) {
        RECT label = {S(28), S(56 + 36 * i), S(166), S(80 + 36 * i)};
        if (ids[i] == LIMB_S_SET_LANGUAGE) label.right = S(166);
        DrawTextW(dc, limb_str(ids[i]), -1, &label, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    }

    RECT hint1 = {S(28), S(516), rc->right - S(24), S(536)};
    DrawTextW(dc, limb_str(LIMB_S_SET_HINT_SAVE), -1, &hint1, DT_LEFT | DT_SINGLELINE);

    RECT hint2 = {S(28), S(538), rc->right - S(24), S(558)};
    DrawTextW(dc, limb_str(LIMB_S_SET_HINT_SERVER), -1, &hint2, DT_LEFT | DT_SINGLELINE);

    RECT hint3 = {S(28), S(560), rc->right - S(24), S(580)};
    DrawTextW(dc, limb_str(LIMB_S_SET_HINT_FW), -1, &hint3, DT_LEFT | DT_SINGLELINE);

    /* the installed launcher version, right of its label */
    wchar_t version[64];
    StringCchPrintfW(version, STR_LEN(version), TEXT("v%s"), limbus_fw_version());
    RECT vrc = {S(176), S(484), S(340), S(510)};
    DrawTextW(dc, version, -1, &vrc, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    FillRect(dc, &rc, g_brush_bg);

    RECT bar = rc;
    bar.right = S(6);
    /* the accent bar's brush is created with the others: a CreateSolidBrush here leaked one
     * GDI object per WM_PAINT */
    FillRect(dc, &bar, g_brush_accent);

    HGDIOBJ old = SelectObject(dc, g_font_label);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0xE6, 0xE7, 0xEB));

    RECT title = {S(28), S(18), rc.right - S(20), S(48)};
    DrawTextW(dc, limb_str(LIMB_S_SET_TITLE), -1, &title, DT_LEFT | DT_SINGLELINE);

    SetTextColor(dc, RGB(0x8A, 0x8F, 0x98));
    paint_labels(dc, &rc);


    SelectObject(dc, old);
    EndPaint(hwnd, &ps);
}

/* y of the row `index` (0-based) */
static int row_y(int index) { return 52 + 36 * index; }

static void layout(HWND hwnd) {
    MoveWindow(g_edit_port, S(176), S(row_y(0)), S(100), S(26), TRUE);
    MoveWindow(g_btn_accel, S(176), S(row_y(1)), S(200), S(26), TRUE);
    MoveWindow(g_edit_mods, S(176), S(row_y(2)), S(330), S(26), TRUE);
    MoveWindow(g_edit_manifest, S(176), S(row_y(3)), S(330), S(26), TRUE);
    MoveWindow(g_btn_asset, S(176), S(row_y(4)), S(260), S(26), TRUE);
    MoveWindow(g_btn_net, S(176), S(row_y(5)), S(260), S(26), TRUE);
    MoveWindow(g_btn_catalog, S(176), S(row_y(6)), S(260), S(26), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_MODPOLICY), S(176), S(row_y(7)), S(260), S(26), TRUE);
    MoveWindow(g_btn_auto, S(176), S(row_y(8)), S(260), S(26), TRUE);
    MoveWindow(g_btn_fwauto, S(176), S(row_y(9)), S(260), S(26), TRUE);
    MoveWindow(g_btn_language, S(176), S(row_y(10)), S(260), S(26), TRUE);
    MoveWindow(g_btn_topmost, S(176), S(row_y(11)), S(130), S(26), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_FWCHECK), S(352), S(row_y(12)), S(154), S(26), TRUE);
    /* beside the port: the panel is that server's front end, opened without the game */
    MoveWindow(GetDlgItem(hwnd, IDC_DASHBOARD), S(288), S(row_y(0)), S(150), S(26), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_UNINSTALL), S(28), S(592), S(240), S(32), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_SAVE), S(300), S(592), S(90), S(32), TRUE);
    MoveWindow(GetDlgItem(hwnd, IDC_CANCEL), S(402), S(592), S(90), S(32), TRUE);
}

/* ---- value labels ---- */

static void accel_label(void) {
    const wchar_t *text = limb_str(LIMB_S_ACCEL_AUTO);
    if (lstrcmpiW(g_accel, TEXT("proxy")) == 0) text = limb_str(LIMB_S_ACCEL_PROXY);
    else if (lstrcmpiW(g_accel, TEXT("direct")) == 0) text = limb_str(LIMB_S_ACCEL_DIRECT);
    SetWindowTextW(g_btn_accel, text);
}

static void cycle_accel(void) {
    if (lstrcmpiW(g_accel, TEXT("auto")) == 0) w_cpy(g_accel, TEXT("proxy"), 16);
    else if (lstrcmpiW(g_accel, TEXT("proxy")) == 0) w_cpy(g_accel, TEXT("direct"), 16);
    else w_cpy(g_accel, TEXT("auto"), 16);
    accel_label();
}

static void asset_label(void) {
    SetWindowTextW(g_btn_asset, lstrcmpiW(g_asset, TEXT("local")) == 0
                                    ? limb_str(LIMB_S_ASSET_LOCAL)
                                    : limb_str(LIMB_S_ASSET_CDN));
}

static void catalog_label(void) {
    const wchar_t *text = limb_str(LIMB_S_CATALOG_BUNDLED);
    if (lstrcmpiW(g_asset, TEXT("local")) == 0) text = limb_str(LIMB_S_CATALOG_LOCAL);
    else if (lstrcmpiW(g_catalog, TEXT("cdn")) == 0) text = limb_str(LIMB_S_CATALOG_CDN);
    SetWindowTextW(g_btn_catalog, text);
}

static void cycle_asset(void) {
    if (lstrcmpiW(g_asset, TEXT("local")) == 0) {
        w_cpy(g_asset, TEXT("cdn"), 16);
    } else {
        w_cpy(g_asset, TEXT("local"), 16);
        /* Local mode never fetches, so the server answers from the client's own cached
         * catalog whatever this key says - but a leftover "bundled" here would come back
         * to life the moment fetching is allowed again, as a phantom content update. */
        w_cpy(g_catalog, TEXT("cdn"), 16);
    }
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

static void net_label(void) {
    SetWindowTextW(g_btn_net, lstrcmpiW(g_net, TEXT("allow")) == 0 ? limb_str(LIMB_S_NET_ALLOW)
                                                                  : limb_str(LIMB_S_NET_BLOCK));
}

static void cycle_net(void) {
    if (lstrcmpiW(g_net, TEXT("allow")) == 0) w_cpy(g_net, TEXT("block"), 16);
    else w_cpy(g_net, TEXT("allow"), 16);
    net_label();
}

static void server_update_label(void) {
    SetWindowTextW(g_btn_auto, lstrcmpiW(g_server_update, TEXT("off")) == 0
                                   ? limb_str(LIMB_S_TOGGLE_OFF)
                                   : limb_str(LIMB_S_TOGGLE_ON));
}

static void cycle_server_update(void) {
    if (lstrcmpiW(g_server_update, TEXT("off")) == 0) w_cpy(g_server_update, TEXT("on"), 16);
    else w_cpy(g_server_update, TEXT("off"), 16);
    server_update_label();
}

static void fw_auto_label(void) {
    SetWindowTextW(g_btn_fwauto, g_fw_auto ? limb_str(LIMB_S_TOGGLE_ON) : limb_str(LIMB_S_TOGGLE_OFF));
}

static void cycle_fw_auto(void) {
    g_fw_auto = !g_fw_auto;
    fw_auto_label();
}

/* "WindowTopMost": off by default, so an ordinary launcher window that other apps can cover.
 * The page, this dialog, the mod-policy dialog, the update window and the save dashboard all
 * read the same key, so the whole launcher switches together. */
static void topmost_label(void) {
    SetWindowTextW(g_btn_topmost,
                   g_topmost ? limb_str(LIMB_S_TOGGLE_ON) : limb_str(LIMB_S_TOGGLE_OFF));
}

static void cycle_topmost(void) {
    g_topmost = !g_topmost;
    topmost_label();
}

static void language_label(void) {
    SetWindowTextW(g_btn_language, limb_i18n_language_name(g_language_index));
}

static void cycle_language(void) {
    int count = limb_i18n_language_count();
    if (count <= 0) return;
    g_language_index = (g_language_index + 1) % count;
    language_label();
}

/* ------------------------------------------------------------------ */
/* per-mod update policy dialog                                        */
/* ------------------------------------------------------------------ */

static int mp_policy_index(int i) {
    if (lstrcmpiW(mp_policy[i], TEXT("untracked")) == 0) return 2;
    if (lstrcmpiW(mp_policy[i], TEXT("hold")) == 0) return 1;
    return 0;
}

static const wchar_t *policy_label_text(int index) {
    if (index == 2) return limb_str(LIMB_S_POLICY_UNTRACKED);
    if (index == 1) return limb_str(LIMB_S_POLICY_HOLD);
    return limb_str(LIMB_S_POLICY_AUTO);
}

static void mp_policy_label(int i) {
    wchar_t text[96];
    StringCchPrintfW(text, STR_LEN(text), TEXT("%s: %s"), MOD_FILES[i],
                     policy_label_text(mp_policy_index(i)));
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
        StringCchPrintfW(key, STR_LEN(key), TEXT("ModPolicy.%s"), MOD_FILES[i]);
        limbus_json_get_str(key, mp_policy[i], 16, TEXT("auto"));

        int idx = mp_policy_index(i);
        if (idx == 2 && i == 0) idx = 0; /* forbidden */
        w_cpy(mp_policy[i], MOD_POLICIES[idx], 16);
    }
}

static void mp_save(void) {
    for (int i = 0; i < MP_COUNT; i++) {
        wchar_t key[128];
        StringCchPrintfW(key, STR_LEN(key), TEXT("ModPolicy.%s"), MOD_FILES[i]);
        limbus_json_set_str(key, mp_policy[i]);
    }
    limbus_json_save();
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
    DrawTextW(dc, limb_str(LIMB_S_MP_HINT), -1, &hint, DT_LEFT | DT_WORDBREAK);

    SetTextColor(dc, RGB(0xC0, 0x6A, 0x3A));
    RECT note = {S(28), S(196), rc.right - S(24), S(216)};
    DrawTextW(dc, limb_str(LIMB_S_MP_NOTE), -1, &note, DT_LEFT | DT_SINGLELINE);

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
        SendMessageW(CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_BTN_SAVE),
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                                     (HMENU)(INT_PTR)IDC_MP_SAVE, NULL, NULL),
                     WM_SETFONT, (WPARAM)g_font_edit, TRUE);
        SendMessageW(CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_BTN_CANCEL),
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
            SetTextColor(d->hDC, RGB(0xE6, 0xE7, 0xEB));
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

    int client_w = S(520), client_h = S(300);
    /* owned by the settings dialog, so it already sits above it; the topmost bit only decides
     * whether it also sits above every other application (same flag as the start page) */
    mp_hwnd = CreateWindowExW(g_topmost ? WS_EX_TOPMOST : 0, MODPOLICY_CLASS,
                              limb_str(LIMB_S_MP_TITLE), WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y,
                              client_w, client_h, owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!mp_hwnd) {
        UnregisterClassW(MODPOLICY_CLASS, GetModuleHandleW(NULL));
        return;
    }

    /* same client-vs-outer correction as the settings dialog */
    {
        RECT client;
        GetClientRect(mp_hwnd, &client);
        int outer_w = client_w + (client_w - (client.right - client.left));
        int outer_h = client_h + (client_h - (client.bottom - client.top));

        RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        if (x + outer_w > work.right) x = work.right - outer_w - S(8);
        if (y + outer_h > work.bottom) y = work.bottom - outer_h - S(8);
        if (x < work.left) x = work.left + S(8);
        if (y < work.top) y = work.top + S(8);

        SetWindowPos(mp_hwnd, NULL, x, y, outer_w, outer_h, SWP_NOZORDER | SWP_NOACTIVATE);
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

/* ------------------------------------------------------------------ */
/* save / window proc                                                  */
/* ------------------------------------------------------------------ */

static void apply_and_save(HWND dlg) {
    /* GetDlgItemInt reads the EDIT control itself (0 when the field is empty or not a
     * number) — the hand-rolled digit loop could overflow a signed int on a long paste */
    int port = (int)GetDlgItemInt(g_hwnd, IDC_PORT, NULL, FALSE);
    if (port < 1024 || port > 65535) port = 5180;

    wchar_t mods[512], manifest[1024];
    GetWindowTextW(g_edit_mods, mods, 512);
    GetWindowTextW(g_edit_manifest, manifest, 1024);

    limbus_json_set_int(TEXT("ServerPort"), port);
    limbus_json_set_str(TEXT("AccelMode"), g_accel);
    limbus_json_set_str(TEXT("AssetFetchMode"), g_asset);
    /* Write what the server will actually do. "local" never fetches, so the catalog key
     * must not stay "bundled": that value makes the server skip the client's own cached
     * catalog (AssetProxy: `if (!preferBundled)`), and the Steam install catalog names
     * bundle files the CDN has already re-issued - so the client asks for a download that
     * can only 404, on every launch. "cdn" keeps the catalog and the cache in step. */
    limbus_json_set_str(TEXT("AssetCatalogSource"),
                        lstrcmpiW(g_asset, TEXT("local")) == 0 ? TEXT("cdn") : g_catalog);
    limbus_json_set_bool(TEXT("AssetCatalogSourceMigrated"), 1);
    limbus_json_set_bool(TEXT("BlockUnknownHosts"), lstrcmpiW(g_net, TEXT("allow")) != 0);
    limbus_json_set_str(TEXT("ServerUpdateMode"), g_server_update);
    limbus_json_set_str(TEXT("FrameworkUpdateMode"), g_fw_auto ? TEXT("on") : TEXT("off"));
    limbus_json_set_str(TEXT("Language"), limb_i18n_language_tag(g_language_index));
    limbus_json_set_bool(TEXT("WindowTopMost"), g_topmost);
    if (mods[0]) limbus_json_set_str(TEXT("ModsBaseUrl"), mods);
    if (manifest[0]) limbus_json_set_str(TEXT("ServerManifestUrl"), manifest);
    limbus_json_save();

    /* Windows that are already up follow the toggle immediately, so "save and look" works
     * without relaunching: the page behind this dialog, and the save dashboard when it is
     * open. Windows created later read the key at creation time. */
    HWND owner = GetWindow(dlg, GW_OWNER);
    if (owner)
        SetWindowPos(owner, g_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    limbus_dashboard_apply_topmost(g_topmost);

    /* a language change applies as soon as it is saved (both dialogs repaint from it) */
    limb_i18n_init();
}

static LRESULT CALLBACK settings_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_edit_port = CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), TEXT(""),
                                      WS_CHILD | WS_VISIBLE | ES_NUMBER | ES_AUTOHSCROLL, 0, 0, 0,
                                      0, hwnd, (HMENU)(INT_PTR)IDC_PORT, NULL, NULL);
        g_btn_accel = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                      0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_ACCEL, NULL, NULL);
        g_btn_asset = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                      0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_ASSET, NULL, NULL);
        g_btn_net = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                    0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_NET, NULL, NULL);
        g_btn_catalog = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                        (HMENU)(INT_PTR)IDC_CATALOG, NULL, NULL);
        g_btn_auto = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                                     0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_AUTOUPDATE, NULL, NULL);
        g_btn_fwauto = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                       WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                       (HMENU)(INT_PTR)IDC_FWAUTO, NULL, NULL);
        g_btn_language = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                         WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                         (HMENU)(INT_PTR)IDC_LANGUAGE, NULL, NULL);
        g_btn_topmost = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""),
                                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
                                        (HMENU)(INT_PTR)IDC_TOPMOST, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_BTN_MODPOLICY),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_MODPOLICY, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_BTN_UNINSTALL),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_UNINSTALL, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_SET_CHECK_NOW),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_FWCHECK, NULL, NULL);
        g_edit_mods = CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), TEXT(""),
                                      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
                                      (HMENU)(INT_PTR)IDC_MODS, NULL, NULL);
        g_edit_manifest = CreateWindowExW(WS_EX_CLIENTEDGE, TEXT("EDIT"), TEXT(""),
                                          WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
                                          (HMENU)(INT_PTR)IDC_MANIFEST, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_BTN_SAVE),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_SAVE, NULL, NULL);
        CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_BTN_CANCEL),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_CANCEL, NULL, NULL);
        /* row 0's right half: the port field ends at 276, the dialog content at 532 */
        CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_SET_BTN_DASHBOARD),
                        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                        (HMENU)(INT_PTR)IDC_DASHBOARD, NULL, NULL);

        HFONT f = g_font_edit;
        for (int id = IDC_PORT; id <= IDC_FWCHECK; id++) {
            HWND c = GetDlgItem(hwnd, id);
            if (c) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
        }
        SendMessageW(GetDlgItem(hwnd, IDC_MODPOLICY), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(g_btn_topmost, WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_DASHBOARD), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_UNINSTALL), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_SAVE), WM_SETFONT, (WPARAM)f, TRUE);
        SendMessageW(GetDlgItem(hwnd, IDC_CANCEL), WM_SETFONT, (WPARAM)f, TRUE);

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
            || d->CtlID == IDC_NET || d->CtlID == IDC_AUTOUPDATE || d->CtlID == IDC_LANGUAGE
            || d->CtlID == IDC_FWAUTO || d->CtlID == IDC_TOPMOST) {
            FillRect(d->hDC, &d->rcItem, g_brush_field);
            FrameRect(d->hDC, &d->rcItem, g_brush_line);
            wchar_t text[96];
            GetWindowTextW(d->hwndItem, text, 96);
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
        else if (LOWORD(wp) == IDC_AUTOUPDATE) cycle_server_update();
        else if (LOWORD(wp) == IDC_FWAUTO) cycle_fw_auto();
        else if (LOWORD(wp) == IDC_TOPMOST) cycle_topmost();
        else if (LOWORD(wp) == IDC_LANGUAGE) cycle_language();
        else if (LOWORD(wp) == IDC_FWCHECK) {
            // manual check: same window as the automatic one, but it also reports "up to date"
            limbus_update_window_open(hwnd, 1);
            InvalidateRect(hwnd, NULL, TRUE);
        } else if (LOWORD(wp) == IDC_UNINSTALL) limbus_uninstall_run(hwnd);
        else if (LOWORD(wp) == IDC_DASHBOARD) {
            /* Starts the local server outside the game and opens the save editor. The window
             * is not owned by this dialog: closing settings must not stop the server. The
             * button is deliberately NOT part of "save" - it acts immediately, like 卸载. */
            limbus_dashboard_open(hwnd);
        } else if (LOWORD(wp) == IDC_MODPOLICY) {
            // shares the loaded file buffer with this dialog: the policy rows are written into
            // the same in-memory JSON, so a later "save" here cannot drop them
            limbus_modpolicy_run(hwnd);
        } else if (LOWORD(wp) == IDC_SAVE) {
            apply_and_save(hwnd);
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
    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    g_scale = limb_ui_scale(dpi_x);

    g_font_label = make_font(13, FW_SEMIBOLD, dpi_y);
    g_font_edit = make_font(10, FW_NORMAL, dpi_y);
    g_brush_bg = CreateSolidBrush(RGB(0x14, 0x16, 0x1B));
    g_brush_field = CreateSolidBrush(RGB(0x1C, 0x1F, 0x26));
    g_brush_line = CreateSolidBrush(RGB(0x2A, 0x2E, 0x37));
    g_brush_accent = CreateSolidBrush(RGB(0xC0, 0x39, 0x2B));

    limbus_json_load();
    limbus_json_get_str(TEXT("AccelMode"), g_accel, 16, TEXT("auto"));
    limbus_json_get_str(TEXT("AssetFetchMode"), g_asset, 16, TEXT("cdn"));
    limbus_json_get_str(TEXT("AssetCatalogSource"), g_catalog, 16, TEXT("cdn"));

    /* Builds before this one defaulted AssetCatalogSource to "bundled" (the Steam install
     * copy) and wrote that default into every launcher.json they touched. That catalog
     * names bundle files the CDN has since re-issued under different hashes, so replaying
     * it makes the client ask for downloads that can only 404 - the "asks for ~283 MB on
     * every launch and never finishes" report. Correct a stored default once; the marker
     * keeps a "bundled" the user deliberately picks afterwards (the label warns about it). */
    if (!limbus_json_get_bool(TEXT("AssetCatalogSourceMigrated"), 0)) {
        if (lstrcmpiW(g_catalog, TEXT("bundled")) == 0) {
            w_cpy(g_catalog, TEXT("cdn"), 16);
        }
        limbus_json_set_bool(TEXT("AssetCatalogSourceMigrated"), 1);
        limbus_json_save();
    }
    w_cpy(g_net, limbus_json_get_bool(TEXT("BlockUnknownHosts"), 1) ? TEXT("block") : TEXT("allow"), 16);
    limbus_json_get_str(TEXT("ServerUpdateMode"), g_server_update, 16, TEXT("on"));

    wchar_t fw_mode[16];
    limbus_json_get_str(TEXT("FrameworkUpdateMode"), fw_mode, 16, TEXT("on"));
    g_fw_auto = lstrcmpiW(fw_mode, TEXT("off")) != 0;
    g_topmost = limbus_json_get_bool(TEXT("WindowTopMost"), 0);
    g_language_index = limb_i18n_language_index();

    int port = limbus_json_get_int(TEXT("ServerPort"), 5180);
    wchar_t mods[512], manifest[1024];
    limbus_json_get_str(TEXT("ModsBaseUrl"), mods, 512, TEXT("https://api.lethelc.site/"));
    limbus_json_get_str(TEXT("ServerManifestUrl"), manifest, 1024, TEXT(""));

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = settings_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = SETTINGS_CLASS;
    RegisterClassExW(&wc);

    int client_w = S(560), client_h = S(636);
    RECT ownerRect = {0};
    if (owner) GetWindowRect(owner, &ownerRect);
    int x = owner ? ownerRect.left + S(30) : 200;
    int y = owner ? ownerRect.top + S(20) : 200;

    g_hwnd = CreateWindowExW(g_topmost ? WS_EX_TOPMOST : 0, SETTINGS_CLASS,
                             limb_str(LIMB_S_SET_TITLE), WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y,
                             client_w, client_h, owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_hwnd) {
        LOG("settings: CreateWindowEx failed (%lu)", GetLastError());
        goto cleanup;
    }

    /* CreateWindowEx sizes the OUTER window while everything below is laid out in client
     * coordinates: grow by the measured chrome (caption + borders, ~39 px at 120 DPI) or the
     * save/cancel row ends up under the frame. Then keep it inside the work area, because a
     * 636 px client dialog is tall on a 1152 px desktop. */
    {
        RECT client;
        GetClientRect(g_hwnd, &client);
        int chrome_w = client_w - (client.right - client.left);
        int chrome_h = client_h - (client.bottom - client.top);
        int outer_w = client_w + chrome_w;
        int outer_h = client_h + chrome_h;

        RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        if (x + outer_w > work.right) x = work.right - outer_w - S(8);
        if (y + outer_h > work.bottom) y = work.bottom - outer_h - S(8);
        if (x < work.left) x = work.left + S(8);
        if (y < work.top) y = work.top + S(8);

        SetWindowPos(g_hwnd, NULL, x, y, outer_w, outer_h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    {
        wchar_t text[32];
        StringCchPrintfW(text, STR_LEN(text), TEXT("%d"), port);
        SetWindowTextW(g_edit_port, text);
    }
    SetWindowTextW(g_edit_mods, mods);
    SetWindowTextW(g_edit_manifest, manifest);
    accel_label();
    asset_label();
    catalog_label();
    net_label();
    server_update_label();
    fw_auto_label();
    language_label();
    topmost_label();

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
    limbus_json_free();
    DeleteObject(g_font_label);
    DeleteObject(g_font_edit);
    DeleteObject(g_brush_bg);
    DeleteObject(g_brush_field);
    DeleteObject(g_brush_line);
    DeleteObject(g_brush_accent);
    (void)w_len;
}
