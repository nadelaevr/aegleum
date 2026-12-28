#pragma once

// GDI subset used by native/src/main.cpp and the shared UI headers.
#include "platform.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

cairo_t* linuxPaintContext(HWND);

constexpr COLORREF RGB(unsigned r, unsigned g, unsigned b) {
  return (r & 255u) | ((g & 255u) << 8) | ((b & 255u) << 16);
}
constexpr BYTE GetRValue(COLORREF c) { return static_cast<BYTE>(c); }
constexpr BYTE GetGValue(COLORREF c) { return static_cast<BYTE>(c >> 8); }
constexpr BYTE GetBValue(COLORREF c) { return static_cast<BYTE>(c >> 16); }
constexpr COLORREF CLR_INVALID = 0xffffffffu;

constexpr int WHITE_BRUSH = 0, BLACK_BRUSH = 4, NULL_BRUSH = 5, BLACK_PEN = 7,
              NULL_PEN = 8, DEFAULT_GUI_FONT = 17;
constexpr int BS_SOLID = 0, PS_SOLID = 0, PS_DOT = 2, PS_GEOMETRIC = 0x10000,
              PS_ENDCAP_ROUND = 0, PS_JOIN_ROUND = 0;
constexpr int FW_NORMAL = 400, FW_SEMIBOLD = 600, FW_BOLD = 700;
constexpr int DEFAULT_CHARSET = 1, OUT_DEFAULT_PRECIS = 0, CLIP_DEFAULT_PRECIS = 0,
              CLEARTYPE_QUALITY = 5, DEFAULT_PITCH = 0, FF_DONTCARE = 0, FF_SWISS = 32;
constexpr int TRANSPARENT = 1, OPAQUE = 2;
constexpr UINT DT_LEFT = 0, DT_TOP = 0, DT_CENTER = 1, DT_RIGHT = 2, DT_VCENTER = 4,
               DT_WORDBREAK = 0x10, DT_SINGLELINE = 0x20, DT_CALCRECT = 0x400,
               DT_NOPREFIX = 0x800, DT_EDITCONTROL = 0x2000, DT_PATH_ELLIPSIS = 0x4000,
               DT_END_ELLIPSIS = 0x8000;
constexpr DWORD BI_RGB = 0, BI_BITFIELDS = 3, SRCCOPY = 0x00cc0020;
constexpr UINT DIB_RGB_COLORS = 0, PW_RENDERFULLCONTENT = 2;
constexpr int COLORONCOLOR = 3, HALFTONE = 4, HORZRES = 8, VERTRES = 10;

struct LOGBRUSH {
  UINT lbStyle;
  COLORREF lbColor;
  std::uintptr_t lbHatch;
};

// MPR writes these headers verbatim to BMP files. Linux long is not a DWORD.
#pragma pack(push, 2)
struct BITMAPFILEHEADER {
  WORD bfType;
  DWORD bfSize;
  WORD bfReserved1, bfReserved2;
  DWORD bfOffBits;
};
#pragma pack(pop)
struct BITMAPINFOHEADER {
  DWORD biSize;
  std::int32_t biWidth, biHeight;
  WORD biPlanes, biBitCount;
  DWORD biCompression, biSizeImage;
  std::int32_t biXPelsPerMeter, biYPelsPerMeter;
  DWORD biClrUsed, biClrImportant;
};
struct BITMAPINFO {
  BITMAPINFOHEADER bmiHeader;
};
struct BITMAPV5HEADER {
  DWORD bV5Size;
  std::int32_t bV5Width, bV5Height;
  WORD bV5Planes, bV5BitCount;
  DWORD bV5Compression, bV5SizeImage;
  std::int32_t bV5XPelsPerMeter, bV5YPelsPerMeter;
  DWORD bV5ClrUsed, bV5ClrImportant;
  DWORD bV5RedMask, bV5GreenMask, bV5BlueMask, bV5AlphaMask;
  BYTE colorSpaceAndProfile[68];
};
static_assert(sizeof(BITMAPFILEHEADER) == 14 && sizeof(BITMAPINFOHEADER) == 40 &&
              sizeof(BITMAPV5HEADER) == 124);

