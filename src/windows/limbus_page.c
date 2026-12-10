/*
 * limbus_page.c — PortableLethe start page.
 *
 * Asked on EVERY game launch (by design): boot vanilla, boot the official client with
 * BepInEx (plugins from PortableLethe\official), or boot the private server stack
 * (CoreCLR -> BepInEx -> game). Esc / closing the window ABORTS the launch: it must
 * never fall through to vanilla, which would start the official client behind the
 * user's back.
 *
 * The "official + mods" card only exists when PortableLethe\official actually holds at
 * least one dll. Users who never asked for it keep the familiar two-card page, and the
 * page can never offer a mode that would silently do nothing.
 *
 * Constraints:
 *  - doorstop is built freestanding (-nostdlib); only the shims declared in
 *    ../crt.h (memset/memcpy/malloc/calloc/free/widen/narrow/str*_wide) plus
 *    Win32 API are available. No sprintf, no stdio.
 *  - Uses OEM-free owner-drawn buttons: standard BUTTON controls cannot be
 *    themed dark reliably, and this page is the first thing users see.
 *
 * Threading: called from the thread that resolves il2cpp_init (game main
 * thread), never from DllMain.
 */
#include "limbus_page.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/paths.h"
#include "../util/util.h"
#include "limbus_dashboard.h"
#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_settings.h"
#include "limbus_str.h"
#include "limbus_ui.h"
#include "limbus_update.h"

#include <windows.h>
#include <shlwapi.h>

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

/* ---- palette: near-black base, one deep crimson accent, hairline separators ---- */
#define CLR_BG_TOP       RGB(0x12, 0x14, 0x1A)
#define CLR_BG_BOTTOM    RGB(0x0B, 0x0C, 0x10)
#define CLR_SURFACE      RGB(0x19, 0x1C, 0x23)
#define CLR_SURFACE_HOT  RGB(0x21, 0x25, 0x2F)
#define CLR_HAIRLINE     RGB(0x2B, 0x30, 0x3B)
#define CLR_TEXT         RGB(0xEC, 0xED, 0xF1)
#define CLR_SUBTEXT      RGB(0x99, 0xA0, 0xAD)
#define CLR_MUTED        RGB(0x69, 0x70, 0x7E)
#define CLR_ACCENT       RGB(0xA3, 0x2B, 0x25)
#define CLR_ACCENT_HOT   RGB(0xC0, 0x39, 0x2B)
#define CLR_ON_ACCENT    RGB(0xF7, 0xF6, 0xF5)

/* content column: every block below lines up on these two edges */
#define COL_W 520   /* two cards */
#define COL_W_3 700 /* three cards: only drawn when PortableLethe\official has mods */
#define GUTTER 24

/* ---- state ---- */
static int g_choice = CHOICE_NONE; /* set by the page UI */
static int g_choice_made = 0;      /* the page was answered by the user */
static int g_gate_done = 0;        /* the gate question was resolved */
static int g_gate_answer = CHOICE_NONE;
static int g_hot = CHOICE_PRIVATE; /* keyboard highlight */
static int g_scale = 1;
static int g_has_official = 0; /* PortableLethe\official holds >= 1 dll: offer the third card */

static HWND g_hwnd;
static HWND g_btn_vanilla;
static HWND g_btn_private;
static HWND g_btn_official;
static HWND g_btn_settings;
static HFONT g_font_title;
static HFONT g_font_sub;
static HFONT g_font_card;
static HFONT g_font_btn;
static HFONT g_font_small;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_surface;
static HBRUSH g_brush_surface_hot;
static HBRUSH g_brush_accent;
static HBRUSH g_brush_accent_hot;
static HBRUSH g_brush_hairline;
static HPEN g_pen_hairline;
static HPEN g_pen_accent;
static HPEN g_pen_accent_hot;
static HPEN g_pen_surface_hot;

static int S(int v) { return v * g_scale; }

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

/* ---- which cards the page offers -------------------------------------------
 * "Official + mods" only makes sense once the user put a mod there, and a plain user
 * must never be shown an extra decision they did not ask for. So the third card exists
 * only when PortableLethe\official contains at least one dll. BepInEx scans that folder
 * non-recursively, so the check is top-level too - subdirectories are for a mod's private
 * dependencies only (BepInEx resolves those recursively). */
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

