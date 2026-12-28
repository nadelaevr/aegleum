#include "measurements.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace pet {
namespace {

constexpr int kHistogramBins = 32;

MeasurementStats finish(const std::vector<double>& values, double unitExtent) {
  MeasurementStats stats;
  if (values.empty()) return stats;
  double sum = 0.0;
  double sumSquares = 0.0;
  stats.min = values.front();
  stats.max = values.front();
  for (double value : values) {
    sum += value;
    sumSquares += value * value;
    stats.min = std::min(stats.min, value);
    stats.max = std::max(stats.max, value);
  }
  stats.count = values.size();
  stats.mean = sum / static_cast<double>(values.size());
  const double variance = std::max(sumSquares / static_cast<double>(values.size()) -
                                      stats.mean * stats.mean,
                                  0.0);
  stats.sd = std::sqrt(variance);
  stats.extent = static_cast<double>(values.size()) * unitExtent;
  stats.valid = true;

  // Гистограмма по тем же значениям. Одинаковые значения (однородная область)
  // укладываем в одну корзину: делить нулевой диапазон не на что.
  stats.histogram.bins = kHistogramBins;
  stats.histogram.low = stats.min;
  stats.histogram.high = stats.max;
  stats.histogram.counts.assign(static_cast<std::size_t>(kHistogramBins), 0);
  const double span = stats.max - stats.min;
  for (double value : values) {
    int index = 0;
    if (span > 0.0) {
      // max попадает в последнюю корзину, а не за неё.
      index = static_cast<int>((value - stats.min) / span * kHistogramBins);
      index = std::clamp(index, 0, kHistogramBins - 1);
    }
    ++stats.histogram.counts[static_cast<std::size_t>(index)];
  }
  return stats;
}

void collectPlane(const std::int16_t* pixels, std::size_t count, int width, int height,
                  double spacingX, double spacingY,
                  const std::function<bool(double, double)>& inside,
                  MeasurementStats& out) {
  if (pixels == nullptr || width <= 0 || height <= 0) return;
  const std::size_t needed = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  if (count < needed) return;
  std::vector<double> values;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      if (!inside(static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5)) continue;
      values.push_back(static_cast<double>(
          pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)]));
    }
  }
  out = finish(values, std::max(spacingX, 0.0) * std::max(spacingY, 0.0));
}

// Перебор по индексной коробке с проверкой условия в мм: так VOI не зависит
// от того, как объём повёрнут относительно осей пациента.
MeasurementStats collectVolume(const VolumeGrid& grid, const std::int16_t* voxels,
                               std::size_t voxelCount, const double centreMm[3],
                               const double halfSizeMm[3],
                               const std::function<bool(double, double, double)>& inside) {
  MeasurementStats empty;
  if (voxels == nullptr || grid.width <= 0 || grid.height <= 0 || grid.depth <= 0 ||
      voxelCount < grid.size()) {
    return empty;
  }
  const double unitVolume = grid.spacingX * grid.spacingY * grid.spacingZ;
  if (unitVolume <= 0.0) return empty;

  std::vector<double> values;
  for (int z = 0; z < grid.depth; ++z) {
    for (int y = 0; y < grid.height; ++y) {
      for (int x = 0; x < grid.width; ++x) {
        double point[3];
        volumePointMm(grid, x, y, z, point);
        const double dx = point[0] - centreMm[0];
        const double dy = point[1] - centreMm[1];
        const double dz = point[2] - centreMm[2];
        if (std::fabs(dx) > halfSizeMm[0] || std::fabs(dy) > halfSizeMm[1] ||
            std::fabs(dz) > halfSizeMm[2]) {
          continue;
        }
        if (!inside(dx, dy, dz)) continue;
        values.push_back(static_cast<double>(voxels[(
            static_cast<std::size_t>(z) * static_cast<std::size_t>(grid.height) +
            static_cast<std::size_t>(y)) *
                static_cast<std::size_t>(grid.width) +
            static_cast<std::size_t>(x)]));
      }
    }
  }
  return finish(values, unitVolume);
}

}  // namespace

int ValueHistogram::peakBin() const {
  if (!valid()) return -1;
  int best = 0;
  for (int i = 1; i < bins; ++i) {
    if (counts[static_cast<std::size_t>(i)] > counts[static_cast<std::size_t>(best)]) best = i;
  }
  return best;
}

double ValueHistogram::occupiedFraction() const {
  if (!valid()) return 0.0;
  std::size_t occupied = 0;
  for (std::uint32_t count : counts) {
    if (count > 0) ++occupied;
  }
  return static_cast<double>(occupied) / static_cast<double>(bins);
}

double distanceMm(double dx, double dy, double spacingX, double spacingY) {
  return std::hypot(dx * spacingX, dy * spacingY);
}

MeasurementStats collectValues(const std::vector<double>& values, double unitExtent) {
  return finish(values, unitExtent);
}