namespace linux_gdi {

enum class Kind { Brush, Pen, Font, Bitmap };
struct Object {
  Kind kind;
  COLORREF color = 0;
  int width = 1, style = PS_SOLID;
  bool stock = false, bottomUp = false;
  cairo_surface_t* surface = nullptr;
  PangoFontDescription* font = nullptr;

  ~Object() {
    if (surface) cairo_surface_destroy(surface);
    if (font) pango_font_description_free(font);
  }
};

inline PangoFontDescription* fontDescription(int height, int weight, bool italic,
                                             const wchar_t* face) {
  auto* desc = pango_font_description_new();
  const std::string family = face && *face ? linuxUtf8(face) : "Sans";
  pango_font_description_set_family(desc, family == "Segoe UI" ? "Segoe UI, Liberation Sans, Sans"
                                                              : family.c_str());
  // Negative GDI heights specify the em size; positive ones include leading.
  const double pixels = height < 0 ? -double(height) : height > 0 ? height * 0.85 : 14;
  pango_font_description_set_absolute_size(desc, pixels * PANGO_SCALE);
  pango_font_description_set_weight(desc, static_cast<PangoWeight>(weight));
  if (italic) pango_font_description_set_style(desc, PANGO_STYLE_ITALIC);
  return desc;
}

// DIBs can be accessed directly by the native rasterizers and the GL upload.
inline thread_local std::vector<cairo_surface_t*> dibs;

inline void source(cairo_t* cr, COLORREF c) {
  cairo_set_source_rgb(cr, GetRValue(c) / 255., GetGValue(c) / 255., GetBValue(c) / 255.);
}

}  // namespace linux_gdi

using HGDIOBJ = linux_gdi::Object*;
using HPEN = HGDIOBJ;
using HBRUSH = HGDIOBJ;
using HFONT = HGDIOBJ;
using HBITMAP = HGDIOBJ;

inline HPEN CreatePen(int style, int width, COLORREF color) {
  return new linux_gdi::Object{linux_gdi::Kind::Pen, color, std::max(1, width), style};
}
inline HPEN ExtCreatePen(DWORD style, DWORD width, const LOGBRUSH* brush, DWORD, const DWORD*) {
  return brush ? CreatePen(style, width, brush->lbColor) : nullptr;
}
inline HBRUSH CreateSolidBrush(COLORREF color) {
  return new linux_gdi::Object{linux_gdi::Kind::Brush, color};
}
inline HFONT CreateFontW(int height, int, int, int, int weight, DWORD italic, DWORD, DWORD,
                         DWORD, DWORD, DWORD, DWORD, DWORD, const wchar_t* face) {
  auto* font = new linux_gdi::Object{linux_gdi::Kind::Font};
  font->font = linux_gdi::fontDescription(height, weight, italic, face);
  return font;
}
inline HGDIOBJ GetStockObject(int index) {
  using namespace linux_gdi;
  static Object white{Kind::Brush, RGB(255, 255, 255), 1, 0, true};
  static Object black{Kind::Brush, 0, 1, 0, true};
  static Object noBrush{Kind::Brush, CLR_INVALID, 1, 0, true};
  static Object pen{Kind::Pen, 0, 1, 0, true};
  static Object noPen{Kind::Pen, CLR_INVALID, 1, 0, true};
  static Object font{Kind::Font, 0, 1, 0, true, false, nullptr,
                     fontDescription(-14, FW_NORMAL, false, L"Segoe UI")};
  switch (index) {
    case WHITE_BRUSH: return &white;
    case BLACK_BRUSH: return &black;
    case NULL_BRUSH: return &noBrush;
    case BLACK_PEN: return &pen;
    case NULL_PEN: return &noPen;
    case DEFAULT_GUI_FONT: return &font;
    default: return nullptr;
  }
}
inline BOOL DeleteObject(HGDIOBJ object) {
  if (!object) return FALSE;
  if (!object->stock) {
    if (object->surface) std::erase(linux_gdi::dibs, object->surface);
    delete object;
  }
  return TRUE;
}

