/*
 * limbus_dashboard.c — the save dashboard window.
 *
 * Why a window at all: the panel is a web page, but the server behind it is normally started
 * by the preloader patcher, so it only exists while the game runs. "Open the panel" from the
 * launcher therefore has to start the server itself - and whatever starts it must also be
 * able to stop it, or the game launch would race a second server on another port writing the
 * same account database.
 *
 * Split of duties:
 *   - the host (managed, PortableLethe\host) owns runtime/package/port/health and writes
 *     PortableLethe\state\dashboard-host.txt (line-based, reason CODES not sentences);
 *   - this window only paints that progress, opens the browser, and kills the host on close.
 * The window is deliberately dumb: no .NET here, no message loop of its own, and no state
 * that outlives it.
 *
 * Two hazards worth remembering:
 *   1. This window must NEVER call PostQuitMessage on WM_DESTROY. The start page's loop ends
 *      on the first WM_QUIT it sees, and this window is destroyed while that loop is running
 *      (the launch is still being decided) - posting one would abort the launch silently.
 *   2. The window is created from inside the settings dialog's message loop but is owned by
 *      nobody. If it were owned by the dialog, closing settings would destroy it and take the
 *      server down without the user asking.
 *
 * Freestanding build: no CRT. Only ../crt.h shims, Win32 and the other limbus_* modules.
 */
#include "limbus_dashboard.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_str.h"
#include "limbus_ui.h"

#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h> /* StrToIntW: the pid file holds ASCII digits */

#define DASHBOARD_CLASS TEXT("PortableLetheDashboardClass")

#define IDC_DASH_OPEN 4001
#define IDC_DASH_STOP 4002

#define TIMER_POLL 1
#define POLL_MS 400

/* same palette as the settings dialog: this window is a sibling of that one */
#define CLR_BG     RGB(0x14, 0x16, 0x1B)
#define CLR_FIELD  RGB(0x1C, 0x1F, 0x26)
#define CLR_LINE   RGB(0x2A, 0x2E, 0x37)
#define CLR_ACCENT RGB(0xC0, 0x39, 0x2B)
#define CLR_TEXT   RGB(0xE6, 0xE7, 0xEB)
#define CLR_SUB    RGB(0x9A, 0xA1, 0xAC)
#define CLR_MUTED  RGB(0x6B, 0x72, 0x7E)

#define STATUS_NAME TEXT("PortableLethe\\state\\dashboard-host.txt")
#define COL_W 520
#define GUTTER 24

/* the host's state words (see core/PortableLethe.Host/Program.cs) */
#define DS_NONE 0
#define DS_STARTING 1
#define DS_READY 2
#define DS_ERROR 3
#define DS_STOPPED 4

static int g_scale = 1;
static HWND g_hwnd;
static HWND g_btn_open;
static HWND g_btn_stop;
static HANDLE g_host; /* PortableLethe.Host process, NULL when not started */
static HANDLE g_job;  /* kill-on-close job holding the host */
static int g_class_registered;
static int g_auto_opened; /* the browser is opened exactly once per ready transition */

/* one field per status line; the reason is a code the UI localizes */
static int g_state = DS_NONE;
static wchar_t g_state_text[16];
static wchar_t g_url[512];
static wchar_t g_stage[32];
static wchar_t g_reason[48];
static wchar_t g_detail[512];

/* what the last WM_PAINT drew, so the poll only repaints on a real change */
static wchar_t g_painted[1400];

/* The window's own clock. A stage can honestly last a minute (the server rewrites the game's
 * static tables before it answers /health, see limbus_dashboard.h), and a sentence that never
 * changes is what "hung" looks like, so the elapsed time is painted next to the buttons. */
static ULONGLONG g_started_ms;
static int g_elapsed;

static HFONT g_font_status;
static HFONT g_font_body;
static HFONT g_font_button;
static HFONT g_font_small;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_field;
static HBRUSH g_brush_line;
static HBRUSH g_brush_accent;

static int S(int v) { return v * g_scale; }

/* ---- small string helpers (no CRT: only the crt.h shims exist) ---- */

