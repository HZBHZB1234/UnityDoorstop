/*
 * limbus_update_ui.c — the framework update window.
 *
 * A dedicated top-level window, modal over the start page (same pattern as the
 * settings dialog): it is only created when there is something to show, and it renders
 * the state machine of limbus_update.h. Every string comes from limbus_i18n, so the
 * window follows the UI language like the rest of the page.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_update_ui.h"

#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_update.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"

#include <shellapi.h>
#include <windows.h>

#define UPDATE_CLASS TEXT("PortableLetheUpdateClass")

#define IDB_PRIMARY 6001
#define IDB_SECONDARY 6002
#define IDB_SKIP 6003
#define IDB_NOTES 6004
#define IDB_MANUAL 6005
#define IDB_RETRY 6006

#define TIMER_ID 1
#define TIMER_MS 200

static int g_scale = 1;
static HWND g_hwnd;
static int g_open;
static int g_manual;
static HWND g_page;

static HFONT g_font_title;
static HFONT g_font_body;
static HFONT g_font_small;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_track;
static HBRUSH g_brush_fill;
static HBRUSH g_brush_accent_bar;

static int S(int v) { return v * g_scale; }

/* ---- painting helpers ---- */

static void draw_text(HDC dc, HFONT font, COLORREF color, RECT *rc, UINT flags,
                      const wchar_t *text) {
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, rc, flags);
    SelectObject(dc, old);
}