namespace linux_gdi {

struct State {
  HBRUSH brush = GetStockObject(WHITE_BRUSH);
  HPEN pen = GetStockObject(BLACK_PEN);
  HFONT font = GetStockObject(DEFAULT_GUI_FONT);
  HBITMAP bitmap = nullptr;
  COLORREF text = 0;
  int background = OPAQUE, stretch = COLORONCOLOR;
  POINT position{};
  cairo_t* cr = nullptr;
};

struct DC : State {
  Object blank{Kind::Bitmap, 0, 1, 0, true};
  std::vector<State> saved;
  HWND window = nullptr;

  explicit DC(cairo_t* paint = nullptr) {
    if (paint) {
      cr = cairo_reference(paint);
      cairo_save(cr);
    } else {
      blank.surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 1, 1);
      bitmap = &blank;
      cr = cairo_create(blank.surface);
    }
  }
  ~DC() {
    while (!saved.empty()) restore();
    if (!bitmap) cairo_restore(cr);
    cairo_destroy(cr);
  }
  void restore() {
    cairo_destroy(cr);
    static_cast<State&>(*this) = saved.back();
    saved.pop_back();
    cairo_restore(cr);
  }
};

}  // namespace linux_gdi

using HDC = linux_gdi::DC*;
struct PAINTSTRUCT {
  HDC hdc;
  RECT rcPaint;
};

inline HDC CreateCompatibleDC(HDC) { return new linux_gdi::DC; }
inline BOOL DeleteDC(HDC dc) {
  delete dc;
  return TRUE;
}
inline HBITMAP CreateCompatibleBitmap(HDC, int w, int h) {
  if (w <= 0 || h <= 0) return nullptr;
  // RGB24 is Cairo's native-endian XRGB32. The unused byte may contain the
  // viewer's mask opacity, or zero in MPR planes: don't premultiply either.
  auto* surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
  if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(surface);
    return nullptr;
  }
  auto* bmp = new linux_gdi::Object{linux_gdi::Kind::Bitmap};
  bmp->surface = surface;
  return bmp;
}
inline HBITMAP CreateDIBSection(HDC dc, const BITMAPINFO* info, UINT, void** bits, void*, DWORD) {
  if (!bits) return nullptr;
  *bits = nullptr;
  if (!info) return nullptr;
  BITMAPINFOHEADER h;
  std::memcpy(&h, info, sizeof(h));  // Also accepts the prefix of BITMAPV5HEADER.
  if (h.biBitCount != 32 || (h.biCompression != BI_RGB && h.biCompression != BI_BITFIELDS) ||
      h.biHeight == INT32_MIN) return nullptr;
  auto* bmp = CreateCompatibleBitmap(dc, h.biWidth, std::abs(h.biHeight));
  if (!bmp) return nullptr;
  bmp->bottomUp = h.biHeight > 0;
  *bits = cairo_image_surface_get_data(bmp->surface);
  linux_gdi::dibs.push_back(bmp->surface);
  return bmp;
}
inline BOOL GdiFlush() {
  for (auto* surface : linux_gdi::dibs) cairo_surface_flush(surface);
  return TRUE;
}
// HiDPI: DIB выделяется в физических пикселях (width*scale), а GDI-код
// по-прежнему рисует в логических координатах. device_scale говорит cairo
// умножать их (и растеризовать шрифты) в scale раз; метрики Pango при этом
// остаются логическими.
inline void SetBitmapDeviceScale(HBITMAP bmp, int scale) {
  if (!bmp || !bmp->surface || scale <= 1) return;
  cairo_surface_set_device_scale(bmp->surface, scale, scale);
}