/* Control id -> CHOICE_*: the drawing, the mouse hit test and WM_COMMAND all agree. */
static int choice_from_ctrl_id(int id) {
    if (id == IDB_PRIVATE) return CHOICE_PRIVATE;
    if (id == IDB_OFFICIAL) return CHOICE_OFFICIAL;
    return CHOICE_VANILLA;
}

/* Number of cards on screen: 2 normally, 3 once PortableLethe\official has mods. */
static int card_count(void) { return g_has_official ? 3 : 2; }

/* Keyboard cursor wraps over the cards that actually exist. */
static void hot_move(int delta) {
    int count = card_count();
    int next = g_hot + delta;
    if (next < 0) next = count - 1;
    if (next >= count) next = 0;
    if (next == g_hot) return;
    g_hot = next;
    if (g_btn_vanilla) InvalidateRect(g_btn_vanilla, NULL, TRUE);
    if (g_btn_private) InvalidateRect(g_btn_private, NULL, TRUE);
    if (g_btn_official) InvalidateRect(g_btn_official, NULL, TRUE);
}

static HFONT make_font(int pt, int weight, int dpi_y) {
    return CreateFontW(-MulDiv(pt, dpi_y, 72), 0, 0, 0, weight, 0, 0, 0,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                       limb_i18n_font());
}

/* DWMWA_USE_IMMERSIVE_DARK_MODE via LoadLibrary: keeps the import table clean
 * (dwmapi is absent on very old Windows, and we build freestanding). */
static void set_dark_titlebar(HWND hwnd) {
    typedef HRESULT(WINAPI * pfn_dwm_set_window_attribute)(HWND, DWORD, LPCVOID,
                                                           DWORD);
    HMODULE dll = LoadLibraryW(TEXT("dwmapi.dll"));
    if (!dll) return;
    pfn_dwm_set_window_attribute fn =
        (pfn_dwm_set_window_attribute)(void *)GetProcAddress(
            dll, "DwmSetWindowAttribute");
    if (fn) {
        BOOL dark = TRUE;
        fn(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    }
}

static void init_resources(void) {
    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    g_scale = limb_ui_scale(dpi_x);

    /* one type scale: display / body / label / caption */
    g_font_title = make_font(21, FW_SEMIBOLD, dpi_y);
    g_font_sub = make_font(10, FW_NORMAL, dpi_y);
    g_font_btn = make_font(13, FW_SEMIBOLD, dpi_y);
    g_font_card = make_font(14, FW_SEMIBOLD, dpi_y);
    g_font_small = make_font(9, FW_NORMAL, dpi_y);

    g_brush_bg = CreateSolidBrush(CLR_BG_BOTTOM);
    g_brush_surface = CreateSolidBrush(CLR_SURFACE);
    g_brush_surface_hot = CreateSolidBrush(CLR_SURFACE_HOT);
    g_brush_accent = CreateSolidBrush(CLR_ACCENT);
    g_brush_accent_hot = CreateSolidBrush(CLR_ACCENT_HOT);
    g_brush_hairline = CreateSolidBrush(CLR_HAIRLINE);
    g_pen_hairline = CreatePen(PS_SOLID, 1, CLR_HAIRLINE);
    g_pen_accent = CreatePen(PS_SOLID, 1, CLR_ACCENT);
    g_pen_accent_hot = CreatePen(PS_SOLID, 1, CLR_ACCENT_HOT);
    g_pen_surface_hot = CreatePen(PS_SOLID, 1, CLR_SURFACE_HOT);
}

static void free_resources(void) {
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_sub) DeleteObject(g_font_sub);
    if (g_font_btn) DeleteObject(g_font_btn);
    if (g_font_card) DeleteObject(g_font_card);
    if (g_font_small) DeleteObject(g_font_small);
    if (g_brush_bg) DeleteObject(g_brush_bg);
    if (g_brush_surface) DeleteObject(g_brush_surface);
    if (g_brush_surface_hot) DeleteObject(g_brush_surface_hot);
    if (g_brush_accent) DeleteObject(g_brush_accent);
    if (g_brush_accent_hot) DeleteObject(g_brush_accent_hot);
    if (g_brush_hairline) DeleteObject(g_brush_hairline);
    if (g_pen_hairline) DeleteObject(g_pen_hairline);
    if (g_pen_accent) DeleteObject(g_pen_accent);
    if (g_pen_accent_hot) DeleteObject(g_pen_accent_hot);
    if (g_pen_surface_hot) DeleteObject(g_pen_surface_hot);
}

