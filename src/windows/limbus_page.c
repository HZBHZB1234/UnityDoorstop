/*
 * limbus_page.c — LimbusPrivate start page.
 *
 * Asked on EVERY game launch (by design): boot vanilla, or boot with the private
 * server stack (CoreCLR -> BepInEx -> game).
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
#include "../util/util.h"
#include "limbus_settings.h"

#include <windows.h>

#define LIMBUS_PAGE_VERSION TEXT("0.1.4")
#define LIMBUS_PAGE_CLASS TEXT("LimbusPrivatePageClass")

#define IDB_VANILLA 1001
#define IDB_PRIVATE 1002
#define IDB_SETTINGS 1003

#define CHOICE_NONE (-1)
#define CHOICE_VANILLA 0
#define CHOICE_PRIVATE 1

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
#define COL_W 520
#define GUTTER 24

/* ---- state ---- */
static int g_choice = CHOICE_NONE; /* set by the page UI */
static int g_choice_made = 0;      /* the page was answered by the user */
static int g_gate_done = 0;        /* the gate question was resolved */
static int g_gate_answer = CHOICE_NONE;
static int g_hot = CHOICE_PRIVATE; /* keyboard highlight */
static int g_scale = 1;

static HWND g_hwnd;
static HWND g_btn_vanilla;
static HWND g_btn_private;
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
 * Set LIMBUS_TRACE=1 to write LimbusPrivate\logs\limbus_page_trace.log. */
