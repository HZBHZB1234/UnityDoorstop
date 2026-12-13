/*
 * limbus_theme.h — design tokens for the Direct2D launcher prototype.
 *
 * This is intentionally a separate layer: colours, spacing, radii and type sizes
 * live here so the page/settings code never hard-codes a magic number.
 *
 * The palette is a deep neutral gray (not blue-black) with the rose accent taken
 * from icon.ico. Every colour has an alpha channel because cards, badges and the
 * background glow are composited.
 */
#ifndef LIMBUS_THEME_H
#define LIMBUS_THEME_H

#include <d2d1.h>

#define LX_RGB(hex, alpha)                                                     \
    ((D2D1_COLOR_F){                                                           \
        (float)(((hex) >> 16) & 0xFF) / 255.0f,                                \
            (float)(((hex) >> 8) & 0xFF) / 255.0f,                             \
            (float)((hex) & 0xFF) / 255.0f, (float)(alpha)                     \
    })

/* background / “mask”: deliberately neutral dark gray */
#define LX_BG_TOP       LX_RGB(0x202226, 1.0f)
#define LX_BG_BOTTOM    LX_RGB(0x151619, 1.0f)
#define LX_BG_GLOW      LX_RGB(0xFFFFFF, 0.030f)
#define LX_BG_GLOW_END  LX_RGB(0xFFFFFF, 0.00f)

/* surfaces */
#define LX_SURFACE       LX_RGB(0x26282D, 1.0f)
#define LX_SURFACE_HOT   LX_RGB(0x2E3137, 1.0f)
#define LX_SURFACE_SOFT  LX_RGB(0x202226, 1.0f)
#define LX_SURFACE_TINT  LX_RGB(0x2B2222, 1.0f)
#define LX_SURFACE_TINT_HOT LX_RGB(0x362929, 1.0f)

/* lines */
#define LX_BORDER        LX_RGB(0x35383F, 1.0f)
#define LX_BORDER_SOFT   LX_RGB(0x2B2E34, 1.0f)
#define LX_BORDER_HOT    LX_RGB(0xB33A32, 1.0f)
/* cards use a neutral light gray border, not the accent */
#define LX_BORDER_CARD       LX_RGB(0x4A4F58, 1.0f)
#define LX_BORDER_CARD_HOT   LX_RGB(0x9AA1AC, 1.0f)

/* text */
#define LX_TEXT          LX_RGB(0xF2F3F5, 1.0f)
#define LX_TEXT_SUB      LX_RGB(0xA5A9B2, 1.0f)
#define LX_TEXT_MUTED    LX_RGB(0x717681, 1.0f)

/* accent (matches the rose in icon.ico) */
#define LX_ACCENT        LX_RGB(0xB33A32, 1.0f)
#define LX_ACCENT_HOT    LX_RGB(0xD0473D, 1.0f)
#define LX_ACCENT_SOFT   LX_RGB(0xB33A32, 0.16f)
#define LX_ACCENT_LINE   LX_RGB(0xB33A32, 0.55f)
#define LX_ON_ACCENT     LX_RGB(0xFBF7F6, 1.0f)

/* status */
#define LX_SUCCESS       LX_RGB(0x56B870, 1.0f)

/* layout / type scale (DIPs) */
#define LX_MARGIN        28.0f
#define LX_HEADER_H      64.0f
#define LX_CARD_TOP      112.0f
#define LX_CARD_H        184.0f
#define LX_CARD_GAP      16.0f
#define LX_RADIUS_CARD   18.0f
#define LX_RADIUS_TILE   14.0f
#define LX_RADIUS_CTRL   8.0f
#define LX_RADIUS_BADGE  6.0f
#define LX_RADIUS_PILL   999.0f

#define LX_FONT_TITLE    20.0f
#define LX_FONT_CARD     16.0f
#define LX_FONT_BODY     12.0f
#define LX_FONT_SMALL    11.0f
#define LX_FONT_TINY     10.0f

#endif