/* One line of status text, resolved from the state machine snapshot. */
static void status_text(const limb_fw_state *st, wchar_t *line1, int cap1, wchar_t *line2,
                        int cap2) {
    line1[0] = 0;
    line2[0] = 0;

    switch (st->phase) {
    case LIMB_FW_CHECKING:
        lstrcpynW(line1, limb_str(LIMB_S_UPD_CHECKING), cap1);
        break;

    case LIMB_FW_LATEST:
        wsprintfW(line1, limb_str(LIMB_S_UPD_LATEST),
                  st->latest[0] ? st->latest : st->current);
        break;

    case LIMB_FW_AVAILABLE:
        wsprintfW(line1, limb_str(LIMB_S_UPD_AVAILABLE), st->latest, st->current);
        if (st->total > 0)
            wsprintfW(line2, limb_str(LIMB_S_UPD_SIZE), (int)(st->total / (1024 * 1024)),
                      (int)((st->total % (1024 * 1024)) * 10 / (1024 * 1024)));
        break;

    case LIMB_FW_DOWNLOADING: {
        int percent = st->percent < 0 ? 0 : st->percent;
        wsprintfW(line1, limb_str(LIMB_S_UPD_DOWNLOADING), percent);
        if (st->total > 0)
            wsprintfW(line2, limb_str(LIMB_S_UPD_BYTES), (int)(st->got / (1024 * 1024)),
                      (int)((st->got % (1024 * 1024)) * 10 / (1024 * 1024)),
                      (int)(st->total / (1024 * 1024)),
                      (int)((st->total % (1024 * 1024)) * 10 / (1024 * 1024)));
        break;
    }

    case LIMB_FW_EXTRACTING:
        wsprintfW(line1, limb_str(LIMB_S_UPD_EXTRACTING), st->index + 1, st->count);
        break;

    case LIMB_FW_VERIFYING:
        wsprintfW(line1, limb_str(LIMB_S_UPD_VERIFYING), st->index, st->count);
        break;

    case LIMB_FW_STAGED:
        if (st->error == LIMB_FW_ERR_APPLY)
            wsprintfW(line1, limb_str(LIMB_S_UPD_ERR_APPLY),
                      st->detail[0] ? st->detail : st->latest);
        else
            wsprintfW(line1, limb_str(LIMB_S_UPD_STAGED), st->latest);
        break;

    case LIMB_FW_ERROR:
        switch (st->error) {
        case LIMB_FW_ERR_NET:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_NET), cap1);
            break;
        case LIMB_FW_ERR_HTTP:
            wsprintfW(line1, limb_str(LIMB_S_UPD_ERR_HTTP), st->http_status);
            break;
        case LIMB_FW_ERR_MANIFEST:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_MANIFEST), cap1);
            break;
        case LIMB_FW_ERR_SHA:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_SHA), cap1);
            break;
        case LIMB_FW_ERR_ZIP:
            wsprintfW(line1, limb_str(LIMB_S_UPD_ERR_ZIP), st->detail);
            break;
        case LIMB_FW_ERR_DISK:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_DISK), cap1);
            break;
        case LIMB_FW_ERR_APPLY:
            wsprintfW(line1, limb_str(LIMB_S_UPD_ERR_APPLY),
                      st->detail[0] ? st->detail : st->latest);
            break;
        default:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_UNKNOWN), cap1);
            break;
        }
        break;

    default:
        lstrcpynW(line1, limb_str(LIMB_S_UPD_CHECKING), cap1);
        break;
    }
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);

    FillRect(dc, &rc, g_brush_bg);
    RECT bar = rc;
    bar.right = S(6);
    FillRect(dc, &bar, g_brush_accent_bar);

    draw_text(dc, g_font_title, RGB(0xE6, 0xE7, 0xEB),
              &(RECT){S(28), S(16), rc.right - S(24), S(46)}, DT_LEFT | DT_SINGLELINE,
              limb_str(LIMB_S_UPD_TITLE));

    limb_fw_state st;
    limbus_fw_snapshot(&st);

    wchar_t current[128];
    wsprintfW(current, limb_str(LIMB_S_UPD_CURRENT), st.current);
    draw_text(dc, g_font_small, RGB(0x6E, 0x74, 0x80),
              &(RECT){S(28), S(48), rc.right - S(24), S(66)}, DT_LEFT | DT_SINGLELINE, current);

    wchar_t line1[512], line2[256];
    status_text(&st, line1, 512, line2, 256);

    draw_text(dc, g_font_body, RGB(0xD8, 0xDA, 0xE0),
              &(RECT){S(28), S(78), rc.right - S(24), S(106)}, DT_LEFT | DT_WORDBREAK, line1);
    if (line2[0])
        draw_text(dc, g_font_small, RGB(0x8A, 0x8F, 0x98),
                  &(RECT){S(28), S(108), rc.right - S(24), S(126)}, DT_LEFT | DT_SINGLELINE, line2);

    /* progress track + fill */
    RECT track = {S(28), S(136), rc.right - S(28), S(142)};
    FillRect(dc, &track, g_brush_track);

    int percent = st.percent;
    if (st.phase == LIMB_FW_DOWNLOADING && percent < 0) percent = 0;
    if (st.phase == LIMB_FW_EXTRACTING && st.count > 0)
        percent = (int)(((long long)(st.index + 1) * 100) / st.count);
    if (st.phase == LIMB_FW_VERIFYING && st.count > 0)
        percent = (int)(((long long)st.index * 100) / st.count);
    if (st.phase == LIMB_FW_STAGED) percent = 100;
    if ((st.phase == LIMB_FW_LATEST || st.phase == LIMB_FW_ERROR) && percent < 0) percent = 0;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;

    if (percent > 0) {
        RECT fill = track;
        fill.right = track.left + (int)(((long long)(track.right - track.left) * percent) / 100);
        FillRect(dc, &fill, g_brush_fill);
    }

    EndPaint(hwnd, &ps);
}

/* ---- buttons ---- */

static void show_button(HWND hwnd, int id, const wchar_t *text, int *x) {
    HWND button = GetDlgItem(hwnd, id);
    if (!button) return;

    if (!text || !text[0]) {
        ShowWindow(button, SW_HIDE);
        return;
    }

    SetWindowTextW(button, text);
    ShowWindow(button, SW_SHOW);
    *x -= S(118);
    MoveWindow(button, *x, S(190), S(110), S(30), TRUE);
}