static void w_cpy(wchar_t *dst, const wchar_t *src, int cap) {
    int i = 0;
    if (cap <= 0) return;
    for (; src[i] && i < cap - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* Copies `len` characters out of a non-terminated slice of the status file. */
static void w_cpy_n(wchar_t *dst, const wchar_t *src, int len, int cap) {
    int n = len < cap - 1 ? len : cap - 1;
    for (int i = 0; i < n; i++) dst[i] = src[i];
    dst[n] = 0;
}

/* True when the line starts with `key` (a literal, '=' included). */
static int line_has_key(const wchar_t *line, int len, const wchar_t *key, int *key_len) {
    int k = (int)strlen(key);
    if (len < k) return 0;
    for (int i = 0; i < k; i++) {
        if (line[i] != key[i]) return 0;
    }
    *key_len = k;
    return 1;
}

/* ---- status file ---- */

static int state_from_text(const wchar_t *text) {
    if (lstrcmpiW(text, TEXT("starting")) == 0) return DS_STARTING;
    if (lstrcmpiW(text, TEXT("ready")) == 0) return DS_READY;
    if (lstrcmpiW(text, TEXT("error")) == 0) return DS_ERROR;
    if (lstrcmpiW(text, TEXT("stopped")) == 0) return DS_STOPPED;
    return DS_NONE;
}

static void read_status(void) {
    int len = 0;
    char *raw = limbus_read_text(STATUS_NAME, 8192, &len);
    if (!raw) return; /* not written yet: keep what we have (the host is just starting) */

    wchar_t *text = widen(raw);
    free(raw);
    if (!text) return;

    const wchar_t *p = text;
    while (*p) {
        const wchar_t *eol = p;
        while (*eol && *eol != L'\n' && *eol != L'\r') eol++;
        const int line_len = (int)(eol - p);
        int klen = 0;

        /* "key=value"; the value is taken verbatim (it may contain spaces and backslashes) */
        if (line_has_key(p, line_len, TEXT("state="), &klen)) {
            w_cpy_n(g_state_text, p + klen, line_len - klen, (int)STR_LEN(g_state_text));
        } else if (line_has_key(p, line_len, TEXT("url="), &klen)) {
            w_cpy_n(g_url, p + klen, line_len - klen, (int)STR_LEN(g_url));
        } else if (line_has_key(p, line_len, TEXT("stage="), &klen)) {
            w_cpy_n(g_stage, p + klen, line_len - klen, (int)STR_LEN(g_stage));
        } else if (line_has_key(p, line_len, TEXT("reason="), &klen)) {
            w_cpy_n(g_reason, p + klen, line_len - klen, (int)STR_LEN(g_reason));
        } else if (line_has_key(p, line_len, TEXT("detail="), &klen)) {
            w_cpy_n(g_detail, p + klen, line_len - klen, (int)STR_LEN(g_detail));
        }

        p = eol;
        while (*p == L'\r' || *p == L'\n') p++;
    }

    free(text);
    g_state = state_from_text(g_state_text);
}

/* ---- reason code -> localized string ---- */

static int reason_id(const wchar_t *code) {
    if (!code[0]) return LIMB_S_DASH_ERR_UNKNOWN;
    if (lstrcmpiW(code, TEXT("no-runtime")) == 0) return LIMB_S_DASH_ERR_NO_RUNTIME;
    if (lstrcmpiW(code, TEXT("no-server")) == 0) return LIMB_S_DASH_ERR_NO_SERVER;
    if (lstrcmpiW(code, TEXT("no-health")) == 0) return LIMB_S_DASH_ERR_NO_HEALTH;
    if (lstrcmpiW(code, TEXT("duplicate")) == 0) return LIMB_S_DASH_ERR_DUPLICATE;
    if (lstrcmpiW(code, TEXT("skip-server")) == 0) return LIMB_S_DASH_ERR_SKIP_SERVER;
    if (lstrcmpiW(code, TEXT("server-exited")) == 0) return LIMB_S_DASH_ERR_SERVER_EXITED;
    if (lstrcmpiW(code, TEXT("exception")) == 0) return LIMB_S_DASH_ERR_EXCEPTION;
    if (lstrcmpiW(code, TEXT("no-host")) == 0) return LIMB_S_DASH_ERR_NO_HOST;
    if (lstrcmpiW(code, TEXT("launch-failed")) == 0) return LIMB_S_DASH_ERR_LAUNCH;
    if (lstrcmpiW(code, TEXT("host-exited")) == 0) return LIMB_S_DASH_ERR_HOST_EXITED;
    return LIMB_S_DASH_ERR_UNKNOWN;
}

static int status_string_id(void) {
    switch (g_state) {
    case DS_READY:
        return LIMB_S_DASH_READY;
    case DS_ERROR:
        return reason_id(g_reason);
    case DS_STOPPED:
        return LIMB_S_DASH_STOPPED;
    case DS_STARTING:
        /* the server reports its own phase while it boots (state\server-startup.txt, relayed by
         * the host): unpacking the game's tables happens before /health can answer, so without
         * this the window would claim "starting the server" for the whole minute */
        if (lstrcmpiW(g_stage, TEXT("static-data")) == 0) return LIMB_S_DASH_STAGE_STATIC_DATA;
        return lstrcmpiW(g_stage, TEXT("server")) == 0 ? LIMB_S_DASH_STAGE_SERVER
                                                       : LIMB_S_DASH_STAGE_RUNTIME;
    default:
        return LIMB_S_DASH_STAGE_RUNTIME; /* no file yet: the host was just started */
    }
}

/* ---- host process ---- */

static int host_alive(void) {
    if (!g_host) return 0;
    return WaitForSingleObject(g_host, 0) == WAIT_TIMEOUT;
}

static void set_local_error(const wchar_t *code) {
    g_state = DS_ERROR;
    w_cpy(g_state_text, TEXT("error"), (int)STR_LEN(g_state_text));
    w_cpy(g_reason, code, (int)STR_LEN(g_reason));
    g_url[0] = 0;
}

/* Returns 1 on success; on failure the window shows the reason instead of a URL. */
static int start_host(void) {
    wchar_t game[MAX_PATH];
    limbus_game_dir(game, MAX_PATH);

    wchar_t dotnet[MAX_PATH];
    wchar_t hostdll[MAX_PATH];
    StringCchPrintfW(dotnet, STR_LEN(dotnet), TEXT("%s\\PortableLethe\\runtime\\dotnet.exe"), game);
    StringCchPrintfW(hostdll, STR_LEN(hostdll),
                     TEXT("%s\\PortableLethe\\host\\PortableLethe.Host.dll"), game);

    /* Checked here (not left to CreateProcess) because "the pack predates the host" and "the
     * runtime is not installed yet" need different advice, and a bare create failure cannot
     * tell them apart. */
    if (!file_exists(dotnet)) {
        set_local_error(TEXT("no-runtime"));
        return 0;
    }
    if (!file_exists(hostdll)) {
        set_local_error(TEXT("no-host"));
        return 0;
    }

    wchar_t cmd[MAX_PATH * 2];
    StringCchPrintfW(cmd, STR_LEN(cmd), TEXT("\"%s\" \"%s\" --parent %lu"), dotnet, hostdll,
                     (unsigned long)GetCurrentProcessId());

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    /* Working directory = the game directory: the host resolves the same root from its own
     * location, but a relative path in launcher.json must not depend on where the launcher
     * happened to be started from. */
    if (!CreateProcessW(dotnet, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, game, &si, &pi)) {
        LOG("dashboard: CreateProcess failed (%lu)", GetLastError());
        set_local_error(TEXT("launch-failed"));
        return 0;
    }

    CloseHandle(pi.hThread);
    g_host = pi.hProcess;

    /* If this process dies - normal exit, or killed by Steam - the host must not survive. The
     * host holds the server in a job of its own, so the chain reaches the server too. */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
        memset(&info, 0, sizeof(info));
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info)) ||
            !AssignProcessToJobObject(job, pi.hProcess)) {
            LOG("dashboard: job setup failed (%lu)", GetLastError());
            CloseHandle(job);
        } else {
            g_job = job;
        }
    }

    LOG("dashboard: host started (pid %lu)", (unsigned long)pi.dwProcessId);
    return 1;
}