inline HGDIOBJ SelectObject(HDC dc, HGDIOBJ object) {
  if (!dc || !object) return nullptr;
  using linux_gdi::Kind;
  switch (object->kind) {
    case Kind::Pen: return std::exchange(dc->pen, object);
    case Kind::Brush: return std::exchange(dc->brush, object);
    case Kind::Font: return std::exchange(dc->font, object);
    case Kind::Bitmap:
      if (!dc->bitmap) return nullptr;
      if (dc->bitmap == object) return object;
      cairo_surface_flush(dc->bitmap->surface);
      cairo_destroy(dc->cr);
      cairo_surface_mark_dirty(object->surface);
      dc->cr = cairo_create(object->surface);
      if (object->bottomUp) {
        cairo_translate(dc->cr, 0, cairo_image_surface_get_height(object->surface));
        cairo_scale(dc->cr, 1, -1);
      }
      return std::exchange(dc->bitmap, object);
  }
  return nullptr;
}
inline int SaveDC(HDC dc) {
  dc->saved.push_back(*dc);
  cairo_reference(dc->cr);
  cairo_save(dc->cr);
  return static_cast<int>(dc->saved.size());
}
inline BOOL RestoreDC(HDC dc, int level) {
  const int count = static_cast<int>(dc->saved.size());
  const int target = level < 0 ? count + level : level - 1;
  if (target < 0 || target >= count) return FALSE;
  while (static_cast<int>(dc->saved.size()) > target) dc->restore();
  return TRUE;
}
inline int IntersectClipRect(HDC dc, int l, int t, int r, int b) {
  cairo_rectangle(dc->cr, l, t, std::max(0, r - l), std::max(0, b - t));
  cairo_clip(dc->cr);
  double x1, y1, x2, y2;
  cairo_clip_extents(dc->cr, &x1, &y1, &x2, &y2);
  return x2 <= x1 || y2 <= y1 ? 1 : 2;
}

inline HDC GetDC(HWND window) {
  auto* dc = new linux_gdi::DC(window ? linuxPaintContext(window) : nullptr);
  dc->window = window;
  return dc;
}
inline int ReleaseDC(HWND, HDC dc) { return DeleteDC(dc); }
inline HDC BeginPaint(HWND window, PAINTSTRUCT* ps) {
  ps->hdc = GetDC(window);
  ps->rcPaint = {0, 0, gtk_widget_get_allocated_width(window), gtk_widget_get_allocated_height(window)};
  return ps->hdc;
}
inline BOOL EndPaint(HWND window, const PAINTSTRUCT* ps) { return ReleaseDC(window, ps->hdc); }
inline BOOL PrintWindow(HWND window, HDC dc, UINT) {
  if (!window || !dc || !gtk_widget_get_realized(window)) return FALSE;
  cairo_save(dc->cr);
  gtk_widget_draw(window, dc->cr);
  cairo_restore(dc->cr);
  cairo_surface_flush(cairo_get_target(dc->cr));
  return cairo_status(dc->cr) == CAIRO_STATUS_SUCCESS;
}
inline int GetDeviceCaps(HDC dc, int cap) {
  if (!dc || (cap != HORZRES && cap != VERTRES)) return 0;
  if (dc->window) return cap == HORZRES ? gtk_widget_get_allocated_width(dc->window)
                                       : gtk_widget_get_allocated_height(dc->window);
  double x1, y1, x2, y2;
  cairo_clip_extents(dc->cr, &x1, &y1, &x2, &y2);
  return static_cast<int>(cap == HORZRES ? x2 - x1 : y2 - y1);
}

struct ICONINFO {
  BOOL fIcon;
  DWORD xHotspot, yHotspot;
  HBITMAP hbmMask, hbmColor;
};
inline HBITMAP CreateBitmap(int w, int h, UINT, UINT, const void*) {
  // The only separate bitmap is the empty AND mask for a 32-bit alpha icon.
  return CreateCompatibleBitmap(nullptr, w, h);
}
inline GdkPixbuf* linuxBitmapPixbuf(HBITMAP bmp, bool alpha = false) {
  if (!bmp || !bmp->surface) return nullptr;
  auto* surface = bmp->surface;
  const int w = cairo_image_surface_get_width(surface), h = cairo_image_surface_get_height(surface);
  cairo_surface_flush(surface);
  auto* image = gdk_pixbuf_new(GDK_COLORSPACE_RGB, alpha, 8, w, h);
  if (!image) return nullptr;
  for (int y = 0; y < h; ++y) {
    const auto* src = cairo_image_surface_get_data(surface) +
                      (bmp->bottomUp ? h - 1 - y : y) * cairo_image_surface_get_stride(surface);
    auto* dst = gdk_pixbuf_get_pixels(image) + y * gdk_pixbuf_get_rowstride(image);
    for (int x = 0; x < w; ++x, src += 4) {
      *dst++ = src[2];
      *dst++ = src[1];
      *dst++ = src[0];
      if (alpha) *dst++ = src[3];
    }
  }
  return image;
}
inline GdkPixbuf* CreateIconIndirect(const ICONINFO* info) {
  return info ? linuxBitmapPixbuf(info->hbmColor, true) : nullptr;
}

