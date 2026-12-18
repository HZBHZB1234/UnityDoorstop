/*
 * limbus_settings.c — settings view of the PortableLethe start page.
 *
 * Drawn in the start page's own window (limbus_page.c switches to it), so opening
 * settings never spawns a second window: a group list on the left, the active
 * group's form on the right, and a flat action bar. Only the three text fields
 * are native EDIT controls (positioned over the drawn field frames); every other
 * control is drawn and hit-tested by this file.
 *
 * launcher.json is read/written through limbus_json (yyjson): the whole file is parsed
 * once and only the keys owned by this view are assigned, so every other key — the
 * ModPolicy.* rows, and anything the managed core adds — survives a save untouched.
 *
 * All user-visible text comes from limbus_i18n, so the view follows the system
 * language (or the language picked in this very view) like the start page.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_settings.h"

#include "limbus_dashboard.h"
#include "limbus_draw.h"
#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_theme.h"
#include "limbus_uninstall.h"
#include "limbus_update.h"
#include "limbus_update_ui.h"
#include "limbus_widgets.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/paths.h"
#include "../util/util.h"
#include "limbus_str.h"
#include "limbus_ui.h"

#include <shellapi.h>
#include <windows.h>
#include <windowsx.h>

#define IDC_PORT 3001
#define IDC_MODS 3003
#define IDC_MANIFEST 3004

#define MP_COUNT 3

#define LETHE_REPO_URL TEXT("https://github.com/HZBHZB1234/PortableLethe")

/* ---- design geometry (DIPs) ---- */
#define SET_W 720.0f
#define SET_H 560.0f
#define NAV_X 28.0f
#define NAV_W 144.0f
#define NAV_TOP 102.0f
#define NAV_ROW_H 44.0f
#define NAV_H 40.0f
#define CONTENT_X 208.0f
#define CTRL_X 470.0f
#define CTRL_W 210.0f
#define ROW_TOP 158.0f
#define ROW_H 42.0f
#define CTRL_H 30.0f
#define ACTION_Y (SET_H - 58.0f)
#define ACTION_BTN_Y (ACTION_Y + 14.0f)

static int g_scale = 1;
static float g_dip = 1.0f;
static LimbusCanvas *g_canvas;

static HFONT g_font_edit;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_field;

static wchar_t g_accel[16];
static wchar_t g_asset[16];
static wchar_t g_catalog[16];
static wchar_t g_net[16];
static wchar_t g_server_update[16];
static int g_fw_auto;
static int g_topmost;
static int g_language_index;

static int g_group = 0; /* 0 general, 1 network, 2 mods, 3 about */
static int g_hover;
static int g_focus;
static WNDPROC g_edit_old;
static wchar_t g_icon_path[MAX_PATH];

static HWND g_edit_port;
static HWND g_edit_mods;
static HWND g_edit_manifest;

static int S(int v) { return (int)((float)v * g_dip + 0.5f); }
static int PX(float v) { return (int)(v * g_dip + 0.5f); }

/* ---- per-mod update policy dialog ------------------------------------------------ */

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

/* ------------------------------------------------------------------ */
/* tiny string helpers (no CRT)                                        */
/* ------------------------------------------------------------------ */

