/*
 * limbus_update_ui.c — the framework update window.
 *
 * A dedicated top-level window, modal over the start page (same pattern as the
 * settings dialog): it is only created when there is something to show, and it renders
 * the state machine of limbus_update.h. Every string comes from limbus_i18n, so the
 * window follows the UI language like the rest of the page.
 *
 * Sizing notes (learned the hard way):
 *  - CreateWindowExW takes the OUTER size, but everything here is laid out in client
 *    coordinates. The chrome (caption + borders, ~39 px at 120 DPI) is measured on the
 *    live window once and the window is grown with SetWindowPos, exactly like the start
 *    page does — otherwise the button row ends up under the window frame.
 *  - The button row is distributed evenly across the width: up to five buttons are
 *    visible at once and a fixed 118 px pitch overflowed the 560 px client.
 *  - The release notes body comes from the manifest and is rendered in a scrollable box
 *    (mouse wheel), so the window height depends on whether there is anything to show.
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
#include "limbus_str.h"
#include "limbus_ui.h"

#include <shellapi.h>
#include <windows.h>

#define UPDATE_CLASS TEXT("PortableLetheUpdateClass")

#define IDB_PRIMARY 6001
#define IDB_SECONDARY 6002
#define IDB_SKIP 6003
#define IDB_NOTES 6004
#define IDB_MANUAL 6005
#define IDB_RETRY 6006
#define BUTTON_IDS 6

#define TIMER_ID 1
#define TIMER_MS 200      /* busy: progress moves, so keep polling */
#define TIMER_IDLE_MS 1000 /* settled: a heartbeat is enough, and nothing is repainted */

/* client geometry, in unscaled units */
#define UI_W 560
#define MARGIN 28
#define BTN_H 30
#define BTN_GAP 8
#define BTN_BOTTOM 14
#define NOTES_TOP 152
#define NOTES_MIN_H 90
#define UI_H_NOTES 430 /* with a release-notes box */
#define UI_H_PLAIN 250 /* states without notes */

static int g_scale = 1;
static HWND g_hwnd;
static int g_open;
static int g_chrome_w; /* outer - client, measured once at creation */
static int g_chrome_h;
static int g_notes_scroll;

/* What the last repaint drew. The timer used to invalidate the whole window five times a
 * second no matter what: with a release-notes box on screen that re-laid-out a few thousand
 * characters and repainted six buttons 5x/s, which reads as a permanently flickering dialog.
 * The poll now compares these values and only touches the window when one of them moved. */
static wchar_t g_painted[192];

typedef struct {
    int x, y, w, h;
    const wchar_t *text; /* limb_str() pointers are stable per language */
} ui_button_cache;

static ui_button_cache g_btn_cache[BUTTON_IDS];

static HFONT g_font_title;
static HFONT g_font_body;
static HFONT g_font_small;
static HBRUSH g_brush_bg;
static HBRUSH g_brush_track;
static HBRUSH g_brush_fill;
static HBRUSH g_brush_accent_bar;
static HBRUSH g_brush_notes;
static HPEN g_pen_hairline;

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

/* Light markdown cleanup: the manifest carries the release-notes file as-is, and raw
 * "##" / "**" markers look out of place in a native dialog. */