inline int SetStretchBltMode(HDC dc, int mode) { return std::exchange(dc->stretch, mode); }

inline BOOL StretchBlt(HDC dst, int x, int y, int w, int h, HDC src,
                       int sx, int sy, int sw, int sh, DWORD op) {
  if (!dst || !src || !w || !h || !sw || !sh || op != SRCCOPY) return FALSE;
  cairo_t* cr = dst->cr;
  cairo_save(cr);
  cairo_rectangle(cr, x, y, w, h);
  cairo_clip(cr);
  cairo_translate(cr, x, y);
  cairo_scale(cr, double(w) / sw, double(h) / sh);
  cairo_translate(cr, -sx, -sy);
  BOOL ok = TRUE;
  if (src->window && src->bitmap == &src->blank) {
    // GetDC outside a draw callback is a readback for MPR copy/print. Ask
    // GTK to redraw the client, which also works without screen access.
    HWND client = GTK_IS_WINDOW(src->window) ? gtk_bin_get_child(GTK_BIN(src->window)) : nullptr;
    ok = PrintWindow(client ? client : src->window, dst, PW_RENDERFULLCONTENT);
  } else {
    auto* surface = cairo_get_target(src->cr);
    if (src->bitmap) {
      cairo_surface_mark_dirty(surface);
      if (src->bitmap->bottomUp) {
        cairo_translate(cr, 0, cairo_image_surface_get_height(surface));
        cairo_scale(cr, 1, -1);
      }
    }
    cairo_set_source_surface(cr, surface, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), dst->stretch == HALFTONE
                                                   ? CAIRO_FILTER_BILINEAR : CAIRO_FILTER_NEAREST);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
  }
  cairo_restore(cr);
  return ok && cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

inline BOOL BitBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, DWORD op) {
  return StretchBlt(dst, x, y, w, h, src, sx, sy, w, h, op);
}

inline int StretchDIBits(HDC dc, int x, int y, int w, int h, int sx, int sy, int sw, int sh,
                         const void* data, const BITMAPINFO* info, UINT, DWORD op) {
  if (!info || !data) return 0;
  const auto& header = info->bmiHeader;
  if (header.biHeight == INT32_MIN || header.biCompression != BI_RGB ||
      (header.biBitCount != 24 && header.biBitCount != 32)) return 0;
  const int width = header.biWidth, height = std::abs(header.biHeight);
  auto* bmp = CreateCompatibleBitmap(dc, width, height);
  if (!bmp) return 0;
  const int bytes = header.biBitCount / 8;
  const int stride = (width * bytes + 3) & ~3;
  auto* pixels = cairo_image_surface_get_data(bmp->surface);
  for (int row = 0; row < height; ++row) {
    const int srcRow = header.biHeight > 0 ? height - row - 1 : row;
    const auto* in = static_cast<const BYTE*>(data) + std::size_t(srcRow) * stride;
    auto* out = pixels + std::size_t(row) * cairo_image_surface_get_stride(bmp->surface);
    for (int col = 0; col < width; ++col, in += bytes, out += 4) {
      out[0] = in[0];
      out[1] = in[1];
      out[2] = in[2];
      out[3] = 255;
    }
  }
  linux_gdi::DC source;
  auto* old = SelectObject(&source, bmp);
  const BOOL ok = StretchBlt(dc, x, y, w, h, &source, sx, sy, sw, sh, op);
  SelectObject(&source, old);
  DeleteObject(bmp);
  return ok ? std::abs(sh) : 0;
}