static void trace(const wchar_t *text) {
    wchar_t enabled[8];
    if (GetEnvironmentVariableW(TEXT("LIMBUS_TRACE"), enabled, 8) == 0) return;
    if (enabled[0] != L'1') return;

    CreateDirectoryW(TEXT("LimbusPrivate"), NULL);
    CreateDirectoryW(TEXT("LimbusPrivate\\logs"), NULL);
    HANDLE h = CreateFileW(TEXT("LimbusPrivate\\logs\\limbus_page_trace.log"), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    DWORD len = (DWORD)strlen_wide(text);
    WriteFile(h, text, len * sizeof(wchar_t), &written, NULL);
    WriteFile(h, TEXT("\r\n"), 4, &written, NULL);
    CloseHandle(h);
}

static HFONT make_font(int pt, int weight, int dpi_y) {
    return CreateFontW(-MulDiv(pt, dpi_y, 72), 0, 0, 0, weight, 0, 0, 0,
                       DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                       TEXT("Microsoft YaHei UI"));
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
    HDC dc = GetDC(NULL);
    int dpi_x = GetDeviceCaps(dc, LOGPIXELSX);
    int dpi_y = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);

    g_scale = MulDiv(dpi_x, 1, 96);
    if (g_scale < 1) g_scale = 1;
    if (g_scale > 3) g_scale = 3;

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
 * (native, pre-managed) is the only place that can do it before the game starts. */
static void stop_stale_server(void) {
    wchar_t path[MAX_PATH];
    wchar_t *app = program_path();
    wchar_t *dir = get_folder_name(app);
    *path = 0;
    if (dir) {
        strcpy(path, dir);
        strcat(path, TEXT("\\LimbusPrivate\\state\\server.pid"));
    }
    free(app);
    free(dir);
    if (!*path) return;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char buffer[32] = {0};
    DWORD read = 0;
    ReadFile(h, buffer, sizeof(buffer) - 1, &read, NULL);
    CloseHandle(h);
    if (read == 0) return;

    int pid = 0;
    for (DWORD i = 0; i < read && buffer[i] >= '0' && buffer[i] <= '9'; i++)
        pid = pid * 10 + (buffer[i] - '0');
    if (pid <= 0) return;

    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (!process) return;
    LOG("Limbus page: stopping stale server pid %d", pid);
    TerminateProcess(process, 0);
    CloseHandle(process);
    DeleteFileW(path);
}

static void answer(int choice) {
    if (g_choice_made) return;
    g_choice_made = 1;
    g_choice = choice;
    trace(choice == CHOICE_PRIVATE ? TEXT("answer: PRIVATE") : TEXT("answer: VANILLA"));
    LOG("Limbus page: user chose %s",
        choice == CHOICE_PRIVATE ? TEXT("PRIVATE") : TEXT("VANILLA"));
    if (choice == CHOICE_VANILLA) stop_stale_server();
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
    int width = S(COL_W);
    int available = rc->right - S(GUTTER * 2);
    if (width > available) width = available;
    if (width < S(240)) width = S(240);
    *left = (rc->right - width) / 2;
    *right = *left + width;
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

/* Vertical gradient background: GDI has no gradient brush we can build freestanding, so
 * paint it one scanline at a time. Only ever runs on WM_PAINT. */
static void fill_vertical_gradient(HDC dc, const RECT *rc, COLORREF top, COLORREF bottom) {
    int height = rc->bottom - rc->top;
    if (height <= 0) return;

    int r0 = GetRValue(top), g0 = GetGValue(top), b0 = GetBValue(top);
    int r1 = GetRValue(bottom), g1 = GetGValue(bottom), b1 = GetBValue(bottom);

    for (int y = 0; y < height; y++) {
        int r = r0 + (r1 - r0) * y / height;
        int g = g0 + (g1 - g0) * y / height;
        int b = b0 + (b1 - b0) * y / height;

        HBRUSH brush = CreateSolidBrush(RGB(r, g, b));
        RECT line = {rc->left, rc->top + y, rc->right, rc->top + y + 1};
        FillRect(dc, &line, brush);
        DeleteObject(brush);
    }
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    fill_vertical_gradient(dc, &rc, CLR_BG_TOP, CLR_BG_BOTTOM);

    int left, right;
    content_box(&rc, &left, &right);

    /* header */
    RECT title = {left, S(24), right, S(60)};
    draw_text(dc, g_font_title, CLR_TEXT, &title,
              DT_LEFT | DT_SINGLELINE | DT_BOTTOM, TEXT("LimbusPrivate"));

    RECT sub = {left, S(64), right, S(84)};
    draw_text(dc, g_font_sub, CLR_SUBTEXT, &sub, DT_LEFT | DT_SINGLELINE | DT_TOP,
              TEXT("\u9009\u62E9\u672C\u6B21\u542F\u52A8\u6A21\u5F0F \u00B7 "
                   "\u6BCF\u6B21\u542F\u52A8\u90FD\u4F1A\u8BE2\u95EE"));

    /* section rule: hairline with a short accent lead-in */
    RECT rule = {left, S(94), right, S(95)};
    FillRect(dc, &rule, g_brush_hairline);
    RECT lead = {left, S(94), left + S(56), S(97)};
    FillRect(dc, &lead, g_brush_accent);

    /* footer: version + keys on the left, outcome hint on the right */
    RECT foot = {left, rc.bottom - S(30), right - S(96), rc.bottom - S(12)};
    draw_text(dc, g_font_small, CLR_MUTED, &foot,
              DT_LEFT | DT_SINGLELINE | DT_BOTTOM,
              TEXT("v" LIMBUS_PAGE_VERSION
                   "     \u2190/\u2192 \u9009\u62E9    Enter \u786E\u8BA4    "
                   "Esc \u539F\u7248"));

    RECT foot2 = {right - S(200), rc.bottom - S(30), right, rc.bottom - S(12)};
    draw_text(dc, g_font_small, CLR_MUTED, &foot2,
              DT_RIGHT | DT_SINGLELINE | DT_BOTTOM,
              TEXT("\u6E38\u620F\u5C06\u5728\u9009\u62E9\u540E\u542F\u52A8"));

    EndPaint(hwnd, &ps);
}

static void draw_settings_button(const DRAWITEMSTRUCT *d) {
    RECT rc = d->rcItem;
    int hot = (d->itemState & ODS_SELECTED) != 0;
    card(d->hDC, &rc, hot ? g_brush_surface_hot : g_brush_surface,
         hot ? g_pen_accent : g_pen_hairline, g_font_small,
         hot ? CLR_TEXT : CLR_SUBTEXT, TEXT("\u8BBE\u7F6E"));
}

static void draw_choice_button(const DRAWITEMSTRUCT *d) {
    int is_private = ((int)d->CtlID == IDB_PRIVATE);
    int hot = (g_hot == (is_private ? CHOICE_PRIVATE : CHOICE_VANILLA));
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

    card(d->hDC, &rc, fill, border, g_font_card, text_color,
         is_private ? TEXT("\u79C1\u670D\u6A21\u5F0F") : TEXT("\u539F\u7248\u8FDB\u5165"));
}

/* Pointer feedback on the two cards: the highlight follows the mouse, not only the keys. */
static WNDPROC g_choice_btn_proc_old;

static LRESULT CALLBACK choice_btn_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEMOVE) {
        int choice = ((INT_PTR)GetWindowLongPtrW(hwnd, GWLP_ID) == IDB_PRIVATE)
                         ? CHOICE_PRIVATE
                         : CHOICE_VANILLA;
        if (g_hot != choice) {
            g_hot = choice;
            if (g_btn_vanilla) InvalidateRect(g_btn_vanilla, NULL, TRUE);
            if (g_btn_private) InvalidateRect(g_btn_private, NULL, TRUE);
        }
    }
    return CallWindowProcW(g_choice_btn_proc_old, hwnd, msg, wp, lp);
}

