/*
 * limbus_page.c — PortableLethe start page.
 *
 * Asked on EVERY game launch (by design): boot vanilla, boot the official client with
 * BepInEx (plugins from PortableLethe\official), or boot the private server stack
 * (CoreCLR -> BepInEx -> game). Esc / closing the window ABORTS the launch: it must
 * never fall through to vanilla, which would start the official client behind the
 * user's back.
 *
 * The page is drawn with Direct2D / DirectWrite (limbus_draw.c). The window is a
 * borderless popup: the header is draggable, the project icon is rendered directly
 * (no tile / mask), and the close button answers CANCEL like the old title bar.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_page.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/paths.h"
#include "../util/util.h"
#include "limbus_dashboard.h"
#include "limbus_draw.h"
#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_settings.h"
#include "limbus_str.h"
#include "limbus_theme.h"
#include "limbus_update.h"
#include "limbus_ui.h"

#include <windows.h>
#include <windowsx.h>

#define LIMBUS_PAGE_CLASS TEXT("PortableLethePageClass")

#define IDB_VANILLA 1001
#define IDB_PRIVATE 1002
#define IDB_SETTINGS 1003
#define IDB_OFFICIAL 1004

#define TIMER_POLL 1
#define TIMER_POLL_MS 500

#define CHOICE_NONE (-1)
#define CHOICE_VANILLA 0
#define CHOICE_PRIVATE 1
#define CHOICE_OFFICIAL 2 /* only reachable while PortableLethe\official holds mods */
#define CHOICE_CANCEL (-2) /* Esc / window closed: quit without starting the game */

#define PAGE_W 720.0f
#define PAGE_H 400.0f
#define SETTINGS_W 720.0f
#define SETTINGS_H 560.0f
#define PAGE_MARGIN 28.0f
#define CARD_GAP 16.0f
#define CARD_W_2 300.0f

#define VIEW_PAGE 0
#define VIEW_SETTINGS 1

typedef struct {
    float x, y, w, h;
} CardBox;

/* ---- state ---- */
static int g_choice = CHOICE_NONE;
static int g_choice_made = 0;
static int g_gate_done = 0;
static int g_gate_answer = CHOICE_NONE;
static int g_hot = CHOICE_PRIVATE;
static int g_has_official = 0;
static int g_hover_ui = 0;  /* 1 = settings, 2 = close */
static int g_mouse_card = -1; /* card under the pointer, for the hover effect */
static int g_selected = -1; /* pressed card, for the pressed fill */
static int g_view = VIEW_PAGE;

static HWND g_hwnd;
static LimbusCanvas *g_canvas;
static CardBox g_cards[3];
static wchar_t g_icon_path[MAX_PATH];
static HBRUSH g_brush_bg;
static int g_fallback_paint = 0;

/* --- diagnostics (opt-in): proves which messages actually arrive ---
 * Set LIMBUS_TRACE=1 to write PortableLethe\logs\limbus_page_trace.log. */
static void trace(const wchar_t *text) {
    wchar_t enabled[8];
    if (GetEnvironmentVariableW(TEXT("LIMBUS_TRACE"), enabled, 8) == 0) return;
    if (enabled[0] != L'1') return;

    CreateDirectoryW(TEXT("PortableLethe"), NULL);
    CreateDirectoryW(TEXT("PortableLethe\\logs"), NULL);
    HANDLE h = CreateFileW(TEXT("PortableLethe\\logs\\limbus_page_trace.log"), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    DWORD len = (DWORD)strlen_wide(text);
    WriteFile(h, text, len * sizeof(wchar_t), &written, NULL);
    WriteFile(h, TEXT("\r\n"), 4, &written, NULL);
    CloseHandle(h);
}

/* ---- which cards the page offers ------------------------------------------- */
static int has_official_mods(void) {
    char_t *app_path = program_path();
    char_t *app_dir = get_folder_name(app_path);
    free(app_path);

    char_t pattern[MAX_PATH * 2];
    StringCchPrintfW(pattern, STR_LEN(pattern), TEXT("%s\\PortableLethe\\official\\*.dll"),
                     app_dir);
    free(app_dir);

    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;

    int found = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            found = 1;
            break;
        }
    } while (FindNextFileW(find, &fd));

    FindClose(find);
    return found;
}

