/*
 * limbus_update_ui.c — the framework update window.
 *
 * A dedicated top-level popup, modal over the start page (it disables its owner and runs
 * its own message loop): it only appears when there is really something to say — a new
 * version, an update in progress, or a failure — and renders the state machine of
 * limbus_update.h in the same Direct2D / DirectWrite look as the start page and the
 * settings view (limbus_draw / limbus_widgets / limbus_theme).
 *
 * The window has no system caption: like the start page it is a borderless popup with a
 * self-drawn header (icon + wordmark + subtitle + version pill + close button), drawn
 * buttons with hover states and a rounded release-notes card. All user-visible text comes
 * from limbus_i18n, so the window follows the UI language like the rest of the page.
 *
 * Sizing: client size is the outer size now (no caption), and the window grows when there
 * are release notes to read and shrinks when there are not.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_update_ui.h"

#include "limbus_draw.h"
#include "limbus_i18n.h"
#include "limbus_json.h"
#include "limbus_theme.h"
#include "limbus_update.h"
#include "limbus_widgets.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"
#include "limbus_ui.h"

#include <shellapi.h>
#include <windows.h>
#include <windowsx.h>

#define UPDATE_CLASS TEXT("PortableLetheUpdateClass")

#define IDB_PRIMARY 6001
#define IDB_SECONDARY 6002
#define IDB_SKIP 6003
#define IDB_NOTES 6004
#define IDB_MANUAL 6005
#define IDB_RETRY 6006
#define BUTTON_IDS 6

#define TIMER_ID 1
#define TIMER_MS 200    /* busy: progress moves, so keep polling */
#define TIMER_IDLE_MS 1000 /* settled: a heartbeat is enough, and nothing is repainted */

/* client geometry, in DIPs */
#define UI_W 560.0f
#define MARGIN 28.0f
#define HEADER_DRAG_H 76.0f
#define BTN_H 30.0f
#define BTN_GAP 8.0f
#define BTN_BOTTOM 14.0f
#define NOTES_TOP 200.0f
#define NOTES_MIN_H 90.0f
#define UI_H_NOTES 486.0f /* with a release-notes box */
#define UI_H_PLAIN 286.0f /* states without notes */

static HWND g_hwnd;
static LimbusCanvas *g_canvas;
static int g_open;
static int g_notes_scroll;
static int g_hover_btn;
static int g_hover_close;

/* What the last repaint drew: the poll compares these values and only touches the
 * window when one of them moved (no 5 Hz full repaints of a long notes layout). */
static wchar_t g_painted[192];

typedef struct {
    int id;
    const wchar_t *text; /* limb_str() pointers are stable per language */
} ui_button;

typedef struct {
    int id;
    const wchar_t *text;
    float x, y, w, h;
} ui_button_box;

/* ---- painting helpers ---- */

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