static void w_cpy(wchar_t *dst, const wchar_t *src, int cap) {
    int i = 0;
    if (cap <= 0) return;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

/* ---- drawing helpers ------------------------------------------------------- */

/* actions the settings window understands (hover, click) */
enum {
    ACT_NONE = 0,
    ACT_NAV0 = 1, /* 1..4 */
    ACT_NAV1,
    ACT_NAV2,
    ACT_NAV3,
    ACT_BACK = 101,
    ACT_CLOSE = 102,
    ACT_CANCEL = 103,
    ACT_SAVE = 104,
    ACT_DASHBOARD = 110,
    ACT_ACCEL0 = 120,
    ACT_ACCEL1,
    ACT_ACCEL2,
    ACT_LANGUAGE = 130,
    ACT_TOPMOST,
    ACT_SERVER_UPDATE,
    ACT_FW_UPDATE,
    ACT_ASSET = 140,
    ACT_NET,
    ACT_CATALOG,
    ACT_MP0 = 150,
    ACT_MP1,
    ACT_MP2,
    ACT_CHECK = 160,
    ACT_UNINSTALL,
    ACT_GITHUB = 170
};

static float row_y(int index) { return ROW_TOP + ROW_H * (float)index; }

/* thin wrappers over the shared widgets so the row-paint helpers stay short */
static void draw_field(float x, float y, float w, float h, const wchar_t *text,
                       int chevron) {
    widget_field(x, y, w, h, text, chevron);
}

static void draw_toggle(float x, float y, int on) { widget_toggle(x, y, on); }

static void draw_button(float x, float y, float w, float h, const wchar_t *text,
                        int primary, int hot) {
    widget_button(x, y, w, h, text, primary ? WIDGET_BTN_PRIMARY : WIDGET_BTN_SECONDARY,
                  hot, 0);
}

static void draw_flat_button(float x, float y, float w, float h, const wchar_t *text,
                             int hot) {
    widget_button(x, y, w, h, text, WIDGET_BTN_SECONDARY, hot, 0);
}

static const wchar_t *accel_text(void) {
    if (lstrcmpiW(g_accel, TEXT("proxy")) == 0) return limb_str(LIMB_S_ACCEL_PROXY);
    if (lstrcmpiW(g_accel, TEXT("direct")) == 0) return limb_str(LIMB_S_ACCEL_DIRECT);
    return limb_str(LIMB_S_ACCEL_AUTO);
}

static const wchar_t *asset_text(void) {
    return lstrcmpiW(g_asset, TEXT("local")) == 0 ? limb_str(LIMB_S_ASSET_LOCAL)
                                                  : limb_str(LIMB_S_ASSET_CDN);
}

static const wchar_t *net_text(void) {
    return lstrcmpiW(g_net, TEXT("allow")) == 0 ? limb_str(LIMB_S_NET_ALLOW)
                                               : limb_str(LIMB_S_NET_BLOCK);
}

static const wchar_t *catalog_text(void) {
    const wchar_t *text = limb_str(LIMB_S_CATALOG_BUNDLED);
    if (lstrcmpiW(g_asset, TEXT("local")) == 0) text = limb_str(LIMB_S_CATALOG_LOCAL);
    else if (lstrcmpiW(g_catalog, TEXT("cdn")) == 0) text = limb_str(LIMB_S_CATALOG_CDN);
    return text;
}

/* ---- row painting ---------------------------------------------------------- */

static int action_rect(int act, float *x, float *y, float *w, float *h);

static void row_label(int row, const wchar_t *text) {
    draw_text(LX_TXT_ROW, text, CONTENT_X, row_y(row), 240.0f, CTRL_H, LX_TEXT);
}

static void paint_general(void) {
    row_label(0, limb_str(LIMB_S_SET_SERVER_PORT));
    draw_field(CTRL_X, row_y(0), 96.0f, CTRL_H, NULL, 0);
    draw_flat_button(CTRL_X + 104.0f, row_y(0), 106.0f, CTRL_H,
                     limb_str(LIMB_S_SET_BTN_DASHBOARD), g_hover == ACT_DASHBOARD);

    row_label(1, limb_str(LIMB_S_SET_ACCEL));
    draw_field(CTRL_X, row_y(1), CTRL_W, CTRL_H, accel_text(), 1);

    row_label(2, limb_str(LIMB_S_SET_LANGUAGE));
    draw_field(CTRL_X, row_y(2), CTRL_W, CTRL_H,
               limb_i18n_language_name(g_language_index), 1);

    row_label(3, limb_str(LIMB_S_SET_TOPMOST));
    draw_toggle(CTRL_X, row_y(3) + 4.0f, g_topmost);

    row_label(4, limb_str(LIMB_S_SET_SERVER_AUTO));
    draw_toggle(CTRL_X, row_y(4) + 4.0f,
                lstrcmpiW(g_server_update, TEXT("off")) != 0);

    row_label(5, limb_str(LIMB_S_SET_FW_AUTO));
    draw_toggle(CTRL_X, row_y(5) + 4.0f, g_fw_auto);

    float hint_y = row_y(6) - 4.0f;
    draw_text(LX_TXT_TINY, limb_str(LIMB_S_SET_HINT_SAVE), CONTENT_X, hint_y,
              SET_W - CONTENT_X - 28.0f, 16.0f, LX_TEXT_MUTED);
    draw_text(LX_TXT_TINY, limb_str(LIMB_S_SET_HINT_SERVER), CONTENT_X,
              hint_y + 20.0f, SET_W - CONTENT_X - 28.0f, 16.0f, LX_TEXT_MUTED);
    draw_text(LX_TXT_TINY, limb_str(LIMB_S_SET_HINT_FW), CONTENT_X,
              hint_y + 40.0f, SET_W - CONTENT_X - 28.0f, 16.0f, LX_TEXT_MUTED);
}

static void paint_network(void) {
    row_label(0, limb_str(LIMB_S_SET_MODS));
    draw_field(CTRL_X, row_y(0), CTRL_W, CTRL_H, NULL, 0);

    row_label(1, limb_str(LIMB_S_SET_MANIFEST));
    draw_field(CTRL_X, row_y(1), CTRL_W, CTRL_H, NULL, 0);

    row_label(2, limb_str(LIMB_S_SET_ASSET));
    draw_field(CTRL_X, row_y(2), CTRL_W, CTRL_H, asset_text(), 1);

    row_label(3, limb_str(LIMB_S_SET_NET));
    draw_toggle(CTRL_X, row_y(3) + 4.0f,
                lstrcmpiW(g_net, TEXT("allow")) != 0);

    row_label(4, limb_str(LIMB_S_SET_CATALOG));
    draw_field(CTRL_X, row_y(4), CTRL_W, CTRL_H, catalog_text(), 1);

    /* keep the values visible while the group is open */
    draw_text(LX_TXT_TINY, net_text(), CONTENT_X, row_y(3), 200.0f, CTRL_H,
              LX_TEXT_MUTED);
}

static const wchar_t *policy_label_text(int index);
static int mp_policy_index(int i);
static void paint_mods(void) {
    /* Per-mod update policies are part of the settings form: one row per mod,
     * click cycles the value (Lethe.dll stays auto/hold), and the normal Save /
     * Cancel buttons decide whether the choice is written to launcher.json. */
    for (int i = 0; i < MP_COUNT; i++) {
        row_label(i, MOD_FILES[i]);
        draw_field(CTRL_X, row_y(i), CTRL_W, CTRL_H,
                   policy_label_text(mp_policy_index(i)), 1);
    }

    float hint_y = row_y(3) + 8.0f;
    draw_text(LX_TXT_SMALL, limb_str(LIMB_S_MP_HINT), CONTENT_X, hint_y,
              SET_W - CONTENT_X - 28.0f, 72.0f, LX_TEXT_SUB);
    draw_text(LX_TXT_SMALL, limb_str(LIMB_S_MP_NOTE), CONTENT_X, hint_y + 74.0f,
              SET_W - CONTENT_X - 28.0f, 20.0f, LX_ACCENT_HOT);
}

static void paint_about(void) {
    row_label(0, limb_str(LIMB_S_SET_FW_VERSION));

    wchar_t version[64];
    StringCchPrintfW(version, STR_LEN(version), TEXT("v%s"), limbus_fw_version());
    draw_text(LX_TXT_ROW, version, CTRL_X, row_y(0), 84.0f, CTRL_H, LX_TEXT);
    draw_flat_button(CTRL_X + 90.0f, row_y(0), 120.0f, CTRL_H,
                     limb_str(LIMB_S_SET_CHECK_NOW), g_hover == ACT_CHECK);

    row_label(1, limb_str(LIMB_S_SET_GITHUB));
    draw_flat_button(CTRL_X, row_y(1), CTRL_W, CTRL_H,
                     limb_str(LIMB_S_BTN_GITHUB), g_hover == ACT_GITHUB);

    row_label(2, limb_str(LIMB_S_SET_MAINTENANCE));
    draw_flat_button(CTRL_X, row_y(2), CTRL_W, CTRL_H,
                     limb_str(LIMB_S_BTN_UNINSTALL), g_hover == ACT_UNINSTALL);
}

void limbus_settings_paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);

    canvas_use(g_canvas);
    if (!g_canvas || !draw_begin()) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, g_brush_bg);
        EndPaint(hwnd, &ps);
        return;
    }

    float w = draw_width();
    float h = draw_height();

    /* ---------- header ---------- */
    wchar_t version[64];
    StringCchPrintfW(version, STR_LEN(version), TEXT("v%s"), limbus_fw_version());
    widget_header(limb_str(LIMB_S_SET_TITLE), version, g_hover == ACT_BACK,
                  g_hover == ACT_CLOSE,
                  WIDGET_HEADER_BACK | WIDGET_HEADER_CLOSE | WIDGET_HEADER_VERSION);

    /* ---------- left navigation ---------- */
    static const unsigned nav_ids[4] = {LIMB_S_SET_NAV_GENERAL, LIMB_S_SET_NAV_NETWORK,
                                        LIMB_S_SET_NAV_MODS, LIMB_S_SET_NAV_ABOUT};
    for (int i = 0; i < 4; i++) {
        float y = NAV_TOP + NAV_ROW_H * (float)i;
        if (i == g_group) {
            draw_fill_rr(NAV_X, y, NAV_W, NAV_H, 10.0f, LX_ACCENT_SOFT);
            draw_fill_rr(NAV_X + 2.0f, y + 11.0f, 3.0f, 18.0f, 1.5f, LX_ACCENT);
        }
        draw_text(LX_TXT_ROW, limb_str(nav_ids[i]), NAV_X + 18.0f, y,
                  NAV_W - 18.0f, NAV_H, i == g_group ? LX_TEXT : LX_TEXT_SUB);
    }

    draw_line(188.0f, NAV_TOP - 2.0f, 188.0f, h - 76.0f, 1.0f, LX_BORDER_SOFT);

    /* ---------- active group ---------- */
    draw_text(LX_TXT_HEADING, limb_str(nav_ids[g_group]), CONTENT_X, NAV_TOP - 4.0f,
              300.0f, 26.0f, LX_TEXT);

    if (g_group == 0) paint_general();
    else if (g_group == 1) paint_network();
    else if (g_group == 2) paint_mods();
    else paint_about();

    /* ---------- keyboard focus ring ---------- */
    {
        float fx, fy, fw, fh;
        /* toggles deliberately have no outline at all, not even a focus ring */
        int is_toggle = g_focus == ACT_TOPMOST || g_focus == ACT_NET ||
                        g_focus == ACT_SERVER_UPDATE || g_focus == ACT_FW_UPDATE;
        if (g_focus != ACT_NONE && !is_toggle &&
            action_rect(g_focus, &fx, &fy, &fw, &fh))
            draw_stroke_rr(fx - 2.0f, fy - 2.0f, fw + 4.0f, fh + 4.0f,
                           LX_RADIUS_CTRL + 2.0f, 1.5f, LX_ACCENT);
    }

    /* ---------- action bar (no divider: the buttons sit on the same surface) ---------- */
    float save_x = w - LX_MARGIN - 78.0f;
    float cancel_x = save_x - 8.0f - 78.0f;
    draw_button(cancel_x, ACTION_BTN_Y, 78.0f, CTRL_H, limb_str(LIMB_S_BTN_CANCEL),
                0, g_hover == ACT_CANCEL);
    draw_button(save_x, ACTION_BTN_Y, 78.0f, CTRL_H, limb_str(LIMB_S_BTN_SAVE), 1,
                g_hover == ACT_SAVE);

    draw_end();
    EndPaint(hwnd, &ps);
}