static void sanitize_notes(const wchar_t *src, wchar_t *out, int cap) {
    int o = 0;
    if (cap <= 1) return;
    out[0] = 0;

    int i = 0;
    int line_start = 1;
    int blank_run = 0;
    while (src[i] && o < cap - 4) {
        if (line_start) {
            line_start = 0;
            while (src[i] == L'#') i++;
            if (src[i] == L' ') i++;
            /* drop horizontal rules */
            if (src[i] == L'-' && src[i + 1] == L'-' && src[i + 2] == L'-') {
                while (src[i] && src[i] != L'\n') i++;
            }
        }

        wchar_t c = src[i];
        if (!c) break;

        if (c == L'*' && src[i + 1] == L'*') {
            i += 2;
            continue;
        }
        if (c == L'`') {
            i++;
            continue;
        }
        if (c == L'\r') {
            i++;
            continue;
        }
        if (c == L'\n') {
            blank_run++;
            if (blank_run > 2) {
                i++;
                continue;
            }
            out[o++] = L'\n';
            i++;
            line_start = 1;
            continue;
        }
        blank_run = 0;
        out[o++] = c;
        i++;
    }
    out[o] = 0;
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
        StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_LATEST),
                         st->latest[0] ? st->latest : st->current);
        break;

    case LIMB_FW_AVAILABLE:
        StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_AVAILABLE), st->latest,
                         st->current);
        if (st->total > 0)
            StringCchPrintfW(line2, (size_t)cap2, limb_str(LIMB_S_UPD_SIZE),
                             (int)(st->total / (1024 * 1024)),
                             (int)((st->total % (1024 * 1024)) * 10 / (1024 * 1024)));
        break;

    case LIMB_FW_DOWNLOADING: {
        int percent = st->percent < 0 ? 0 : st->percent;
        StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_DOWNLOADING), percent);
        if (st->total > 0)
            StringCchPrintfW(line2, (size_t)cap2, limb_str(LIMB_S_UPD_BYTES),
                             (int)(st->got / (1024 * 1024)),
                             (int)((st->got % (1024 * 1024)) * 10 / (1024 * 1024)),
                             (int)(st->total / (1024 * 1024)),
                             (int)((st->total % (1024 * 1024)) * 10 / (1024 * 1024)));
        break;
    }

    case LIMB_FW_EXTRACTING:
        StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_EXTRACTING), st->index + 1,
                         st->count);
        break;

    case LIMB_FW_VERIFYING:
        StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_VERIFYING), st->index,
                         st->count);
        break;

    case LIMB_FW_STAGED:
        if (st->error == LIMB_FW_ERR_APPLY)
            StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_ERR_APPLY),
                             st->detail[0] ? st->detail : st->latest);
        else
            StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_STAGED), st->latest);
        break;

    case LIMB_FW_ERROR:
        switch (st->error) {
        case LIMB_FW_ERR_NET:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_NET), cap1);
            /* 127 (missing winhttp export) / 12029 (blocked) only exist in the log;
             * the second line is where a user (or support) can actually read them */
            if (st->detail[0]) lstrcpynW(line2, st->detail, cap2);
            break;
        case LIMB_FW_ERR_HTTP:
            StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_ERR_HTTP), st->http_status);
            break;
        case LIMB_FW_ERR_MANIFEST:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_MANIFEST), cap1);
            break;
        case LIMB_FW_ERR_SHA:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_SHA), cap1);
            break;
        case LIMB_FW_ERR_ZIP:
            StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_ERR_ZIP), st->detail);
            break;
        case LIMB_FW_ERR_DISK:
            lstrcpynW(line1, limb_str(LIMB_S_UPD_ERR_DISK), cap1);
            break;
        case LIMB_FW_ERR_APPLY:
            StringCchPrintfW(line1, (size_t)cap1, limb_str(LIMB_S_UPD_ERR_APPLY),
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

/* The notes box, shared by the painter and the layout. */
static void notes_rect(const RECT *rc, RECT *box) {
    int bottom = rc->bottom - S(BTN_H + BTN_BOTTOM + 8);
    box->left = S(MARGIN);
    box->top = S(NOTES_TOP);
    box->right = rc->right - S(MARGIN);
    box->bottom = bottom;
    if (box->bottom < box->top + S(NOTES_MIN_H)) box->bottom = box->top + S(NOTES_MIN_H);
}

static void paint_notes(HDC dc, const RECT *box, const wchar_t *notes) {
    static wchar_t clean[4096];
    sanitize_notes(notes, clean, 4096);

    FillRect(dc, box, g_brush_notes);
    HGDIOBJ old_pen = SelectObject(dc, g_pen_hairline);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, box->left, box->top, box->right, box->bottom);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);

    RECT inner = *box;
    inner.left += S(10);
    inner.top += S(8);
    inner.right -= S(14);
    inner.bottom -= S(8);

    int box_h = inner.bottom - inner.top;
    int content_h = box_h;
    if (clean[0]) {
        HGDIOBJ old = SelectObject(dc, g_font_small);
        RECT measure = inner;
        measure.bottom = 0;
        DrawTextW(dc, clean, -1, &measure, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        content_h = measure.bottom - measure.top + S(2);
        SelectObject(dc, old);
    }

    int max_scroll = content_h - box_h;
    if (max_scroll < 0) max_scroll = 0;
    if (g_notes_scroll > max_scroll) g_notes_scroll = max_scroll;
    if (g_notes_scroll < 0) g_notes_scroll = 0;

    int saved = SaveDC(dc);
    IntersectClipRect(dc, inner.left, inner.top, inner.right, inner.bottom);
    RECT text = inner;
    text.top -= g_notes_scroll;
    text.bottom = text.top + content_h + S(3600);
    draw_text(dc, g_font_small, RGB(0x9A, 0xA0, 0xAB), &text, DT_WORDBREAK | DT_NOPREFIX, clean);
    RestoreDC(dc, saved);

    /* thin scroll indicator when the text overflows */
    if (max_scroll > 0) {
        RECT track = *box;
        track.left = track.right - S(6);
        track.top += S(4);
        track.bottom -= S(4);
        FillRect(dc, &track, g_brush_track);

        int track_h = track.bottom - track.top;
        int thumb_h = (int)(((long long)track_h * box_h) / content_h);
        if (thumb_h < S(20)) thumb_h = S(20);
        int thumb_y = track.top;
        if (max_scroll > 0)
            thumb_y += (int)(((long long)(track_h - thumb_h) * g_notes_scroll) / max_scroll);

        RECT thumb = track;
        thumb.top = thumb_y;
        thumb.bottom = thumb_y + thumb_h;
        FillRect(dc, &thumb, g_brush_fill);
    }
}