static void stop_host(void) {
    if (g_host) {
        TerminateProcess(g_host, 0);
        WaitForSingleObject(g_host, 2500);
        CloseHandle(g_host);
        g_host = NULL;
        LOG("dashboard: host stopped");
    }
    if (g_job) {
        /* closing the job kills whatever is left in it, including the server child */
        CloseHandle(g_job);
        g_job = NULL;
    }
    /* last resort for the window being killed mid-flight: the pid file names the server */
    limbus_server_stop_stale();
}

/* ---- painting ---- */

static void open_browser(void) {
    if (!g_url[0]) return;
    ShellExecuteW(NULL, TEXT("open"), g_url, NULL, NULL, SW_SHOWNORMAL);
    LOG("dashboard: opened %ls", g_url);
}

static HFONT make_font(int pt, int weight, int dpi_y) {
    return CreateFontW(-MulDiv(pt, dpi_y, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, limb_i18n_font());
}

static void init_resources(void) {
    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    g_scale = limb_ui_scale(dpi_x);

    g_font_status = make_font(13, FW_SEMIBOLD, dpi_y);
    g_font_body = make_font(10, FW_NORMAL, dpi_y);
    g_font_button = make_font(10, FW_NORMAL, dpi_y);
    g_font_small = make_font(9, FW_NORMAL, dpi_y);
    g_brush_bg = CreateSolidBrush(CLR_BG);
    g_brush_field = CreateSolidBrush(CLR_FIELD);
    g_brush_line = CreateSolidBrush(CLR_LINE);
    g_brush_accent = CreateSolidBrush(CLR_ACCENT);
}

static void free_resources(void) {
    if (g_font_status) DeleteObject(g_font_status);
    if (g_font_body) DeleteObject(g_font_body);
    if (g_font_button) DeleteObject(g_font_button);
    if (g_font_small) DeleteObject(g_font_small);
    if (g_brush_bg) DeleteObject(g_brush_bg);
    if (g_brush_field) DeleteObject(g_brush_field);
    if (g_brush_line) DeleteObject(g_brush_line);
    if (g_brush_accent) DeleteObject(g_brush_accent);
    g_font_status = g_font_body = g_font_button = g_font_small = NULL;
    g_brush_bg = g_brush_field = g_brush_line = g_brush_accent = NULL;
}

static void draw_text(HDC dc, HFONT font, COLORREF color, RECT *rc, UINT flags,
                      const wchar_t *text) {
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, rc, flags);
    SelectObject(dc, old);
}

