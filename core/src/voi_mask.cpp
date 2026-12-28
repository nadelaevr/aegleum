// Пороговый VOI: 3D-маска внутри ограничивающей рамки и её контуры на трёх
// плоскостях. Чистая арифметика без Win32/Direct3D — проверяется на Linux.

#include "voi_mask.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pet {
namespace {

std::size_t indexOf(int x, int y, int z, int width, int height) {
  return (static_cast<std::size_t>(z) * static_cast<std::size_t>(height) +
          static_cast<std::size_t>(y)) * static_cast<std::size_t>(width) +
         static_cast<std::size_t>(x);
}

std::vector<std::array<int, 3>> neighbours(VoiConnectivity connectivity) {
  std::vector<std::array<int, 3>> offsets;
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0 && dz == 0) continue;
        const int order = std::abs(dx) + std::abs(dy) + std::abs(dz);
        const int limit = connectivity == VoiConnectivity::Six ? 1
                          : connectivity == VoiConnectivity::Eighteen ? 2 : 3;
        if (order > limit) continue;
        offsets.push_back({dx, dy, dz});
      }
    }
  }
  return offsets;
}

}  // namespace

VoiMaskResult thresholdVoi(const std::int16_t* values, std::size_t count,
                           int width, int height, int depth, const double spacing[3],
                           const VoiBox& box, double threshold,
                           VoiConnectivity connectivity, VoiComponent component,
                           const int seed[3]) {
  VoiMaskResult result;
  result.width = width;
  result.height = height;
  result.depth = depth;
  result.threshold = threshold;
  for (int i = 0; i < 3; ++i) result.spacing[i] = spacing[i] > 0.0 ? spacing[i] : 1.0;
  if (!values || width <= 0 || height <= 0 || depth <= 0 ||
      count < static_cast<std::size_t>(width) * height * depth) {
    return result;
  }
  const int x0 = std::clamp(std::min(box.x0, box.x1), 0, width - 1);
  const int x1 = std::clamp(std::max(box.x0, box.x1), 0, width - 1);
  const int y0 = std::clamp(std::min(box.y0, box.y1), 0, height - 1);
  const int y1 = std::clamp(std::max(box.y0, box.y1), 0, height - 1);
  const int z0 = std::clamp(std::min(box.z0, box.z1), 0, depth - 1);
  const int z1 = std::clamp(std::max(box.z0, box.z1), 0, depth - 1);
  result.box = VoiBox{x0, y0, z0, x1, y1, z1};

  const int dx = x1 - x0 + 1;
  const int dy = y1 - y0 + 1;
  const int dz = z1 - z0 + 1;
  const std::size_t localTotal = static_cast<std::size_t>(dx) * dy * dz;
  // Куб на всё тело (ПЭТ-МРТ: 344x344x600) — это сотни мегабайт под маску и
  // очередь обхода, а BFS по такому кубу на каждое движение мыши ронял
  // приложение по bad_alloc. Клинический пороговый VOI всегда локальный,
  // поэтому слишком большой куб не считаем вовсе: вызывающий покажет рамку без
  // заливки и честно скажет, что порог не применён.
  constexpr std::size_t kMaxCubeVoxels = 48ull * 1024 * 1024;
  if (localTotal == 0 || localTotal > kMaxCubeVoxels) return result;
  const auto localAt = [&](int x, int y, int z) {
    return (static_cast<std::size_t>(z - z0) * dy + static_cast<std::size_t>(y - y0)) *
               static_cast<std::size_t>(dx) +
           static_cast<std::size_t>(x - x0);
  };
  std::vector<std::uint8_t> candidate(localTotal, 0);
  for (int z = z0; z <= z1; ++z) {
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        const std::size_t at = indexOf(x, y, z, width, height);
        if (static_cast<double>(values[at]) >= threshold) candidate[localAt(x, y, z)] = 1;
      }
    }
  }

  const std::vector<std::array<int, 3>> offsets = neighbours(connectivity);
  std::vector<std::uint8_t> visited(localTotal, 0);
  // Очередь обхода — 32-битные локальные индексы: куб на 20 млн вокселей иначе
  // занимал бы под очередь в четыре раза больше, чем под саму маску.
  std::vector<std::uint32_t> queue;
  std::vector<std::uint32_t> best;
  int seedVoxel[3] = {0, 0, 0};
  bool haveSeed = seed != nullptr && component == VoiComponent::Seed;
  if (haveSeed) {
    for (int i = 0; i < 3; ++i) seedVoxel[i] = seed[i];
    seedVoxel[0] = std::clamp(seedVoxel[0], x0, x1);
    seedVoxel[1] = std::clamp(seedVoxel[1], y0, y1);
    seedVoxel[2] = std::clamp(seedVoxel[2], z0, z1);
    // Клик мимо «горячего» вокселя не должен давать пустой VOI: берём
    // ближайший отобранный воксель в пределах той же рамки.
    if (!candidate[localAt(seedVoxel[0], seedVoxel[1], seedVoxel[2])]) {
      double bestDistance = 1e18;
      int nearest[3] = {seedVoxel[0], seedVoxel[1], seedVoxel[2]};
      bool found = false;
      for (int z = z0; z <= z1; ++z) {
        for (int y = y0; y <= y1; ++y) {
          for (int x = x0; x <= x1; ++x) {
            if (!candidate[localAt(x, y, z)]) continue;
            const double ddx = (x - seedVoxel[0]) * result.spacing[0];
            const double ddy = (y - seedVoxel[1]) * result.spacing[1];
            const double ddz = (z - seedVoxel[2]) * result.spacing[2];
            const double distance = ddx * ddx + ddy * ddy + ddz * ddz;
            if (distance < bestDistance) {
              bestDistance = distance;
              nearest[0] = x; nearest[1] = y; nearest[2] = z;
              found = true;
            }
          }
        }
      }
      if (!found) return result;
      for (int i = 0; i < 3; ++i) seedVoxel[i] = nearest[i];
    }
  }
  const std::uint32_t seedIndex = haveSeed
                                      ? static_cast<std::uint32_t>(localAt(seedVoxel[0], seedVoxel[1], seedVoxel[2]))
                                      : 0u;

  const auto flood = [&](std::uint32_t start) {
    queue.clear();
    queue.push_back(start);
    visited[start] = 1;
    for (std::size_t head = 0; head < queue.size(); ++head) {
      const std::uint32_t at = queue[head];
      const int cz = static_cast<int>(at / (static_cast<std::size_t>(dx) * dy));
      const int cy = static_cast<int>((at / static_cast<std::size_t>(dx)) % dy);
      const int cx = static_cast<int>(at % static_cast<std::size_t>(dx));
      for (const auto& offset : offsets) {
        const int nx = cx + offset[0];
        const int ny = cy + offset[1];
        const int nz = cz + offset[2];
        if (nx < 0 || nx >= dx || ny < 0 || ny >= dy || nz < 0 || nz >= dz) continue;
        const std::size_t ni =
            (static_cast<std::size_t>(nz) * dy + static_cast<std::size_t>(ny)) *
                static_cast<std::size_t>(dx) +
            static_cast<std::size_t>(nx);
        if (!candidate[ni] || visited[ni]) continue;
        visited[ni] = 1;
        queue.push_back(static_cast<std::uint32_t>(ni));
      }
    }
  };

  if (!haveSeed) {
    for (std::size_t start = 0; start < localTotal; ++start) {
      if (!candidate[start] || visited[start]) continue;
      flood(static_cast<std::uint32_t>(start));
      if (queue.size() > best.size()) best = queue;
    }
  } else {
    flood(seedIndex);
    best = queue;
  }
  if (best.empty()) return result;

  result.mask.assign(localTotal, 0);
  double sum = 0.0;
  double sumSquares = 0.0;
  result.max = -1e30;
  result.min = 1e30;
  result.hasMax = false;
  for (const std::uint32_t at32 : best) {
    const std::size_t at = at32;
    result.mask[at] = 1;
    const int lz = static_cast<int>(at / (static_cast<std::size_t>(dx) * dy));
    const int ly = static_cast<int>((at / static_cast<std::size_t>(dx)) % dy);
    const int lx = static_cast<int>(at % static_cast<std::size_t>(dx));
    const int gx = x0 + lx;
    const int gy = y0 + ly;
    const int gz = z0 + lz;
    const double value = static_cast<double>(values[indexOf(gx, gy, gz, width, height)]);
    sum += value;
    sumSquares += value * value;
    if (value > result.max) {
      result.max = value;
      result.maxX = gx;
      result.maxY = gy;
      result.maxZ = gz;
      result.hasMax = true;
    }
    result.min = std::min(result.min, value);
  }
  result.voxels = best.size();
  result.mean = sum / static_cast<double>(result.voxels);
  const double variance = std::max(0.0, sumSquares / static_cast<double>(result.voxels) -
                                           result.mean * result.mean);
  result.sd = std::sqrt(variance);
  result.volumeMm3 = static_cast<double>(result.voxels) * result.spacing[0] *
                     result.spacing[1] * result.spacing[2];
  result.valid = true;
  return result;
}

