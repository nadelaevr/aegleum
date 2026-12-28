#include "measurements.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

bool near(double a, double b, double tolerance = 1e-6) {
  return std::fabs(a - b) <= tolerance;
}

}  // namespace

int main() {
  // Линейка: диагональ 3×4 пикселя с разным шагом по осям.
  check(near(pet::distanceMm(3.0, 4.0, 1.0, 1.0), 5.0), "distance isotropic");
  check(near(pet::distanceMm(3.0, 4.0, 2.0, 0.5), std::hypot(6.0, 2.0)),
        "distance anisotropic");

  // ROI: плоскость 8×8, значение = номер столбца. Эллипс в центре.
  std::vector<std::int16_t> plane(8 * 8);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) plane[y * 8 + x] = static_cast<std::int16_t>(x);
  }
  const auto ellipse =
      pet::roiEllipse(plane.data(), plane.size(), 8, 8, 4.0, 4.0, 1.0, 1.0, 0.5, 0.5);
  check(ellipse.valid, "ellipse valid");
  // Центры пикселей внутри радиуса 1: (3.5,3.5), (4.5,3.5), (3.5,4.5), (4.5,4.5).
  check(ellipse.count == 4, "ellipse pixel count");
  check(near(ellipse.mean, 3.5), "ellipse mean");
  check(near(ellipse.min, 3.0) && near(ellipse.max, 4.0), "ellipse min/max");
  check(near(ellipse.extent, 4.0 * 0.25), "ellipse area mm2");

  const auto rectangle = pet::roiRectangle(plane.data(), plane.size(), 8, 8, 2.0, 2.0, 5.0, 4.0,
                                           1.0, 2.0);
  check(rectangle.valid && rectangle.count == 6, "rectangle pixel count");
  check(near(rectangle.mean, 3.0), "rectangle mean");
  check(near(rectangle.extent, 6.0 * 2.0), "rectangle area mm2");
  check(near(rectangle.sd, std::sqrt(2.0 / 3.0), 1e-5), "rectangle sd");
  check(!pet::roiEllipse(plane.data(), plane.size(), 8, 8, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0).valid,
        "degenerate ellipse invalid");

  // VOI: объём 4×4×4 со значением = z, шаг 2 мм, начало в (10,20,30).
  pet::VolumeGrid grid;
  grid.width = grid.height = grid.depth = 4;
  grid.spacingX = grid.spacingY = grid.spacingZ = 2.0;
  grid.origin[0] = 10.0;
  grid.origin[1] = 20.0;
  grid.origin[2] = 30.0;
  grid.voxels.resize(grid.size());
  for (int z = 0; z < 4; ++z) {
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        grid.voxels[(z * 4 + y) * 4 + x] = static_cast<std::int16_t>(z * 10);
      }
    }
  }
  const double centre[3] = {13.0, 23.0, 33.0};
  const auto sphere = pet::voiSphere(grid, grid.voxels.data(), grid.voxels.size(), centre, 2.0);
  check(sphere.valid, "sphere valid");
  // 8 углов куба вокруг центра: смещение ±1 мм по каждой оси, √3 ≤ 2 мм.
  check(sphere.count == 8, "sphere voxel count");
  check(near(sphere.max, 20.0) && near(sphere.min, 10.0), "sphere min/max");
  check(near(sphere.mean, 15.0), "sphere mean");
  check(near(sphere.extent, 8.0 * 8.0), "sphere volume mm3");

  const double boxSize[3] = {4.0, 4.0, 4.0};
  const auto box = pet::voiBox(grid, grid.voxels.data(), grid.voxels.size(), centre, boxSize);
  check(box.valid, "box valid");
  check(box.count == 8, "box voxel count");
  check(near(box.mean, 15.0), "box mean");
  check(near(box.extent, 8.0 * 8.0), "box volume mm3");
  check(!pet::voiSphere(grid, nullptr, 0, centre, 2.0).valid, "sphere without voxels invalid");

  // Гистограмма: те же значения, что и статистика, разложенные по корзинам.
  // Проверяем сумму (ничего не потеряно), диапазон и края: у эллипса значения
  // 3 и 4, поэтому единицы обязаны лежать в первой и последней корзине.
  check(ellipse.histogram.valid(), "histogram valid");
  check(ellipse.histogram.bins == 32, "histogram bins");
  std::uint64_t histTotal = 0;
  for (std::uint32_t count : ellipse.histogram.counts) histTotal += count;
  check(histTotal == ellipse.count, "histogram keeps every value");
  check(near(ellipse.histogram.low, ellipse.min) && near(ellipse.histogram.high, ellipse.max),
        "histogram range matches min/max");
  check(ellipse.histogram.counts.front() == 2 && ellipse.histogram.counts.back() == 2,
        "histogram edges hold both values");
  check(near(ellipse.histogram.occupiedFraction(), 2.0 / 32.0), "histogram occupied fraction");
  check(ellipse.histogram.peakBin() == 0 || ellipse.histogram.peakBin() == 31,
        "histogram peak is at an edge");

  // Однородная область: делить нулевой диапазон не на что, всё в одной корзине.
  const auto flat = pet::collectValues({5.0, 5.0, 5.0}, 1.0);
  check(flat.histogram.valid() && flat.histogram.counts.front() == 3,
        "uniform values fall into one bin");
  check(near(flat.histogram.low, 5.0) && near(flat.histogram.high, 5.0), "uniform range");
  check(near(flat.histogram.occupiedFraction(), 1.0 / 32.0), "uniform occupied fraction");
  check(!pet::ValueHistogram{}.valid(), "empty histogram invalid");
  check(pet::ValueHistogram{}.peakBin() == -1, "empty histogram has no peak");

  if (failures == 0) std::printf("measurements_test: ok\n");
  return failures == 0 ? 0 : 1;
}
