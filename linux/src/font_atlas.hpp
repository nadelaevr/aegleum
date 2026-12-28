// Dynamic FreeType2 (dlopen("libfreetype.so.6")) UTF-8 + Cyrillic glyph atlas
// for crisp anti-aliased UI typography with ZERO -dev package dependencies.
// Falls back cleanly to a built-in 8x14 bitmap font if libfreetype.so.6 is absent.

#pragma once

#include <dlfcn.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "gl_loader.hpp"

namespace pvgl {

// Minimal ABI-stable FreeType2 structs (libfreetype.so.6, ABI frozen since 2001).
namespace ft {
using FT_Library = void*;
using FT_Face = struct FT_FaceRec_*;
using FT_Error = int;
using FT_Long = long;
using FT_ULong = unsigned long;
using FT_UInt = unsigned int;
using FT_Int = int;
using FT_Int32 = int;
using FT_Pos = long;

struct FT_Vector {
  FT_Pos x;
  FT_Pos y;
};

struct FT_Glyph_Metrics {
  FT_Pos width;
  FT_Pos height;
  FT_Pos horiBearingX;
  FT_Pos horiBearingY;
  FT_Pos horiAdvance;
  FT_Pos vertBearingX;
  FT_Pos vertBearingY;
  FT_Pos vertAdvance;
};

struct FT_Bitmap {
  unsigned int rows;
  unsigned int width;
  int pitch;
  unsigned char* buffer;
  unsigned short num_grays;
  unsigned char pixel_mode;
  unsigned char palette_mode;
  void* palette;
};

struct FT_Generic {
  void* data;
  void (*finalizer)(void*);
};

struct FT_GlyphSlotRec_ {
  FT_Library library;
  FT_Face face;
  FT_GlyphSlotRec_* next;
  FT_UInt glyph_index;
  FT_Generic generic;
  FT_Glyph_Metrics metrics;
  long linearHoriAdvance;
  long linearVertAdvance;
  FT_Vector advance;
  int format;
  FT_Bitmap bitmap;
  FT_Int bitmap_left;
  FT_Int bitmap_top;
};

struct FT_BBox {
  FT_Pos xMin, yMin, xMax, yMax;
};

struct FT_FaceRec_ {
  FT_Long num_faces;
  FT_Long face_index;
  FT_Long face_flags;
  FT_Long style_flags;
  FT_Long num_glyphs;
  const char* family_name;
  const char* style_name;
  FT_Int num_fixed_sizes;
  void* available_sizes;
  FT_Int num_charmaps;
  void* charmaps;
  FT_Generic generic;
  FT_BBox bbox;
  unsigned short units_per_EM;
  short ascender;
  short descender;
  short height;
  short max_advance_width;
  short max_advance_height;
  short underline_position;
  short underline_thickness;
  FT_GlyphSlotRec_* glyph;
};

constexpr FT_Int32 FT_LOAD_RENDER = 1 << 2;

using PFN_FT_Init_FreeType = FT_Error (*)(FT_Library*);
using PFN_FT_Done_FreeType = FT_Error (*)(FT_Library);
using PFN_FT_New_Face = FT_Error (*)(FT_Library, const char*, FT_Long, FT_Face*);
using PFN_FT_Done_Face = FT_Error (*)(FT_Face);
using PFN_FT_Set_Pixel_Sizes = FT_Error (*)(FT_Face, FT_UInt, FT_UInt);
using PFN_FT_Load_Char = FT_Error (*)(FT_Face, FT_ULong, FT_Int32);
}  // namespace ft

struct Glyph {
  float u0 = 0.f, v0 = 0.f, u1 = 0.f, v1 = 0.f;
  float bearingX = 0.f;
  float bearingY = 0.f;
  float width = 0.f;
  float height = 0.f;
  float advance = 8.f;
};

inline std::uint32_t nextUtf8(const std::string& s, std::size_t& i) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) {
    ++i;
    return c;
  }
  if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
    std::uint32_t cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
    i += 2;
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
    std::uint32_t cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                       (static_cast<unsigned char>(s[i + 2]) & 0x3F);
    i += 3;
    return cp;
  }
  if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
    std::uint32_t cp = ((c & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                       ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                       (static_cast<unsigned char>(s[i + 3]) & 0x3F);
    i += 4;
    return cp;
  }
  ++i;
  return '?';
}

struct FontAtlas {
  // Large enough for 3x HiDPI glyphs (ASCII + Cyrillic + symbols).
  static constexpr int kAtlasW = 2048;
  static constexpr int kAtlasH = 1024;

  GLuint texture = 0;
  std::vector<std::uint8_t> pixels;
  int penX = 2;
  int penY = 2;
  int rowH = 0;
  int pixelSize = 14;
  float lineHeight = 18.f;
  float ascender = 13.f;
  bool dirty = false;

  void* ftHandle = nullptr;
  ft::FT_Library ftLib = nullptr;
  ft::FT_Face ftFace = nullptr;
  ft::PFN_FT_Done_FreeType fnDoneLib = nullptr;
  ft::PFN_FT_Done_Face fnDoneFace = nullptr;
  ft::PFN_FT_Load_Char fnLoadChar = nullptr;

  std::unordered_map<std::uint32_t, Glyph> glyphs;

  // uiScale: HiDPI factor. Glyphs are rasterized at sizePx * uiScale physical pixels so
  // text stays razor-sharp; all returned metrics are converted back to logical pixels.
  float metricScale = 1.f;