namespace linux_gdi {

// HiDPI: DIB в scale раз крупнее логической сетки, пиксельная точка GDI —
// квадрат scale×scale физических пикселей.
inline int pixelScale(cairo_surface_t* surface) {
  double sx = 1, sy = 1;
  cairo_surface_get_device_scale(surface, &sx, &sy);
  return sx > 1.5 ? static_cast<int>(std::lround(sx)) : 1;
}

inline BYTE* pixel(HDC dc, int x, int y) {
  if (!dc->bitmap || !cairo_in_clip(dc->cr, x + .5, y + .5)) return nullptr;
  auto* surface = dc->bitmap->surface;
  const int s = pixelScale(surface);
  const int height = cairo_image_surface_get_height(surface);
  int row = dc->bitmap->bottomUp ? height - 1 - y * s - (s - 1) : y * s;
  cairo_surface_flush(surface);
  return cairo_image_surface_get_data(surface) + std::size_t(row) * cairo_image_surface_get_stride(surface)
         + std::size_t(x) * s * 4;
}

inline void finishPath(HDC dc, bool fill) {
  auto* cr = dc->cr;
  if (fill && dc->brush->color != CLR_INVALID) {
    source(cr, dc->brush->color);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_fill_preserve(cr);
  }
  const auto* pen = dc->pen;
  if (pen->color == CLR_INVALID) {
    cairo_new_path(cr);
    return;
  }
  source(cr, pen->color);
  cairo_set_line_width(cr, pen->width);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_set_line_cap(cr, pen->width > 1 || (pen->style & PS_GEOMETRIC)
                           ? CAIRO_LINE_CAP_ROUND : CAIRO_LINE_CAP_BUTT);
  const double dash[] = {1, 2};
  cairo_set_dash(cr, dash, (pen->style & 15) == PS_DOT ? 2 : 0, 0);
  cairo_stroke(cr);
}

inline double offset(HDC dc) { return dc->pen->width % 2 ? .5 : 0.; }

}  // namespace linux_gdi

inline COLORREF GetPixel(HDC dc, int x, int y) {
  const auto* p = linux_gdi::pixel(dc, x, y);
  return p ? RGB(p[2], p[1], p[0]) : CLR_INVALID;
}
inline BOOL SetPixelV(HDC dc, int x, int y, COLORREF color) {
  auto* p = linux_gdi::pixel(dc, x, y);
  if (!p) return FALSE;
  auto* surface = dc->bitmap->surface;
  const int s = linux_gdi::pixelScale(surface);
  const int stride = cairo_image_surface_get_stride(surface);
  for (int dy = 0; dy < s; ++dy) {
    for (int dx = 0; dx < s; ++dx) {
      BYTE* q = p + std::size_t(dy) * stride + dx * 4;
      q[0] = GetBValue(color);
      q[1] = GetGValue(color);
      q[2] = GetRValue(color);
      q[3] = 255;
    }
  }
  cairo_surface_mark_dirty(surface);
  return TRUE;
}

inline int FillRect(HDC dc, const RECT* r, HBRUSH brush) {
  if (!dc || !brush || !r || r->left >= r->right || r->top >= r->bottom) return 0;
  auto* cr = dc->cr;
  if (brush->color == CLR_INVALID) return 1;
  if (brush->color == RGB(255, 0, 255)) {
    // The overlay shader discards only the exact chroma key. Blending glyph
    // and geometry edges with magenta would leave a bright fringe on scans.
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    auto* options = cairo_font_options_create();
    cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_NONE);
    cairo_set_font_options(cr, options);
    cairo_font_options_destroy(options);
  }
  linux_gdi::source(cr, brush->color);
  cairo_rectangle(cr, r->left, r->top, r->right - r->left, r->bottom - r->top);
  cairo_fill(cr);
  return 1;
}
inline BOOL MoveToEx(HDC dc, int x, int y, POINT* previous) {
  if (previous) *previous = dc->position;
  dc->position = {x, y};
  return TRUE;
}
inline BOOL LineTo(HDC dc, int x, int y) {
  const double d = linux_gdi::offset(dc);
  cairo_move_to(dc->cr, dc->position.x + d, dc->position.y + d);
  cairo_line_to(dc->cr, x + d, y + d);
  linux_gdi::finishPath(dc, false);
  dc->position = {x, y};
  return TRUE;
}
inline BOOL Polyline(HDC dc, const POINT* points, int count, bool close = false) {
  if (!points || count < 2) return FALSE;
  const double d = linux_gdi::offset(dc);
  cairo_move_to(dc->cr, points[0].x + d, points[0].y + d);
  for (int i = 1; i < count; ++i) cairo_line_to(dc->cr, points[i].x + d, points[i].y + d);
  if (close) cairo_close_path(dc->cr);
  linux_gdi::finishPath(dc, close);
  return TRUE;
}
inline BOOL Polygon(HDC dc, const POINT* points, int count) {
  return Polyline(dc, points, count, true);
}