ContourPlane voiContour(const VoiMaskResult& mask, int axis) {
  ContourPlane plane;
  plane.axis = axis;
  if (!mask.valid || axis < 0 || axis > 2) return plane;
  const int width = axis == 0 ? mask.height : mask.width;
  const int height = axis == 2 ? mask.height : mask.depth;
  plane.width = width;
  plane.height = height;
  const std::size_t size = static_cast<std::size_t>(width) * height;
  if (size == 0 || size > 64ull * 1024 * 1024) return plane;
  const int x0 = std::min(mask.box.x0, mask.box.x1);
  const int x1 = std::max(mask.box.x0, mask.box.x1);
  const int y0 = std::min(mask.box.y0, mask.box.y1);
  const int y1 = std::max(mask.box.y0, mask.box.y1);
  const int z0 = std::min(mask.box.z0, mask.box.z1);
  const int z1 = std::max(mask.box.z0, mask.box.z1);
  const int dx = x1 - x0 + 1;
  const int dy = y1 - y0 + 1;
  if (dx <= 0 || dy <= 0 || z1 < z0) return plane;
  if (mask.mask.size() < static_cast<std::size_t>(dx) * dy * (z1 - z0 + 1)) return plane;
  std::vector<std::uint8_t> projection(size, 0);
  for (int z = z0; z <= z1; ++z) {
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        const std::size_t local =
            (static_cast<std::size_t>(z - z0) * dy + static_cast<std::size_t>(y - y0)) *
                static_cast<std::size_t>(dx) +
            static_cast<std::size_t>(x - x0);
        if (!mask.mask[local]) continue;
        const int u = axis == 0 ? y : x;
        const int v = axis == 2 ? y : z;
        if (u >= 0 && u < width && v >= 0 && v < height) {
          projection[static_cast<std::size_t>(v) * width + u] = 1;
        }
      }
    }
  }
  plane.pixels.assign(size, 0);
  const int u0 = std::clamp(axis == 0 ? y0 : x0, 0, width - 1);
  const int u1 = std::clamp(axis == 0 ? y1 : x1, 0, width - 1);
  const int v0 = std::clamp(axis == 2 ? y0 : z0, 0, height - 1);
  const int v1 = std::clamp(axis == 2 ? y1 : z1, 0, height - 1);
  for (int v = v0; v <= v1; ++v) {
    for (int u = u0; u <= u1; ++u) {
      const std::size_t at = static_cast<std::size_t>(v) * width + u;
      if (!projection[at]) continue;
      const bool edge = u == 0 || u == width - 1 || v == 0 || v == height - 1 ||
                        !projection[at - 1] || !projection[at + 1] ||
                        !projection[at - static_cast<std::size_t>(width)] ||
                        !projection[at + static_cast<std::size_t>(width)];
      if (edge) plane.pixels[at] = 1;
    }
  }
  return plane;
}

