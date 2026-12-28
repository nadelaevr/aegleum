#pragma once
// Быстрая аффинная растеризация NIfTI-карт и масок сегментации прямо в
// 32-битный BGRA DIB-буфер (без GDI SetPixelV и без пересчёта 4 матриц
// на каждый пиксель). Кроссплатформенный заголовок — покрыт unit-тестами
// и бенчмарком в core/tests/overlay_raster_test.cpp.

#include "nifti.hpp"
#include "volume_grid.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pet {

struct OverlayBBox {
  int minI = 0, maxI = -1;
  int minJ = 0, maxJ = -1;
  int minK = 0, maxK = -1;
  bool valid = false;
};

// Вычисляет 3D bounding box непустых вокселей (>= threshold) один раз при
// загрузке маски/карты, чтобы при прокрутке срезов пропускать пустые участки
// и пустые срезы за O(1).
inline OverlayBBox computeOverlayBBox(const NiftiVolume& vol, double threshold) {
  OverlayBBox box;
  if (!vol.valid()) return box;
  const int nx = vol.dim[0];
  const int ny = vol.dim[1];
  const int nz = vol.dim[2];
  const int frame = std::clamp(vol.activeFrame, 0, vol.frames - 1);
  const std::size_t base = static_cast<std::size_t>(frame) * vol.voxelCount();
  if (base + vol.voxelCount() > vol.values.size()) return box;
  int minI = nx, maxI = -1;
  int minJ = ny, maxJ = -1;
  int minK = nz, maxK = -1;
  for (int k = 0; k < nz; ++k) {
    const std::size_t zOff = base + static_cast<std::size_t>(k) * static_cast<std::size_t>(ny) *
                                        static_cast<std::size_t>(nx);
    bool sliceAny = false;
    for (int j = 0; j < ny; ++j) {
      const std::size_t rowOff = zOff + static_cast<std::size_t>(j) * static_cast<std::size_t>(nx);
      for (int i = 0; i < nx; ++i) {
        const float v = vol.values[rowOff + static_cast<std::size_t>(i)];
        if (std::isfinite(v) && static_cast<double>(v) >= threshold) {
          if (i < minI) minI = i;
          if (i > maxI) maxI = i;
          if (j < minJ) minJ = j;
          if (j > maxJ) maxJ = j;
          sliceAny = true;
        }
      }
    }
    if (sliceAny) {
      if (k < minK) minK = k;
      if (k > maxK) maxK = k;
    }
  }
  if (maxI >= minI && maxJ >= minJ && maxK >= minK) {
    box.minI = minI; box.maxI = maxI;
    box.minJ = minJ; box.maxJ = maxJ;
    box.minK = minK; box.maxK = maxK;
    box.valid = true;
  }
  return box;
}

struct OverlayViewTransform {
  int areaLeft = 0;
  int areaTop = 0;
  int areaRight = 0;
  int areaBottom = 0;
  int viewWidth = 0;
  int viewHeight = 0;
  double panX = 0.0;
  double panY = 0.0;
  double scaleX = 1.0;
  double scaleY = 1.0;
  int viewMode = 0;  // 0 = axial, 1..3 = MPR
  int sliceIndex = 0;
  int uAxis = 0;
  int uSign = 1;
  int uSize = 0;
  int vAxis = 1;
  bool vFlip = false;
  int vSize = 0;
  int fixedAxis = 2;
};

