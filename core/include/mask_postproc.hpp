#pragma once
// Постобработка и 2D-правка бинарных масок сегментации без повторного запуска
// нейросети: неразрушающая 2D-эрозия (4-связный крест по срезам, совместимо с
// scipy.ndimage.binary_erosion в модуля сегментации), 2D-кисть и ластик с линейной
// интерполяцией штриха и стеком отмены (Undo), а также быстрый пересчёт объёма
// и статистик интенсивности базового объёма (медиана, среднее, SD) через
// физический аффин.

#include "nifti.hpp"
#include "overlay_raster.hpp"
#include "volume_grid.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pet {

struct MaskUndoEntry {
  int maskIndex = 0;
  // Список (плоский индекс вокселя, исходное значение 0/1 до штриха).
  std::vector<std::pair<std::size_t, std::uint8_t>> before;
};

struct MaskStrokeBuilder {
  int maskIndex = 0;
  std::unordered_map<std::size_t, std::uint8_t> saved;

  void clear(int idx = 0) {
    maskIndex = idx;
    saved.clear();
  }

  void recordBefore(std::size_t flatIdx, std::uint8_t oldVal) {
    if (saved.find(flatIdx) == saved.end()) {
      saved.emplace(flatIdx, oldVal);
    }
  }

  bool empty() const { return saved.empty(); }

  MaskUndoEntry finalize() {
    MaskUndoEntry e;
    e.maskIndex = maskIndex;
    e.before.reserve(saved.size());
    for (const auto& kv : saved) {
      e.before.push_back(kv);
    }
    saved.clear();
    return e;
  }
};

struct MaskLiveStats {
  std::size_t rawVoxels = 0;
  double rawVolumeCm3 = 0.0;
  std::size_t activeVoxels = 0;
  double activeVolumeCm3 = 0.0;
  std::size_t sampledVoxels = 0;
  double median = 0.0;
  double mean = 0.0;
  double sd = 0.0;
  bool hasIntensity = false;
};

// Извлекает бинарную маску (0/1) из активного кадра NIfTI-объёма по порогу.
inline void extractBinaryMask(const NiftiVolume& vol, double threshold,
                              std::vector<std::uint8_t>& out) {
  out.clear();
  if (!vol.valid()) return;
  const std::size_t count = vol.voxelCount();
  const int frame = std::clamp(vol.activeFrame, 0, vol.frames - 1);
  const std::size_t base = static_cast<std::size_t>(frame) * count;
  if (base + count > vol.values.size()) return;
  out.resize(count, 0);
  for (std::size_t i = 0; i < count; ++i) {
    const float v = vol.values[base + i];
    out[i] = (std::isfinite(v) && static_cast<double>(v) >= threshold) ? 1u : 0u;
  }
}

// Записывает бинарную маску (0/1) в активный кадр NIfTI-объёма (0.0f / 1.0f).
inline void applyBinaryMaskToNifti(const std::vector<std::uint8_t>& active, NiftiVolume& vol) {
  if (!vol.valid()) return;
  const std::size_t count = vol.voxelCount();
  if (active.size() != count) return;
  const int frame = std::clamp(vol.activeFrame, 0, vol.frames - 1);
  const std::size_t base = static_cast<std::size_t>(frame) * count;
  if (base + count > vol.values.size()) return;
  bool anyOn = false;
  for (std::size_t i = 0; i < count; ++i) {
    const bool on = active[i] != 0;
    vol.values[base + i] = on ? 1.0f : 0.0f;
    if (on) anyOn = true;
  }
  vol.minValue = 0.0f;
  vol.maxValue = anyOn ? 1.0f : 0.0f;
}