inline BOOL RoundRect(HDC dc, int l, int t, int r, int b, int ew, int eh) {
  if (r <= l || b <= t) return FALSE;
  auto* cr = dc->cr;
  const double inset = dc->pen->color == CLR_INVALID ? 0 : .5;
  const double w = r - l - 2 * inset, h = b - t - 2 * inset;
  const double rx = std::min(w, double(ew)) / 2, ry = std::min(h, double(eh)) / 2;
  if (rx <= 0 || ry <= 0) {
    cairo_rectangle(cr, l + inset, t + inset, w, h);
  } else {
    cairo_save(cr);
    cairo_translate(cr, l + inset, t + inset);
    cairo_scale(cr, rx, ry);
    const double right = w / rx - 1, bottom = h / ry - 1;
    cairo_arc(cr, right, 1, 1, -G_PI_2, 0);
    cairo_arc(cr, right, bottom, 1, 0, G_PI_2);
    cairo_arc(cr, 1, bottom, 1, G_PI_2, G_PI);
    cairo_arc(cr, 1, 1, 1, G_PI, 3 * G_PI_2);
    cairo_close_path(cr);
    cairo_restore(cr);
  }
  linux_gdi::finishPath(dc, true);
  return TRUE;
}
inline BOOL Rectangle(HDC dc, int l, int t, int r, int b) {
  return RoundRect(dc, l, t, r, b, 0, 0);
}

namespace linux_gdi {
inline BOOL ellipsePath(HDC dc, int l, int t, int r, int b, const POINT* start, const POINT* end,
                        bool fill) {
  if (r <= l || b <= t) return FALSE;
  auto* cr = dc->cr;
  const double cx = (l + r) * .5, cy = (t + b) * .5;
  const double inset = dc->pen->color == CLR_INVALID ? 0 : .5;
  const double rx = std::max(.5, (r - l) * .5 - inset), ry = std::max(.5, (b - t) * .5 - inset);
  cairo_save(cr);
  cairo_translate(cr, cx, cy);
  cairo_scale(cr, rx, ry);
  if (start && end) {
    if (fill) cairo_move_to(cr, 0, 0);
    const auto angle = [&](POINT p) { return std::atan2((p.y - cy) / ry, (p.x - cx) / rx); };
    cairo_arc_negative(cr, 0, 0, 1, angle(*start), angle(*end));
  } else {
    cairo_arc(cr, 0, 0, 1, 0, 2 * G_PI);
  }
  if (fill) cairo_close_path(cr);
  cairo_restore(cr);
  finishPath(dc, fill);
  return TRUE;
}
}  // namespace linux_gdi

inline BOOL Ellipse(HDC dc, int l, int t, int r, int b) {
  return linux_gdi::ellipsePath(dc, l, t, r, b, nullptr, nullptr, true);
}
inline BOOL Arc(HDC dc, int l, int t, int r, int b, int xs, int ys, int xe, int ye) {
  const POINT start{xs, ys}, end{xe, ye};
  return linux_gdi::ellipsePath(dc, l, t, r, b, &start, &end, false);
}
inline BOOL Pie(HDC dc, int l, int t, int r, int b, int xs, int ys, int xe, int ye) {
  const POINT start{xs, ys}, end{xe, ye};
  return linux_gdi::ellipsePath(dc, l, t, r, b, &start, &end, true);
}