std::vector<ContourSegment> voiContourSlice(const std::uint8_t* mask, const VoiBox& box,
                                            int axis, int slice) {
  std::vector<ContourSegment> segments;
  if (!mask || axis < 0 || axis > 2) return segments;
  const int lo[3] = {std::min(box.x0, box.x1), std::min(box.y0, box.y1),
                     std::min(box.z0, box.z1)};
  const int hi[3] = {std::max(box.x0, box.x1), std::max(box.y0, box.y1),
                     std::max(box.z0, box.z1)};
  const int dim[3] = {hi[0] - lo[0] + 1, hi[1] - lo[1] + 1, hi[2] - lo[2] + 1};
  if (slice < lo[axis] || slice > hi[axis]) return segments;
  // u/v для axis=0: (y,z); axis=1: (x,z); axis=2: (x,y) — как в voiContour.
  const int uAxis = axis == 0 ? 1 : 0;
  const int vAxis = axis == 2 ? 1 : 2;
  const int uSize = dim[uAxis];
  const int vSize = dim[vAxis];
  const auto at = [&](int u, int v) -> std::uint8_t {
    if (u < 0 || u >= uSize || v < 0 || v >= vSize) return 0;
    // Все три координаты — абсолютные индексы сетки: slice и du/dv выше
    // заданы именно в них. Относительные u/v здесь давали бы сдвиг на слой.
    int coord[3] = {0, 0, 0};
    coord[axis] = slice;
    coord[uAxis] = lo[uAxis] + u;
    coord[vAxis] = lo[vAxis] + v;
    const std::size_t index =
        (static_cast<std::size_t>(coord[2] - lo[2]) * dim[1] + (coord[1] - lo[1])) * dim[0] +
        (coord[0] - lo[0]);
    return mask[index];
  };
  for (int v = 0; v < vSize; ++v) {
    for (int u = 0; u < uSize; ++u) {
      if (!at(u, v)) continue;
      const double du = static_cast<double>(lo[uAxis] + u);
      const double dv = static_cast<double>(lo[vAxis] + v);
      // По одному отрезку на каждую сторону, где сосед вне маски: получается
      // сплошная граница, а не россыпь точек.
      if (!at(u - 1, v)) segments.push_back({du - 0.5, dv - 0.5, du - 0.5, dv + 0.5});
      if (!at(u + 1, v)) segments.push_back({du + 0.5, dv - 0.5, du + 0.5, dv + 0.5});
      if (!at(u, v - 1)) segments.push_back({du - 0.5, dv - 0.5, du + 0.5, dv - 0.5});
      if (!at(u, v + 1)) segments.push_back({du - 0.5, dv + 0.5, du + 0.5, dv + 0.5});
    }
  }
  return segments;
}

}  // namespace pet