namespace detail {

inline void gridPointMmLocal(const VolumeGrid& grid, const double voxel[3], double mm[3]) {
  for (int c = 0; c < 3; ++c) {
    mm[c] = grid.origin[c] +
            grid.rowDirection[c] * grid.spacingX * voxel[0] +
            grid.columnDirection[c] * grid.spacingY * voxel[1] +
            grid.normalDirection[c] * grid.spacingZ * voxel[2];
  }
}

inline void mmToNiftiIndexLocal(const NiftiVolume& vol, const double mm[3], double idx[3]) {
  for (int a = 0; a < 3; ++a) {
    const double sp = std::max(1e-6, static_cast<double>(vol.spacing[a]));
    double along = 0.0;
    for (int c = 0; c < 3; ++c) {
      along += (mm[c] - static_cast<double>(vol.origin[c])) *
               static_cast<double>(vol.direction[a][c]);
    }
    idx[a] = along / sp;
  }
}

inline void screenToNiftiIndex(const VolumeGrid& ct, const NiftiVolume& vol,
                               const OverlayViewTransform& vt,
                               double sx, double sy, double idx[3]) {
  const double w = static_cast<double>(std::max(vt.areaRight - vt.areaLeft, 1));
  const double h = static_cast<double>(std::max(vt.areaBottom - vt.areaTop, 1));
  const double nx = (sx - static_cast<double>(vt.areaLeft)) / w;
  const double ny = (sy - static_cast<double>(vt.areaTop)) / h;
  const double px = ((nx - 0.5 - vt.panX) / vt.scaleX + 0.5) * static_cast<double>(vt.viewWidth);
  const double py = ((ny - 0.5 - vt.panY) / vt.scaleY + 0.5) * static_cast<double>(vt.viewHeight);
  double voxel[3] = {0.0, 0.0, 0.0};
  if (vt.viewMode == 0) {
    voxel[0] = px;
    voxel[1] = py;
    voxel[2] = static_cast<double>(vt.sliceIndex);
  } else {
    voxel[vt.uAxis] = vt.uSign < 0 ? (static_cast<double>(vt.uSize - 1) - px) : px;
    voxel[vt.vAxis] = vt.vFlip ? (static_cast<double>(vt.vSize - 1) - py) : py;
    voxel[vt.fixedAxis] = static_cast<double>(vt.sliceIndex);
  }
  double mm[3] = {0.0, 0.0, 0.0};
  gridPointMmLocal(ct, voxel, mm);
  mmToNiftiIndexLocal(vol, mm, idx);
}

inline bool computeClippedImageRect(const OverlayViewTransform& vt, int fbWidth, int fbHeight,
                                    int& x0, int& y0, int& x1, int& y1) {
  if (vt.viewWidth <= 0 || vt.viewHeight <= 0) return false;
  if (vt.scaleX <= 0.0 || vt.scaleY <= 0.0) return false;
  const double w = static_cast<double>(std::max(vt.areaRight - vt.areaLeft, 1));
  const double h = static_cast<double>(std::max(vt.areaBottom - vt.areaTop, 1));
  const double nxMin = 0.5 + vt.panX - 0.5 * vt.scaleX;
  const double nxMax = 0.5 + vt.panX + 0.5 * vt.scaleX;
  const double nyMin = 0.5 + vt.panY - 0.5 * vt.scaleY;
  const double nyMax = 0.5 + vt.panY + 0.5 * vt.scaleY;
  const int imgL = static_cast<int>(std::floor(static_cast<double>(vt.areaLeft) + nxMin * w));
  const int imgR = static_cast<int>(std::ceil(static_cast<double>(vt.areaLeft) + nxMax * w));
  const int imgT = static_cast<int>(std::floor(static_cast<double>(vt.areaTop) + nyMin * h));
  const int imgB = static_cast<int>(std::ceil(static_cast<double>(vt.areaTop) + nyMax * h));

  x0 = std::max({vt.areaLeft, imgL, 0});
  y0 = std::max({vt.areaTop, imgT, 0});
  x1 = std::min({vt.areaRight, imgR, fbWidth});
  y1 = std::min({vt.areaBottom, imgB, fbHeight});
  return x0 < x1 && y0 < y1;
}

inline bool rectIntersectsBBox(const double base[3], const double dx[3], const double dy[3],
                               int x0, int y0, int x1, int y1, const OverlayBBox& bbox) {
  if (!bbox.valid) return true;
  const double xs[2] = {static_cast<double>(x0), static_cast<double>(x1 - 1)};
  const double ys[2] = {static_cast<double>(y0), static_cast<double>(y1 - 1)};
  const double bMin[3] = {bbox.minI - 0.5, bbox.minJ - 0.5, bbox.minK - 0.5};
  const double bMax[3] = {bbox.maxI + 0.5, bbox.maxJ + 0.5, bbox.maxK + 0.5};
  for (int a = 0; a < 3; ++a) {
    double lo = 1e30, hi = -1e30;
    for (double x : xs) {
      for (double y : ys) {
        const double v = base[a] + x * dx[a] + y * dy[a];
        if (v < lo) lo = v;
        if (v > hi) hi = v;
      }
    }
    if (hi < bMin[a] || lo > bMax[a]) return false;
  }
  return true;
}

inline std::uint32_t makeBgra(int r, int g, int b) {
  if (r > 250 && g < 5 && b > 250) g = 6;
  return (static_cast<std::uint32_t>(std::clamp(r, 0, 255)) << 16) |
         (static_cast<std::uint32_t>(std::clamp(g, 0, 255)) << 8) |
         static_cast<std::uint32_t>(std::clamp(b, 0, 255));
}

}  // namespace detail