/* FNV-1a over UTF-16: the notes text is up to 4096 wide chars and is only compared for
 * "did it change", so a hash keeps the per-tick cost constant. */
static unsigned hash_text(const wchar_t *text) {
    unsigned h = 2166136261u;
    if (!text) return h;
    for (const wchar_t *p = text; *p; p++) {
        h ^= (unsigned)(*p & 0xFFFF);
        h *= 16777619u;
    }
    return h;
}

static int is_busy(const limb_fw_state *st) {
    return st->phase == LIMB_FW_CHECKING || st->phase == LIMB_FW_DOWNLOADING
           || st->phase == LIMB_FW_EXTRACTING || st->phase == LIMB_FW_VERIFYING;
}

/* One place decides what the progress bar shows: the paint and the "did anything change"
 * comparison must not drift apart, or the bar freezes at a value nobody redraws. */
static int percent_of(const limb_fw_state *st) {
    int percent = st->percent;
    if (st->phase == LIMB_FW_DOWNLOADING && percent < 0) percent = 0;
    if (st->phase == LIMB_FW_EXTRACTING && st->count > 0)
        percent = (int)(((long long)(st->index + 1) * 100) / st->count);
    if (st->phase == LIMB_FW_VERIFYING && st->count > 0)
        percent = (int)(((long long)st->index * 100) / st->count);
    if (st->phase == LIMB_FW_STAGED) percent = 100;
    if ((st->phase == LIMB_FW_LATEST || st->phase == LIMB_FW_ERROR) && percent < 0) percent = 0;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return percent;
}

