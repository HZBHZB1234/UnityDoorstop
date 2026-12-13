/*
 * limbus_draw.h — thin Direct2D / DirectWrite layer for the launcher prototype.
 *
 * Everything below works in DIPs: the render target is told the window DPI, so the
 * same 720x400 design renders crisp at 100%, 125%, 150% and 200%.
 */
#ifndef LIMBUS_DRAW_H
#define LIMBUS_DRAW_H

#include <windows.h>
#include <d2d1.h>

typedef enum {
    LX_TXT_WORDMARK = 0,
    LX_TXT_HEADING,
    LX_TXT_CARD_TITLE,
    LX_TXT_BODY,
    LX_TXT_SMALL,
    LX_TXT_TINY,
    LX_TXT_BADGE,
    LX_TXT_KEY,
    LX_TXT_FOOTER,
    LX_TXT_VERSION,
    LX_TXT_VERSION_PILL,
    LX_TXT_ROW,
    LX_TXT_BUTTON,
    LX_TXT_COUNT
} LimbusTextRole;

int draw_init(HWND hwnd, const wchar_t *icon_path);
void draw_shutdown(void);
void draw_resize(HWND hwnd);

int draw_begin(void);   /* BeginDraw + background */
int draw_end(void);     /* EndDraw, recreates the target on device loss */

float draw_width(void);
float draw_height(void);
float draw_dpi(void);
HWND draw_target(void);

void draw_background(void);

void draw_fill_rr(float x, float y, float w, float h, float radius,
                  D2D1_COLOR_F color);
void draw_stroke_rr(float x, float y, float w, float h, float radius,
                    float thickness, D2D1_COLOR_F color);
void draw_fill_rect(float x, float y, float w, float h, D2D1_COLOR_F color);
void draw_line(float x1, float y1, float x2, float y2, float thickness,
               D2D1_COLOR_F color);
void draw_circle(float cx, float cy, float radius, D2D1_COLOR_F fill,
                 D2D1_COLOR_F stroke, float thickness);
void draw_text(LimbusTextRole role, const wchar_t *text, float x, float y,
               float w, float h, D2D1_COLOR_F color);
/* natural single-line width of text in a role, for content-sized chips */
float draw_measure_text(LimbusTextRole role, const wchar_t *text);
void draw_icon(float x, float y, float size);

#endif
