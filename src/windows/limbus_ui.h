/*
 * limbus_ui.h — the one DPI scale the native page and its dialogs share.
 *
 * Everything on the page is laid out in scaled pixels, so the multiplier has to come
 * from a single place: with plain integer division a 144 DPI screen (1.5x) would round
 * back down to 1x, while MulDiv keeps the fraction for the layouts and for the font
 * heights (-MulDiv(pt, dpi_y, 72)).
 *
 * GetDeviceCaps is read from ONE live DC and released afterwards — reading it after
 * ReleaseDC returns a DC that is no longer ours.
 */
#ifndef LIMBUS_UI_H
#define LIMBUS_UI_H

#include <windows.h>

/* DPI of the desktop the window opens on. */
static inline void limb_ui_dpi(int *dpi_x, int *dpi_y) {
    HDC dc = GetDC(NULL);
    if (dpi_x) *dpi_x = GetDeviceCaps(dc, LOGPIXELSX);
    if (dpi_y) *dpi_y = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
}

/* Layout multiplier: 2 (not 1) on a 144 DPI screen, clamped to what the layouts survive. */
static inline int limb_ui_scale(int dpi_x) {
    int scale = MulDiv(dpi_x, 1, 96);
    if (scale < 1) scale = 1;
    if (scale > 3) scale = 3;
    return scale;
}

#endif
