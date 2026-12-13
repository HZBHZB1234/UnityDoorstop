#define COBJMACROS
#include "limbus_draw.h"
#include "limbus_theme.h"

#include <dwrite.h>
#include <wincodec.h>

#include "../crt.h"

#define RT ((ID2D1RenderTarget *)g_rt)

/* MinGW's dwrite import library does not export the interface GUID. */
const GUID IID_IDWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b,
    {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};

static ID2D1Factory *g_factory;
static IDWriteFactory *g_dwrite;
static ID2D1HwndRenderTarget *g_rt;
static ID2D1SolidColorBrush *g_solid;
static ID2D1Bitmap *g_icon;
static IDWriteTextFormat *g_fmt[LX_TXT_COUNT];

static HWND g_hwnd;
static float g_dpi = 96.0f;
static float g_w;
static float g_h;
static wchar_t g_icon_path[MAX_PATH];

static void release_unknown(IUnknown *p) {
    if (p) p->lpVtbl->Release(p);
}

static IDWriteTextFormat *make_format(const wchar_t *family, float size,
                                      DWRITE_FONT_WEIGHT weight,
                                      DWRITE_TEXT_ALIGNMENT align,
                                      DWRITE_PARAGRAPH_ALIGNMENT palign) {
    IDWriteTextFormat *fmt = NULL;
    if (FAILED(g_dwrite->lpVtbl->CreateTextFormat(
            g_dwrite, family, NULL, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &fmt)))
        return NULL;
    fmt->lpVtbl->SetTextAlignment(fmt, align);
    fmt->lpVtbl->SetParagraphAlignment(fmt, palign);
    fmt->lpVtbl->SetWordWrapping(fmt, DWRITE_WORD_WRAPPING_WRAP);
    return fmt;
}