enum class MapPalette : int {
  Hot = 0,
  Turbo = 1,
  Viridis = 2,
  Plasma = 3,
  CoolWarm = 4,
  Count = 5,
};

namespace detail {

struct RgbStop {
  double t;
  int r, g, b;
};

inline std::array<std::uint32_t, 256> buildLutFromStops(const RgbStop* stops, std::size_t n) {
  std::array<std::uint32_t, 256> lut{};
  for (int i = 0; i < 256; ++i) {
    const double t = static_cast<double>(i) / 255.0;
    std::size_t seg = 0;
    while (seg + 2 < n && t > stops[seg + 1].t) ++seg;
    const RgbStop& a = stops[seg];
    const RgbStop& b = stops[seg + 1];
    const double span = (b.t - a.t > 1e-9) ? (b.t - a.t) : 1.0;
    const double u = std::clamp((t - a.t) / span, 0.0, 1.0);
    const int r = static_cast<int>(std::lround(a.r + (b.r - a.r) * u));
    const int g = static_cast<int>(std::lround(a.g + (b.g - a.g) * u));
    const int bl = static_cast<int>(std::lround(a.b + (b.b - a.b) * u));
    lut[static_cast<std::size_t>(i)] = makeBgra(r, g, bl);
  }
  return lut;
}

inline const std::array<std::uint32_t, 256>& cachedMapPaletteLut(MapPalette palette) {
  static const std::array<std::uint32_t, 256> kHot = [] {
    static constexpr RgbStop stops[] = {
        {0.00, 180,  42,  14},
        {0.25, 240,  96,  20},
        {0.55, 255, 168,  34},
        {0.82, 255, 224,  92},
        {1.00, 255, 250, 210},
    };
    return buildLutFromStops(stops, sizeof(stops) / sizeof(stops[0]));
  }();
  static const std::array<std::uint32_t, 256> kTurbo = [] {
    static constexpr RgbStop stops[] = {
        {0.00,  48,  18,  59},
        {0.18,  65, 105, 225},
        {0.38,  34, 198, 178},
        {0.58, 164, 232,  60},
        {0.78, 251, 148,  38},
        {1.00, 186,  28,  18},
    };
    return buildLutFromStops(stops, sizeof(stops) / sizeof(stops[0]));
  }();
  static const std::array<std::uint32_t, 256> kViridis = [] {
    static constexpr RgbStop stops[] = {
        {0.00,  68,   1,  84},
        {0.25,  59,  82, 139},
        {0.50,  33, 145, 140},
        {0.75,  94, 201,  98},
        {1.00, 253, 231,  37},
    };
    return buildLutFromStops(stops, sizeof(stops) / sizeof(stops[0]));
  }();
  static const std::array<std::uint32_t, 256> kPlasma = [] {
    static constexpr RgbStop stops[] = {
        {0.00,  13,   8, 135},
        {0.25, 126,   3, 168},
        {0.50, 204,  71, 120},
        {0.75, 248, 149,  64},
        {1.00, 240, 249,  33},
    };
    return buildLutFromStops(stops, sizeof(stops) / sizeof(stops[0]));
  }();
  static const std::array<std::uint32_t, 256> kCoolWarm = [] {
    static constexpr RgbStop stops[] = {
        {0.00,  59,  76, 192},
        {0.25, 124, 159, 249},
        {0.50, 221, 221, 221},
        {0.75, 244, 152, 118},
        {1.00, 180,   4,  38},
    };
    return buildLutFromStops(stops, sizeof(stops) / sizeof(stops[0]));
  }();
  switch (palette) {
    case MapPalette::Turbo: return kTurbo;
    case MapPalette::Viridis: return kViridis;
    case MapPalette::Plasma: return kPlasma;
    case MapPalette::CoolWarm: return kCoolWarm;
    case MapPalette::Hot:
    default: return kHot;
  }
}

inline float sampleTrilinear(const float* data, int dim0, int dim1, int dim2,
                             std::size_t strideY, std::size_t strideZ,
                             double ix, double iy, double iz) {
  int x0 = static_cast<int>(std::floor(ix));
  int y0 = static_cast<int>(std::floor(iy));
  int z0 = static_cast<int>(std::floor(iz));
  const double fx = ix - static_cast<double>(x0);
  const double fy = iy - static_cast<double>(y0);
  const double fz = iz - static_cast<double>(z0);
  int x1 = x0 + 1;
  int y1 = y0 + 1;
  int z1 = z0 + 1;
  if (x0 < 0) x0 = 0; else if (x0 >= dim0) x0 = dim0 - 1;
  if (x1 < 0) x1 = 0; else if (x1 >= dim0) x1 = dim0 - 1;
  if (y0 < 0) y0 = 0; else if (y0 >= dim1) y0 = dim1 - 1;
  if (y1 < 0) y1 = 0; else if (y1 >= dim1) y1 = dim1 - 1;
  if (z0 < 0) z0 = 0; else if (z0 >= dim2) z0 = dim2 - 1;
  if (z1 < 0) z1 = 0; else if (z1 >= dim2) z1 = dim2 - 1;

  const std::size_t z0Off = static_cast<std::size_t>(z0) * strideZ;
  const std::size_t z1Off = static_cast<std::size_t>(z1) * strideZ;
  const std::size_t y0Off = static_cast<std::size_t>(y0) * strideY;
  const std::size_t y1Off = static_cast<std::size_t>(y1) * strideY;

  const float c000 = data[z0Off + y0Off + static_cast<std::size_t>(x0)];
  const float c100 = data[z0Off + y0Off + static_cast<std::size_t>(x1)];
  const float c010 = data[z0Off + y1Off + static_cast<std::size_t>(x0)];
  const float c110 = data[z0Off + y1Off + static_cast<std::size_t>(x1)];
  const float c001 = data[z1Off + y0Off + static_cast<std::size_t>(x0)];
  const float c101 = data[z1Off + y0Off + static_cast<std::size_t>(x1)];
  const float c011 = data[z1Off + y1Off + static_cast<std::size_t>(x0)];
  const float c111 = data[z1Off + y1Off + static_cast<std::size_t>(x1)];

  const double c00 = c000 + (c100 - c000) * fx;
  const double c10 = c010 + (c110 - c010) * fx;
  const double c01 = c001 + (c101 - c001) * fx;
  const double c11 = c011 + (c111 - c011) * fx;
  const double c0 = c00 + (c10 - c00) * fy;
  const double c1 = c01 + (c11 - c01) * fy;
  return static_cast<float>(c0 + (c1 - c0) * fz);
}

}  // namespace detail

