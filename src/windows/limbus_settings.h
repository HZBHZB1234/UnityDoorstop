/*
 * limbus_settings.h — settings view for the PortableLethe start page.
 *
 * The view is drawn in the start page's own window (no second window): the page
 * switches to it, forwards messages while it is open, and switches back when
 * click / key / command returns 1.
 *
 * It edits PortableLethe/launcher.json in place: only the keys it owns are
 * rewritten, everything else in the file is preserved.
 */
#ifndef LIMBUS_SETTINGS_H
#define LIMBUS_SETTINGS_H

#include "../util/util.h"
#include "limbus_draw.h"
#include <windows.h>

/* Enter / leave the view. open() reads launcher.json and creates the native
 * edit fields; close() destroys them and releases the view's GDI objects. */
void limbus_settings_open(HWND host, LimbusCanvas *canvas);
void limbus_settings_close(HWND host);

void limbus_settings_paint(HWND host);
void limbus_settings_layout(HWND host);

void limbus_settings_mouse(HWND host, float x, float y);
void limbus_settings_mouseleave(HWND host);

int limbus_settings_cursor(float x, float y); /* 1 = hand over a control */
int limbus_settings_drag(float x, float y);   /* 1 = header area, drag the window */

/* Input. Each returns 1 when the view wants the page to switch back. */
int limbus_settings_click(HWND host, float x, float y);
int limbus_settings_key(HWND host, WPARAM key);
int limbus_settings_command(HWND host, WPARAM wp);

/* WM_CTLCOLOREDIT for the native text fields. */
HBRUSH limbus_settings_edit_brush(HDC dc);

#endif