static void create_formats(void) {
    g_fmt[LX_TXT_WORDMARK] = make_format(
        L"Segoe UI", LX_FONT_TITLE, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_HEADING] = make_format(
        L"Microsoft YaHei UI", 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_CARD_TITLE] = make_format(
        L"Microsoft YaHei UI", LX_FONT_CARD, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    g_fmt[LX_TXT_BODY] = make_format(
        L"Microsoft YaHei UI", LX_FONT_BODY, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    g_fmt[LX_TXT_SMALL] = make_format(
        L"Microsoft YaHei UI", LX_FONT_SMALL, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_TINY] = make_format(
        L"Microsoft YaHei UI", LX_FONT_TINY, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_BADGE] = make_format(
        L"Microsoft YaHei UI", LX_FONT_TINY, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_KEY] = make_format(
        L"Segoe UI", 9.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_FOOTER] = make_format(
        L"Microsoft YaHei UI", LX_FONT_SMALL, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_VERSION] = make_format(
        L"Segoe UI", LX_FONT_SMALL, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    /* same face as VERSION, but centred inside the header pill */
    g_fmt[LX_TXT_VERSION_PILL] = make_format(
        L"Segoe UI", LX_FONT_SMALL, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_ROW] = make_format(
        L"Microsoft YaHei UI", 12.0f, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    g_fmt[LX_TXT_BUTTON] = make_format(
        L"Microsoft YaHei UI", 11.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    /* single-line roles: a value never wraps into a second line inside its field */
    static const LimbusTextRole single[] = {
        LX_TXT_WORDMARK, LX_TXT_HEADING, LX_TXT_CARD_TITLE, LX_TXT_BADGE,
        LX_TXT_KEY,      LX_TXT_VERSION, LX_TXT_VERSION_PILL,
        LX_TXT_ROW,      LX_TXT_BUTTON,  LX_TXT_FOOTER,       LX_TXT_TINY};
    for (int i = 0; i < (int)(sizeof(single) / sizeof(single[0])); i++) {
        if (g_fmt[single[i]])
            g_fmt[single[i]]->lpVtbl->SetWordWrapping(g_fmt[single[i]],
                                                     DWRITE_WORD_WRAPPING_NO_WRAP);
    }
}

static int create_target(HWND hwnd, UINT pixel_w, UINT pixel_h, float dpi) {
    D2D1_RENDER_TARGET_PROPERTIES rt_props;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwnd_props;
    HRESULT hr;

    memset(&rt_props, 0, sizeof(rt_props));
    rt_props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    rt_props.pixelFormat.format = DXGI_FORMAT_UNKNOWN;
    rt_props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_UNKNOWN;
    rt_props.dpiX = dpi;
    rt_props.dpiY = dpi;
    rt_props.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    rt_props.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;

    memset(&hwnd_props, 0, sizeof(hwnd_props));
    hwnd_props.hwnd = hwnd;
    hwnd_props.pixelSize.width = pixel_w;
    hwnd_props.pixelSize.height = pixel_h;
    hwnd_props.presentOptions = D2D1_PRESENT_OPTIONS_NONE;

    hr = g_factory->lpVtbl->CreateHwndRenderTarget(
        g_factory, &rt_props, &hwnd_props, &g_rt);
    if (FAILED(hr)) return 0;

    RT->lpVtbl->SetDpi(RT, dpi, dpi);
    /* subpixel (ClearType) text, not grayscale AA */
    RT->lpVtbl->SetTextAntialiasMode(RT, D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);

    D2D1_COLOR_F white = LX_RGB(0xFFFFFF, 1.0f);
    if (FAILED(RT->lpVtbl->CreateSolidColorBrush(RT, &white, NULL, &g_solid)))
        return 0;

    g_dpi = dpi;
    g_w = (float)pixel_w * 96.0f / dpi;
    g_h = (float)pixel_h * 96.0f / dpi;
    return 1;
}

static void release_target(void) {
    release_unknown((IUnknown *)g_solid);
    g_solid = NULL;
    release_unknown((IUnknown *)g_rt);
    g_rt = NULL;
}

static void release_icon(void) {
    release_unknown((IUnknown *)g_icon);
    g_icon = NULL;
}

static int load_icon_bitmap(const wchar_t *path) {
    IWICImagingFactory *wic = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *best = NULL;
    IWICFormatConverter *conv = NULL;
    UINT count = 0, best_w = 0, best_h = 0;
    int ok = 0;

    release_icon();
    if (!path || !path[0]) return 0;

    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL,
                                CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                (void **)&wic)))
        return 0;

    if (FAILED(wic->lpVtbl->CreateDecoderFromFilename(
            wic, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
            &decoder)))
        goto done;

    if (FAILED(decoder->lpVtbl->GetFrameCount(decoder, &count))) goto done;

    for (UINT i = 0; i < count; i++) {
        IWICBitmapFrameDecode *frame = NULL;
        UINT fw = 0, fh = 0;
        if (FAILED(decoder->lpVtbl->GetFrame(decoder, i, &frame))) continue;
        if (FAILED(frame->lpVtbl->GetSize(frame, &fw, &fh))) {
            release_unknown((IUnknown *)frame);
            continue;
        }
        if (fw * fh > best_w * best_h) {
            release_unknown((IUnknown *)best);
            best = frame;
            best_w = fw;
            best_h = fh;
        } else {
            release_unknown((IUnknown *)frame);
        }
    }
    if (!best) goto done;

    if (FAILED(wic->lpVtbl->CreateFormatConverter(wic, &conv))) goto done;
    if (FAILED(conv->lpVtbl->Initialize(
            conv, (IWICBitmapSource *)best, &GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)))
        goto done;

    UINT w = 0, h = 0;
    if (FAILED(conv->lpVtbl->GetSize(conv, &w, &h)) || !w || !h) goto done;

    const UINT stride = w * 4;
    const UINT bytes = stride * h;
    BYTE *pixels = (BYTE *)malloc(bytes);
    if (!pixels) goto done;

    if (FAILED(conv->lpVtbl->CopyPixels(conv, NULL, stride, bytes, pixels))) {
        free(pixels);
        goto done;
    }

    D2D1_BITMAP_PROPERTIES props;
    memset(&props, 0, sizeof(props));
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    props.dpiX = 96.0f;
    props.dpiY = 96.0f;

    D2D1_SIZE_U size;
    size.width = w;
    size.height = h;
    HRESULT hr = RT->lpVtbl->CreateBitmap(RT, size, pixels, stride, &props,
                                            &g_icon);
    free(pixels);
    ok = SUCCEEDED(hr) && g_icon != NULL;

done:
    release_unknown((IUnknown *)conv);
    release_unknown((IUnknown *)best);
    release_unknown((IUnknown *)decoder);
    release_unknown((IUnknown *)wic);
    return ok;
}

int draw_init(HWND hwnd, const wchar_t *icon_path) {
    RECT rc;

    g_hwnd = hwnd;
    if (icon_path) lstrcpynW(g_icon_path, icon_path,
                             (int)(sizeof(g_icon_path) / sizeof(g_icon_path[0])));

    HDC dc = GetDC(NULL);
    g_dpi = (float)GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    if (g_dpi < 96.0f) g_dpi = 96.0f;

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                 &IID_ID2D1Factory, NULL,
                                 (void **)&g_factory)))
        return 0;

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                   &IID_IDWriteFactory,
                                   (IUnknown **)&g_dwrite)))
        return 0;

    create_formats();

    GetClientRect(hwnd, &rc);
    if (!create_target(hwnd, (UINT)(rc.right - rc.left),
                       (UINT)(rc.bottom - rc.top), g_dpi))
        return 0;

    load_icon_bitmap(g_icon_path);
    return 1;
}