/* Everything paint() and layout_buttons() read, in one comparable string. */
static void paint_key(const limb_fw_state *st, const RECT *rc, wchar_t *out, size_t cap) {
    StringCchPrintfW(out, cap, TEXT("%d|%d|%d|%u|%u|%u|%d|%d|%d|%s"), (int)st->phase,
                     (int)st->error, percent_of(st), hash_text(st->notes), hash_text(st->notes_url),
                     hash_text(st->manual_url), g_notes_scroll, (int)rc->right, (int)rc->bottom,
                     st->current);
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
              &(RECT){S(MARGIN), S(16), rc.right - S(24), S(46)}, DT_LEFT | DT_SINGLELINE,
              limb_str(LIMB_S_UPD_TITLE));

    limb_fw_state st;
    limbus_fw_snapshot(&st);

    wchar_t current[128];
    StringCchPrintfW(current, STR_LEN(current), limb_str(LIMB_S_UPD_CURRENT), st.current);
    draw_text(dc, g_font_small, RGB(0x6E, 0x74, 0x80),
              &(RECT){S(MARGIN), S(48), rc.right - S(24), S(66)}, DT_LEFT | DT_SINGLELINE, current);

    wchar_t line1[512], line2[256];
    status_text(&st, line1, 512, line2, 256);

    draw_text(dc, g_font_body, RGB(0xD8, 0xDA, 0xE0),
              &(RECT){S(MARGIN), S(78), rc.right - S(24), S(108)}, DT_LEFT | DT_WORDBREAK, line1);
    if (line2[0])
        draw_text(dc, g_font_small, RGB(0x8A, 0x8F, 0x98),
                  &(RECT){S(MARGIN), S(110), rc.right - S(24), S(128)}, DT_LEFT | DT_SINGLELINE,
                  line2);

    /* progress track + fill */
    RECT track = {S(MARGIN), S(136), rc.right - S(MARGIN), S(142)};
    FillRect(dc, &track, g_brush_track);

    int percent = percent_of(&st);

    if (percent > 0) {
        RECT fill = track;
        fill.right = track.left + (int)(((long long)(track.right - track.left) * percent) / 100);
        FillRect(dc, &fill, g_brush_fill);
    }

    if (st.notes[0]) {
        RECT box;
        notes_rect(&rc, &box);
        paint_notes(dc, &box, st.notes);
    }

    EndPaint(hwnd, &ps);
}

/* ---- buttons ---- */

typedef struct {
    int id;
    const wchar_t *text;
} ui_button;

/* Places the visible buttons right-to-left across the client width. */
static void layout_buttons(HWND hwnd) {
    limb_fw_state st;
    limbus_fw_snapshot(&st);

    RECT rc;
    GetClientRect(hwnd, &rc);

    int busy = st.phase == LIMB_FW_CHECKING || st.phase == LIMB_FW_DOWNLOADING
               || st.phase == LIMB_FW_EXTRACTING || st.phase == LIMB_FW_VERIFYING;
    int applied = st.phase == LIMB_FW_STAGED
                  || (st.phase == LIMB_FW_ERROR && st.error == LIMB_FW_ERR_APPLY);
    int available = st.phase == LIMB_FW_AVAILABLE;

    ui_button items[BUTTON_IDS];
    int n = 0;

    items[n].id = IDB_SECONDARY;
    items[n++].text = (!busy && available) ? limb_str(LIMB_S_UPD_BTN_LATER) : NULL;

    items[n].id = IDB_PRIMARY;
    items[n++].text = busy ? limb_str(LIMB_S_UPD_BTN_CANCEL)
                           : applied ? limb_str(LIMB_S_UPD_BTN_RESTART)
                                     : (available ? limb_str(LIMB_S_UPD_BTN_UPDATE)
                                                  : limb_str(LIMB_S_UPD_BTN_CLOSE));

    items[n].id = IDB_RETRY;
    items[n++].text = (st.phase == LIMB_FW_ERROR && st.error != LIMB_FW_ERR_APPLY)
                          ? limb_str(LIMB_S_UPD_BTN_RETRY)
                          : NULL;

    items[n].id = IDB_SKIP;
    items[n++].text = available ? limb_str(LIMB_S_UPD_BTN_IGNORE) : NULL;

    items[n].id = IDB_NOTES;
    items[n++].text = (available && st.notes_url[0]) ? limb_str(LIMB_S_UPD_BTN_NOTES) : NULL;

    items[n].id = IDB_MANUAL;
    items[n++].text = ((available || st.phase == LIMB_FW_ERROR) && st.manual_url[0])
                          ? limb_str(LIMB_S_UPD_BTN_MANUAL)
                          : NULL;

    /* the width depends on how many rows are visible, so count them first */
    int visible = 0;
    for (int i = 0; i < n; i++)
        if (items[i].text && items[i].text[0]) visible++;
    if (visible == 0) return;

    int avail = (rc.right - S(MARGIN)) - S(MARGIN);
    int bw = (avail - S(BTN_GAP) * (visible - 1)) / visible;
    if (bw > S(120)) bw = S(120);
    if (bw < S(64)) bw = S(64);

    int y = rc.bottom - S(BTN_H) - S(BTN_BOTTOM);
    int x = rc.right - S(MARGIN) - bw;

    for (int i = 0; i < n; i++) {
        HWND button = GetDlgItem(hwnd, items[i].id);
        if (!button) continue;

        ui_button_cache *cache = &g_btn_cache[i];

        if (!items[i].text || !items[i].text[0]) {
            if (IsWindowVisible(button)) {
                ShowWindow(button, SW_HIDE);
                cache->text = NULL;
            }
            continue;
        }

        /* MoveWindow(..., TRUE) repaints the child even when nothing moved, and these are the
         * light native buttons on a dark dialog - that is the flicker people see. */
        if (cache->text != items[i].text) {
            SetWindowTextW(button, items[i].text);
            cache->text = items[i].text;
        }
        if (cache->x != x || cache->y != y || cache->w != bw || cache->h != S(BTN_H)) {
            MoveWindow(button, x, y, bw, S(BTN_H), TRUE);
            cache->x = x;
            cache->y = y;
            cache->w = bw;
            cache->h = S(BTN_H);
        }
        if (!IsWindowVisible(button)) ShowWindow(button, SW_SHOW);
        x -= bw + S(BTN_GAP);
    }
}