// Неразрушающая 2D-эрозия по срезам (4-связный крест, border_value=0 —
// соответствует scipy.ndimage.binary_erosion с дефолтным структурирующим
// элементом 2D rank=2, connectivity=1).
inline void erodeMask2D(const std::vector<std::uint8_t>& raw, int nx, int ny, int nz,
                        int iterations, std::vector<std::uint8_t>& out) {
  const std::size_t sliceSize =
      static_cast<std::size_t>(std::max(nx, 0)) * static_cast<std::size_t>(std::max(ny, 0));
  const std::size_t total = sliceSize * static_cast<std::size_t>(std::max(nz, 0));
  if (nx <= 0 || ny <= 0 || nz <= 0 || raw.size() != total) {
    out.clear();
    return;
  }
  if (iterations <= 0) {
    out = raw;
    return;
  }
  out.assign(total, 0);
  if (nx < 3 || ny < 3) {
    // Любой пиксель граничит с краем -> при border_value=0 эрозия обнуляет срез.
    return;
  }

  std::vector<std::uint8_t> bufA(sliceSize, 0);
  std::vector<std::uint8_t> bufB(sliceSize, 0);

  for (int k = 0; k < nz; ++k) {
    const std::size_t zOff = static_cast<std::size_t>(k) * sliceSize;
    bool sliceHasOn = false;
    for (std::size_t p = 0; p < sliceSize; ++p) {
      if (raw[zOff + p] != 0) {
        sliceHasOn = true;
        break;
      }
    }
    if (!sliceHasOn) continue;

    std::copy_n(raw.data() + zOff, sliceSize, bufA.data());
    std::uint8_t* src = bufA.data();
    std::uint8_t* dst = bufB.data();

    for (int it = 0; it < iterations; ++it) {
      std::fill(dst, dst + sliceSize, static_cast<std::uint8_t>(0));
      bool anyLeft = false;
      for (int j = 1; j < ny - 1; ++j) {
        const std::size_t row = static_cast<std::size_t>(j) * static_cast<std::size_t>(nx);
        const std::size_t prevRow = row - static_cast<std::size_t>(nx);
        const std::size_t nextRow = row + static_cast<std::size_t>(nx);
        for (int i = 1; i < nx - 1; ++i) {
          const std::size_t idx = row + static_cast<std::size_t>(i);
          if (src[idx] && src[idx - 1] && src[idx + 1] &&
              src[prevRow + static_cast<std::size_t>(i)] &&
              src[nextRow + static_cast<std::size_t>(i)]) {
            dst[idx] = 1u;
            anyLeft = true;
          }
        }
      }
      std::swap(src, dst);
      if (!anyLeft) break;
    }

    std::copy_n(src, sliceSize, out.data() + zOff);
  }
}

// Рисует 2D-диск радиуса radiusPx в плоскости среза (fixedAxis фиксирован,
// два других индекса — в плоскости) на rawMask, опционально записывая в
// активный кадр vol (для мгновенной визуализации во время ведения мышью) и
// сохраняя старые значения в stroke для Undo.
inline int paintMaskDiskOnPlane(std::vector<std::uint8_t>& rawMask, NiftiVolume* liveVol,
                                int nx, int ny, int nz,
                                double ci, double cj, double ck,
                                int fixedAxis, int radiusPx, std::uint8_t paintVal,
                                MaskStrokeBuilder* stroke) {
  const std::size_t total =
      static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) * static_cast<std::size_t>(nz);
  if (nx <= 0 || ny <= 0 || nz <= 0 || rawMask.size() != total) return 0;
  const int r = std::clamp(radiusPx, 1, 64);
  const int r2 = r * r;

  const int dims[3] = {nx, ny, nz};
  const int center[3] = {
      static_cast<int>(std::llround(ci)),
      static_cast<int>(std::llround(cj)),
      static_cast<int>(std::llround(ck)),
  };
  const int fixAxis = std::clamp(fixedAxis, 0, 2);
  if (center[fixAxis] < 0 || center[fixAxis] >= dims[fixAxis]) return 0;

  const int uAxis = (fixAxis == 0) ? 1 : 0;
  const int vAxis = (fixAxis == 2) ? 1 : 2;

  const int uMin = std::max(0, center[uAxis] - r);
  const int uMax = std::min(dims[uAxis] - 1, center[uAxis] + r);
  const int vMin = std::max(0, center[vAxis] - r);
  const int vMax = std::min(dims[vAxis] - 1, center[vAxis] + r);

  const std::size_t frameBase =
      (liveVol && liveVol->valid())
          ? static_cast<std::size_t>(std::clamp(liveVol->activeFrame, 0, liveVol->frames - 1)) * total
          : 0;
  const bool updateLive = liveVol && liveVol->valid() && (frameBase + total <= liveVol->values.size());
  const float liveFloat = paintVal ? 1.0f : 0.0f;

  int changed = 0;
  int coord[3] = {center[0], center[1], center[2]};
  for (int v = vMin; v <= vMax; ++v) {
    const int dv = v - center[vAxis];
    coord[vAxis] = v;
    for (int u = uMin; u <= uMax; ++u) {
      const int du = u - center[uAxis];
      if (du * du + dv * dv > r2) continue;
      coord[uAxis] = u;
      const std::size_t flat =
          (static_cast<std::size_t>(coord[2]) * static_cast<std::size_t>(ny) +
           static_cast<std::size_t>(coord[1])) *
              static_cast<std::size_t>(nx) +
          static_cast<std::size_t>(coord[0]);
      if (rawMask[flat] != paintVal) {
        if (stroke) stroke->recordBefore(flat, rawMask[flat]);
        rawMask[flat] = paintVal;
        ++changed;
      }
      if (updateLive) {
        liveVol->values[frameBase + flat] = liveFloat;
      }
    }
  }
  if (updateLive && paintVal != 0 && liveVol->maxValue < 1.0f) {
    liveVol->maxValue = 1.0f;
  }
  return changed;
}