void draw_shutdown(void) {
    release_icon();
    release_target();
    for (int i = 0; i < LX_TXT_COUNT; i++) {
        if (g_fmt[i]) IDWriteTextFormat_Release(g_fmt[i]);
        g_fmt[i] = NULL;
    }
    release_unknown((IUnknown *)g_dwrite);
    g_dwrite = NULL;
    release_unknown((IUnknown *)g_factory);
    g_factory = NULL;
}

void draw_resize(HWND hwnd) {
    RECT rc;
    if (!g_factory) return;
    GetClientRect(hwnd, &rc);
    UINT pw = (UINT)rc.right;
    UINT ph = (UINT)rc.bottom;
    if (!pw || !ph) return;

    HDC dc = GetDC(NULL);
    float dpi = (float)GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    if (dpi < 96.0f) dpi = 96.0f;

    if (!g_rt) {
        create_target(hwnd, pw, ph, dpi);
        load_icon_bitmap(g_icon_path);
        return;
    }

    D2D1_SIZE_U size;
    size.width = pw;
    size.height = ph;
    g_rt->lpVtbl->Resize(g_rt, &size);
    RT->lpVtbl->SetDpi(RT, dpi, dpi);
    g_dpi = dpi;
    g_w = (float)pw * 96.0f / dpi;
    g_h = (float)ph * 96.0f / dpi;
}

float draw_width(void) { return g_w; }
float draw_height(void) { return g_h; }
float draw_dpi(void) { return g_dpi; }
HWND draw_target(void) { return g_hwnd; }

void draw_background(void) {
    D2D1_GRADIENT_STOP stops[2];
    ID2D1GradientStopCollection *coll = NULL;
    ID2D1LinearGradientBrush *lin = NULL;

    stops[0].position = 0.0f;
    stops[0].color = LX_BG_TOP;
    stops[1].position = 1.0f;
    stops[1].color = LX_BG_BOTTOM;

    if (SUCCEEDED(RT->lpVtbl->CreateGradientStopCollection(
            RT, stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &coll)) &&
        SUCCEEDED(RT->lpVtbl->CreateLinearGradientBrush(
            RT, &(D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES){{0, 0}, {0, g_h}},
            NULL, coll, &lin))) {
        RT->lpVtbl->FillRectangle(
            RT, &(D2D1_RECT_F){0, 0, g_w, g_h}, (ID2D1Brush *)lin);
    }
    release_unknown((IUnknown *)lin);
    release_unknown((IUnknown *)coll);

    /* very soft warm glow behind the mark, not a vignette */
    D2D1_GRADIENT_STOP glow_stops[2];
    glow_stops[0].position = 0.0f;
    glow_stops[0].color = LX_BG_GLOW;
    glow_stops[1].position = 1.0f;
    glow_stops[1].color = LX_BG_GLOW_END;

    ID2D1GradientStopCollection *glow_coll = NULL;
    ID2D1RadialGradientBrush *glow = NULL;
    if (SUCCEEDED(RT->lpVtbl->CreateGradientStopCollection(
            RT, glow_stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP,
            &glow_coll)) &&
        SUCCEEDED(RT->lpVtbl->CreateRadialGradientBrush(
            RT,
            &(D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES){
                {118.0f, 54.0f}, {0.0f, 0.0f}, 360.0f, 260.0f},
            NULL, glow_coll, &glow))) {
        RT->lpVtbl->FillRectangle(
            RT, &(D2D1_RECT_F){0, 0, g_w, g_h}, (ID2D1Brush *)glow);
    }
    release_unknown((IUnknown *)glow);
    release_unknown((IUnknown *)glow_coll);
}

int draw_begin(void) {
    if (!g_rt) {
        RECT rc;
        GetClientRect(g_hwnd, &rc);
        if (!create_target(g_hwnd, (UINT)rc.right, (UINT)rc.bottom, g_dpi))
            return 0;
        load_icon_bitmap(g_icon_path);
    }
    RT->lpVtbl->BeginDraw(RT);
    draw_background();
    return 1;
}

int draw_end(void) {
    HRESULT hr = RT->lpVtbl->EndDraw(RT, NULL, NULL);
    if (hr == D2DERR_RECREATE_TARGET) {
        release_target();
        RECT rc;
        GetClientRect(g_hwnd, &rc);
        if (create_target(g_hwnd, (UINT)rc.right, (UINT)rc.bottom, g_dpi))
            load_icon_bitmap(g_icon_path);
        return 0;
    }
    return SUCCEEDED(hr);
}