/* the single content column, shared with the start page so both windows line up */
static void content_box(const RECT *rc, int *left, int *right) {
    int width = S(COL_W);
    int available = rc->right - S(GUTTER * 2);
    if (width > available) width = available;
    if (width < S(240)) width = S(240);
    *left = (rc->right - width) / 2;
    *right = *left + width;
}

static void layout(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int left, right;
    content_box(&rc, &left, &right);

    int w = S(150), h = S(30), gap = S(12);
    if (g_btn_stop) MoveWindow(g_btn_stop, right - w, S(176), w, h, TRUE);
    if (g_btn_open) MoveWindow(g_btn_open, right - w - gap - w, S(176), w, h, TRUE);
    (void)left;
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    FillRect(dc, &rc, g_brush_bg);

    int left, right;
    content_box(&rc, &left, &right);

    /* accent lead-in, same as the start page's section rule */
    RECT lead = {left, S(18), left + S(46), S(21)};
    FillRect(dc, &lead, g_brush_accent);

    /* Two lines of room, always: a stage sentence is a full sentence in both languages, and the
     * static-data one wraps on a 520 px window ("Unpacking static data (about a minute - please
     * don't close)" put "don't close)" on line 2 and the 34 px box cut it in half - caught by the
     * first real screenshot of this window). Everything below moves down with it; the button row
     * and the client height stay put, so the layout still ends where it did. */
    RECT status = {left, S(30), right, S(72)};
    draw_text(dc, g_font_status, CLR_TEXT, &status, DT_LEFT | DT_TOP | DT_WORDBREAK,
              limb_str(status_string_id()));

    /* the host's free-text detail (an exception, a log path) is dimmed and optional */
    if (g_detail[0]) {
        RECT detail = {left, S(74), right, S(98)};
        draw_text(dc, g_font_small, CLR_MUTED, &detail, DT_LEFT | DT_TOP | DT_WORDBREAK, g_detail);
    }

    /* the URL only means something once the server is ready */
    if (g_state == DS_READY && g_url[0]) {
        RECT url = {left, S(102), right, S(122)};
        draw_text(dc, g_font_body, CLR_SUB, &url, DT_LEFT | DT_SINGLELINE | DT_VCENTER, g_url);
    }

    RECT rule = {left, S(126), right, S(127)};
    FillRect(dc, &rule, g_brush_line);

    /* The hint is a full sentence in both languages, so it gets the height of three wrapped
     * lines: clipping it was the first thing visible in the screenshot that caught this. */
    RECT hint = {left, S(132), right, S(172)};
    draw_text(dc, g_font_small, CLR_MUTED, &hint, DT_LEFT | DT_TOP | DT_WORDBREAK,
              limb_str(LIMB_S_DASH_HINT));

    /* Elapsed time, on the button row's left half (the buttons are right-aligned, so this costs
     * no layout change and no extra height). Only while starting: once it is ready or failed the
     * number means nothing. */
    if (g_state == DS_STARTING || g_state == DS_NONE) {
        wchar_t elapsed[64];
        RECT er = {left, S(178), left + S(160), S(206)};
        StringCchPrintfW(elapsed, STR_LEN(elapsed), limb_str(LIMB_S_DASH_ELAPSED), g_elapsed);
        draw_text(dc, g_font_small, CLR_SUB, &er, DT_LEFT | DT_SINGLELINE | DT_VCENTER, elapsed);
    }

    EndPaint(hwnd, &ps);
}