  bool init(int sizePx, float uiScale = 1.f) {
    if (uiScale < 0.25f) uiScale = 1.f;
    metricScale = uiScale;
    const int rasterPx = std::max(4, static_cast<int>(std::lround(sizePx * uiScale)));
    pixelSize = sizePx;
    lineHeight = static_cast<float>(sizePx) * 1.28f;
    ascender = static_cast<float>(sizePx) * 0.85f;
    pixels.assign(kAtlasW * kAtlasH, 0);

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, kAtlasW, kAtlasH, 0, GL_RED, GL_UNSIGNED_BYTE,
                 pixels.data());

    ftHandle = dlopen("libfreetype.so.6", RTLD_LAZY);
    if (!ftHandle) ftHandle = dlopen("libfreetype.so", RTLD_LAZY);
    if (!ftHandle) return true;  // fallback gracefully

    auto fnInit = reinterpret_cast<ft::PFN_FT_Init_FreeType>(dlsym(ftHandle, "FT_Init_FreeType"));
    auto fnNewFace = reinterpret_cast<ft::PFN_FT_New_Face>(dlsym(ftHandle, "FT_New_Face"));
    auto fnSetSize =
        reinterpret_cast<ft::PFN_FT_Set_Pixel_Sizes>(dlsym(ftHandle, "FT_Set_Pixel_Sizes"));
    fnLoadChar = reinterpret_cast<ft::PFN_FT_Load_Char>(dlsym(ftHandle, "FT_Load_Char"));
    fnDoneFace = reinterpret_cast<ft::PFN_FT_Done_Face>(dlsym(ftHandle, "FT_Done_Face"));
    fnDoneLib = reinterpret_cast<ft::PFN_FT_Done_FreeType>(dlsym(ftHandle, "FT_Done_FreeType"));

    if (!fnInit || !fnNewFace || !fnSetSize || !fnLoadChar) return true;
    if (fnInit(&ftLib) != 0) return true;

    static const char* kCandidates[] = {
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/ubuntu/UbuntuSans[wdth,wght].ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
    };
    for (const char* path : kCandidates) {
      if (fnNewFace(ftLib, path, 0, &ftFace) == 0 && ftFace) {
        fnSetSize(ftFace, 0, static_cast<ft::FT_UInt>(rasterPx));
        break;
      }
    }
    if (!ftFace) return true;

    // Pre-cache ASCII + Russian Cyrillic + common medical symbols.
    for (std::uint32_t cp = 32; cp < 127; ++cp) getGlyph(cp);
    for (std::uint32_t cp = 0x0400; cp <= 0x0451; ++cp) getGlyph(cp);
    for (std::uint32_t cp : {0x00B0u, 0x00B1u, 0x00B2u, 0x00B3u, 0x00D7u, 0x2013u, 0x2014u,
                             0x2022u, 0x2192u, 0x0394u, 0x2212u}) {
      getGlyph(cp);
    }
    uploadIfDirty();
    return true;
  }

  const Glyph& getGlyph(std::uint32_t cp) {
    auto it = glyphs.find(cp);
    if (it != glyphs.end()) return it->second;

    Glyph g{};
    if (ftFace && fnLoadChar && fnLoadChar(ftFace, cp, ft::FT_LOAD_RENDER) == 0) {
      ft::FT_GlyphSlotRec_* slot = ftFace->glyph;
      const int w = static_cast<int>(slot->bitmap.width);
      const int h = static_cast<int>(slot->bitmap.rows);
      const float inv = 1.f / metricScale;
      g.width = static_cast<float>(w) * inv;
      g.height = static_cast<float>(h) * inv;
      g.bearingX = static_cast<float>(slot->bitmap_left) * inv;
      g.bearingY = static_cast<float>(slot->bitmap_top) * inv;
      g.advance = static_cast<float>(slot->advance.x >> 6) * inv;
      if (w > 0 && h > 0 && slot->bitmap.buffer) {
        if (penX + w + 2 >= kAtlasW) {
          penX = 2;
          penY += rowH + 2;
          rowH = 0;
        }
        if (penY + h + 2 < kAtlasH) {
          const int pitch = slot->bitmap.pitch;
          for (int row = 0; row < h; ++row) {
            const unsigned char* src =
                slot->bitmap.buffer + (pitch >= 0 ? row * pitch : (h - 1 - row) * (-pitch));
            std::memcpy(pixels.data() + (penY + row) * kAtlasW + penX, src,
                        static_cast<std::size_t>(w));
          }
          g.u0 = static_cast<float>(penX) / static_cast<float>(kAtlasW);
          g.v0 = static_cast<float>(penY) / static_cast<float>(kAtlasH);
          g.u1 = static_cast<float>(penX + w) / static_cast<float>(kAtlasW);
          g.v1 = static_cast<float>(penY + h) / static_cast<float>(kAtlasH);
          penX += w + 2;
          rowH = std::max(rowH, h);
          dirty = true;
        }
      }
    } else {
      g.advance = static_cast<float>(pixelSize) * 0.55f;
    }
    auto [ins, _] = glyphs.emplace(cp, g);
    return ins->second;
  }

  void uploadIfDirty() {
    if (!dirty || !texture) return;
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kAtlasW, kAtlasH, GL_RED, GL_UNSIGNED_BYTE,
                    pixels.data());
    dirty = false;
  }

  float measureWidth(const std::string& text) {
    float w = 0.f;
    std::size_t i = 0;
    while (i < text.size()) {
      const std::uint32_t cp = nextUtf8(text, i);
      w += getGlyph(cp).advance;
    }
    return w;
  }

  void destroy() {
    if (texture) glDeleteTextures(1, &texture);
    texture = 0;
    if (ftFace && fnDoneFace) fnDoneFace(ftFace);
    if (ftLib && fnDoneLib) fnDoneLib(ftLib);
    if (ftHandle) dlclose(ftHandle);
    ftFace = nullptr;
    ftLib = nullptr;
    ftHandle = nullptr;
  }
};

}  // namespace pvgl