/* Vanilla launch must not leave the previous session's server running: the doorstop
 * (native, pre-managed) is the only place that can do it before the game starts.
 * The helper itself lives in limbus_dashboard.c, together with the window that starts a
 * server without the game - one module owns both ends of the server's lifetime. */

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

    /* The single funnel for every way out of this page (cards, Esc, X, Alt+F4), which is
     * exactly why the panel window is closed here and not at each call site: a private
     * launch must not race a server the settings dialog started, and the other two choices
     * must not leave one behind. Stop the panel's server first, then the pid-file leftover. */
    limbus_dashboard_close();

    /* Neither vanilla nor cancel will start a server: drop the previous session's
     * leftover so it does not keep holding the port. */
    if (choice != CHOICE_PRIVATE) limbus_server_stop_stale();

    if (g_hwnd) DestroyWindow(g_hwnd);
}

/* ---- drawing ---- */

static void draw_text(HDC dc, HFONT font, COLORREF color, RECT *rc, UINT flags,
                      const wchar_t *text) {
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, rc, flags);
    SelectObject(dc, old);
}

/* The single content column: header, cards and footer all share these edges. */
static void content_box(const RECT *rc, int *left, int *right) {
    int width = S(g_has_official ? COL_W_3 : COL_W);
    int available = rc->right - S(GUTTER * 2);
    if (width > available) width = available;
    if (width < S(240)) width = S(240);
    *left = (rc->right - width) / 2;
    *right = *left + width;
}

/* Child placement, resolved from the client rect so it survives the resize that
 * turns the measured outer size into an exact client size (see run_page). */
static void layout_children(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int left, right;
    content_box(&rc, &left, &right);

    int w = g_has_official ? S(212) : S(250);
    int h = S(92);
    int gap = g_has_official ? S(16) : S(20);
    int count = g_has_official ? 3 : 2;
    int total = w * count + gap * (count - 1);
    int x = left + ((right - left) - total) / 2;
    int y = S(126);

    if (g_btn_vanilla) MoveWindow(g_btn_vanilla, x, y, w, h, TRUE);
    if (g_btn_private) MoveWindow(g_btn_private, x + w + gap, y, w, h, TRUE);
    if (g_btn_official)
        MoveWindow(g_btn_official, x + (w + gap) * 2, y, w, h, TRUE);
    if (g_btn_settings) MoveWindow(g_btn_settings, right - S(84), S(30), S(84), S(26), TRUE);
}

/* Rounded card: fill + 1px border, no gradients (GDI only, keeps the build freestanding). */
static void card(HDC dc, const RECT *rc, HBRUSH fill, HPEN border, HFONT font,
                 COLORREF text_color, const wchar_t *label) {
    HGDIOBJ old_brush = SelectObject(dc, fill);
    HGDIOBJ old_pen = SelectObject(dc, border);
    RoundRect(dc, rc->left, rc->top, rc->right, rc->bottom, S(10), S(10));
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);

    RECT text_rc = *rc;
    draw_text(dc, font, text_color, &text_rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE, label);
}

/* Vertical gradient background: one GradientFill (msimg32, an OS component) call instead
 * of the CreateSolidBrush/FillRect/DeleteObject per scanline it used to do — hundreds of
 * GDI calls per repaint. Same two endpoint colours, so the result looks identical. */