/* ---- polling ---- */

static void update_buttons(void) {
    int ready = (g_state == DS_READY) && g_url[0];
    if (g_btn_open) EnableWindow(g_btn_open, ready);
    if (g_btn_stop) EnableWindow(g_btn_stop, 1);
}

/* Everything the paint step draws, in one string: the poll runs 2.5x a second, and repainting a
 * window whose content did not change is pure GDI churn (and a flicker source). */
static void painted_key(wchar_t *out, int cap) {
    StringCchPrintfW(out, (size_t)cap, TEXT("%d|%d|%s|%s|%s|%s|%s"), g_state, g_elapsed, g_stage,
                     g_reason, g_detail, g_url, g_state_text);
}

static void poll(HWND hwnd) {
    read_status();

    /* whole seconds only: this repaints once a second while waiting (400 ms timer), which is
     * nothing next to a stage that lasts a minute - and it is the only proof of life there is */
    g_elapsed = (int)((GetTickCount64() - g_started_ms) / 1000ULL);

    /* the host may have died without writing anything (killed, crashed) */
    if (g_host && !host_alive() && g_state != DS_ERROR && g_state != DS_STOPPED) {
        set_local_error(TEXT("host-exited"));
    }

    if (g_state == DS_READY && g_url[0] && !g_auto_opened) {
        g_auto_opened = 1;
        open_browser(); /* the user clicked "open the panel": one tab, not two */
    }

    update_buttons();

    wchar_t key[1400];
    painted_key(key, (int)STR_LEN(key));
    if (lstrcmpW(key, g_painted) != 0) {
        lstrcpynW(g_painted, key, (int)STR_LEN(g_painted));
        InvalidateRect(hwnd, NULL, TRUE);
    }
}

/* ---- window ---- */

static LRESULT CALLBACK dashboard_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_btn_open = CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_DASH_BTN_OPEN),
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                                     (HMENU)(INT_PTR)IDC_DASH_OPEN, NULL, NULL);
        g_btn_stop = CreateWindowExW(0, TEXT("BUTTON"), limb_str(LIMB_S_DASH_BTN_STOP),
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd,
                                     (HMENU)(INT_PTR)IDC_DASH_STOP, NULL, NULL);
        if (g_btn_open) SendMessageW(g_btn_open, WM_SETFONT, (WPARAM)g_font_button, TRUE);
        if (g_btn_stop) SendMessageW(g_btn_stop, WM_SETFONT, (WPARAM)g_font_button, TRUE);
        layout(hwnd);
        SetTimer(hwnd, TIMER_POLL, POLL_MS, NULL);
        poll(hwnd);
        return 0;

    case WM_TIMER:
        if (wp == TIMER_POLL) poll(hwnd);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        paint(hwnd);
        return 0;

    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED) return 0;
        if (LOWORD(wp) == IDC_DASH_OPEN) {
            open_browser();
        } else if (LOWORD(wp) == IDC_DASH_STOP) {
            limbus_dashboard_close();
        }
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            limbus_dashboard_close();
        } else if (wp == VK_RETURN) {
            if ((g_state == DS_READY) && g_url[0]) open_browser();
        }
        return 0;

    case WM_CLOSE:
        /* X / Alt+F4 means "stop the server and go away", never "leave it running" */
        limbus_dashboard_close();
        return 0;

    case WM_DESTROY:
        /* No PostQuitMessage here, on purpose: this window shares the thread's queue with the
         * start page, whose loop exits on the first WM_QUIT - that would abort a launch that is
         * still being decided (see the file header). */
        KillTimer(hwnd, TIMER_POLL);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void reset_fields(void) {
    g_state = DS_NONE;
    g_state_text[0] = 0;
    g_url[0] = 0;
    g_stage[0] = 0;
    g_reason[0] = 0;
    g_detail[0] = 0;
    g_auto_opened = 0;
    g_painted[0] = 0; /* the next poll paints unconditionally */
}