static void paint_notes(float bx, float by, float bw, float bh, const wchar_t *notes) {
    static wchar_t clean[4096];
    sanitize_notes(notes, clean, 4096);

    draw_fill_rr(bx, by, bw, bh, LX_RADIUS_CTRL, LX_SURFACE_SOFT);
    draw_stroke_rr(bx, by, bw, bh, LX_RADIUS_CTRL, 1.0f, LX_BORDER_SOFT);

    float ix = bx + 14.0f;
    float iy = by + 12.0f;
    float iw = bw - 36.0f; /* room for the scroll indicator on the right */
    float ih = bh - 24.0f;
    if (ih < 10.0f) ih = 10.0f;

    float content_h = clean[0] ? draw_measure_block(LX_TXT_NOTES, clean, iw) + 2.0f : 0.0f;
    float max_scroll = content_h - ih;
    if (max_scroll < 0.0f) max_scroll = 0.0f;
    if ((float)g_notes_scroll > max_scroll) g_notes_scroll = (int)max_scroll;
    if (g_notes_scroll < 0) g_notes_scroll = 0;

    draw_clip_push(ix, iy, iw, ih);
    draw_text(LX_TXT_NOTES, clean, ix, iy - (float)g_notes_scroll, iw,
              content_h + 4.0f, LX_TEXT_SUB);
    draw_clip_pop();

    /* thin scroll indicator when the text overflows */
    if (max_scroll > 0.0f) {
        float tx = bx + bw - 12.0f;
        float ty = by + 10.0f;
        float th = bh - 20.0f;
        draw_fill_rr(tx, ty, 4.0f, th, 2.0f, LX_SURFACE_HOT);
        float thumb_h = th * ih / content_h;
        if (thumb_h < 20.0f) thumb_h = 20.0f;
        float thumb_y = ty + (th - thumb_h) * (float)g_notes_scroll / max_scroll;
        draw_fill_rr(tx, thumb_y, 4.0f, thumb_h, 2.0f, LX_TEXT_MUTED);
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

/* Everything paint() reads, in one comparable string. */
static void paint_key(const limb_fw_state *st, const RECT *rc, wchar_t *out, size_t cap) {
    StringCchPrintfW(out, cap, TEXT("%d|%d|%d|%u|%u|%u|%d|%d|%d|%s"), (int)st->phase,
                     (int)st->error, percent_of(st), hash_text(st->notes), hash_text(st->notes_url),
                     hash_text(st->manual_url), g_notes_scroll, (int)rc->right, (int)rc->bottom,
                     st->current);
}

static void build_buttons(const limb_fw_state *st, ui_button *items) {
    int n = 0;
    int busy = is_busy(st);
    int applied = st->phase == LIMB_FW_STAGED
                  || (st->phase == LIMB_FW_ERROR && st->error == LIMB_FW_ERR_APPLY);
    int available = st->phase == LIMB_FW_AVAILABLE;

    /* same order as before: the rightmost is the secondary ("later"), next to it the
     * primary, then the rest to the left (notes / manual / ignore / retry) */
    items[n].id = IDB_SECONDARY;
    items[n++].text = (!busy && available) ? limb_str(LIMB_S_UPD_BTN_LATER) : NULL;

    items[n].id = IDB_PRIMARY;
    items[n++].text = busy ? limb_str(LIMB_S_UPD_BTN_CANCEL)
                           : applied ? limb_str(LIMB_S_UPD_BTN_RESTART)
                                     : (available ? limb_str(LIMB_S_UPD_BTN_UPDATE)
                                                  : limb_str(LIMB_S_UPD_BTN_CLOSE));

    items[n].id = IDB_RETRY;
    items[n++].text = (st->phase == LIMB_FW_ERROR && st->error != LIMB_FW_ERR_APPLY)
                          ? limb_str(LIMB_S_UPD_BTN_RETRY)
                          : NULL;

    items[n].id = IDB_SKIP;
    items[n++].text = available ? limb_str(LIMB_S_UPD_BTN_IGNORE) : NULL;

    items[n].id = IDB_NOTES;
    items[n++].text = (available && st->notes_url[0]) ? limb_str(LIMB_S_UPD_BTN_NOTES) : NULL;

    items[n].id = IDB_MANUAL;
    items[n++].text = ((available || st->phase == LIMB_FW_ERROR) && st->manual_url[0])
                          ? limb_str(LIMB_S_UPD_BTN_MANUAL)
                          : NULL;
    (void)n;
}

/* Places the visible buttons right-to-left across the client width, in DIPs. */
static int layout_buttons(const limb_fw_state *st, float width, float height,
                          ui_button_box *boxes) {
    ui_button items[BUTTON_IDS];
    build_buttons(st, items);

    int visible = 0;
    for (int i = 0; i < BUTTON_IDS; i++)
        if (items[i].text && items[i].text[0]) visible++;
    if (visible == 0) return 0;

    float avail = (width - MARGIN) - MARGIN;
    float bw = (avail - BTN_GAP * (float)(visible - 1)) / (float)visible;
    if (bw > 120.0f) bw = 120.0f;
    if (bw < 64.0f) bw = 64.0f;

    float y = height - BTN_H - BTN_BOTTOM;
    float x = width - MARGIN - bw;

    int count = 0;
    for (int i = 0; i < BUTTON_IDS; i++) {
        if (!items[i].text || !items[i].text[0]) continue;
        boxes[count].id = items[i].id;
        boxes[count].text = items[i].text;
        boxes[count].x = x;
        boxes[count].y = y;
        boxes[count].w = bw;
        boxes[count].h = BTN_H;
        count++;
        x -= bw + BTN_GAP;
    }
    return count;
}

static void paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);

    canvas_use(g_canvas);
    if (!g_canvas || !draw_begin()) {
        EndPaint(hwnd, &ps);
        return;
    }

    float w = draw_width();
    float h = draw_height();

    limb_fw_state st;
    limbus_fw_snapshot(&st);

    wchar_t version[64];
    StringCchPrintfW(version, STR_LEN(version), TEXT("v%s"), limbus_fw_version());
    widget_header(limb_str(LIMB_S_UPD_TITLE), version, 0, g_hover_close,
                  WIDGET_HEADER_CLOSE | WIDGET_HEADER_VERSION);

    wchar_t current[128];
    StringCchPrintfW(current, STR_LEN(current), limb_str(LIMB_S_UPD_CURRENT), st.current);
    draw_text(LX_TXT_SMALL, current, MARGIN, 90.0f, w - MARGIN * 2.0f, 18.0f, LX_TEXT_MUTED);

    wchar_t line1[512], line2[256];
    status_text(&st, line1, 512, line2, 256);

    draw_text(LX_TXT_STATUS, line1, MARGIN, 112.0f, w - MARGIN * 2.0f, 46.0f, LX_TEXT);
    if (line2[0])
        draw_text(LX_TXT_SMALL, line2, MARGIN, 160.0f, w - MARGIN * 2.0f, 18.0f, LX_TEXT_SUB);

    widget_progress(MARGIN, 184.0f, w - MARGIN * 2.0f, 5.0f, percent_of(&st));

    if (st.notes[0]) {
        float box_h = h - BTN_BOTTOM - BTN_H - 10.0f - NOTES_TOP;
        if (box_h < NOTES_MIN_H) box_h = NOTES_MIN_H;
        paint_notes(MARGIN, NOTES_TOP, w - MARGIN * 2.0f, box_h, st.notes);
    }

    ui_button_box boxes[BUTTON_IDS];
    int count = layout_buttons(&st, w, h, boxes);
    for (int i = 0; i < count; i++) {
        widget_button(boxes[i].x, boxes[i].y, boxes[i].w, boxes[i].h, boxes[i].text,
                      boxes[i].id == IDB_PRIMARY ? WIDGET_BTN_PRIMARY : WIDGET_BTN_SECONDARY,
                      boxes[i].id == g_hover_btn, 0);
    }

    draw_end();
    EndPaint(hwnd, &ps);
}