static void fill_vertical_gradient(HDC dc, const RECT *rc, COLORREF top, COLORREF bottom) {
    if (rc->bottom <= rc->top) return;

    TRIVERTEX vertex[2];
    vertex[0].x = rc->left;
    vertex[0].y = rc->top;
    vertex[0].Red = (COLOR16)(GetRValue(top) << 8);
    vertex[0].Green = (COLOR16)(GetGValue(top) << 8);
    vertex[0].Blue = (COLOR16)(GetBValue(top) << 8);
    vertex[0].Alpha = 0;

    vertex[1].x = rc->right;
    vertex[1].y = rc->bottom;
    vertex[1].Red = (COLOR16)(GetRValue(bottom) << 8);
    vertex[1].Green = (COLOR16)(GetGValue(bottom) << 8);
    vertex[1].Blue = (COLOR16)(GetBValue(bottom) << 8);
    vertex[1].Alpha = 0;

    GRADIENT_RECT rect = {0, 1};
    GradientFill(dc, vertex, 2, &rect, 1, GRADIENT_FILL_RECT_V);
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    fill_vertical_gradient(dc, &rc, CLR_BG_TOP, CLR_BG_BOTTOM);

    int left, right;
    content_box(&rc, &left, &right);

    /* header: the question is the headline, the product name is the subtitle */
    RECT title = {left, S(24), right, S(60)};
    draw_text(dc, g_font_title, CLR_TEXT, &title,
              DT_LEFT | DT_SINGLELINE | DT_BOTTOM,
              limb_str(LIMB_S_PAGE_TITLE));

    wchar_t subtitle[96];
    StringCchPrintfW(subtitle, STR_LEN(subtitle), TEXT("%s  v%s"), limb_str(LIMB_S_PAGE_SUBTITLE),
                     limbus_fw_version());
    RECT sub = {left, S(64), right, S(84)};
    draw_text(dc, g_font_sub, CLR_SUBTEXT, &sub, DT_LEFT | DT_SINGLELINE | DT_TOP,
              subtitle);

    /* section rule: hairline with a short accent lead-in */
    RECT rule = {left, S(94), right, S(95)};
    FillRect(dc, &rule, g_brush_hairline);
    RECT lead = {left, S(94), left + S(56), S(97)};
    FillRect(dc, &lead, g_brush_accent);

    /* Three-card page only: one caption line that says where the mods come from. Without it
     * the third card would be an unexplained extra decision. */
    if (g_has_official) {
        RECT hint = {left, S(226), right, S(248)};
        draw_text(dc, g_font_small, CLR_MUTED, &hint,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER,
                  limb_str(LIMB_S_PAGE_HINT_OFFICIAL));
    }

    EndPaint(hwnd, &ps);
}

static void draw_settings_button(const DRAWITEMSTRUCT *d) {
    RECT rc = d->rcItem;
    int hot = (d->itemState & ODS_SELECTED) != 0;
    card(d->hDC, &rc, hot ? g_brush_surface_hot : g_brush_surface,
         hot ? g_pen_accent : g_pen_hairline, g_font_small,
         hot ? CLR_TEXT : CLR_SUBTEXT, limb_str(LIMB_S_PAGE_BTN_SETTINGS));
}

static void draw_choice_button(const DRAWITEMSTRUCT *d) {
    int choice = choice_from_ctrl_id((int)d->CtlID);
    int is_private = (choice == CHOICE_PRIVATE);
    int hot = (g_hot == choice);
    int pressed = (d->itemState & ODS_SELECTED) != 0;
    RECT rc = d->rcItem;

    HBRUSH fill;
    HPEN border;
    COLORREF text_color;
    if (is_private) {
        /* the CTA stays a deep crimson; only pressing lifts it (the keyboard cursor is
         * already visible on the border, so a permanent bright fill would shout) */
        fill = pressed ? g_brush_accent_hot : g_brush_accent;
        border = (hot || pressed) ? g_pen_accent_hot : g_pen_accent;
        text_color = CLR_ON_ACCENT;
    } else {
        fill = (hot || pressed) ? g_brush_surface_hot : g_brush_surface;
        border = (hot || pressed) ? g_pen_accent : g_pen_hairline;
        text_color = (hot || pressed) ? CLR_TEXT : RGB(0xC7, 0xCC, 0xD5);
    }

    const wchar_t *label;
    if (choice == CHOICE_PRIVATE) label = limb_str(LIMB_S_PAGE_BTN_PRIVATE);
    else if (choice == CHOICE_OFFICIAL) label = limb_str(LIMB_S_PAGE_BTN_OFFICIAL);
    else label = limb_str(LIMB_S_PAGE_BTN_VANILLA);

    card(d->hDC, &rc, fill, border, g_font_card, text_color, label);
}

/* Pointer feedback on the cards: the highlight follows the mouse, not only the keys. */
static WNDPROC g_choice_btn_proc_old;