/* A new session must not inherit the previous one's "ready": the file would still name a
 * port from a server that this window already stopped. */
static void clear_previous_status(void) {
    limbus_delete_file(STATUS_NAME);
    reset_fields();
}

void limbus_dashboard_open(HWND owner) {
    if (g_hwnd) {
        ShowWindow(g_hwnd, SW_SHOW);
        SetForegroundWindow(g_hwnd);
        return;
    }

    limb_i18n_init();
    init_resources();
    clear_previous_status();
    g_started_ms = GetTickCount64(); /* before CreateWindowEx: WM_CREATE polls immediately */

    if (!g_class_registered) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = dashboard_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = DASHBOARD_CLASS;
        if (!RegisterClassExW(&wc)) {
            LOG("dashboard: RegisterClassEx failed (%lu)", GetLastError());
            free_resources();
            return;
        }
        g_class_registered = 1;
    }

    int client_w = S(520), client_h = S(228);
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + ((work.right - work.left) - client_w) / 2;
    int y = work.top + ((work.bottom - work.top) - client_h) / 2;

    /* Not owned by `owner`: closing the settings dialog must not stop a running server.
     * Whether it also stays above other applications follows launcher.json "WindowTopMost"
     * (off by default), like the start page and its dialogs. */
    g_hwnd = CreateWindowExW(limbus_json_read_topmost() ? WS_EX_TOPMOST : 0, DASHBOARD_CLASS,
                             limb_str(LIMB_S_DASH_TITLE), WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y,
                             client_w, client_h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_hwnd) {
        LOG("dashboard: CreateWindowEx failed (%lu)", GetLastError());
        free_resources();
        return;
    }

    /* CreateWindowEx sizes the OUTER window; grow by the measured chrome so the layout (in
     * client coordinates) is not clipped by the caption */
    {
        RECT client;
        GetClientRect(g_hwnd, &client);
        int outer_w = client_w + (client_w - (client.right - client.left));
        int outer_h = client_h + (client_h - (client.bottom - client.top));
        SetWindowPos(g_hwnd, NULL, x, y, outer_w, outer_h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    /* a start failure leaves the window up with the reason painted (start_host set it) */
    start_host();

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetForegroundWindow(g_hwnd);
    (void)owner;
}

void limbus_dashboard_close(void) {
    HWND hwnd = g_hwnd;
    g_hwnd = NULL; /* the WM_DESTROY path must not re-enter through WM_CLOSE */

    stop_host();
    reset_fields();

    if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
    free_resources();
}

int limbus_dashboard_is_open(void) { return g_hwnd != NULL; }

void limbus_dashboard_apply_topmost(int on) {
    if (!g_hwnd) return;
    SetWindowPos(g_hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void limbus_server_stop_stale(void) {
    wchar_t path[MAX_PATH];
    wchar_t *app = program_path();
    wchar_t *dir = get_folder_name(app);
    path[0] = 0;
    if (dir) {
        lstrcpynW(path, dir, MAX_PATH);
        lstrcatW(path, TEXT("\\PortableLethe\\state\\server.pid"));
    }
    free(app);
    free(dir);
    if (!path[0]) return;

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    /* NOT "buffer": that name belongs to the logger's global UTF-16 scratch, and the LOG
     * macro would then write wide text into this narrow array. */
    char pid_buf[32] = {0};
    DWORD read = 0;
    ReadFile(h, pid_buf, sizeof(pid_buf) - 1, &read, NULL);
    CloseHandle(h);
    if (read == 0) return;

    wchar_t pid_text[32] = {0};
    if (MultiByteToWideChar(CP_ACP, 0, pid_buf, (int)read, pid_text, (int)STR_LEN(pid_text) - 1) <= 0)
        return;
    int pid = StrToIntW(pid_text);
    if (pid <= 0) return;

    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (!process) return;
    LOG("dashboard: stopping stale server pid %d", pid);
    TerminateProcess(process, 0);
    CloseHandle(process);
    DeleteFileW(path);
}
