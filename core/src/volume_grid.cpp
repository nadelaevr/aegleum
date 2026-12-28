#include "volume_grid.hpp"

#include <algorithm>
#include <cmath>
#include <thread>
#include <vector>

namespace pet {
namespace {

double dot(const double a[3], const double b[3]) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Направления из DICOM приходят не единичными: у некоторых станций они
// округлены или заданы в долях. Нормируем, иначе пересчёт в мм «съезжает».
void normalise(const double in[3], double out[3]) {
  const double length = std::sqrt(dot(in, in));
  if (length < 1e-9) {
    out[0] = 1.0;
    out[1] = 0.0;
    out[2] = 0.0;
    return;
  }
  for (int i = 0; i < 3; ++i) out[i] = in[i] / length;
}

}  // namespace

void volumePointMm(const VolumeGrid& grid, int column, int row, int slice, double out[3]) {
  const double x = static_cast<double>(column) * grid.spacingX;
  const double y = static_cast<double>(row) * grid.spacingY;
  const double z = static_cast<double>(slice) * grid.spacingZ;
  for (int i = 0; i < 3; ++i) {
    out[i] = grid.origin[i] + grid.rowDirection[i] * x + grid.columnDirection[i] * y +
             grid.normalDirection[i] * z;
  }
}

bool volumeIndex(const VolumeGrid& grid, const double pointMm[3], double out[3]) {
  if (grid.empty()) return false;
  double delta[3];
  for (int i = 0; i < 3; ++i) delta[i] = pointMm[i] - grid.origin[i];
  const double x = dot(delta, grid.rowDirection) / grid.spacingX;
  const double y = dot(delta, grid.columnDirection) / grid.spacingY;
  const double z = dot(delta, grid.normalDirection) / grid.spacingZ;
  if (x < -0.5 || y < -0.5 || z < -0.5) return false;
  if (x > grid.width - 0.5 || y > grid.height - 0.5 || z > grid.depth - 0.5) return false;
  out[0] = x;
  out[1] = y;
  out[2] = z;
  return true;
}

bool sampleVolumeMm(const VolumeGrid& grid, const double pointMm[3], double& value) {
  double index[3];
  if (!volumeIndex(grid, pointMm, index)) return false;
  const double fx = index[0];
  const double fy = index[1];
  const double fz = index[2];

  const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, grid.width - 1);
  const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, grid.height - 1);
  const int z0 = std::clamp(static_cast<int>(std::floor(fz)), 0, grid.depth - 1);
  const int x1 = std::min(x0 + 1, grid.width - 1);
  const int y1 = std::min(y0 + 1, grid.height - 1);
  const int z1 = std::min(z0 + 1, grid.depth - 1);
  const double tx = std::clamp(fx - x0, 0.0, 1.0);
  const double ty = std::clamp(fy - y0, 0.0, 1.0);
  const double tz = std::clamp(fz - z0, 0.0, 1.0);

  const double c00 = grid.at(x0, y0, z0) * (1.0 - tx) + grid.at(x1, y0, z0) * tx;
  const double c10 = grid.at(x0, y1, z0) * (1.0 - tx) + grid.at(x1, y1, z0) * tx;
  const double c01 = grid.at(x0, y0, z1) * (1.0 - tx) + grid.at(x1, y0, z1) * tx;
  const double c11 = grid.at(x0, y1, z1) * (1.0 - tx) + grid.at(x1, y1, z1) * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  value = c0 * (1.0 - tz) + c1 * tz;
  return true;
}

void fillVolumeGeometry(const DicomSeries& series, int width, int height, int depth,
                        VolumeGrid& grid) {
  grid.width = width;
  grid.height = height;
  grid.depth = depth;
  grid.spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  grid.spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  grid.spacingZ = series.sliceSpacing > 0.0 ? series.sliceSpacing : 1.0;
  for (int i = 0; i < 3; ++i) grid.origin[i] = series.origin[i];
  normalise(series.rowDirection, grid.rowDirection);
  normalise(series.columnDirection, grid.columnDirection);
  // Нормаль всегда пересчитываем из строки и столбца: в файле её может не
  // быть, а от неё зависит порядок срезов и направление луча.
  grid.normalDirection[0] = grid.rowDirection[1] * grid.columnDirection[2] -
                            grid.rowDirection[2] * grid.columnDirection[1];
  grid.normalDirection[1] = grid.rowDirection[2] * grid.columnDirection[0] -
                            grid.rowDirection[0] * grid.columnDirection[2];
  grid.normalDirection[2] = grid.rowDirection[0] * grid.columnDirection[1] -
                            grid.rowDirection[1] * grid.columnDirection[0];
  normalise(grid.normalDirection, grid.normalDirection);
}

bool buildVolumeGrid(const DicomSeries& series, VolumeGrid& grid, std::string& error) {
  grid = VolumeGrid{};
  if (series.color) {
    error = "colour series has no voxel volume";
    return false;
  }
  const int width = series.width;
  const int height = series.height;
  const int depth = static_cast<int>(series.slices.size());
  if (width <= 0 || height <= 0 || depth <= 0) {
    error = "series has no geometry";
    return false;
  }

  fillVolumeGeometry(series, width, height, depth, grid);
  const std::size_t slicePixels = grid.pixelCount();
  grid.voxels.assign(slicePixels * static_cast<std::size_t>(depth), 0);

  // Срезы читаются параллельно: у больших серий это основная часть времени
  // подготовки, а порядок записи по срезам не пересекается.
  const unsigned hardware = std::thread::hardware_concurrency();
  const int workers = std::clamp(static_cast<int>(hardware == 0 ? 1 : hardware), 1, depth);
  std::string firstError;

  auto loadRange = [&](int from, int to) {
    for (int z = from; z < to; ++z) {
      DicomPixels pixels;
      std::string sliceError;
      const DicomSlice& slice = series.slices[static_cast<std::size_t>(z)];
      if (!loadDicomSlice(slice.path, series, pixels, sliceError, slice.frame)) {
        if (firstError.empty()) firstError = "slice " + std::to_string(z) + ": " + sliceError;
        return;
      }
      if (pixels.color || pixels.hu.size() != slicePixels) {
        if (firstError.empty()) firstError = "slice " + std::to_string(z) + " has a different size";
        return;
      }
      std::copy(pixels.hu.begin(), pixels.hu.end(),
                grid.voxels.begin() + static_cast<std::ptrdiff_t>(slicePixels *
                                                                 static_cast<std::size_t>(z)));
    }
  };

  if (workers <= 1) {
    loadRange(0, depth);
  } else {
    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(workers));
    const int chunk = (depth + workers - 1) / workers;
    for (int w = 0; w < workers; ++w) {
      const int from = w * chunk;
      const int to = std::min(depth, from + chunk);
      if (from >= to) break;
      pool.emplace_back(loadRange, from, to);
    }
    for (std::thread& thread : pool) thread.join();
  }

  if (!firstError.empty()) {
    error = firstError;
    grid = VolumeGrid{};
    return false;
  }
  return true;
}

}  // namespace pet