/* Visibility/text of the button row for the current phase. */
static void layout_buttons(HWND hwnd, const limb_fw_state *st) {
    int x = S(532);
    int busy = st->phase == LIMB_FW_CHECKING || st->phase == LIMB_FW_DOWNLOADING
               || st->phase == LIMB_FW_EXTRACTING || st->phase == LIMB_FW_VERIFYING;

    int applied = st->phase == LIMB_FW_STAGED || (st->phase == LIMB_FW_ERROR && st->error == LIMB_FW_ERR_APPLY);

    /* right-most button first: "later" only exists while there is something to defer */
    show_button(hwnd, IDB_SECONDARY,
                (!busy && st->phase == LIMB_FW_AVAILABLE) ? limb_str(LIMB_S_UPD_BTN_LATER) : NULL,
                &x);

    show_button(hwnd, IDB_PRIMARY,
                busy ? limb_str(LIMB_S_UPD_BTN_CANCEL)
                     : applied ? limb_str(LIMB_S_UPD_BTN_RESTART)
                               : (st->phase == LIMB_FW_AVAILABLE ? limb_str(LIMB_S_UPD_BTN_UPDATE)
                                                                 : limb_str(LIMB_S_UPD_BTN_CLOSE)),
                &x);

    show_button(hwnd, IDB_RETRY,
                (st->phase == LIMB_FW_ERROR && st->error != LIMB_FW_ERR_APPLY) ? limb_str(LIMB_S_UPD_BTN_RETRY)
                                                                              : NULL,
                &x);

    show_button(hwnd, IDB_SKIP, st->phase == LIMB_FW_AVAILABLE ? limb_str(LIMB_S_UPD_BTN_IGNORE) : NULL,
                &x);
    show_button(hwnd, IDB_NOTES,
                (st->phase == LIMB_FW_AVAILABLE && st->notes_url[0]) ? limb_str(LIMB_S_UPD_BTN_NOTES)
                                                                     : NULL,
                &x);
    show_button(hwnd, IDB_MANUAL,
                ((st->phase == LIMB_FW_AVAILABLE || st->phase == LIMB_FW_ERROR) && st->manual_url[0])
                    ? limb_str(LIMB_S_UPD_BTN_MANUAL)
                    : NULL,
                &x);
}

/* ---- window procedure ---- */

static void close_window(void) {
    if (g_hwnd) DestroyWindow(g_hwnd);
}

static LRESULT CALLBACK update_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;

        const int ids[] = {IDB_PRIMARY, IDB_SECONDARY, IDB_SKIP, IDB_NOTES, IDB_MANUAL, IDB_RETRY};
        for (int i = 0; i < 6; i++) {
            HWND b = CreateWindowExW(0, TEXT("BUTTON"), TEXT(""), WS_CHILD | BS_PUSHBUTTON, 0, 0, 0,
                                     0, hwnd, (HMENU)(INT_PTR)ids[i], NULL, NULL);
            SendMessageW(b, WM_SETFONT, (WPARAM)g_font_body, TRUE);
        }

        SetTimer(hwnd, TIMER_ID, TIMER_MS, NULL);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        paint(hwnd);
        return 0;

    case WM_TIMER: {
        limb_fw_state st;
        limbus_fw_snapshot(&st);
        layout_buttons(hwnd, &st);
        InvalidateRect(hwnd, NULL, TRUE);

        /* nothing left to say after a manual check that found nothing */
        if (g_manual && st.phase == LIMB_FW_LATEST) { /* keep the window: the user asked */
        }
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        limb_fw_state st;
        limbus_fw_snapshot(&st);

        if (id == IDB_PRIMARY) {
            if (st.phase == LIMB_FW_CHECKING || st.phase == LIMB_FW_DOWNLOADING
                || st.phase == LIMB_FW_EXTRACTING || st.phase == LIMB_FW_VERIFYING) {
                limbus_fw_cancel_download();
                close_window();
            } else if (st.phase == LIMB_FW_STAGED
                       || (st.phase == LIMB_FW_ERROR && st.error == LIMB_FW_ERR_APPLY)) {
                limbus_fw_apply();
                LOG("update: 用户选择立即重启以完成更新");
                ExitProcess(0);
            } else if (st.phase == LIMB_FW_AVAILABLE) {
                limbus_fw_start_download();
            } else {
                close_window();
            }
        } else if (id == IDB_SECONDARY) {
            limbus_fw_dismiss();
            close_window();
        } else if (id == IDB_SKIP) {
            limbus_fw_skip_version();
            close_window();
        } else if (id == IDB_RETRY) {
            limbus_fw_check_now();
        } else if (id == IDB_NOTES) {
            if (st.notes_url[0]) ShellExecuteW(NULL, TEXT("open"), st.notes_url, NULL, NULL, SW_SHOWNORMAL);
        } else if (id == IDB_MANUAL) {
            const wchar_t *url = st.manual_url[0] ? st.manual_url : st.notes_url;
            if (url[0]) ShellExecuteW(NULL, TEXT("open"), url, NULL, NULL, SW_SHOWNORMAL);
        }
        return 0;
    }

    case WM_CLOSE:
        limbus_fw_dismiss();
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ID);
        g_open = 0;
        g_hwnd = NULL;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- resources ---- */