/* The window grows when there are notes to read and shrinks when there are not. */
static void ensure_size(HWND hwnd) {
    limb_fw_state st;
    limbus_fw_snapshot(&st);

    RECT client;
    GetClientRect(hwnd, &client);
    int want = st.notes[0] ? S(UI_H_NOTES) : S(UI_H_PLAIN);
    if (client.bottom == want) return;

    RECT wr;
    GetWindowRect(hwnd, &wr);
    SetWindowPos(hwnd, NULL, wr.left, wr.top, wr.right - wr.left, want + g_chrome_h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    g_notes_scroll = 0;
    InvalidateRect(hwnd, NULL, TRUE);
}

/* ---- window procedure ---- */

static void close_window(void) {
    if (g_hwnd) DestroyWindow(g_hwnd);
}

static LRESULT CALLBACK update_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;

        const int ids[BUTTON_IDS] = {IDB_PRIMARY, IDB_SECONDARY, IDB_SKIP,
                                     IDB_NOTES,   IDB_MANUAL,    IDB_RETRY};
        for (int i = 0; i < BUTTON_IDS; i++) {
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

    case WM_MOUSEWHEEL: {
        limb_fw_state st;
        limbus_fw_snapshot(&st);
        if (st.notes[0]) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            g_notes_scroll -= (delta / WHEEL_DELTA) * S(48);
            if (g_notes_scroll < 0) g_notes_scroll = 0;
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;
    }

    case WM_TIMER: {
        limb_fw_state st;
        limbus_fw_snapshot(&st);

        RECT rc;
        GetClientRect(hwnd, &rc);

        wchar_t key[192];
        paint_key(&st, &rc, key, STR_LEN(key));
        if (lstrcmpW(key, g_painted) != 0) {
            lstrcpynW(g_painted, key, (int)STR_LEN(g_painted));
            ensure_size(hwnd);   /* may resize, which invalidates on its own */
            layout_buttons(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
        }

        /* A settled window still needs a heartbeat (the apply helper can move the state on its
         * own), but 1 Hz with no repaint is free, while a running download wants 5 Hz. */
        SetTimer(hwnd, TIMER_ID, is_busy(&st) ? TIMER_MS : TIMER_IDLE_MS, NULL);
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
            if (st.notes_url[0])
                ShellExecuteW(NULL, TEXT("open"), st.notes_url, NULL, NULL, SW_SHOWNORMAL);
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
    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    g_scale = limb_ui_scale(dpi_x);

    g_font_title = make_font(14, FW_SEMIBOLD, dpi_y);
    g_font_body = make_font(10, FW_NORMAL, dpi_y);
    g_font_small = make_font(9, FW_NORMAL, dpi_y);

    g_brush_bg = CreateSolidBrush(RGB(0x14, 0x16, 0x1B));
    g_brush_track = CreateSolidBrush(RGB(0x1C, 0x1F, 0x26));
    g_brush_fill = CreateSolidBrush(RGB(0xA3, 0x2B, 0x25));
    g_brush_accent_bar = CreateSolidBrush(RGB(0xC0, 0x39, 0x2B));
    g_brush_notes = CreateSolidBrush(RGB(0x11, 0x13, 0x18));
    g_pen_hairline = CreatePen(PS_SOLID, 1, RGB(0x2A, 0x2E, 0x37));
}

static void free_resources(void) {
    if (g_font_title) DeleteObject(g_font_title);
    if (g_font_body) DeleteObject(g_font_body);
    if (g_font_small) DeleteObject(g_font_small);
    if (g_brush_bg) DeleteObject(g_brush_bg);
    if (g_brush_track) DeleteObject(g_brush_track);
    if (g_brush_fill) DeleteObject(g_brush_fill);
    if (g_brush_accent_bar) DeleteObject(g_brush_accent_bar);
    if (g_brush_notes) DeleteObject(g_brush_notes);
    if (g_pen_hairline) DeleteObject(g_pen_hairline);
    g_font_title = g_font_body = g_font_small = NULL;
    g_brush_bg = g_brush_track = g_brush_fill = g_brush_accent_bar = g_brush_notes = NULL;
    g_pen_hairline = NULL;
}

int limbus_update_window_is_open(void) { return g_open; }

void limbus_update_window_open(HWND owner, int manual) {
    if (g_open) return;

    g_notes_scroll = 0;
    g_painted[0] = 0;
    memset(g_btn_cache, 0, sizeof(g_btn_cache));

    /* a manual check must actually ask the server */
    if (manual) limbus_fw_check_now();

    limb_fw_state st;
    limbus_fw_snapshot(&st);

    init_resources();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = update_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = UPDATE_CLASS;
    RegisterClassExW(&wc);

    int client_w = S(UI_W);
    int client_h = st.notes[0] ? S(UI_H_NOTES) : S(UI_H_PLAIN);

    RECT owner_rect = {0};
    if (owner) GetWindowRect(owner, &owner_rect);
    int x = owner ? owner_rect.left + S(40) : 240;
    int y = owner ? owner_rect.top + S(40) : 240;

    /* Modal over the start page (it disables its owner), so the owner relation already keeps it
     * above the page; the topmost bit only decides whether it also covers other applications.
     * Same launcher.json flag as the page and the other dialogs. */
    HWND hwnd = CreateWindowExW(limbus_json_read_topmost() ? WS_EX_TOPMOST : 0, UPDATE_CLASS,
                                limb_str(LIMB_S_UPD_TITLE), WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y,
                                client_w, client_h, owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) {
        LOG("update window: CreateWindowEx failed (%lu)", GetLastError());
        free_resources();
        UnregisterClassW(UPDATE_CLASS, GetModuleHandleW(NULL));
        return;
    }

    /* grow by the caption/border chrome (CreateWindowEx sized a CLIENT rect would put the
     * button row under the frame), then keep the window inside the work area */
    RECT client;
    GetClientRect(hwnd, &client);
    g_chrome_w = client_w - (client.right - client.left);
    g_chrome_h = client_h - (client.bottom - client.top);

    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int outer_w = client_w + g_chrome_w;
    int outer_h = client_h + g_chrome_h;
    if (x + outer_w > work.right) x = work.right - outer_w;
    if (y + outer_h > work.bottom) y = work.bottom - outer_h;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    SetWindowPos(hwnd, NULL, x, y, outer_w, outer_h, SWP_NOZORDER | SWP_NOACTIVATE);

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