/* ---- hit testing ----------------------------------------------------------- */

static int in_rect(float x, float y, float rx, float ry, float rw, float rh) {
    return x >= rx && x <= rx + rw && y >= ry && y <= ry + rh;
}

static int hit_settings(float x, float y) {
    float w = draw_width();
    float close_x = w - LX_MARGIN - 32.0f;
    float back_x = close_x - 8.0f - 32.0f;

    if (in_rect(x, y, back_x, 32.0f, 32.0f, 32.0f)) return ACT_BACK;
    if (in_rect(x, y, close_x, 32.0f, 32.0f, 32.0f)) return ACT_CLOSE;

    for (int i = 0; i < 4; i++) {
        float ny = NAV_TOP + NAV_ROW_H * (float)i;
        if (in_rect(x, y, NAV_X, ny, NAV_W, NAV_H)) return ACT_NAV0 + i;
    }

    float save_x = w - LX_MARGIN - 78.0f;
    float cancel_x = save_x - 8.0f - 78.0f;
    if (in_rect(x, y, save_x, ACTION_BTN_Y, 78.0f, CTRL_H)) return ACT_SAVE;
    if (in_rect(x, y, cancel_x, ACTION_BTN_Y, 78.0f, CTRL_H)) return ACT_CANCEL;

    for (int i = 0; i < 7; i++) {
        float ry = row_y(i) + 4.0f;
        if (!in_rect(x, y, CTRL_X, ry - 4.0f, CTRL_W, CTRL_H)) continue;

        if (g_group == 0) {
            if (i == 0) {
                if (x >= CTRL_X + 104.0f) return ACT_DASHBOARD;
                return ACT_NONE; /* native port field */
            }
            if (i == 1) return ACT_ACCEL0;
            if (i == 2) return ACT_LANGUAGE;
            if (i == 3) return ACT_TOPMOST;
            if (i == 4) return ACT_SERVER_UPDATE;
            if (i == 5) return ACT_FW_UPDATE;
        } else if (g_group == 1) {
            if (i == 0 || i == 1) return ACT_NONE; /* native URL fields */
            if (i == 2) return ACT_ASSET;
            if (i == 3) return ACT_NET;
            if (i == 4) return ACT_CATALOG;
        } else if (g_group == 2) {
            if (i < MP_COUNT) return ACT_MP0 + i;
        } else if (g_group == 3) {
            if (i == 0 && x >= CTRL_X + 90.0f) return ACT_CHECK;
            if (i == 1) return ACT_GITHUB;
            if (i == 2) return ACT_UNINSTALL;
        }
    }
    return ACT_NONE;
}