static HFONT make_font(int pt, int weight, int dpi_y) {
    return CreateFontW(-MulDiv(pt, dpi_y, 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, limb_i18n_font());
}

static void init_resources(void) {
    HDC dc = GetDC(NULL);
    int dpi_x = GetDeviceCaps(dc, LOGPIXELSX);
    int dpi_y = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);

    g_scale = MulDiv(dpi_x, 1, 96);
    if (g_scale < 1) g_scale = 1;
    if (g_scale > 3) g_scale = 3;

    g_font_title = make_font(14, FW_SEMIBOLD, dpi_y);
    g_font_body = make_font(10, FW_NORMAL, dpi_y);
    g_font_small = make_font(9, FW_NORMAL, dpi_y);

    g_brush_bg = CreateSolidBrush(RGB(0x14, 0x16, 0x1B));
    g_brush_track = CreateSolidBrush(RGB(0x1C, 0x1F, 0x26));
    g_brush_fill = CreateSolidBrush(RGB(0xA3, 0x2B, 0x25));
    g_brush_accent_bar = CreateSolidBrush(RGB(0xC0, 0x39, 0x2B));
}

static void free_resources(void) {
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_body) DeleteObject(g_font_body);
    if (g_font_small) DeleteObject(g_font_small);
    if (g_brush_bg) DeleteObject(g_brush_bg);
    if (g_brush_track) DeleteObject(g_brush_track);
    if (g_brush_fill) DeleteObject(g_brush_fill);
    if (g_brush_accent_bar) DeleteObject(g_brush_accent_bar);
    g_font_title = g_font_body = g_font_small = NULL;
    g_brush_bg = g_brush_track = g_brush_fill = g_brush_accent_bar = NULL;
}

int limbus_update_window_is_open(void) { return g_open; }

void limbus_update_window_open(HWND owner, int manual) {
    if (g_open) return;

    g_page = owner;
    g_manual = manual;

    /* a manual check must actually ask the server */
    if (manual) limbus_fw_check_now();

    init_resources();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = update_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = UPDATE_CLASS;
    RegisterClassExW(&wc);

    RECT owner_rect = {0};
    if (owner) GetWindowRect(owner, &owner_rect);
    int x = owner ? owner_rect.left + S(40) : 240;
    int y = owner ? owner_rect.top + S(40) : 240;
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (y + S(260) > work.bottom) y = work.bottom - S(260);
    if (y < work.top) y = work.top;
    if (x + S(560) > work.right) x = work.right - S(560);
    if (x < work.left) x = work.left;

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, UPDATE_CLASS, limb_str(LIMB_S_UPD_TITLE),
                                WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, S(560), S(240), owner,
                                NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) {
        LOG("update window: CreateWindowEx failed (%lu)", GetLastError());
        free_resources();
        UnregisterClassW(UPDATE_CLASS, GetModuleHandleW(NULL));
        return;
    }

    g_open = 1;
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (owner) EnableWindow(owner, TRUE);
    if (owner) SetForegroundWindow(owner);
    UnregisterClassW(UPDATE_CLASS, GetModuleHandleW(NULL));
    free_resources();
}