/* ---- window procedure ---- */

static LRESULT CALLBACK page_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        int left, right;
        content_box(&rc, &left, &right);

        int w = S(250), h = S(92), gap = S(20);
        int total = w * 2 + gap;
        int x = left + ((right - left) - total) / 2;
        int y = S(126);

        g_btn_vanilla = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            x, y, w, h, hwnd, (HMENU)(INT_PTR)IDB_VANILLA, NULL, NULL);
        g_btn_private = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            x + w + gap, y, w, h, hwnd, (HMENU)(INT_PTR)IDB_PRIVATE, NULL, NULL);

        /* pointer highlight (the keyboard already owns g_hot) */
        g_choice_btn_proc_old = (WNDPROC)(void *)SetWindowLongPtrW(
            g_btn_vanilla, GWLP_WNDPROC, (LONG_PTR)(void *)choice_btn_proc);
        SetWindowLongPtrW(g_btn_private, GWLP_WNDPROC, (LONG_PTR)(void *)choice_btn_proc);

        CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            right - S(84), S(30), S(84), S(26), hwnd,
            (HMENU)(INT_PTR)IDB_SETTINGS, NULL, NULL);
        SetFocus(hwnd);
        return 0;
    }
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
        wsprintfW(buf, TEXT("WM_COMMAND wp=%u"), (unsigned)wp);
        trace(buf);
        if (HIWORD(wp) == BN_CLICKED) {
            if (LOWORD(wp) == IDB_VANILLA) answer(CHOICE_VANILLA);
            else if (LOWORD(wp) == IDB_PRIVATE) answer(CHOICE_PRIVATE);
            else if (LOWORD(wp) == IDB_SETTINGS) {
                limbus_settings_run(hwnd);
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
        RECT v, p;
        GetWindowRect(g_btn_vanilla, &v);
        GetWindowRect(g_btn_private, &p);
        ClientToScreen(hwnd, &pt);
        if (pt.x >= v.left && pt.x < v.right && pt.y >= v.top && pt.y < v.bottom)
            answer(CHOICE_VANILLA);
        else if (pt.x >= p.left && pt.x < p.right && pt.y >= p.top &&
                 pt.y < p.bottom)
            answer(CHOICE_PRIVATE);
        return 0;
    }
    case WM_KEYDOWN:
        trace(TEXT("WM_KEYDOWN"));
        if (wp == VK_LEFT) { g_hot = CHOICE_VANILLA; InvalidateRect(hwnd, NULL, TRUE); }
        else if (wp == VK_RIGHT) { g_hot = CHOICE_PRIVATE; InvalidateRect(hwnd, NULL, TRUE); }
        else if (wp == VK_RETURN) { answer(g_hot); }
        else if (wp == VK_ESCAPE) { answer(CHOICE_VANILLA); }
        return 0;
    case WM_CLOSE:
        answer(CHOICE_VANILLA);
        return 0;
    case WM_DESTROY:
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
    return CHOICE_NONE;
}

static int run_page(void) {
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

    int w = S(640), h = S(300);
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    g_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_APPWINDOW, LIMBUS_PAGE_CLASS, TEXT("LimbusPrivate"),
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        (sw - w) / 2, (sh - h) / 2, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);

    if (!g_hwnd) {
        LOG("Limbus page: CreateWindowEx failed (%lu)", GetLastError());
        free_resources();
        return CHOICE_VANILLA; /* fail open: vanilla is the safe default */
    }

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

    return (g_choice == CHOICE_NONE) ? CHOICE_VANILLA : g_choice;
}

bool_t limbus_page_wants_injection(void) {
    if (g_gate_done) return (bool_t)(g_gate_answer == CHOICE_PRIVATE);

    int forced = read_env_mode();
    if (forced != CHOICE_NONE) {
        g_gate_done = 1;
        g_gate_answer = forced;
        LOG("Limbus page: LIMBUS_MODE forces %s",
            forced == CHOICE_PRIVATE ? TEXT("PRIVATE") : TEXT("VANILLA"));
        return (bool_t)(forced == CHOICE_PRIVATE);
    }

    int choice = run_page();
    g_gate_done = 1;
    g_gate_answer = (choice == CHOICE_NONE) ? CHOICE_VANILLA : choice;
    return (bool_t)(g_gate_answer == CHOICE_PRIVATE);
}

void limbus_page_reset(void) {
    g_gate_done = 0;
    g_gate_answer = CHOICE_NONE;
    g_choice = CHOICE_NONE;
    g_choice_made = 0;
}
