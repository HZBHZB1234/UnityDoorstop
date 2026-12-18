/*
 * limbus_widgets.h — shared Direct2D widgets for the launcher windows.
 *
 * The start page, settings view, update window and save dashboard all use the
 * same header, buttons, fields, toggles and progress bar so the four surfaces
 * read as one product. Every helper draws on the canvas selected with
 * canvas_use() (limbus_draw.h).
 */
#ifndef LIMBUS_WIDGETS_H
#define LIMBUS_WIDGETS_H

#include "limbus_draw.h"

/* header composition flags */
#define WIDGET_HEADER_BACK     1
#define WIDGET_HEADER_SETTINGS 2
#define WIDGET_HEADER_CLOSE    4
#define WIDGET_HEADER_VERSION  8

#define WIDGET_BTN_SECONDARY 0
#define WIDGET_BTN_PRIMARY   1

/* positions of the two right-side header buttons (same math everywhere) */
float widget_header_close_x(float w);
float widget_header_second_x(float w);

/* 0 = nothing, 1 = second button (back / settings), 2 = close */
int widget_header_hit(float x, float y, float w, int flags);

/* icon + wordmark + subtitle + optional version pill + right-side buttons */
void widget_header(const wchar_t *subtitle, const wchar_t *version,
                   int hover_second, int hover_close, int flags);

/* DWM dark-mode / rounded-corner / border-colour attributes for a popup window */
void widget_modern_window(HWND hwnd);

/* icon.ico next to the module, else PortableLethe\icon.ico next to it */
int widget_find_icon_path(wchar_t *out, int cap);

void widget_close_icon(float cx, float cy, D2D1_COLOR_F color);
void widget_back_icon(float cx, float cy, D2D1_COLOR_F color);
void widget_chevron(float cx, float cy, D2D1_COLOR_F color);
void widget_sliders(float cx, float cy, D2D1_COLOR_F color);

void widget_button(float x, float y, float w, float h, const wchar_t *text,
                   int primary, int hot, int disabled);
void widget_field(float x, float y, float w, float h, const wchar_t *text,
                  int chevron);
void widget_toggle(float x, float y, int on);
void widget_progress(float x, float y, float w, float h, int percent);

#endif