inline BOOL InflateRect(RECT* rect, int dx, int dy) {
  rect->left -= dx;
  rect->top -= dy;
  rect->right += dx;
  rect->bottom += dy;
  return TRUE;
}
inline int SetBkMode(HDC dc, int mode) { return std::exchange(dc->background, mode); }
inline COLORREF SetTextColor(HDC dc, COLORREF color) { return std::exchange(dc->text, color); }

namespace linux_gdi {

struct Text {
  PangoLayout* layout;
  int width, height;

  Text(HDC dc, const wchar_t* text, int count, UINT flags, int w = 0, int h = 0)
      : layout(pango_cairo_create_layout(dc->cr)) {
    const auto view = count < 0 ? std::wstring_view(text) : std::wstring_view(text, count);
    const auto utf8 = linuxUtf8(view);
    pango_layout_set_font_description(layout, dc->font->font);
    pango_layout_set_text(layout, utf8.data(), static_cast<int>(utf8.size()));
    const bool single = flags & DT_SINGLELINE;
    const bool wrap = !single && (flags & DT_WORDBREAK);
    const bool ellipsis = !(flags & DT_CALCRECT) && (flags & (DT_END_ELLIPSIS | DT_PATH_ELLIPSIS));
    pango_layout_set_single_paragraph_mode(layout, single);
    if (wrap || ellipsis) {
      pango_layout_set_width(layout, std::max(1, w) * PANGO_SCALE);
      pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
      if (ellipsis) {
        pango_layout_set_ellipsize(layout, flags & DT_PATH_ELLIPSIS
                                              ? PANGO_ELLIPSIZE_MIDDLE : PANGO_ELLIPSIZE_END);
        pango_layout_set_height(layout, single ? -1 : std::max(1, h) * PANGO_SCALE);
      }
    }
    pango_layout_get_pixel_size(layout, &width, &height);
  }
  ~Text() { g_object_unref(layout); }

  void draw(HDC dc, int x, int y) const {
    if (dc->background == OPAQUE) {
      cairo_set_source_rgb(dc->cr, 1, 1, 1);
      cairo_rectangle(dc->cr, x, y, width, height);
      cairo_fill(dc->cr);
    }
    source(dc->cr, dc->text);
    cairo_move_to(dc->cr, x, y);
    pango_cairo_show_layout(dc->cr, layout);
    cairo_new_path(dc->cr);
  }
};

}  // namespace linux_gdi

inline BOOL GetTextExtentPoint32W(HDC dc, const wchar_t* text, int count, SIZE* size) {
  if (!dc || !text || !size) return FALSE;
  linux_gdi::Text line(dc, text, count, DT_SINGLELINE);
  *size = {line.width, line.height};
  return TRUE;
}
inline BOOL TextOutW(HDC dc, int x, int y, const wchar_t* text, int count) {
  if (!dc || !text) return FALSE;
  linux_gdi::Text(dc, text, count, DT_SINGLELINE).draw(dc, x, y);
  return TRUE;
}
inline int DrawTextW(HDC dc, const wchar_t* text, int count, RECT* rect, UINT flags) {
  if (!dc || !text || !rect) return 0;
  const int w = rect->right - rect->left, h = rect->bottom - rect->top;
  linux_gdi::Text block(dc, text, count, flags, w, h);
  if (flags & DT_CALCRECT) {
    rect->right = rect->left + block.width;
    rect->bottom = rect->top + block.height;
    return block.height;
  }
  if (w <= 0 || h <= 0) return 0;
  int x = rect->left, y = rect->top;
  if (flags & DT_CENTER) x += (w - block.width) / 2;
  else if (flags & DT_RIGHT) x += w - block.width;
  if (flags & DT_VCENTER) y += (h - block.height) / 2;
  cairo_save(dc->cr);
  cairo_rectangle(dc->cr, rect->left, rect->top, w, h);
  cairo_clip(dc->cr);
  block.draw(dc, x, y);
  cairo_restore(dc->cr);
  return block.height;
}