/* ---- value cycling --------------------------------------------------------- */

static void cycle_accel(void) {
    if (lstrcmpiW(g_accel, TEXT("auto")) == 0) w_cpy(g_accel, TEXT("proxy"), 16);
    else if (lstrcmpiW(g_accel, TEXT("proxy")) == 0) w_cpy(g_accel, TEXT("direct"), 16);
    else w_cpy(g_accel, TEXT("auto"), 16);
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
}

/* The catalog source is only meaningful when missing assets may be fetched at all. */
static void cycle_catalog(void) {
    if (lstrcmpiW(g_asset, TEXT("local")) == 0) {
        MessageBeep(MB_ICONWARNING);
        return;
    }

    if (lstrcmpiW(g_catalog, TEXT("cdn")) == 0) w_cpy(g_catalog, TEXT("bundled"), 16);
    else w_cpy(g_catalog, TEXT("cdn"), 16);
}

static void cycle_net(void) {
    if (lstrcmpiW(g_net, TEXT("allow")) == 0) w_cpy(g_net, TEXT("block"), 16);
    else w_cpy(g_net, TEXT("allow"), 16);
}

static void cycle_server_update(void) {
    if (lstrcmpiW(g_server_update, TEXT("off")) == 0) w_cpy(g_server_update, TEXT("on"), 16);
    else w_cpy(g_server_update, TEXT("off"), 16);
}