static LRESULT CALLBACK choice_btn_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEMOVE) {
        int choice = choice_from_ctrl_id((int)(INT_PTR)GetWindowLongPtrW(hwnd, GWLP_ID));
        if (g_hot != choice) {
            g_hot = choice;
            if (g_btn_vanilla) InvalidateRect(g_btn_vanilla, NULL, TRUE);
            if (g_btn_private) InvalidateRect(g_btn_private, NULL, TRUE);
            if (g_btn_official) InvalidateRect(g_btn_official, NULL, TRUE);
        }
    }
    /* A clicked card keeps the focus, which would otherwise swallow the keyboard
     * (arrow/Enter navigation and Esc). Keys are always resolved by the page. */
    if (msg == WM_KEYDOWN) {
        switch (wp) {
        case VK_ESCAPE:
        case VK_RETURN:
        case VK_LEFT:
        case VK_RIGHT:
            SendMessageW(GetParent(hwnd), WM_KEYDOWN, wp, lp);
            return 0;
        }
    }
    return CallWindowProcW(g_choice_btn_proc_old, hwnd, msg, wp, lp);
}

/* ---- window procedure ---- */

static LRESULT CALLBACK page_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        /* placeholder geometry; layout_children() runs once the outer size is final */
        g_btn_vanilla = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDB_VANILLA, NULL, NULL);
        g_btn_private = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDB_PRIVATE, NULL, NULL);
        if (g_has_official) {
            g_btn_official = CreateWindowExW(
                0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDB_OFFICIAL, NULL, NULL);
        }

        /* pointer highlight (the keyboard already owns g_hot) */
        g_choice_btn_proc_old = (WNDPROC)(void *)SetWindowLongPtrW(
            g_btn_vanilla, GWLP_WNDPROC, (LONG_PTR)(void *)choice_btn_proc);
        SetWindowLongPtrW(g_btn_private, GWLP_WNDPROC, (LONG_PTR)(void *)choice_btn_proc);
        if (g_btn_official)
            SetWindowLongPtrW(g_btn_official, GWLP_WNDPROC, (LONG_PTR)(void *)choice_btn_proc);

        g_btn_settings = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDB_SETTINGS, NULL, NULL);

        layout_children(hwnd);
        SetFocus(hwnd);

        /* framework update: boot() decides (auto-check setting + cached result) whether a
         * background check starts; the timer below is what actually pops the window. */
        limbus_fw_boot(hwnd);
        SetTimer(hwnd, TIMER_POLL, TIMER_POLL_MS, NULL);
        return 0;
    }
    case WM_TIMER:
        if (wp == TIMER_POLL) limbus_fw_poll(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint_window(hwnd);
        return 0;
    case WM_DRAWITEM:
        if (((const DRAWITEMSTRUCT *)lp)->CtlID == IDB_SETTINGS)
            draw_settings_button((const DRAWITEMSTRUCT *)lp);
        else
            draw_choice_button((const DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_COMMAND: {
        wchar_t buf[64];
        StringCchPrintfW(buf, STR_LEN(buf), TEXT("WM_COMMAND wp=%u"), (unsigned)wp);
        trace(buf);
        if (HIWORD(wp) == BN_CLICKED) {
            if (LOWORD(wp) == IDB_VANILLA) answer(CHOICE_VANILLA);
            else if (LOWORD(wp) == IDB_PRIVATE) answer(CHOICE_PRIVATE);
            else if (LOWORD(wp) == IDB_OFFICIAL) answer(CHOICE_OFFICIAL);
            else if (LOWORD(wp) == IDB_SETTINGS) {
                limbus_settings_run(hwnd);
                SetFocus(hwnd); /* the dialog owned the focus while it was up */

                /* the language (and maybe the font face) may have changed: rebuild the
                 * GDI resources and repaint instead of restarting the page */
                limb_i18n_init();
                free_resources();
                init_resources();
                layout_children(hwnd);
                InvalidateRect(hwnd, NULL, TRUE);
            }
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        trace(TEXT("WM_LBUTTONDOWN (parent)"));
        POINT pt;
        pt.x = (short)LOWORD(lp);
        pt.y = (short)HIWORD(lp);
        ClientToScreen(hwnd, &pt);

        /* PtInRect (user32) instead of four comparisons per button: the rects stay in screen
         * coordinates, and the half-open convention is the same one the manual test used. */
        RECT v, p, o;
        GetWindowRect(g_btn_vanilla, &v);
        GetWindowRect(g_btn_private, &p);
        if (PtInRect(&v, pt))
            answer(CHOICE_VANILLA);
        else if (PtInRect(&p, pt))
            answer(CHOICE_PRIVATE);
        else if (g_btn_official) {
            GetWindowRect(g_btn_official, &o);
            if (PtInRect(&o, pt)) answer(CHOICE_OFFICIAL);
        }
        return 0;
    }
    case WM_KEYDOWN:
        trace(TEXT("WM_KEYDOWN"));
        if (wp == VK_LEFT) hot_move(-1);
        else if (wp == VK_RIGHT) hot_move(1);
        else if (wp == VK_RETURN) { answer(g_hot); }
        else if (wp == VK_ESCAPE) { answer(CHOICE_CANCEL); }
        return 0;
    case WM_CLOSE:
        /* Closing the page (X, Alt+F4, taskbar) aborts the launch instead of
         * starting the official client. */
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
    /* "official" is honoured even when PortableLethe\official is empty: it is the automated /
     * scripted entry point, and an empty folder simply means "BepInEx with no plugins". */
    if (lstrcmpiW(buf, TEXT("official")) == 0) return CHOICE_OFFICIAL;
    return CHOICE_NONE;
}

static int run_page(void) {
    /* the UI language (system language or launcher.json "Language") must be resolved before
     * the first font is created, and the version label is painted from the pack manifest */
    limb_i18n_init();
    limbus_fw_load_version();

    /* decide the card set before anything is measured: it changes the window size */
    g_has_official = has_official_mods();

    init_resources();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = page_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.lpszClassName = LIMBUS_PAGE_CLASS;
    RegisterClassExW(&wc);

    /* Client size, two shapes:
     *   2 cards: 640x242 - header (24..97) + cards (126..218) + symmetric 24 gutter
     *   3 cards: 748x254 - same header (the content column grows to 700) + cards + one
     *            caption line at 226..248
     * The outer size is measured on the live window instead of AdjustWindowRectExW
     * (missing from this MinGW import library) and instead of GetSystemMetrics
     * arithmetic (which would need the same DPI math twice). */
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    /* Default: an ordinary window that other windows may cover (launcher.json
     * "WindowTopMost" turns the old behaviour back on). Every dialog of the page follows the
     * same flag, so the whole launcher is either on top or normal — never half and half. */
    DWORD ex_style = WS_EX_APPWINDOW;
    if (limbus_json_read_topmost()) {
        ex_style |= WS_EX_TOPMOST;
        LOG("Limbus page: WindowTopMost is on, the page stays above other windows");
    }
    int cw = g_has_official ? S(748) : S(640);
    int ch = g_has_official ? S(254) : S(242);

    g_hwnd = CreateWindowExW(ex_style, LIMBUS_PAGE_CLASS, TEXT("PortableLethe"), style,
                             0, 0, cw, ch, NULL, NULL, GetModuleHandleW(NULL), NULL);

    if (!g_hwnd) {
        LOG("Limbus page: CreateWindowEx failed (%lu)", GetLastError());
        free_resources();
        return CHOICE_VANILLA; /* fail open: vanilla is the safe default */
    }

    /* still hidden: grow by the caption chrome, re-centre, then lay out again */
    RECT client;
    GetClientRect(g_hwnd, &client);
    int w = cw + (cw - (client.right - client.left));
    int h = ch + (ch - (client.bottom - client.top));
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(g_hwnd, NULL, (sw - w) / 2, (sh - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    layout_children(g_hwnd);

    /* dark title bar where supported (Win10 1809+) */
    set_dark_titlebar(g_hwnd);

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

    if (IsWindow(g_hwnd)) DestroyWindow(g_hwnd);
    UnregisterClassW(LIMBUS_PAGE_CLASS, GetModuleHandleW(NULL));
    free_resources();

    /* Belt and braces: answer() already closed it on every path that comes through the UI,
     * but a message-only exit (or a failed page) must not hand the game a second server. */
    limbus_dashboard_close();

    /* stops a running check and releases the update helper's "process alive" lock */
    limbus_fw_shutdown();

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
    else g_gate_answer = LIMBUS_PAGE_CHOICE_VANILLA; /* fail open */
    return g_gate_answer;
}

void limbus_page_reset(void) {
    g_gate_done = 0;
    g_gate_answer = LIMBUS_PAGE_CHOICE_VANILLA;
    g_choice = CHOICE_NONE;
    g_choice_made = 0;
    g_has_official = 0; /* re-detected by run_page() */
}
