/*
 * limbus_widgets.c — shared Direct2D widgets for the launcher windows.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_widgets.h"

#include "limbus_i18n.h"
#include "limbus_str.h"
#include "limbus_theme.h"

#include "../crt.h"

void widget_modern_window(HWND hwnd) {
    if (!hwnd) return;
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

float widget_header_close_x(float w) { return w - LX_MARGIN - 32.0f; }

float widget_header_second_x(float w) {
    return widget_header_close_x(w) - 8.0f - 32.0f;
}

int widget_find_icon_path(wchar_t *out, int cap) {
    if (!out || cap <= 0) return 0;
    if (!GetModuleFileNameW(NULL, out, (DWORD)cap)) return 0;
    int len = lstrlenW(out);
    while (len > 0 && out[len - 1] != L'\\' && out[len - 1] != L'/') len--;
    if (len <= 0) return 0;

    lstrcpynW(out + len, TEXT("icon.ico"), cap - len);
    if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return 1;

    lstrcpynW(out + len, TEXT("PortableLethe\\icon.ico"), cap - len);
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

int widget_header_hit(float x, float y, float w, int flags) {
    if (y < 32.0f || y > 64.0f) return 0;
    float close_x = widget_header_close_x(w);
    float second_x = widget_header_second_x(w);
    if ((flags & (WIDGET_HEADER_BACK | WIDGET_HEADER_SETTINGS)) && x >= second_x &&
        x <= second_x + 32.0f)
        return 1;
    if ((flags & WIDGET_HEADER_CLOSE) && x >= close_x && x <= close_x + 32.0f) return 2;
    return 0;
}

void widget_close_icon(float cx, float cy, D2D1_COLOR_F color) {
    draw_line(cx - 6.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f, 1.5f, color);
    draw_line(cx + 6.0f, cy - 6.0f, cx - 6.0f, cy + 6.0f, 1.5f, color);
}

void widget_back_icon(float cx, float cy, D2D1_COLOR_F color) {
    draw_line(cx + 4.0f, cy - 6.0f, cx - 2.0f, cy, 1.6f, color);
    draw_line(cx - 2.0f, cy, cx + 4.0f, cy + 6.0f, 1.6f, color);
}

void widget_chevron(float cx, float cy, D2D1_COLOR_F color) {
    draw_line(cx - 3.0f, cy - 4.0f, cx + 1.0f, cy, 1.4f, color);
    draw_line(cx + 1.0f, cy, cx - 3.0f, cy + 4.0f, 1.4f, color);
}

void widget_sliders(float cx, float cy, D2D1_COLOR_F color) {
    for (int i = 0; i < 3; i++) {
        float y = cy - 6.0f + (float)i * 6.0f;
        float knob = cx - 5.0f + (float)i * 5.0f;
        draw_line(cx - 9.0f, y, cx + 9.0f, y, 1.4f, color);
        draw_circle(knob, y, 2.2f, LX_BG_TOP, color, 1.4f);
    }
}

void widget_header(const wchar_t *subtitle, const wchar_t *version,
                   int hover_second, int hover_close, int flags) {
    float w = draw_width();

    draw_icon(LX_MARGIN, 18.0f, 52.0f);
    draw_text(LX_TXT_WORDMARK, limb_str(LIMB_S_PAGE_SUBTITLE), 96.0f, 14.0f, 320.0f,
              30.0f, LX_TEXT);
    draw_text(LX_TXT_BODY, subtitle, 96.0f, 44.0f, 320.0f, 20.0f, LX_TEXT_SUB);

    float close_x = widget_header_close_x(w);
    float second_x = widget_header_second_x(w);
    int has_second = (flags & (WIDGET_HEADER_BACK | WIDGET_HEADER_SETTINGS)) != 0;

    if ((flags & WIDGET_HEADER_VERSION) && version && version[0]) {
        float anchor = has_second ? second_x : close_x;
        float pill_w = draw_measure_text(LX_TXT_VERSION_PILL, version) + 24.0f;
        if (pill_w < 58.0f) pill_w = 58.0f;
        float pill_x = anchor - 10.0f - pill_w;
        draw_fill_rr(pill_x, 35.0f, pill_w, 24.0f, LX_RADIUS_CTRL, LX_SURFACE_SOFT);
        draw_stroke_rr(pill_x, 35.0f, pill_w, 24.0f, LX_RADIUS_CTRL, 1.0f,
                       LX_BORDER_SOFT);
        draw_text(LX_TXT_VERSION_PILL, version, pill_x, 35.0f, pill_w, 24.0f,
                  LX_TEXT_MUTED);
    }

    if (has_second) {
        if (hover_second)
            draw_fill_rr(second_x, 32.0f, 32.0f, 32.0f, 10.0f, LX_SURFACE_HOT);
        if (flags & WIDGET_HEADER_BACK)
            widget_back_icon(second_x + 16.0f, 48.0f,
                             hover_second ? LX_TEXT : LX_TEXT_SUB);
        else
            widget_sliders(second_x + 16.0f, 48.0f,
                           hover_second ? LX_TEXT : LX_TEXT_SUB);
    }
    if (flags & WIDGET_HEADER_CLOSE) {
        if (hover_close)
            draw_fill_rr(close_x, 32.0f, 32.0f, 32.0f, 10.0f, LX_SURFACE_HOT);
        widget_close_icon(close_x + 16.0f, 48.0f,
                          hover_close ? LX_ACCENT_HOT : LX_TEXT_SUB);
    }
}

void widget_button(float x, float y, float w, float h, const wchar_t *text,
                   int primary, int hot, int disabled) {
    if (disabled) {
        draw_fill_rr(x, y, w, h, LX_RADIUS_CTRL, LX_SURFACE_SOFT);
        draw_stroke_rr(x, y, w, h, LX_RADIUS_CTRL, 1.0f, LX_BORDER_SOFT);
        draw_text(LX_TXT_BUTTON, text, x, y, w, h, LX_TEXT_MUTED);
        return;
    }
    if (primary) {
        draw_fill_rr(x, y, w, h, LX_RADIUS_CTRL, hot ? LX_ACCENT_HOT : LX_ACCENT);
        draw_text(LX_TXT_BUTTON, text, x, y, w, h, LX_ON_ACCENT);
    } else {
        draw_fill_rr(x, y, w, h, LX_RADIUS_CTRL, hot ? LX_SURFACE_HOT : LX_SURFACE_SOFT);
        draw_stroke_rr(x, y, w, h, LX_RADIUS_CTRL, 1.0f,
                       hot ? LX_BORDER : LX_BORDER_SOFT);
        draw_text(LX_TXT_BUTTON, text, x, y, w, h, hot ? LX_TEXT : LX_TEXT_SUB);
    }
}

void widget_field(float x, float y, float w, float h, const wchar_t *text,
                  int chevron) {
    draw_fill_rr(x, y, w, h, LX_RADIUS_CTRL, LX_SURFACE_SOFT);
    draw_stroke_rr(x, y, w, h, LX_RADIUS_CTRL, 1.0f, LX_BORDER_SOFT);
    if (text) draw_text(LX_TXT_ROW, text, x + 12.0f, y, w - 24.0f, h, LX_TEXT);
    if (chevron) widget_chevron(x + w - 16.0f, y + h * 0.5f, LX_TEXT_MUTED);
}

void widget_toggle(float x, float y, int on) {
    draw_fill_rr(x, y, 44.0f, 22.0f, LX_RADIUS_BADGE,
                 on ? LX_ACCENT : LX_SURFACE_HOT);
    draw_circle(x + (on ? 32.0f : 12.0f), y + 11.0f, 7.0f,
                on ? LX_ON_ACCENT : LX_TEXT_SUB, (D2D1_COLOR_F){0, 0, 0, 0}, 0.0f);
}

void widget_progress(float x, float y, float w, float h, int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    draw_fill_rr(x, y, w, h, h * 0.5f, LX_SURFACE_SOFT);
    draw_stroke_rr(x, y, w, h, h * 0.5f, 1.0f, LX_BORDER_SOFT);
    if (percent > 0) {
        float fw = w * (float)percent / 100.0f;
        if (fw < h) fw = h;
        draw_fill_rr(x, y, fw, h, h * 0.5f, LX_ACCENT);
    }
}