// Интерполированный штрих кистью/ластиком между двумя точками в индексных
// координатах маски (чтобы быстрое движение мыши не оставляло разрывов).
inline int paintMaskSegmentOnPlane(std::vector<std::uint8_t>& rawMask, NiftiVolume* liveVol,
                                   int nx, int ny, int nz,
                                   const double p0[3], const double p1[3],
                                   int fixedAxis, int radiusPx, std::uint8_t paintVal,
                                   MaskStrokeBuilder* stroke) {
  const double di = p1[0] - p0[0];
  const double dj = p1[1] - p0[1];
  const double dk = p1[2] - p0[2];
  const double dist = std::sqrt(di * di + dj * dj + dk * dk);
  const int steps = std::max(1, static_cast<int>(std::ceil(dist * 2.0)));
  int totalChanged = 0;
  for (int s = 0; s <= steps; ++s) {
    const double t = static_cast<double>(s) / static_cast<double>(steps);
    const double ci = p0[0] + di * t;
    const double cj = p0[1] + dj * t;
    const double ck = p0[2] + dk * t;
    totalChanged += paintMaskDiskOnPlane(rawMask, liveVol, nx, ny, nz,
                                         ci, cj, ck, fixedAxis, radiusPx, paintVal, stroke);
  }
  return totalChanged;
}

// Определяет, какая ось маски (0=i, 1=j, 2=k) наиболее перпендикулярна
// текущей плоскости экрана (наименьшее изменение при сдвиге по экрану).
inline int detectMaskFixedAxis(const VolumeGrid& ct, const NiftiVolume& vol,
                               const OverlayViewTransform& vt, double sx, double sy) {
  double p0[3] = {0, 0, 0}, px[3] = {0, 0, 0}, py[3] = {0, 0, 0};
  detail::screenToNiftiIndex(ct, vol, vt, sx, sy, p0);
  detail::screenToNiftiIndex(ct, vol, vt, sx + 10.0, sy, px);
  detail::screenToNiftiIndex(ct, vol, vt, sx, sy + 10.0, py);
  double var[3];
  for (int a = 0; a < 3; ++a) {
    var[a] = std::abs(px[a] - p0[a]) + std::abs(py[a] - p0[a]);
  }
  int best = 2;
  if (var[0] < var[best]) best = 0;
  if (var[1] < var[best]) best = 1;
  return best;
}

// Применяет отмену последнего штриха к rawMask.
inline bool applyMaskUndo(std::vector<std::uint8_t>& rawMask, const MaskUndoEntry& entry) {
  if (entry.before.empty()) return false;
  for (const auto& kv : entry.before) {
    if (kv.first < rawMask.size()) {
      rawMask[kv.first] = kv.second;
    }
  }
  return true;
}

