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

#define LIMBUS_PAGE_VERSION TEXT("0.1.0")
#define LIMBUS_PAGE_CLASS TEXT("LimbusPrivatePageClass")

#define IDB_VANILLA 1001
#define IDB_PRIVATE 1002
#define IDB_SETTINGS 1003

#define CHOICE_NONE (-1)
#define CHOICE_VANILLA 0
#define CHOICE_PRIVATE 1

/* ---- palette (BGR) ---- */
#define CLR_BG RGB(0x14, 0x16, 0x1B)
#define CLR_PANEL RGB(0x1C, 0x1F, 0x26)
#define CLR_LINE RGB(0x2A, 0x2E, 0x37)
#define CLR_TEXT RGB(0xE6, 0xE7, 0xEB)
#define CLR_DIM RGB(0x8A, 0x8F, 0x98)
#define CLR_ACCENT RGB(0xC0, 0x39, 0x2B)  /* Lethe red */
#define CLR_VANILLA RGB(0x3A, 0x3F, 0x4B)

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
static HFONT g_font_btn;
static HFONT g_font_small;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_panel;
static HBRUSH g_brush_accent;
static HBRUSH g_brush_vanilla;
static HBRUSH g_brush_line;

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

    g_font_title = make_font(22, FW_SEMIBOLD, dpi_y);
    g_font_sub = make_font(11, FW_NORMAL, dpi_y);
    g_font_btn = make_font(14, FW_SEMIBOLD, dpi_y);
    g_font_small = make_font(10, FW_NORMAL, dpi_y);

    g_brush_bg = CreateSolidBrush(CLR_BG);
    g_brush_panel = CreateSolidBrush(CLR_PANEL);
    g_brush_accent = CreateSolidBrush(CLR_ACCENT);
    g_brush_vanilla = CreateSolidBrush(CLR_VANILLA);
    g_brush_line = CreateSolidBrush(CLR_LINE);
}

static void free_resources(void) {
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_sub) DeleteObject(g_font_sub);
    if (g_font_btn) DeleteObject(g_font_btn);
    if (g_font_small) DeleteObject(g_font_small);
    if (g_brush_bg) DeleteObject(g_brush_bg);
    if (g_brush_panel) DeleteObject(g_brush_panel);
    if (g_brush_accent) DeleteObject(g_brush_accent);
    if (g_brush_vanilla) DeleteObject(g_brush_vanilla);
    if (g_brush_line) DeleteObject(g_brush_line);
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

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    FillRect(dc, &rc, g_brush_bg);

    /* accent bar on the left, like a spine */
    RECT bar = rc;
    bar.right = S(6);
    FillRect(dc, &bar, g_brush_accent);

    /* header */
    RECT title = {S(36), S(28), rc.right - S(24), S(70) };
    draw_text(dc, g_font_title, CLR_TEXT, &title, DT_LEFT | DT_SINGLELINE,
              TEXT("LimbusPrivate"));

    RECT sub = {S(36), S(72), rc.right - S(24), S(96) };
    draw_text(dc, g_font_sub, CLR_DIM, &sub, DT_LEFT | DT_SINGLELINE,
              TEXT("\u9009\u62E9\u672C\u6B21\u542F\u52A8\u6A21\u5F0F \u00B7 "
                   "\u6BCF\u6B21\u542F\u52A8\u90FD\u4F1A\u8BE2\u95EE"));

    /* divider */
    RECT line = {S(36), S(104), rc.right - S(36), S(105) };
    FillRect(dc, &line, g_brush_line);

    /* footer */
    RECT foot = {S(36), rc.bottom - S(40), rc.right - S(36), rc.bottom - S(16) };
    draw_text(dc, g_font_small, CLR_DIM, &foot, DT_LEFT | DT_SINGLELINE,
              TEXT("v" LIMBUS_PAGE_VERSION
                   "   \u2190/\u2192 \u9009\u62E9\uFF0CEnter \u786E\u8BA4\uFF0C"
                   "Esc \u539F\u7248"));
    RECT foot2 = foot;
    foot2.left = rc.right - S(220);
    draw_text(dc, g_font_small, CLR_DIM, &foot2, DT_RIGHT | DT_SINGLELINE,
              TEXT("\u6E38\u620F\u5C06\u5728\u9009\u62E9\u540E\u542F\u52A8"));

    EndPaint(hwnd, &ps);
}

static void draw_settings_button(const DRAWITEMSTRUCT *d) {
    RECT rc = d->rcItem;
    FillRect(d->hDC, &rc, g_brush_panel);
    FrameRect(d->hDC, &rc, g_brush_line);
    draw_text(d->hDC, g_font_small, RGB(0xA8, 0xAE, 0xB9), &rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE,
              TEXT("\u8BBE\u7F6E"));
}

static void draw_choice_button(const DRAWITEMSTRUCT *d) {
    int is_private = ((int)d->CtlID == IDB_PRIVATE);
    int hot = (g_hot == (is_private ? CHOICE_PRIVATE : CHOICE_VANILLA));
    HBRUSH fill = is_private ? g_brush_accent : g_brush_vanilla;
    RECT rc = d->rcItem;

    HBRUSH bg = is_private ? g_brush_accent : g_brush_panel;
    FillRect(d->hDC, &rc, bg);

    /* inner highlight bar so the hot one reads as selected */
    RECT inner = rc;
    InflateRect(&inner, -S(1), -S(1));
    if (hot) {
        RECT mark = rc;
        mark.bottom = rc.top + S(3);
        FillRect(d->hDC, &mark, fill);
    }

    FrameRect(d->hDC, &rc, g_brush_line);

    const wchar_t *label =
        is_private ? TEXT("\u79C1\u670D\u6A21\u5F0F") : TEXT("\u539F\u7248\u8FDB\u5165");
    draw_text(d->hDC, g_font_btn, hot ? CLR_TEXT : RGB(0xC9, 0xCD, 0xD6), &rc,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE, label);
}

/* ---- window procedure ---- */

static LRESULT CALLBACK page_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w = S(280), h = S(96), y = S(132);
        int gap = S(24);
        int total = w * 2 + gap;
        int x = (rc.right - total) / 2;
        g_btn_vanilla = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            x, y, w, h, hwnd, (HMENU)(INT_PTR)IDB_VANILLA, NULL, NULL);
        g_btn_private = CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            x + w + gap, y, w, h, hwnd, (HMENU)(INT_PTR)IDB_PRIVATE, NULL, NULL);
        CreateWindowExW(
            0, TEXT("BUTTON"), TEXT(""), WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            rc.right - S(120), rc.bottom - S(44), S(88), S(28), hwnd,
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

    int w = S(680), h = S(300);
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