static int card_count(void) { return g_has_official ? 3 : 2; }

static void hot_move(int delta) {
    int count = card_count();
    int next = g_hot + delta;
    if (next < 0) next = count - 1;
    if (next >= count) next = 0;
    if (next == g_hot) return;
    g_hot = next;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

/* DWMWA_* via LoadLibrary: keeps the import table clean (dwmapi is absent on very old
 * Windows, and we build freestanding). */
static void set_modern_window(HWND hwnd) {
    typedef HRESULT(WINAPI * pfn_dwm_set_window_attribute)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE dll = LoadLibraryW(TEXT("dwmapi.dll"));
    if (!dll) return;
    pfn_dwm_set_window_attribute fn =
        (pfn_dwm_set_window_attribute)(void *)GetProcAddress(dll, "DwmSetWindowAttribute");
    if (fn) {
        BOOL dark = TRUE;
        fn(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
        int corner = 2; /* DWMWCP_ROUND */
        fn(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof(corner));
        COLORREF border = RGB(0x35, 0x38, 0x3F);
        fn(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    }
}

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

static void init_resources(void) {
    g_brush_bg = CreateSolidBrush(RGB(0x15, 0x16, 0x19));
}

static void free_resources(void) {
    if (g_brush_bg) DeleteObject(g_brush_bg);
    g_brush_bg = NULL;
}

static void answer(int choice) {
    if (g_choice_made) return;
    g_choice_made = 1;
    g_choice = choice;

    const wchar_t *name = TEXT("CANCEL");
    if (choice == CHOICE_PRIVATE) name = TEXT("PRIVATE");
    else if (choice == CHOICE_OFFICIAL) name = TEXT("OFFICIAL");
    else if (choice == CHOICE_VANILLA) name = TEXT("VANILLA");

    trace(name);
    LOG("Limbus page: user chose %s", name);

    limbus_dashboard_close();
    if (choice != CHOICE_PRIVATE) limbus_server_stop_stale();

    if (g_hwnd) DestroyWindow(g_hwnd);
}

/* ---- layout / hit testing (DIPs) -------------------------------------------- */

static void layout_page(void) {
    float w = draw_width();
    float card_w;
    float x;

    if (g_has_official) {
        card_w = (w - PAGE_MARGIN * 2.0f - CARD_GAP * 2.0f) / 3.0f;
        x = PAGE_MARGIN;
    } else {
        card_w = CARD_W_2;
        x = (w - (card_w * 2.0f + CARD_GAP)) * 0.5f;
    }

    for (int i = 0; i < card_count(); i++) {
        g_cards[i].x = x + (card_w + CARD_GAP) * (float)i;
        g_cards[i].y = LX_CARD_TOP;
        g_cards[i].w = card_w;
        g_cards[i].h = LX_CARD_H;
    }
}

static int hit_card(float x, float y) {
    for (int i = 0; i < card_count(); i++) {
        CardBox c = g_cards[i];
        if (x >= c.x && x <= c.x + c.w && y >= c.y && y <= c.y + c.h) return i;
    }
    return -1;
}

static int hit_ui(float x, float y) {
    float close_x = draw_width() - PAGE_MARGIN - 32.0f;
    float settings_x = close_x - 8.0f - 32.0f;
    if (y < 32.0f || y > 64.0f) return 0;
    if (x >= settings_x && x <= settings_x + 32.0f) return 1;
    if (x >= close_x && x <= close_x + 32.0f) return 2;
    return 0;
}

/* ---- drawing helpers ------------------------------------------------------- */

static void draw_sliders(float cx, float cy, D2D1_COLOR_F color) {
    for (int i = 0; i < 3; i++) {
        float y = cy - 6.0f + (float)i * 6.0f;
        float knob = cx - 5.0f + (float)i * 5.0f;
        draw_line(cx - 9.0f, y, cx + 9.0f, y, 1.4f, color);
        draw_circle(knob, y, 2.2f, LX_BG_TOP, color, 1.4f);
    }
}

static void draw_close(float cx, float cy, D2D1_COLOR_F color) {
    draw_line(cx - 6.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f, 1.5f, color);
    draw_line(cx + 6.0f, cy - 6.0f, cx - 6.0f, cy + 6.0f, 1.5f, color);
}

static void draw_mode_icon(int index, float cx, float cy, D2D1_COLOR_F color) {
    if (index == 0) {
        draw_circle(cx, cy, 10.0f, (D2D1_COLOR_F){0, 0, 0, 0}, color, 1.5f);
        draw_line(cx - 3.0f, cy - 5.0f, cx + 5.0f, cy, 1.5f, color);
        draw_line(cx + 5.0f, cy, cx - 3.0f, cy + 5.0f, 1.5f, color);
        draw_line(cx - 3.0f, cy + 5.0f, cx - 3.0f, cy - 5.0f, 1.5f, color);
    } else if (index == 1) {
        for (int i = 0; i < 3; i++) {
            float y = cy - 9.0f + (float)i * 8.0f;
            draw_stroke_rr(cx - 11.0f, y, 22.0f, 6.0f, 2.0f, 1.3f, color);
            draw_circle(cx - 7.0f, y + 3.0f, 1.2f, color, color, 0.0f);
        }
    } else {
        float s = 8.0f;
        float gap = 4.0f;
        float ox = cx - (s + gap * 0.5f);
        float oy = cy - (s + gap * 0.5f);
        for (int r = 0; r < 2; r++) {
            for (int c = 0; c < 2; c++) {
                float x = ox + (s + gap) * (float)c;
                float y = oy + (s + gap) * (float)r;
                if (r == 1 && c == 1)
                    draw_fill_rr(x, y, s, s, 2.5f, color);
                else
                    draw_stroke_rr(x, y, s, s, 2.5f, 1.3f, color);
            }
        }
    }
}

static void draw_card(int i) {
    CardBox c = g_cards[i];
    int recommended = (i == CHOICE_PRIVATE);
    int hover = (g_mouse_card == i);
    int focus = (g_hot == i);
    int pressed = (g_selected == i);

    D2D1_COLOR_F surface;
    if (hover) surface = recommended ? LX_SURFACE_TINT_HOT : LX_SURFACE_HOT;
    else if (recommended) surface = LX_SURFACE_TINT;
    else if (focus) surface = LX_SURFACE_HOT;
    else surface = LX_SURFACE;

    /* The recommended (private) card keeps its rose border; the other cards are
     * neutral gray and only brighten when hovered or focused. */
    D2D1_COLOR_F border;
    float thickness = 1.0f;
    if (recommended) {
        border = (hover || pressed) ? LX_ACCENT_HOT : LX_ACCENT_LINE;
        thickness = (hover || pressed) ? 1.6f : 1.2f;
    } else if (hover || pressed) {
        border = LX_BORDER_CARD_HOT;
        thickness = 1.6f;
    } else if (focus) {
        border = LX_BORDER_CARD_HOT;
        thickness = 1.2f;
    } else {
        border = LX_BORDER_CARD;
    }

    for (int k = 0; k < 3; k++) {
        float spread = 1.0f + (float)k;
        draw_fill_rr(c.x - spread, c.y + 2.0f + (float)k,
                     c.w + spread * 2.0f, c.h + spread * 2.0f,
                     LX_RADIUS_CARD + spread,
                     LX_RGB(0x000000, 0.10f - (float)k * 0.025f));
    }

    draw_fill_rr(c.x, c.y, c.w, c.h, LX_RADIUS_CARD, surface);
    draw_stroke_rr(c.x, c.y, c.w, c.h, LX_RADIUS_CARD, thickness, border);
    draw_line(c.x + LX_RADIUS_CARD, c.y + 1.0f, c.x + c.w - LX_RADIUS_CARD,
              c.y + 1.0f, 0.8f, LX_RGB(0xFFFFFF, 0.045f));

    float tile = 44.0f;
    float tx = c.x + 20.0f;
    float ty = c.y + 20.0f;
    draw_fill_rr(tx, ty, tile, tile, LX_RADIUS_TILE,
                 recommended ? LX_ACCENT_SOFT : LX_SURFACE_SOFT);
    draw_mode_icon(i, tx + tile * 0.5f, ty + tile * 0.5f,
                   recommended ? LX_ACCENT_HOT : LX_TEXT_SUB);

    const wchar_t *title;
    const wchar_t *desc;
    if (i == CHOICE_PRIVATE) {
        title = limb_str(LIMB_S_PAGE_BTN_PRIVATE);
        desc = limb_str(LIMB_S_PAGE_DESC_PRIVATE);
    } else if (i == CHOICE_OFFICIAL) {
        title = limb_str(LIMB_S_PAGE_BTN_OFFICIAL);
        desc = limb_str(LIMB_S_PAGE_DESC_OFFICIAL);
    } else {
        title = limb_str(LIMB_S_PAGE_BTN_VANILLA);
        desc = limb_str(LIMB_S_PAGE_DESC_VANILLA);
    }

    draw_text(LX_TXT_CARD_TITLE, title, c.x + 20.0f, c.y + 80.0f,
              c.w - 40.0f, 24.0f, LX_TEXT);
    draw_text(LX_TXT_BODY, desc, c.x + 20.0f, c.y + 106.0f, c.w - 40.0f,
              48.0f, LX_TEXT_SUB);
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);

    if (g_fallback_paint || !g_canvas) {
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, g_brush_bg);
        EndPaint(hwnd, &ps);
        return;
    }

    canvas_use(g_canvas);
    if (!draw_begin()) {
        EndPaint(hwnd, &ps);
        return;
    }

    float w = draw_width();
    float h = draw_height();
    layout_page();

    /* ---------- header ---------- */
    draw_icon(PAGE_MARGIN, 24.0f, 56.0f);

    draw_text(LX_TXT_WORDMARK, limb_str(LIMB_S_PAGE_SUBTITLE), 96.0f, 19.0f,
              320.0f, 30.0f, LX_TEXT);
    draw_text(LX_TXT_BODY, limb_str(LIMB_S_PAGE_TITLE), 96.0f, 48.0f,
              360.0f, 20.0f, LX_TEXT_SUB);

    float close_x = w - PAGE_MARGIN - 32.0f;
    float settings_x = close_x - 8.0f - 32.0f;

    wchar_t version[64];
    StringCchPrintfW(version, STR_LEN(version), TEXT("v%s"), limbus_fw_version());
    /* the pill hugs its text: measured width + 12 DIP padding per side */
    float version_w = draw_measure_text(LX_TXT_VERSION_PILL, version) + 24.0f;
    if (version_w < 58.0f) version_w = 58.0f;
    float version_x = settings_x - 10.0f - version_w;

    draw_fill_rr(version_x, 35.0f, version_w, 24.0f, LX_RADIUS_CTRL,
                 LX_SURFACE_SOFT);
    draw_stroke_rr(version_x, 35.0f, version_w, 24.0f, LX_RADIUS_CTRL, 1.0f,
                   LX_BORDER_SOFT);

    draw_text(LX_TXT_VERSION_PILL, version, version_x, 35.0f, version_w, 24.0f,
              LX_TEXT_MUTED);

    if (g_hover_ui == 1)
        draw_fill_rr(settings_x, 32.0f, 32.0f, 32.0f, 10.0f, LX_SURFACE_HOT);
    if (g_hover_ui == 2)
        draw_fill_rr(close_x, 32.0f, 32.0f, 32.0f, 10.0f, LX_SURFACE_HOT);

    draw_sliders(settings_x + 16.0f, 48.0f,
                 g_hover_ui == 1 ? LX_TEXT : LX_TEXT_SUB);
    draw_close(close_x + 16.0f, 48.0f,
               g_hover_ui == 2 ? LX_ACCENT_HOT : LX_TEXT_SUB);

    /* ---------- cards ---------- */
    for (int i = 0; i < card_count(); i++) draw_card(i);

    /* ---------- footer: version only, no rule / shortcut hint ---------- */
    wchar_t footer[96];
    StringCchPrintfW(footer, STR_LEN(footer), TEXT("PortableLethe  v%s"),
                     limbus_fw_version());
    draw_text(LX_TXT_VERSION, footer, w - PAGE_MARGIN - 220.0f, h - 30.0f,
              220.0f, 18.0f, LX_TEXT_MUTED);

    draw_end();
    EndPaint(hwnd, &ps);
}

/* ---- view switching -------------------------------------------------------- */

/* One window for both views: settings is a mode of the start page, sized to
 * SETTINGS_W x SETTINGS_H while it is open and back to the page afterwards. */
static void resize_window(HWND hwnd, float w_dip, float h_dip) {
    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    int cw = MulDiv((int)w_dip, dpi_x, 96);
    int ch = MulDiv((int)h_dip, dpi_y, 96);
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(hwnd, NULL, (sw - cw) / 2, (sh - ch) / 2, cw, ch,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

static void open_settings(HWND hwnd) {
    g_view = VIEW_SETTINGS;
    g_hover_ui = 0;
    g_mouse_card = -1;
    limbus_settings_open(hwnd, g_canvas);
    resize_window(hwnd, SETTINGS_W, SETTINGS_H);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void close_settings(HWND hwnd) {
    g_view = VIEW_PAGE;
    limbus_settings_close(hwnd);
    resize_window(hwnd, PAGE_W, PAGE_H);
    InvalidateRect(hwnd, NULL, FALSE);
}

/* ---- window procedure ------------------------------------------------------ */

static LRESULT CALLBACK page_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    canvas_use(g_canvas);
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        limbus_fw_boot(hwnd);
        SetTimer(hwnd, TIMER_POLL, TIMER_POLL_MS, NULL);
        SetFocus(hwnd);
        return 0;
    case WM_TIMER:
        if (wp == TIMER_POLL) limbus_fw_poll(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (g_view == VIEW_SETTINGS) limbus_settings_paint(hwnd);
        else paint_window(hwnd);
        return 0;
    case WM_COMMAND: {
        if (g_view == VIEW_SETTINGS) {
            if (limbus_settings_command(hwnd, wp)) close_settings(hwnd);
            return 0;
        }

        wchar_t buf[64];
        StringCchPrintfW(buf, STR_LEN(buf), TEXT("WM_COMMAND wp=%u"), (unsigned)wp);
        trace(buf);
        if (HIWORD(wp) == BN_CLICKED) {
            if (LOWORD(wp) == IDB_VANILLA) answer(CHOICE_VANILLA);
            else if (LOWORD(wp) == IDB_PRIVATE) answer(CHOICE_PRIVATE);
            else if (LOWORD(wp) == IDB_OFFICIAL) answer(CHOICE_OFFICIAL);
            else if (LOWORD(wp) == IDB_SETTINGS) open_settings(hwnd);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        float scale = draw_dpi() / 96.0f;
        float x = (float)GET_X_LPARAM(lp) / scale;
        float y = (float)GET_Y_LPARAM(lp) / scale;

        if (g_view == VIEW_SETTINGS) {
            limbus_settings_mouse(hwnd, x, y);
        } else {
            int ui = hit_ui(x, y);
            int card = hit_card(x, y);
            int changed = 0;
            if (card >= 0 && g_hot != card) {
                g_hot = card;
                changed = 1;
            }
            if (card != g_mouse_card) {
                g_mouse_card = card;
                changed = 1;
            }
            if (ui != g_hover_ui) {
                g_hover_ui = ui;
                changed = 1;
            }
            if (changed) InvalidateRect(hwnd, NULL, FALSE);
        }

        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_view == VIEW_SETTINGS) {
            limbus_settings_mouseleave(hwnd);
        } else {
            g_hover_ui = 0;
            g_mouse_card = -1;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_SETCURSOR: {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        float scale = draw_dpi() / 96.0f;
        float x = (float)pt.x / scale;
        float y = (float)pt.y / scale;
        int hand = (g_view == VIEW_SETTINGS)
                       ? limbus_settings_cursor(x, y)
                       : (hit_card(x, y) >= 0 || hit_ui(x, y) != 0);
        SetCursor(LoadCursorW(NULL, hand ? IDC_HAND : IDC_ARROW));
        return TRUE;
    }
    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        float scale = draw_dpi() / 96.0f;
        float x = (float)pt.x / scale;
        float y = (float)pt.y / scale;
        if (g_view == VIEW_SETTINGS) {
            return limbus_settings_drag(x, y) ? HTCAPTION : HTCLIENT;
        }
        if (y >= 0.0f && y <= 76.0f && hit_ui(x, y) == 0) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_LBUTTONDOWN: {
        float scale = draw_dpi() / 96.0f;
        float x = (float)GET_X_LPARAM(lp) / scale;
        float y = (float)GET_Y_LPARAM(lp) / scale;

        if (g_view == VIEW_SETTINGS) {
            if (limbus_settings_click(hwnd, x, y)) close_settings(hwnd);
            return 0;
        }

        int ui = hit_ui(x, y);
        if (ui == 2) {
            answer(CHOICE_CANCEL);
            return 0;
        }
        if (ui == 1) {
            open_settings(hwnd);
            return 0;
        }
        int card = hit_card(x, y);
        if (card >= 0) {
            g_selected = card;
            InvalidateRect(hwnd, NULL, FALSE);
            UpdateWindow(hwnd);
            answer(card);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_view == VIEW_PAGE && g_selected >= 0) {
            g_selected = -1;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (g_view == VIEW_SETTINGS) {
            if (limbus_settings_key(hwnd, wp)) close_settings(hwnd);
            return 0;
        }
        trace(TEXT("WM_KEYDOWN"));
        if (wp == VK_LEFT) hot_move(-1);
        else if (wp == VK_RIGHT) hot_move(1);
        else if (wp == VK_RETURN) answer(g_hot);
        else if (wp == VK_ESCAPE) answer(CHOICE_CANCEL);
        return 0;
    case WM_CTLCOLOREDIT:
        if (g_view == VIEW_SETTINGS)
            return (LRESULT)limbus_settings_edit_brush((HDC)wp);
        break;
    case WM_SIZE:
        if (g_canvas) canvas_resize(g_canvas);
        if (g_view == VIEW_SETTINGS) limbus_settings_layout(hwnd);
        else InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_DPICHANGED: {
        RECT *suggested = (RECT *)lp;
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (g_canvas) canvas_resize(g_canvas);
        if (g_view == VIEW_SETTINGS) limbus_settings_layout(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_CLOSE:
        if (g_view == VIEW_SETTINGS) {
            close_settings(hwnd);
            return 0;
        }
        answer(CHOICE_CANCEL);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_POLL);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int read_env_mode(void) {
    wchar_t buf[32];
    DWORD n = GetEnvironmentVariableW(TEXT("LIMBUS_MODE"), buf, 32);
    if (n == 0 || n >= 32) return CHOICE_NONE;
    if (lstrcmpiW(buf, TEXT("vanilla")) == 0) return CHOICE_VANILLA;
    if (lstrcmpiW(buf, TEXT("private")) == 0) return CHOICE_PRIVATE;
    if (lstrcmpiW(buf, TEXT("official")) == 0) return CHOICE_OFFICIAL;
    return CHOICE_NONE;
}

/* The launcher is laid out in DIPs, so it has to see the real monitor DPI: without
 * this, Windows bitmap-stretches the window on a 125%/150% display and every glyph
 * blurs. Thread-scoped on purpose - the game keeps its own DPI behaviour once the
 * page is gone, and we restore the previous context before returning. */
typedef HANDLE(WINAPI * pfn_set_thread_dpi)(HANDLE);
static pfn_set_thread_dpi g_set_thread_dpi;

static HANDLE enable_thread_dpi(void) {
    HMODULE user32 = GetModuleHandleW(TEXT("user32.dll"));
    if (!user32) return NULL;
    g_set_thread_dpi = (pfn_set_thread_dpi)(void *)GetProcAddress(
        user32, "SetThreadDpiAwarenessContext");
    if (!g_set_thread_dpi) return NULL;

    HANDLE prev = g_set_thread_dpi((HANDLE)-4); /* PER_MONITOR_AWARE_V2 */
    if (!prev) prev = g_set_thread_dpi((HANDLE)-3); /* PER_MONITOR_AWARE */
    return prev;
}

static void restore_thread_dpi(HANDLE prev) {
    if (prev && g_set_thread_dpi) g_set_thread_dpi(prev);
}

static int run_page(void) {
    HANDLE prev_dpi = enable_thread_dpi();

    limb_i18n_init();
    limbus_fw_load_version();
    g_has_official = has_official_mods();
    init_resources();
    find_icon_path(g_icon_path, MAX_PATH);

    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    int cw = MulDiv((int)PAGE_W, dpi_x, 96);
    int ch = MulDiv((int)PAGE_H, dpi_y, 96);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = page_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(NULL, g_icon_path, IMAGE_ICON, 0, 0,
                                 LR_LOADFROMFILE | LR_DEFAULTSIZE);
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.lpszClassName = LIMBUS_PAGE_CLASS;
    RegisterClassExW(&wc);

    DWORD style = WS_POPUP | WS_CLIPCHILDREN;
    DWORD ex_style = WS_EX_APPWINDOW;
    if (limbus_json_read_topmost()) {
        ex_style |= WS_EX_TOPMOST;
        LOG("Limbus page: WindowTopMost is on, the page stays above other windows");
    }

    g_hwnd = CreateWindowExW(ex_style, LIMBUS_PAGE_CLASS, TEXT("PortableLethe"), style,
                             0, 0, cw, ch, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_hwnd) {
        LOG("Limbus page: CreateWindowEx failed (%lu)", GetLastError());
        free_resources();
        restore_thread_dpi(prev_dpi);
        return CHOICE_VANILLA;
    }

    set_modern_window(g_hwnd);

    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    g_canvas = canvas_create(g_hwnd, g_icon_path);
    g_fallback_paint = (g_canvas == NULL);
    if (g_fallback_paint) LOG("Limbus page: Direct2D init failed, using flat background");

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(g_hwnd, NULL, (sw - cw) / 2, (sh - ch) / 2, cw, ch,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    trace(TEXT("page shown"));

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_view == VIEW_SETTINGS) limbus_settings_close(g_hwnd);
    if (IsWindow(g_hwnd)) DestroyWindow(g_hwnd);
    canvas_destroy(g_canvas);
    g_canvas = NULL;
    if (SUCCEEDED(co)) CoUninitialize();
    UnregisterClassW(LIMBUS_PAGE_CLASS, GetModuleHandleW(NULL));
    free_resources();

    limbus_dashboard_close();
    limbus_fw_shutdown();

    restore_thread_dpi(prev_dpi);

    return (g_choice == CHOICE_NONE) ? CHOICE_VANILLA : g_choice;
}

int limbus_page_choice(void) {
    if (g_gate_done) return g_gate_answer;

    int forced = read_env_mode();
    if (forced != CHOICE_NONE) {
        g_gate_done = 1;
        if (forced == CHOICE_PRIVATE) {
            g_gate_answer = LIMBUS_PAGE_CHOICE_PRIVATE;
            LOG("Limbus page: LIMBUS_MODE forces PRIVATE");
        } else if (forced == CHOICE_OFFICIAL) {
            g_gate_answer = LIMBUS_PAGE_CHOICE_OFFICIAL;
            LOG("Limbus page: LIMBUS_MODE forces OFFICIAL");
        } else {
            g_gate_answer = LIMBUS_PAGE_CHOICE_VANILLA;
            LOG("Limbus page: LIMBUS_MODE forces VANILLA");
        }
        return g_gate_answer;
    }

    int choice = run_page();
    g_gate_done = 1;
    if (choice == CHOICE_CANCEL) g_gate_answer = LIMBUS_PAGE_CHOICE_ABORT;
    else if (choice == CHOICE_PRIVATE) g_gate_answer = LIMBUS_PAGE_CHOICE_PRIVATE;
    else if (choice == CHOICE_OFFICIAL) g_gate_answer = LIMBUS_PAGE_CHOICE_OFFICIAL;
    else g_gate_answer = LIMBUS_PAGE_CHOICE_VANILLA;
    return g_gate_answer;
}

void limbus_page_reset(void) {
    g_gate_done = 0;
    g_gate_answer = LIMBUS_PAGE_CHOICE_VANILLA;
    g_choice = CHOICE_NONE;
    g_choice_made = 0;
    g_has_official = 0;
    g_view = VIEW_PAGE;
    g_mouse_card = -1;
    g_hover_ui = 0;
    g_selected = -1;
}