MeasurementStats roiEllipse(const std::int16_t* pixels, std::size_t count, int width, int height,
                            double cx, double cy, double rx, double ry, double spacingX,
                            double spacingY) {
  MeasurementStats stats;
  if (rx <= 0.0 || ry <= 0.0) return stats;
  collectPlane(pixels, count, width, height, spacingX, spacingY,
               [=](double x, double y) {
                 const double dx = (x - cx) / rx;
                 const double dy = (y - cy) / ry;
                 return dx * dx + dy * dy <= 1.0;
               },
               stats);
  return stats;
}

MeasurementStats roiRectangle(const std::int16_t* pixels, std::size_t count, int width, int height,
                              double x0, double y0, double x1, double y1, double spacingX,
                              double spacingY) {
  MeasurementStats stats;
  const double left = std::min(x0, x1);
  const double right = std::max(x0, x1);
  const double top = std::min(y0, y1);
  const double bottom = std::max(y0, y1);
  if (right - left <= 0.0 || bottom - top <= 0.0) return stats;
  collectPlane(pixels, count, width, height, spacingX, spacingY,
               [=](double x, double y) {
                 return x >= left && x < right && y >= top && y < bottom;
               },
               stats);
  return stats;
}

MeasurementStats roiEllipseOnSlice(const VolumeGrid& baseGeometry, int sliceIndex,
                                   const VolumeGrid& petVolume,
                                   double cx, double cy, double rx, double ry) {
  MeasurementStats empty;
  if (baseGeometry.width <= 0 || baseGeometry.height <= 0 || baseGeometry.depth <= 0 ||
      petVolume.empty() || rx <= 0.0 || ry <= 0.0) {
    return empty;
  }
  const int z = std::clamp(sliceIndex, 0, baseGeometry.depth - 1);
  const int x0 = std::max(0, static_cast<int>(std::floor(cx - rx)));
  const int x1 = std::min(baseGeometry.width - 1, static_cast<int>(std::ceil(cx + rx)));
  const int y0 = std::max(0, static_cast<int>(std::floor(cy - ry)));
  const int y1 = std::min(baseGeometry.height - 1, static_cast<int>(std::ceil(cy + ry)));
  std::vector<double> values;
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      const double dx = (static_cast<double>(x) + 0.5 - cx) / rx;
      const double dy = (static_cast<double>(y) + 0.5 - cy) / ry;
      if (dx * dx + dy * dy > 1.0) continue;
      double point[3];
      volumePointMm(baseGeometry, x, y, z, point);
      double value = 0.0;
      if (!sampleVolumeMm(petVolume, point, value)) continue;
      values.push_back(value);
    }
  }
  return finish(values, std::max(baseGeometry.spacingX, 0.0) *
                            std::max(baseGeometry.spacingY, 0.0));
}

MeasurementStats roiRectangleOnSlice(const VolumeGrid& baseGeometry, int sliceIndex,
                                     const VolumeGrid& petVolume,
                                     double left, double top, double right, double bottom) {
  MeasurementStats empty;
  if (baseGeometry.width <= 0 || baseGeometry.height <= 0 || baseGeometry.depth <= 0 ||
      petVolume.empty()) {
    return empty;
  }
  const double l = std::min(left, right);
  const double r = std::max(left, right);
  const double t = std::min(top, bottom);
  const double b = std::max(top, bottom);
  if (r - l <= 0.0 || b - t <= 0.0) return empty;
  const int z = std::clamp(sliceIndex, 0, baseGeometry.depth - 1);
  const int x0 = std::max(0, static_cast<int>(std::floor(l)));
  const int x1 = std::min(baseGeometry.width - 1, static_cast<int>(std::ceil(r)) - 1);
  const int y0 = std::max(0, static_cast<int>(std::floor(t)));
  const int y1 = std::min(baseGeometry.height - 1, static_cast<int>(std::ceil(b)) - 1);
  std::vector<double> values;
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      double point[3];
      volumePointMm(baseGeometry, x, y, z, point);
      double value = 0.0;
      if (!sampleVolumeMm(petVolume, point, value)) continue;
      values.push_back(value);
    }
  }
  return finish(values, std::max(baseGeometry.spacingX, 0.0) *
                            std::max(baseGeometry.spacingY, 0.0));
}

MeasurementStats voiSphere(const VolumeGrid& grid, const std::int16_t* voxels,
                           std::size_t voxelCount, const double centreMm[3], double radiusMm) {
  if (radiusMm <= 0.0) return MeasurementStats{};
  const double half[3] = {radiusMm, radiusMm, radiusMm};
  return collectVolume(grid, voxels, voxelCount, centreMm, half,
                       [=](double dx, double dy, double dz) {
                         return dx * dx + dy * dy + dz * dz <= radiusMm * radiusMm;
                       });
}

MeasurementStats voiBox(const VolumeGrid& grid, const std::int16_t* voxels,
                        std::size_t voxelCount, const double centreMm[3],
                        const double sizeMm[3]) {
  const double half[3] = {std::fabs(sizeMm[0]) * 0.5, std::fabs(sizeMm[1]) * 0.5,
                          std::fabs(sizeMm[2]) * 0.5};
  if (half[0] <= 0.0 || half[1] <= 0.0 || half[2] <= 0.0) return MeasurementStats{};
  return collectVolume(grid, voxels, voxelCount, centreMm, half,
                       [](double, double, double) { return true; });
}

}  // namespace pet