static void cycle_fw_auto(void) { g_fw_auto = !g_fw_auto; }

static void cycle_topmost(void) { g_topmost = !g_topmost; }

static void cycle_language(void) {
    int count = limb_i18n_language_count();
    if (count <= 0) return;
    g_language_index = (g_language_index + 1) % count;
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

/* Lethe.dll is required for the private server (the client cannot log in without it), so its row
 * only offers auto <-> hold. The launcher coerces an untracked value back to auto as well, which
 * covers a hand-edited launcher.json. */
static void mp_cycle(int i) {
    int idx = mp_policy_index(i) + 1;
    int last = (i == 0) ? 1 : 2;
    if (idx > last) idx = 0;
    w_cpy(mp_policy[i], MOD_POLICIES[idx], 16);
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


/* ------------------------------------------------------------------ */
/* save / window proc                                                  */
/* ------------------------------------------------------------------ */

static void apply_and_save(HWND host) {
    /* GetDlgItemInt reads the EDIT control itself (0 when the field is empty or not a
     * number) — the hand-rolled digit loop could overflow a signed int on a long paste */
    int port = (int)GetDlgItemInt(host, IDC_PORT, NULL, FALSE);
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
    /* per-mod policies are edited inline in the Mods group; they only hit the file
     * when this form is saved, just like every other row */
    for (int i = 0; i < MP_COUNT; i++) {
        wchar_t key[128];
        StringCchPrintfW(key, STR_LEN(key), TEXT("ModPolicy.%s"), MOD_FILES[i]);
        limbus_json_set_str(key, mp_policy[i]);
    }
    limbus_json_save();

    /* Windows that are already up follow the toggle immediately, so "save and look" works
     * without relaunching: the page itself, and the save dashboard when it is open.
     * Windows created later read the key at creation time. */
    SetWindowPos(host, g_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    limbus_dashboard_apply_topmost(g_topmost);

    /* a language change applies as soon as it is saved (both dialogs repaint from it) */
    limb_i18n_init();
}

/* Remembered geometry of the three native EDIT children: the layout runs on every
 * group switch / resize / DPI change, and moving an already-correct child with
 * MoveWindow(TRUE) repainted it over the parent's D2D frame (the flicker this used to
 * cause). Only move what actually moved, without redrawing. */
static RECT g_edit_rc[3];
static int g_edit_shown[3];

static void place_edit(HWND edit, int slot, int x, int y, int w, int h, int show) {
    if (!edit) return;
    if (show) {
        RECT want = {x, y, x + w, y + h};
        if (!EqualRect(&g_edit_rc[slot], &want)) {
            SetWindowPos(edit, NULL, x, y, w, h,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
            g_edit_rc[slot] = want;
            InvalidateRect(edit, NULL, FALSE);
        }
    }
    if (g_edit_shown[slot] != show) {
        ShowWindow(edit, show ? SW_SHOW : SW_HIDE);
        g_edit_shown[slot] = show;
    }
}

static void layout_edits(HWND host) {
    int show_port = (g_group == 0);
    int show_urls = (g_group == 1);
    int e = PX(1.0f);
    int field_w = PX(CTRL_W) - e * 2;
    int max_h = PX(CTRL_H) - e * 2;

    /* Single-line EDITs draw their text at the top of the control: size the control to
     * the font's line height and centre it inside the drawn field instead. */
    int text_h = max_h;
    HDC dc = GetDC(host);
    if (dc && g_font_edit) {
        HGDIOBJ old = SelectObject(dc, g_font_edit);
        TEXTMETRICW tm;
        if (GetTextMetricsW(dc, &tm)) text_h = tm.tmHeight + PX(3.0f);
        SelectObject(dc, old);
    }
    if (dc) ReleaseDC(host, dc);
    if (text_h > max_h) text_h = max_h;
    int yo = (PX(CTRL_H) - text_h) / 2;

    place_edit(g_edit_port, 0, PX(CTRL_X) + e, PX(row_y(0)) + yo, PX(96.0f) - e * 2,
               text_h, show_port);
    place_edit(g_edit_mods, 1, PX(CTRL_X) + e, PX(row_y(0)) + yo, field_w, text_h,
               show_urls);
    place_edit(g_edit_manifest, 2, PX(CTRL_X) + e, PX(row_y(1)) + yo, field_w, text_h,
               show_urls);
}

static void set_group(HWND host, int group) {
    if (group < 0) group = 0;
    if (group > 3) group = 3;
    g_group = group;
    g_focus = ACT_NONE;
    SetFocus(host);
    layout_edits(host);
    InvalidateRect(host, NULL, FALSE);
}

/* ---- keyboard focus -------------------------------------------------------- */

static int action_rect(int act, float *x, float *y, float *w, float *h) {
    float cw = draw_width();
    *w = CTRL_W;
    *h = CTRL_H;

    if (act == ACT_SAVE) {
        *x = cw - LX_MARGIN - 78.0f;
        *y = ACTION_BTN_Y;
        *w = 78.0f;
        return 1;
    }
    if (act == ACT_CANCEL) {
        *x = cw - LX_MARGIN - 78.0f - 86.0f;
        *y = ACTION_BTN_Y;
        *w = 78.0f;
        return 1;
    }
    if (act == ACT_BACK) {
        *x = cw - LX_MARGIN - 32.0f - 40.0f;
        *y = 32.0f;
        *w = 32.0f;
        *h = 32.0f;
        return 1;
    }
    if (act == ACT_CLOSE) {
        *x = cw - LX_MARGIN - 32.0f;
        *y = 32.0f;
        *w = 32.0f;
        *h = 32.0f;
        return 1;
    }

    int row = -1;
    *x = CTRL_X;
    if (act == ACT_DASHBOARD) {
        row = 0;
        *x = CTRL_X + 104.0f;
        *w = 106.0f;
    } else if (act == ACT_ACCEL0) row = 1;
    else if (act == ACT_LANGUAGE) row = 2;
    else if (act == ACT_TOPMOST) row = 3;
    else if (act == ACT_SERVER_UPDATE) row = 4;
    else if (act == ACT_FW_UPDATE) row = 5;
    else if (act == ACT_ASSET) row = 2;
    else if (act == ACT_NET) row = 3;
    else if (act == ACT_CATALOG) row = 4;
    else if (act >= ACT_MP0 && act <= ACT_MP2) row = act - ACT_MP0;
    else if (act == ACT_CHECK) {
        row = 0;
        *x = CTRL_X + 90.0f;
        *w = 120.0f;
    } else if (act == ACT_GITHUB) row = 1;
    else if (act == ACT_UNINSTALL) row = 2;
    else return 0;

    *y = row_y(row);

    /* toggles are small: ring just the switch itself */
    if (act == ACT_TOPMOST || act == ACT_NET || act == ACT_SERVER_UPDATE ||
        act == ACT_FW_UPDATE) {
        *y = row_y(row) + 4.0f;
        *w = 44.0f;
        *h = 22.0f;
    }
    return 1;
}

static const int *focus_items(int *count) {
    static const int general[] = {ACT_DASHBOARD, ACT_ACCEL0, ACT_LANGUAGE,
                                  ACT_TOPMOST,   ACT_SERVER_UPDATE, ACT_FW_UPDATE,
                                  ACT_SAVE,      ACT_CANCEL};
    static const int network[] = {ACT_ASSET, ACT_NET, ACT_CATALOG, ACT_SAVE, ACT_CANCEL};
    static const int mods[] = {ACT_MP0, ACT_MP1, ACT_MP2, ACT_SAVE, ACT_CANCEL};
    static const int about[] = {ACT_CHECK, ACT_GITHUB, ACT_UNINSTALL, ACT_SAVE, ACT_CANCEL};

    if (g_group == 1) {
        *count = (int)(sizeof(network) / sizeof(network[0]));
        return network;
    }
    if (g_group == 2) {
        *count = (int)(sizeof(mods) / sizeof(mods[0]));
        return mods;
    }
    if (g_group == 3) {
        *count = (int)(sizeof(about) / sizeof(about[0]));
        return about;
    }
    *count = (int)(sizeof(general) / sizeof(general[0]));
    return general;
}

static void focus_move(HWND host, int delta) {
    int n = 0;
    const int *items = focus_items(&n);
    int idx = -1;
    for (int i = 0; i < n; i++) {
        if (items[i] == g_focus) {
            idx = i;
            break;
        }
    }
    int next = idx < 0 ? (delta > 0 ? 0 : n - 1) : (idx + delta + n) % n;
    g_focus = items[next];
    InvalidateRect(host, NULL, FALSE);
}

/* Runs one action. Returns 1 when the settings view should close. */
static int handle_action(HWND host, int act) {
    if (act == ACT_BACK || act == ACT_CLOSE || act == ACT_CANCEL) {
        return 1;
    } else if (act >= ACT_NAV0 && act <= ACT_NAV3) {
        set_group(host, act - ACT_NAV0);
    } else if (act == ACT_SAVE) {
        apply_and_save(host);
        return 1;
    } else if (act == ACT_DASHBOARD) {
        /* Starts the local server outside the game and opens the save editor. The window
         * is not owned by the page: closing settings must not stop the server. The
         * button is deliberately NOT part of "save" - it acts immediately, like 保存. */
        limbus_dashboard_open(host);
    } else if (act == ACT_ACCEL0) {
        cycle_accel();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_LANGUAGE) {
        cycle_language();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_TOPMOST) {
        cycle_topmost();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_SERVER_UPDATE) {
        cycle_server_update();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_FW_UPDATE) {
        cycle_fw_auto();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_ASSET) {
        cycle_asset();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_NET) {
        cycle_net();
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_CATALOG) {
        cycle_catalog();
        InvalidateRect(host, NULL, FALSE);
    } else if (act >= ACT_MP0 && act <= ACT_MP2) {
        mp_cycle(act - ACT_MP0);
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_GITHUB) {
        ShellExecuteW(NULL, TEXT("open"), LETHE_REPO_URL, NULL, NULL, SW_SHOWNORMAL);
    } else if (act == ACT_CHECK) {
        // manual check: same window as the automatic one, but it also reports "up to date"
        limbus_update_window_open(host, 1);
        InvalidateRect(host, NULL, FALSE);
    } else if (act == ACT_UNINSTALL) {
        limbus_uninstall_run(host);
    }
    return 0;
}

/* Tab / Esc / Enter inside a native EDIT field belong to the view, not the field. */
static LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_TAB) {
            g_focus = ACT_NONE;
            focus_move(GetParent(hwnd), 1);
            return 0;
        }
        if (wp == VK_RETURN) {
            focus_move(GetParent(hwnd), 1);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            PostMessageW(GetParent(hwnd), WM_KEYDOWN, VK_ESCAPE, 0);
            return 0;
        }
    }
    if (msg == WM_CHAR && wp == VK_TAB) return 0;
    if (msg == WM_SETFOCUS) {
        if (g_focus != ACT_NONE) {
            g_focus = ACT_NONE;
            InvalidateRect(GetParent(hwnd), NULL, FALSE);
        }
    }
    return CallWindowProcW(g_edit_old, hwnd, msg, wp, lp);
}

/* ---- icon lookup: same rules as the start page ----------------------------- */

static int find_icon_path(wchar_t *out, int cap) {
    if (!GetModuleFileNameW(NULL, out, (DWORD)cap)) return 0;
    int len = lstrlenW(out);
    while (len > 0 && out[len - 1] != L'\\' && out[len - 1] != L'/') len--;
    if (len <= 0) return 0;

    lstrcpynW(out + len, TEXT("icon.ico"), cap - len);
    if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return 1;

    lstrcpynW(out + len, TEXT("PortableLethe\\icon.ico"), cap - len);
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

/* ---- view API -------------------------------------------------------------- */

void limbus_settings_open(HWND host, LimbusCanvas *canvas) {
    g_canvas = canvas;
    canvas_use(g_canvas);
    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    if (g_canvas) dpi_x = (int)(draw_dpi() + 0.5f);
    g_scale = limb_ui_scale(dpi_x);
    g_dip = (float)dpi_x / 96.0f;
    if (g_dip < 1.0f) g_dip = 1.0f;

    g_font_edit = CreateFontW(-MulDiv(10, dpi_y, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                              limb_i18n_font());
    g_brush_bg = CreateSolidBrush(RGB(0x14, 0x16, 0x1B));
    g_brush_field = CreateSolidBrush(RGB(0x20, 0x22, 0x26));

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

    find_icon_path(g_icon_path, MAX_PATH);

    g_group = 0;
    g_hover = ACT_NONE;
    g_focus = ACT_NONE;
    mp_load();
    memset(g_edit_rc, 0, sizeof(g_edit_rc));
    memset(g_edit_shown, 0, sizeof(g_edit_shown));

    /* created hidden; layout_edits shows only the fields of the active group
     * (creating them WS_VISIBLE would flash all three over the parent frame) */
    g_edit_port = CreateWindowExW(0, TEXT("EDIT"), TEXT(""),
                                  WS_CHILD | ES_NUMBER | ES_AUTOHSCROLL, 0, 0, 0,
                                  0, host, (HMENU)(INT_PTR)IDC_PORT, NULL, NULL);
    g_edit_mods = CreateWindowExW(0, TEXT("EDIT"), TEXT(""),
                                  WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, host,
                                  (HMENU)(INT_PTR)IDC_MODS, NULL, NULL);
    g_edit_manifest = CreateWindowExW(0, TEXT("EDIT"), TEXT(""),
                                      WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, host,
                                      (HMENU)(INT_PTR)IDC_MANIFEST, NULL, NULL);

    SendMessageW(g_edit_port, WM_SETFONT, (WPARAM)g_font_edit, TRUE);
    SendMessageW(g_edit_mods, WM_SETFONT, (WPARAM)g_font_edit, TRUE);
    SendMessageW(g_edit_manifest, WM_SETFONT, (WPARAM)g_font_edit, TRUE);

    /* text starts where the drawn field's text starts */
    SendMessageW(g_edit_port, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(PX(8.0f), PX(6.0f)));
    SendMessageW(g_edit_mods, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(PX(10.0f), PX(6.0f)));
    SendMessageW(g_edit_manifest, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(PX(10.0f), PX(6.0f)));

    g_edit_old = (WNDPROC)SetWindowLongPtrW(g_edit_port, GWLP_WNDPROC, (LONG_PTR)edit_proc);
    SetWindowLongPtrW(g_edit_mods, GWLP_WNDPROC, (LONG_PTR)edit_proc);
    SetWindowLongPtrW(g_edit_manifest, GWLP_WNDPROC, (LONG_PTR)edit_proc);

    wchar_t port_text[16];
    StringCchPrintfW(port_text, STR_LEN(port_text), TEXT("%d"), port);
    SetWindowTextW(g_edit_port, port_text);
    SetWindowTextW(g_edit_mods, mods);
    SetWindowTextW(g_edit_manifest, manifest);

    layout_edits(host);
    SetFocus(host);
}

void limbus_settings_close(HWND host) {
    if (g_edit_port) DestroyWindow(g_edit_port);
    if (g_edit_mods) DestroyWindow(g_edit_mods);
    if (g_edit_manifest) DestroyWindow(g_edit_manifest);
    g_edit_port = NULL;
    g_edit_mods = NULL;
    g_edit_manifest = NULL;
    g_edit_old = NULL;

    if (g_font_edit) DeleteObject(g_font_edit);
    if (g_brush_bg) DeleteObject(g_brush_bg);
    if (g_brush_field) DeleteObject(g_brush_field);
    g_font_edit = NULL;
    g_brush_bg = NULL;
    g_brush_field = NULL;
    memset(g_edit_shown, 0, sizeof(g_edit_shown));
    memset(g_edit_rc, 0, sizeof(g_edit_rc));

    g_hover = ACT_NONE;
    g_focus = ACT_NONE;
    g_canvas = NULL;
    if (host) SetFocus(host);
}

void limbus_settings_layout(HWND host) {
    canvas_use(g_canvas);
    if (g_canvas) g_dip = draw_dpi() / 96.0f;
    if (g_dip < 1.0f) g_dip = 1.0f;
    g_scale = limb_ui_scale((int)(g_dip * 96.0f + 0.5f));
    layout_edits(host);
    InvalidateRect(host, NULL, FALSE);
}

void limbus_settings_mouse(HWND host, float x, float y) {
    canvas_use(g_canvas);
    int hover = hit_settings(x, y);
    if (hover != g_hover) {
        g_hover = hover;
        InvalidateRect(host, NULL, FALSE);
    }
}

/* Moving the pointer onto one of the EDIT children makes the parent receive
 * WM_MOUSELEAVE even though the pointer never left the window; clearing the hover state
 * there repainted the whole D2D window every time a field was crossed (and that repaint
 * over the GDI children is what flickered). Only a real leave clears it, and only a
 * change repaints. */
void limbus_settings_mouseleave(HWND host) {
    if (!host) return;
    POINT pt;
    if (GetCursorPos(&pt)) {
        ScreenToClient(host, &pt);
        RECT rc;
        GetClientRect(host, &rc);
        if (PtInRect(&rc, pt)) return; /* still inside (usually over a child EDIT) */
    }
    if (g_hover != ACT_NONE) {
        g_hover = ACT_NONE;
        InvalidateRect(host, NULL, FALSE);
    }
}

int limbus_settings_cursor(float x, float y) {
    canvas_use(g_canvas);
    return hit_settings(x, y) != ACT_NONE;
}

int limbus_settings_drag(float x, float y) {
    canvas_use(g_canvas);
    return y >= 0.0f && y <= 76.0f && hit_settings(x, y) == ACT_NONE;
}

int limbus_settings_click(HWND host, float x, float y) {
    canvas_use(g_canvas);
    int act = hit_settings(x, y);
    if (act != ACT_NONE && !(act >= ACT_NAV0 && act <= ACT_NAV3)) g_focus = act;
    return handle_action(host, act);
}

int limbus_settings_key(HWND host, WPARAM key) {
    if (key == VK_ESCAPE) return 1;
    if (key == VK_LEFT) set_group(host, (g_group + 3) % 4);
    else if (key == VK_RIGHT) set_group(host, (g_group + 1) % 4);
    else if (key == VK_TAB || key == VK_DOWN) focus_move(host, 1);
    else if (key == VK_UP) focus_move(host, -1);
    else if (key == VK_RETURN || key == VK_SPACE) {
        if (g_focus == ACT_NONE) focus_move(host, 1);
        else return handle_action(host, g_focus);
    }
    return 0;
}

int limbus_settings_command(HWND host, WPARAM wp) {
    (void)host;
    (void)wp;
    return 0;
}

HBRUSH limbus_settings_edit_brush(HDC dc) {
    SetTextColor(dc, RGB(0xF2, 0xF3, 0xF5));
    SetBkColor(dc, RGB(0x20, 0x22, 0x26));
    return g_brush_field;
}