/* The window grows when there are notes to read and shrinks when there are not. */
static void ensure_size(HWND hwnd) {
    limb_fw_state st;
    limbus_fw_snapshot(&st);

    RECT client;
    GetClientRect(hwnd, &client);
    float dpi = draw_dpi();
    int want = (int)((st.notes[0] ? UI_H_NOTES : UI_H_PLAIN) * dpi / 96.0f + 0.5f);
    if (client.bottom == want) return;

    RECT wr;
    GetWindowRect(hwnd, &wr);
    int x = wr.left, y = wr.top;
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (y + want > work.bottom) y = work.bottom - want;
    if (y < work.top) y = work.top;
    SetWindowPos(hwnd, NULL, x, y, wr.right - wr.left, want, SWP_NOZORDER | SWP_NOACTIVATE);
    g_notes_scroll = 0;
    InvalidateRect(hwnd, NULL, FALSE);
}

/* ---- window procedure ---- */

static void close_window(void) {
    if (g_hwnd) DestroyWindow(g_hwnd);
}

static void run_action(HWND hwnd, int id) {
    limb_fw_state st;
    limbus_fw_snapshot(&st);

    if (id == IDB_PRIMARY) {
        if (is_busy(&st)) {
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
    (void)hwnd;
}

static int button_at(float x, float y) {
    limb_fw_state st;
    limbus_fw_snapshot(&st);
    ui_button_box boxes[BUTTON_IDS];
    int count = layout_buttons(&st, draw_width(), draw_height(), boxes);
    for (int i = 0; i < count; i++) {
        if (x >= boxes[i].x && x <= boxes[i].x + boxes[i].w && y >= boxes[i].y &&
            y <= boxes[i].y + boxes[i].h)
            return boxes[i].id;
    }
    return 0;
}

static void mouse_to_dip(LPARAM lp, float *x, float *y) {
    float scale = draw_dpi() / 96.0f;
    *x = (float)GET_X_LPARAM(lp) / scale;
    *y = (float)GET_Y_LPARAM(lp) / scale;
}

static LRESULT CALLBACK update_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    canvas_use(g_canvas);
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_hover_btn = 0;
        g_hover_close = 0;
        SetTimer(hwnd, TIMER_ID, TIMER_MS, NULL);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        paint(hwnd);
        return 0;

    case WM_MOUSEMOVE: {
        float x, y;
        mouse_to_dip(lp, &x, &y);
        int btn = button_at(x, y);
        int close = widget_header_hit(x, y, draw_width(),
                                      WIDGET_HEADER_CLOSE | WIDGET_HEADER_VERSION) == 2;
        int changed = 0;
        if (btn != g_hover_btn) {
            g_hover_btn = btn;
            changed = 1;
        }
        if (close != g_hover_close) {
            g_hover_close = close;
            changed = 1;
        }
        if (changed) InvalidateRect(hwnd, NULL, FALSE);
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
        return 0;
    }

    case WM_MOUSELEAVE:
        if (g_hover_btn || g_hover_close) {
            g_hover_btn = 0;
            g_hover_close = 0;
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
        int hand = button_at(x, y) != 0 ||
                   widget_header_hit(x, y, draw_width(),
                                     WIDGET_HEADER_CLOSE | WIDGET_HEADER_VERSION) == 2;
        SetCursor(LoadCursorW(NULL, hand ? IDC_HAND : IDC_ARROW));
        return TRUE;
    }

    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        float scale = draw_dpi() / 96.0f;
        float x = (float)pt.x / scale;
        float y = (float)pt.y / scale;
        if (y >= 0.0f && y <= HEADER_DRAG_H &&
            widget_header_hit(x, y, draw_width(),
                              WIDGET_HEADER_CLOSE | WIDGET_HEADER_VERSION) == 0)
            return HTCAPTION;
        return HTCLIENT;
    }

    case WM_LBUTTONDOWN: {
        float x, y;
        mouse_to_dip(lp, &x, &y);
        if (widget_header_hit(x, y, draw_width(),
                              WIDGET_HEADER_CLOSE | WIDGET_HEADER_VERSION) == 2) {
            limbus_fw_dismiss();
            close_window();
            return 0;
        }
        int id = button_at(x, y);
        if (id) run_action(hwnd, id);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        limb_fw_state st;
        limbus_fw_snapshot(&st);
        if (st.notes[0]) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            g_notes_scroll -= (delta / WHEEL_DELTA) * 48;
            if (g_notes_scroll < 0) g_notes_scroll = 0;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_KEYDOWN: {
        if (wp == VK_ESCAPE) {
            limbus_fw_dismiss();
            close_window();
            return 0;
        }
        if (wp == VK_RETURN || wp == VK_SPACE) {
            run_action(hwnd, IDB_PRIMARY);
            return 0;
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
            ensure_size(hwnd); /* may resize, which invalidates on its own */
            InvalidateRect(hwnd, NULL, FALSE);
        }

        /* A settled window still needs a heartbeat (the apply helper can move the state on its
         * own), but 1 Hz with no repaint is free, while a running download wants 5 Hz. */
        SetTimer(hwnd, TIMER_ID, is_busy(&st) ? TIMER_MS : TIMER_IDLE_MS, NULL);
        return 0;
    }

    case WM_SIZE:
        if (g_canvas) canvas_resize(g_canvas);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_DPICHANGED: {
        RECT *suggested = (RECT *)lp;
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (g_canvas) canvas_resize(g_canvas);
        InvalidateRect(hwnd, NULL, FALSE);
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

int limbus_update_window_is_open(void) { return g_open; }

void limbus_update_window_open(HWND owner, int manual) {
    if (g_open) return;

    g_notes_scroll = 0;
    g_hover_btn = 0;
    g_hover_close = 0;
    g_painted[0] = 0;

    /* a manual check must actually ask the server */
    if (manual) limbus_fw_check_now();

    limb_fw_state st;
    limbus_fw_snapshot(&st);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = update_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = UPDATE_CLASS;
    RegisterClassExW(&wc);

    int dpi_x = 0, dpi_y = 0;
    limb_ui_dpi(&dpi_x, &dpi_y);
    int client_w = MulDiv((int)UI_W, dpi_x, 96);
    int client_h = MulDiv((int)(st.notes[0] ? UI_H_NOTES : UI_H_PLAIN), dpi_y, 96);

    RECT owner_rect = {0};
    if (owner) GetWindowRect(owner, &owner_rect);
    int x = owner ? owner_rect.left + MulDiv(40, dpi_x, 96) : 240;
    int y = owner ? owner_rect.top + MulDiv(40, dpi_y, 96) : 240;

    /* Modal over the start page (it disables its owner), so the owner relation already keeps it
     * above the page; the topmost bit only decides whether it also covers other applications.
     * Same launcher.json flag as the page and the other dialogs. */
    HWND hwnd = CreateWindowExW(limbus_json_read_topmost() ? WS_EX_TOPMOST : 0, UPDATE_CLASS,
                                limb_str(LIMB_S_UPD_TITLE), WS_POPUP, x, y, client_w, client_h,
                                owner, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) {
        LOG("update window: CreateWindowEx failed (%lu)", GetLastError());
        UnregisterClassW(UPDATE_CLASS, GetModuleHandleW(NULL));
        return;
    }
    widget_modern_window(hwnd);

    /* keep the window inside the work area */
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (x + client_w > work.right) x = work.right - client_w;
    if (y + client_h > work.bottom) y = work.bottom - client_h;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    SetWindowPos(hwnd, NULL, x, y, client_w, client_h, SWP_NOZORDER | SWP_NOACTIVATE);

    wchar_t icon_path[MAX_PATH];
    if (!widget_find_icon_path(icon_path, MAX_PATH)) icon_path[0] = 0;
    g_canvas = canvas_create(hwnd, icon_path);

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
    canvas_destroy(g_canvas);
    g_canvas = NULL;
    UnregisterClassW(UPDATE_CLASS, GetModuleHandleW(NULL));
}
