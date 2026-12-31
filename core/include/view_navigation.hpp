#pragma once
// Пропорции среза и скорость листания: общая логика вьюера, проверяемая тестами.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

#include "dicom_series.hpp"
#include "volume_grid.hpp"

namespace pet {

// Физическое отношение ширины к высоте исходного среза.
// columnSpacing — шаг между столбцами (по горизонтали), pixelSpacing — между строками.
inline float stackPhysicalAspect(int width, int height, const DicomSeries& series) {
  if (width <= 0 || height <= 0) return 1.0f;
  const bool validX = std::isfinite(series.columnSpacing) && series.columnSpacing > 0.001;
  const bool validY = std::isfinite(series.pixelSpacing) && series.pixelSpacing > 0.001;
  if (!validX || !validY) return static_cast<float>(width) / static_cast<float>(height);
  const double w = static_cast<double>(width) * series.columnSpacing;
  const double h = static_cast<double>(height) * series.pixelSpacing;
  return static_cast<float>(w / h);
}

struct WheelScrollState {
  int remainder = 0;          // дробные доли щелчка (WHEEL_DELTA = 120)
  double lastEventMs = -1.0;
  double lastNotchMs = -1.0;
  int direction = 0;
  int streak = 0;
  int pane = -1;
  int viewMode = -1;
  std::string seriesUid;
};

// Возвращает сдвиг среза: вниз (отрицательное колесо) — положительный.
inline int wheelScrollSteps(WheelScrollState& state, int delta, double nowMs, int count,
                            int pane, int viewMode, const std::string& seriesUid) {
  if (delta == 0) return 0;
  const int direction = delta > 0 ? -1 : 1;
  if (state.pane != pane || state.viewMode != viewMode || state.seriesUid != seriesUid ||
      state.direction != direction || state.lastEventMs < 0.0 ||
      nowMs - state.lastEventMs > 250.0) {
    state = WheelScrollState{};
  }
  state.pane = pane;
  state.viewMode = viewMode;
  state.seriesUid = seriesUid;
  state.direction = direction;
  state.lastEventMs = nowMs;
  state.remainder += delta;
  const int notches = state.remainder / 120;
  if (notches == 0) return 0;
  state.remainder -= notches * 120;

  // Колесо всегда шагает на один срез за щелчок, в том числе на больших сериях.
  // Ускорение больших серий оставлено только для протяжки ЛКМ (dragScrollOffset).
  (void)count;
  state.lastNotchMs = nowMs;
  return direction * std::abs(notches);
}

// Смещение в срезах при протяжке ЛКМ от точки нажатия.
// Весь стек проходится примерно за половину высоты окна; небольшие серии
// листаются по 6 пикселей на срез (раньше было 12).
inline int dragScrollOffset(int dy, int count, int paneHeight) {
  if (dy == 0 || count <= 1) return 0;
  const double height = static_cast<double>(std::max(paneHeight, 200));
  const double travel = height * 0.5;
  const double linear = std::min(6.0, travel / static_cast<double>(count - 1));
  const double distance = std::abs(static_cast<double>(dy));
  double slices = distance / linear;
  if (linear < 3.0) {
    // Первые 12 пикселей — точнее, дальше — быстро по всему объёму.
    const double fineRange = 12.0;
    const double finePixels = 4.0;
    const double fineSlices = fineRange / finePixels;
    if (distance <= fineRange) {
      slices = distance / finePixels;
    } else {
      const double rest = std::max(1.0, static_cast<double>(count - 1) - fineSlices);
      slices = fineSlices + (distance - fineRange) * rest / (travel - fineRange);
    }
  }
  const int rounded = static_cast<int>(std::lround(slices));
  return dy < 0 ? -rounded : rounded;
}


// Смещение списка при перетаскивании ползунка: dragStart — смещение в момент нажатия.
inline int scrollOffsetFromThumbDrag(int dragStart, int deltaY, int travel, int maxScroll) {
  if (maxScroll <= 0) return 0;
  if (travel <= 0) return std::clamp(dragStart, 0, maxScroll);
  const int next = dragStart + static_cast<int>(std::lround(static_cast<double>(deltaY) * maxScroll / travel));
  return std::clamp(next, 0, maxScroll);
}

inline int scrollOffsetFromTrackClick(int y, int trackTop, int trackH, int maxScroll) {
  if (maxScroll <= 0 || trackH <= 0) return 0;
  const double frac = std::clamp(static_cast<double>(y - trackTop) / static_cast<double>(trackH), 0.0, 1.0);
  return std::clamp(static_cast<int>(std::lround(frac * maxScroll)), 0, maxScroll);
}

// Вычисляет 3D AABB объёма в координатах пациента (LPS, мм) по всем 8 углам.
inline bool volumeBoundsMm(const VolumeGrid& grid, double minMm[3], double maxMm[3]) {
  if (grid.width <= 0 || grid.height <= 0 || grid.depth <= 0) return false;
  for (int c = 0; c < 3; ++c) {
    minMm[c] = 1.0e30;
    maxMm[c] = -1.0e30;
  }
  const int xs[2] = {0, std::max(grid.width - 1, 0)};
  const int ys[2] = {0, std::max(grid.height - 1, 0)};
  const int zs[2] = {0, std::max(grid.depth - 1, 0)};
  for (int ix : xs) {
    for (int iy : ys) {
      for (int iz : zs) {
        double p[3] = {0.0, 0.0, 0.0};
        volumePointMm(grid, ix, iy, iz, p);
        for (int c = 0; c < 3; ++c) {
          if (p[c] < minMm[c]) minMm[c] = p[c];
          if (p[c] > maxMm[c]) maxMm[c] = p[c];
        }
      }
    }
  }
  return true;
}

// Симметричная проверка: пересекаются ли два объёма в одном пространстве
// пациента (LPS, мм). Раньше проверялось только попадание центра A в B — это
// ломало синхронизацию и 3D-курсор в окне с крупным ПЭТ/МРТ-фьюжном, когда
// рядом открыт локальный Т2 таза или Т2 Cube шеи.
inline bool volumesSharePatientSpace(const VolumeGrid& a, const VolumeGrid& b,
                                     const DicomSeries& seriesA, const DicomSeries& seriesB) {
  if (!seriesA.patientId.empty() && !seriesB.patientId.empty() &&
      seriesA.patientId != seriesB.patientId) {
    return false;
  }
  double aMin[3], aMax[3], bMin[3], bMax[3];
  if (!volumeBoundsMm(a, aMin, aMax) || !volumeBoundsMm(b, bMin, bMax)) return false;
  for (int c = 0; c < 3; ++c) {
    const double spanA = std::max(aMax[c] - aMin[c], 0.0);
    const double spanB = std::max(bMax[c] - bMin[c], 0.0);
    const double margin = std::max(15.0, 0.35 * std::min(spanA, spanB));
    if (aMax[c] + margin < bMin[c] || bMax[c] + margin < aMin[c]) {
      return false;
    }
  }
  return true;
}

}  // namespace pet