inline std::array<std::uint32_t, 256> buildMapColorLut(MapPalette palette = MapPalette::Hot) {
  return detail::cachedMapPaletteLut(palette);
}

inline std::uint32_t sampleMapPaletteBgra(MapPalette palette, double t, std::uint8_t alpha = 0) {
  const auto& lut = detail::cachedMapPaletteLut(palette);
  int idx = static_cast<int>(std::lround(std::clamp(t, 0.0, 1.0) * 255.0));
  if (idx < 0) idx = 0;
  else if (idx > 255) idx = 255;
  return (static_cast<std::uint32_t>(alpha) << 24) | (lut[static_cast<std::size_t>(idx)] & 0x00FFFFFFu);
}

inline int rasterizeMapOverlayBGRA(std::uint32_t* pixels, int fbWidth, int fbHeight,
                                   const VolumeGrid& ct, const NiftiVolume& vol,
                                   const OverlayBBox& bbox, const OverlayViewTransform& vt,
                                   double low, double high, bool translucent = true,
                                   MapPalette palette = MapPalette::Hot, bool smooth = false,
                                   double opacity = 200.0 / 255.0) {
  if (!pixels || fbWidth <= 0 || fbHeight <= 0) return 0;
  if (!vol.valid() || ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return 0;
  if (vt.viewMode < 0 || vt.viewMode > 3) return 0;

  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  if (!detail::computeClippedImageRect(vt, fbWidth, fbHeight, x0, y0, x1, y1)) return 0;

  double base[3], p10[3], p01[3];
  detail::screenToNiftiIndex(ct, vol, vt, 0.0, 0.0, base);
  detail::screenToNiftiIndex(ct, vol, vt, 1.0, 0.0, p10);
  detail::screenToNiftiIndex(ct, vol, vt, 0.0, 1.0, p01);
  const double dx[3] = {p10[0] - base[0], p10[1] - base[1], p10[2] - base[2]};
  const double dy[3] = {p01[0] - base[0], p01[1] - base[1], p01[2] - base[2]};

  // Расширяем bbox на 1 воксель при трилинейной интерполяции, чтобы не отсекать мягкий край.
  OverlayBBox testBox = bbox;
  if (smooth && testBox.valid) {
    testBox.minI = std::max(0, testBox.minI - 1);
    testBox.minJ = std::max(0, testBox.minJ - 1);
    testBox.minK = std::max(0, testBox.minK - 1);
    testBox.maxI = std::min(vol.dim[0] - 1, testBox.maxI + 1);
    testBox.maxJ = std::min(vol.dim[1] - 1, testBox.maxJ + 1);
    testBox.maxK = std::min(vol.dim[2] - 1, testBox.maxK + 1);
  }
  if (!detail::rectIntersectsBBox(base, dx, dy, x0, y0, x1, y1, testBox)) return 0;

  const int dim0 = vol.dim[0];
  const int dim1 = vol.dim[1];
  const int dim2 = vol.dim[2];
  const double max0 = static_cast<double>(dim0) - 0.5;
  const double max1 = static_cast<double>(dim1) - 0.5;
  const double max2 = static_cast<double>(dim2) - 0.5;
  const int frame = std::clamp(vol.activeFrame, 0, vol.frames - 1);
  const float* data = vol.values.data() + static_cast<std::size_t>(frame) * vol.voxelCount();
  const std::size_t strideY = static_cast<std::size_t>(dim0);
  const std::size_t strideZ = static_cast<std::size_t>(dim0) * static_cast<std::size_t>(dim1);

  const double span = (high - low > 1e-9) ? (high - low) : 1.0;
  const double invSpan = 1.0 / span;
  const float lowF = static_cast<float>(low);
  const float highF = static_cast<float>(high);
  const auto& lut = detail::cachedMapPaletteLut(palette);

  int drawn = 0;
  if (smooth) {
    // Сглаженная трилинейная интерполяция + мягкий альфа-блендинг (без «шахматки»).
    const double dx0 = dx[0], dx1 = dx[1], dx2 = dx[2];
    for (int sy = y0; sy < y1; ++sy) {
      double ix = base[0] + static_cast<double>(x0) * dx0 + static_cast<double>(sy) * dy[0];
      double iy = base[1] + static_cast<double>(x0) * dx1 + static_cast<double>(sy) * dy[1];
      double iz = base[2] + static_cast<double>(x0) * dx2 + static_cast<double>(sy) * dy[2];
      std::uint32_t* row = pixels + static_cast<std::size_t>(sy) * static_cast<std::size_t>(fbWidth);
      for (int sx = x0; sx < x1; ++sx, ix += dx0, iy += dx1, iz += dx2) {
        if (ix < -0.5 || ix > max0 || iy < -0.5 || iy > max1 || iz < -0.5 || iz > max2) continue;
        const float val = detail::sampleTrilinear(data, dim0, dim1, dim2, strideY, strideZ, ix, iy, iz);
        if (!std::isfinite(val) || val < lowF) continue;
        const double t = std::clamp((static_cast<double>(val) - low) * invSpan, 0.0, 1.0);
        int lutIdx = static_cast<int>(t * 255.0);
        if (lutIdx < 0) lutIdx = 0;
        else if (lutIdx > 255) lutIdx = 255;
        const double op = std::clamp(opacity, 0.05, 1.0);
        std::uint32_t alpha = static_cast<std::uint32_t>(std::clamp(std::lround(op * 255.0), 8L, 255L));
        if (translucent) {
          // Мягкое затухание у границы порога с масштабированием по пользовательской прозрачности.
          const double edge = std::min(1.0, t * 8.0);
          const double baseA = 0.38 + 0.62 * edge;
          alpha = static_cast<std::uint32_t>(std::clamp(std::lround(baseA * op * 255.0), 8L, 255L));
        }
        row[sx] = (alpha << 24) | (lut[static_cast<std::size_t>(lutIdx)] & 0x00FFFFFFu);
        ++drawn;
      }
    }
    return drawn;
  }

  // Режим ближайшего соседа (совместим с быстрым дискретным отсечением).
  const double invSpan255 = 255.0 * invSpan;
  for (int sy = y0; sy < y1; ++sy) {
    double ix = base[0] + static_cast<double>(x0) * dx[0] + static_cast<double>(sy) * dy[0];
    double iy = base[1] + static_cast<double>(x0) * dx[1] + static_cast<double>(sy) * dy[1];
    double iz = base[2] + static_cast<double>(x0) * dx[2] + static_cast<double>(sy) * dy[2];
    std::uint32_t* row = pixels + static_cast<std::size_t>(sy) * static_cast<std::size_t>(fbWidth);
    const int xStep = translucent ? 2 : 1;
    int sx = x0;
    if (translucent && ((sx + sy) & 1) != 0) {
      ++sx;
      ix += dx[0]; iy += dx[1]; iz += dx[2];
    }
    const double stepDx0 = dx[0] * xStep;
    const double stepDx1 = dx[1] * xStep;
    const double stepDx2 = dx[2] * xStep;
    for (; sx < x1; sx += xStep, ix += stepDx0, iy += stepDx1, iz += stepDx2) {
      if (ix < -0.5 || ix > max0 || iy < -0.5 || iy > max1 || iz < -0.5 || iz > max2) continue;
      int vx = static_cast<int>(ix + 0.5);
      int vy = static_cast<int>(iy + 0.5);
      int vz = static_cast<int>(iz + 0.5);
      if (vx >= dim0) vx = dim0 - 1;
      if (vy >= dim1) vy = dim1 - 1;
      if (vz >= dim2) vz = dim2 - 1;
      const float val = data[static_cast<std::size_t>(vz) * strideZ +
                             static_cast<std::size_t>(vy) * strideY +
                             static_cast<std::size_t>(vx)];
      if (!std::isfinite(val) || val < lowF) continue;
      int lutIdx = static_cast<int>((static_cast<double>(val) - low) * invSpan255);
      if (lutIdx < 0) lutIdx = 0;
      else if (lutIdx > 255) lutIdx = 255;
      const std::uint32_t nnAlpha = static_cast<std::uint32_t>(std::clamp(std::lround(std::clamp(opacity, 0.05, 1.0) * 255.0), 8L, 255L));
      row[sx] = (nnAlpha << 24) | (lut[static_cast<std::size_t>(lutIdx)] & 0x00FFFFFFu);
      ++drawn;
    }
  }
  return drawn;
}

inline int rasterizeMaskOverlayBGRA(std::uint32_t* pixels, int fbWidth, int fbHeight,
                                    const VolumeGrid& ct, const NiftiVolume& vol,
                                    const OverlayBBox& bbox, const OverlayViewTransform& vt,
                                    double threshold, std::uint32_t contourColor,
                                    std::uint32_t fillColor, bool fillInterior = true,
                                    double opacity = 1.0) {
  if (!pixels || fbWidth <= 0 || fbHeight <= 0) return 0;
  if (!vol.valid() || ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return 0;
  if (vt.viewMode < 0 || vt.viewMode > 3) return 0;

  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  if (!detail::computeClippedImageRect(vt, fbWidth, fbHeight, x0, y0, x1, y1)) return 0;

  double base[3], p10[3], p01[3];
  detail::screenToNiftiIndex(ct, vol, vt, 0.0, 0.0, base);
  detail::screenToNiftiIndex(ct, vol, vt, 1.0, 0.0, p10);
  detail::screenToNiftiIndex(ct, vol, vt, 0.0, 1.0, p01);
  const double dx[3] = {p10[0] - base[0], p10[1] - base[1], p10[2] - base[2]};
  const double dy[3] = {p01[0] - base[0], p01[1] - base[1], p01[2] - base[2]};

  if (!detail::rectIntersectsBBox(base, dx, dy, x0, y0, x1, y1, bbox)) return 0;

  const int dim0 = vol.dim[0];
  const int dim1 = vol.dim[1];
  const int dim2 = vol.dim[2];
  const double max0 = static_cast<double>(dim0) - 0.5;
  const double max1 = static_cast<double>(dim1) - 0.5;
  const double max2 = static_cast<double>(dim2) - 0.5;
  const int frame = std::clamp(vol.activeFrame, 0, vol.frames - 1);
  const float* data = vol.values.data() + static_cast<std::size_t>(frame) * vol.voxelCount();
  const std::size_t strideY = static_cast<std::size_t>(dim0);
  const std::size_t strideZ = static_cast<std::size_t>(dim0) * static_cast<std::size_t>(dim1);
  const float thrF = static_cast<float>(threshold);

  const int rw = x1 - x0;
  const int rh = y1 - y0;
  thread_local std::vector<std::uint8_t> maskBuf;
  const std::size_t total = static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh);
  maskBuf.assign(total, 0);

  int hitCount = 0;
  int hitMinX = rw, hitMaxX = -1, hitMinY = rh, hitMaxY = -1;
  for (int ly = 0; ly < rh; ++ly) {
    const int sy = y0 + ly;
    double ix = base[0] + static_cast<double>(x0) * dx[0] + static_cast<double>(sy) * dy[0];
    double iy = base[1] + static_cast<double>(x0) * dx[1] + static_cast<double>(sy) * dy[1];
    double iz = base[2] + static_cast<double>(x0) * dx[2] + static_cast<double>(sy) * dy[2];
    std::uint8_t* mrow = maskBuf.data() + static_cast<std::size_t>(ly) * static_cast<std::size_t>(rw);
    for (int lx = 0; lx < rw; ++lx, ix += dx[0], iy += dx[1], iz += dx[2]) {
      if (ix < -0.5 || ix > max0 || iy < -0.5 || iy > max1 || iz < -0.5 || iz > max2) continue;
      int vx = static_cast<int>(ix + 0.5);
      int vy = static_cast<int>(iy + 0.5);
      int vz = static_cast<int>(iz + 0.5);
      if (vx >= dim0) vx = dim0 - 1;
      if (vy >= dim1) vy = dim1 - 1;
      if (vz >= dim2) vz = dim2 - 1;
      const float val = data[static_cast<std::size_t>(vz) * strideZ +
                             static_cast<std::size_t>(vy) * strideY +
                             static_cast<std::size_t>(vx)];
      if (std::isfinite(val) && val >= thrF) {
        mrow[lx] = 1;
        ++hitCount;
        if (lx < hitMinX) hitMinX = lx;
        if (lx > hitMaxX) hitMaxX = lx;
        if (ly < hitMinY) hitMinY = ly;
        if (ly > hitMaxY) hitMaxY = ly;
      }
    }
  }
  if (hitCount == 0) return 0;

  int drawn = 0;
  for (int ly = hitMinY; ly <= hitMaxY; ++ly) {
    const int sy = y0 + ly;
    std::uint32_t* row = pixels + static_cast<std::size_t>(sy) * static_cast<std::size_t>(fbWidth);
    const std::uint8_t* mrow = maskBuf.data() + static_cast<std::size_t>(ly) * static_cast<std::size_t>(rw);
    const std::uint8_t* mup = ly > 0 ? mrow - rw : nullptr;
    const std::uint8_t* mdn = ly + 1 < rh ? mrow + rw : nullptr;
    for (int lx = hitMinX; lx <= hitMaxX; ++lx) {
      if (!mrow[lx]) continue;
      const bool edge = (lx == 0 || !mrow[lx - 1]) ||
                        (lx + 1 == rw || !mrow[lx + 1]) ||
                        (!mup || !mup[lx]) ||
                        (!mdn || !mdn[lx]);
      const int sx = x0 + lx;
      if (opacity >= 0.999) {
        if (edge) {
          row[sx] = contourColor;
          ++drawn;
        } else if (fillInterior && ((sx + sy) & 1) == 0) {
          row[sx] = fillColor;
          ++drawn;
        }
      } else {
        const double op = std::clamp(opacity, 0.05, 1.0);
        if (edge) {
          const std::uint32_t ea = static_cast<std::uint32_t>(std::clamp(std::lround(std::min(1.0, op * 1.15) * 255.0), 16L, 255L));
          row[sx] = (ea << 24) | (contourColor & 0x00FFFFFFu);
          ++drawn;
        } else if (fillInterior) {
          const std::uint32_t fa = static_cast<std::uint32_t>(std::clamp(std::lround(op * 0.52 * 255.0), 8L, 240L));
          row[sx] = (fa << 24) | (fillColor & 0x00FFFFFFu);
          ++drawn;
        }
      }
    }
  }
  return drawn;
}

}  // namespace pet