void draw_fill_rr(float x, float y, float w, float h, float radius,
                  D2D1_COLOR_F color) {
    ID2D1SolidColorBrush_SetColor(g_solid, &color);
    D2D1_ROUNDED_RECT rr = {{x, y, x + w, y + h}, radius, radius};
    RT->lpVtbl->FillRoundedRectangle(RT, &rr, (ID2D1Brush *)g_solid);
}

void draw_stroke_rr(float x, float y, float w, float h, float radius,
                    float thickness, D2D1_COLOR_F color) {
    ID2D1SolidColorBrush_SetColor(g_solid, &color);
    D2D1_ROUNDED_RECT rr = {{x, y, x + w, y + h}, radius, radius};
    RT->lpVtbl->DrawRoundedRectangle(RT, &rr, (ID2D1Brush *)g_solid,
                                       thickness, NULL);
}

void draw_fill_rect(float x, float y, float w, float h, D2D1_COLOR_F color) {
    ID2D1SolidColorBrush_SetColor(g_solid, &color);
    D2D1_RECT_F rc = {x, y, x + w, y + h};
    RT->lpVtbl->FillRectangle(RT, &rc, (ID2D1Brush *)g_solid);
}

void draw_line(float x1, float y1, float x2, float y2, float thickness,
               D2D1_COLOR_F color) {
    ID2D1SolidColorBrush_SetColor(g_solid, &color);
    D2D1_POINT_2F a = {x1, y1};
    D2D1_POINT_2F b = {x2, y2};
    RT->lpVtbl->DrawLine(RT, a, b, (ID2D1Brush *)g_solid, thickness, NULL);
}

void draw_circle(float cx, float cy, float radius, D2D1_COLOR_F fill,
                 D2D1_COLOR_F stroke, float thickness) {
    D2D1_ELLIPSE e = {{cx, cy}, radius, radius};
    if (fill.a > 0.0f) {
        ID2D1SolidColorBrush_SetColor(g_solid, &fill);
        RT->lpVtbl->FillEllipse(RT, &e, (ID2D1Brush *)g_solid);
    }
    if (stroke.a > 0.0f && thickness > 0.0f) {
        ID2D1SolidColorBrush_SetColor(g_solid, &stroke);
        RT->lpVtbl->DrawEllipse(RT, &e, (ID2D1Brush *)g_solid, thickness,
                                  NULL);
    }
}

void draw_text(LimbusTextRole role, const wchar_t *text, float x, float y,
               float w, float h, D2D1_COLOR_F color) {
    if (!g_fmt[role] || !text) return;

    UINT32 len = (UINT32)lstrlenW(text);
    IDWriteTextLayout *layout = NULL;
    if (FAILED(g_dwrite->lpVtbl->CreateTextLayout(g_dwrite, text, len, g_fmt[role],
                                                 w, h, &layout)))
        return;

    /* long values are cut with an ellipsis instead of spilling out of their field */
    DWRITE_TRIMMING trimming;
    trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    trimming.delimiter = 0;
    trimming.delimiterCount = 0;
    IDWriteInlineObject *sign = NULL;
    if (SUCCEEDED(g_dwrite->lpVtbl->CreateEllipsisTrimmingSign(g_dwrite, g_fmt[role],
                                                              &sign))) {
        layout->lpVtbl->SetTrimming(layout, &trimming, sign);
        sign->lpVtbl->Release(sign);
    }

    ID2D1SolidColorBrush_SetColor(g_solid, &color);
    RT->lpVtbl->DrawTextLayout(RT, (D2D1_POINT_2F){x, y},
                               (IDWriteTextLayout *)layout, (ID2D1Brush *)g_solid,
                               D2D1_DRAW_TEXT_OPTIONS_CLIP);
    layout->lpVtbl->Release(layout);
}

float draw_measure_text(LimbusTextRole role, const wchar_t *text) {
    if (!g_fmt[role] || !text) return 0.0f;

    IDWriteTextLayout *layout = NULL;
    if (FAILED(g_dwrite->lpVtbl->CreateTextLayout(
            g_dwrite, text, (UINT32)lstrlenW(text), g_fmt[role], 1000.0f, 100.0f,
            &layout)))
        return 0.0f;

    DWRITE_TEXT_METRICS m;
    float width = 0.0f;
    if (SUCCEEDED(layout->lpVtbl->GetMetrics(layout, &m)))
        width = m.widthIncludingTrailingWhitespace;
    layout->lpVtbl->Release(layout);
    return width;
}

void draw_icon(float x, float y, float size) {
    if (!g_icon) {
        draw_circle(x + size * 0.5f, y + size * 0.5f, size * 0.34f,
                    LX_ACCENT_SOFT, LX_ACCENT_LINE, 1.0f);
        return;
    }
    D2D1_RECT_F dest = {x, y, x + size, y + size};
    RT->lpVtbl->DrawBitmap(RT, g_icon, &dest, 1.0f,
                             D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, NULL);
}