// Быстрый пересчёт объёма (см³) и статистик интенсивности (медиана, среднее, SD)
// базового объёма внутри activeMask через физический аффин mask -> mm -> base.
inline MaskLiveStats computeMaskLiveStats(const NiftiVolume& maskVol,
                                          const std::vector<std::uint8_t>& rawMask,
                                          const std::vector<std::uint8_t>& activeMask,
                                          const VolumeGrid& baseGrid,
                                          const std::int16_t* baseVoxels,
                                          std::size_t baseCount,
                                          double valueScale = 1.0,
                                          double valueOffset = 0.0) {
  MaskLiveStats stats;
  if (!maskVol.valid()) return stats;
  const int nx = maskVol.dim[0];
  const int ny = maskVol.dim[1];
  const int nz = maskVol.dim[2];
  const std::size_t total = maskVol.voxelCount();
  const double voxCm3 = maskVol.voxelMm3() / 1000.0;

  if (rawMask.size() == total) {
    for (std::uint8_t v : rawMask) {
      if (v) ++stats.rawVoxels;
    }
    stats.rawVolumeCm3 = static_cast<double>(stats.rawVoxels) * voxCm3;
  }
  if (activeMask.size() != total) return stats;

  for (std::uint8_t v : activeMask) {
    if (v) ++stats.activeVoxels;
  }
  stats.activeVolumeCm3 = static_cast<double>(stats.activeVoxels) * voxCm3;

  const bool canSample = baseVoxels != nullptr &&
                         baseGrid.width > 0 && baseGrid.height > 0 && baseGrid.depth > 0 &&
                         baseCount >= static_cast<std::size_t>(baseGrid.width) *
                                          static_cast<std::size_t>(baseGrid.height) *
                                          static_cast<std::size_t>(baseGrid.depth) &&
                         stats.activeVoxels > 0;
  if (!canSample) return stats;

  // Предрасчёт аффинного отображения mask(i, j, k) -> base(bx, by, bz).
  const double spB[3] = {
      std::max(1e-6, baseGrid.spacingX),
      std::max(1e-6, baseGrid.spacingY),
      std::max(1e-6, baseGrid.spacingZ),
  };
  const double bAxis[3][3] = {
      {baseGrid.rowDirection[0], baseGrid.rowDirection[1], baseGrid.rowDirection[2]},
      {baseGrid.columnDirection[0], baseGrid.columnDirection[1], baseGrid.columnDirection[2]},
      {baseGrid.normalDirection[0], baseGrid.normalDirection[1], baseGrid.normalDirection[2]},
  };

  double offset[3] = {0.0, 0.0, 0.0};
  for (int b = 0; b < 3; ++b) {
    double dot = 0.0;
    for (int c = 0; c < 3; ++c) {
      dot += (static_cast<double>(maskVol.origin[c]) - baseGrid.origin[c]) * bAxis[b][c];
    }
    offset[b] = dot / spB[b];
  }

  // step[a][b] = d(base_b) / d(mask_a)
  double step[3][3] = {};
  for (int a = 0; a < 3; ++a) {
    for (int b = 0; b < 3; ++b) {
      double dot = 0.0;
      for (int c = 0; c < 3; ++c) {
        dot += static_cast<double>(maskVol.direction[a][c]) *
               static_cast<double>(maskVol.spacing[a]) * bAxis[b][c];
      }
      step[a][b] = dot / spB[b];
    }
  }

  std::vector<double> samples;
  samples.reserve(stats.activeVoxels);

  const int bw = baseGrid.width;
  const int bh = baseGrid.height;
  const int bd = baseGrid.depth;
  const std::size_t sliceStride = static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh);

  for (int k = 0; k < nz; ++k) {
    const double baseKx = offset[0] + step[2][0] * k;
    const double baseKy = offset[1] + step[2][1] * k;
    const double baseKz = offset[2] + step[2][2] * k;
    const std::size_t zOff = static_cast<std::size_t>(k) * static_cast<std::size_t>(ny) *
                             static_cast<std::size_t>(nx);
    for (int j = 0; j < ny; ++j) {
      const double baseJx = baseKx + step[1][0] * j;
      const double baseJy = baseKy + step[1][1] * j;
      const double baseJz = baseKz + step[1][2] * j;
      const std::size_t rowOff = zOff + static_cast<std::size_t>(j) * static_cast<std::size_t>(nx);
      for (int i = 0; i < nx; ++i) {
        if (!activeMask[rowOff + static_cast<std::size_t>(i)]) continue;
        const int bx = static_cast<int>(std::llround(baseJx + step[0][0] * i));
        const int by = static_cast<int>(std::llround(baseJy + step[0][1] * i));
        const int bz = static_cast<int>(std::llround(baseJz + step[0][2] * i));
        if (bx < 0 || bx >= bw || by < 0 || by >= bh || bz < 0 || bz >= bd) continue;
        const std::size_t bIdx = static_cast<std::size_t>(bz) * sliceStride +
                                 static_cast<std::size_t>(by) * static_cast<std::size_t>(bw) +
                                 static_cast<std::size_t>(bx);
        const double val = static_cast<double>(baseVoxels[bIdx]) * valueScale + valueOffset;
        samples.push_back(val);
      }
    }
  }

  if (samples.empty()) return stats;
  stats.sampledVoxels = samples.size();
  stats.hasIntensity = true;

  double sum = 0.0;
  for (double v : samples) sum += v;
  stats.mean = sum / static_cast<double>(samples.size());

  double varSum = 0.0;
  for (double v : samples) {
    const double d = v - stats.mean;
    varSum += d * d;
  }
  stats.sd = std::sqrt(varSum / static_cast<double>(samples.size()));

  const std::size_t mid = samples.size() / 2;
  std::nth_element(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(mid), samples.end());
  if ((samples.size() & 1u) == 1u) {
    stats.median = samples[mid];
  } else {
    const double hi = samples[mid];
    const double lo = *std::max_element(samples.begin(),
                                        samples.begin() + static_cast<std::ptrdiff_t>(mid));
    stats.median = 0.5 * (lo + hi);
  }
  return stats;
}

}  // namespace pet
