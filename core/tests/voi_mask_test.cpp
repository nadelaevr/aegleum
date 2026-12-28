// Пороговый VOI: отбор в 3D, связность, компонента по seed и контуры проекций.

#include "voi_mask.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

int failures = 0;
#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n";  \
      ++failures;                                                              \
    }                                                                          \
  } while (false)

constexpr int kW = 16, kH = 16, kD = 8;
const double kSpacing[3] = {2.0, 2.0, 3.0};

std::vector<std::int16_t> makeVolume() {
  std::vector<std::int16_t> volume(static_cast<std::size_t>(kW) * kH * kD, 0);
  auto put = [&](int x, int y, int z, std::int16_t value) {
    volume[(static_cast<std::size_t>(z) * kH + y) * kW + x] = value;
  };
  // Два очага: крупный 3×3×3 и маленький, но более горячий 2×2×2.
  for (int z = 2; z <= 4; ++z)
    for (int y = 2; y <= 4; ++y)
      for (int x = 2; x <= 4; ++x) put(x, y, z, 100);
  for (int z = 6; z <= 7; ++z)
    for (int y = 10; y <= 11; ++y)
      for (int x = 10; x <= 11; ++x) put(x, y, z, 200);
  // Диагональный «мостик»: виден только при связности 18/26.
  put(5, 5, 5, 90);
  return volume;
}

}  // namespace

int main() {
  const std::vector<std::int16_t> volume = makeVolume();
  const pet::VoiBox whole{0, 0, 0, kW - 1, kH - 1, kD - 1};

  const pet::VoiMaskResult largest = pet::thresholdVoi(
      volume.data(), volume.size(), kW, kH, kD, kSpacing, whole, 50.0);
  CHECK(largest.valid);
  CHECK(largest.voxels == 27);
  CHECK(std::fabs(largest.mean - 100.0) < 1e-9);
  CHECK(std::fabs(largest.max - 100.0) < 1e-9);
  CHECK(std::fabs(largest.min - 100.0) < 1e-9);
  CHECK(std::fabs(largest.sd) < 1e-9);
  CHECK(std::fabs(largest.volumeMm3 - 27.0 * 2.0 * 2.0 * 3.0) < 1e-6);
  CHECK(largest.mask.size() == volume.size());

  const int seed[3] = {10, 10, 6};
  const pet::VoiMaskResult bySeed = pet::thresholdVoi(
      volume.data(), volume.size(), kW, kH, kD, kSpacing, whole, 150.0,
      pet::VoiConnectivity::Six, pet::VoiComponent::Seed, seed);
  CHECK(bySeed.valid);
  CHECK(bySeed.voxels == 8);
  CHECK(std::fabs(bySeed.max - 200.0) < 1e-9);

  // Клик мимо горячего вокселя подтягивается к ближайшему в рамке.
  const int nearby[3] = {14, 14, 7};
  const pet::VoiMaskResult snapped = pet::thresholdVoi(
      volume.data(), volume.size(), kW, kH, kD, kSpacing, whole, 150.0,
      pet::VoiConnectivity::Six, pet::VoiComponent::Seed, nearby);
  CHECK(snapped.valid);
  CHECK(snapped.voxels == 8);

  const pet::VoiBox small{2, 2, 2, 4, 4, 4};
  const pet::VoiMaskResult bounded = pet::thresholdVoi(
      volume.data(), volume.size(), kW, kH, kD, kSpacing, small, 150.0);
  CHECK(!bounded.valid);   // горячего очага внутри рамки нет

  // Связность: единичный диагональный воксель при 6 не входит в компоненту,
  // при 26 — входит (он касается крупного очага только по диагонали).
  std::vector<std::int16_t> diagonal(static_cast<std::size_t>(kW) * kH * kD, 0);
  diagonal[(static_cast<std::size_t>(2) * kH + 2) * kW + 2] = 100;
  diagonal[(static_cast<std::size_t>(3) * kH + 3) * kW + 3] = 100;
  const pet::VoiMaskResult six = pet::thresholdVoi(
      diagonal.data(), diagonal.size(), kW, kH, kD, kSpacing, whole, 50.0,
      pet::VoiConnectivity::Six);
  const pet::VoiMaskResult twentySix = pet::thresholdVoi(
      diagonal.data(), diagonal.size(), kW, kH, kD, kSpacing, whole, 50.0,
      pet::VoiConnectivity::TwentySix);
  CHECK(six.valid && six.voxels == 1);
  CHECK(twentySix.valid && twentySix.voxels == 2);

  // Контуры на всех трёх плоскостях: граница проекции 3×3 на аксиальной.
  const pet::ContourPlane axial = pet::voiContour(largest, 2);
  const pet::ContourPlane coronal = pet::voiContour(largest, 1);
  const pet::ContourPlane sagittal = pet::voiContour(largest, 0);
  CHECK(axial.width == kW && axial.height == kH);
  CHECK(coronal.width == kW && coronal.height == kD);
  CHECK(sagittal.width == kH && sagittal.height == kD);
  int axialEdges = 0;
  for (std::uint8_t value : axial.pixels) axialEdges += value != 0;
  CHECK(axialEdges == 8);   // рамка 3×3 без центра
  int coronalEdges = 0, sagittalEdges = 0;
  for (std::uint8_t value : coronal.pixels) coronalEdges += value != 0;
  for (std::uint8_t value : sagittal.pixels) sagittalEdges += value != 0;
  CHECK(coronalEdges == 8);
  CHECK(sagittalEdges == 8);
  const pet::ContourPlane bad = pet::voiContour(pet::VoiMaskResult{}, 2);
  CHECK(bad.pixels.empty());

  // Сечение меняется вместе со срезом: на z=1 очага ещё нет, на z=3 есть
  // кольцо 3×3, на z=5 снова пусто. Проекция давала бы одно и то же на всех.
  const pet::VoiBox cube{2, 2, 2, 4, 4, 4};
  std::vector<std::uint8_t> local(27, 0);
  local[13] = 0;   // центр сечения z=3 пуст, остальное — маска
  for (std::size_t i = 0; i < local.size(); ++i) local[i] = i == 13 ? 0 : 1;
  const auto empty = pet::voiContourSlice(local.data(), cube, 2, 1);
  const auto ring = pet::voiContourSlice(local.data(), cube, 2, 3);
  const auto outside = pet::voiContourSlice(local.data(), cube, 2, 5);
  CHECK(empty.empty());
  CHECK(outside.empty());
  CHECK(!ring.empty());
  // Внешняя граница 3×3 = 12 отрезков плюс 4 стороны вокруг пустого центра.
  CHECK(ring.size() == 16);
  // Координаты — абсолютные дробные индексы сетки (box от 2 до 4):
  // сдвиг на слой дал бы значения вне [1.5, 4.5].
  bool inBounds = true;
  for (const auto& segment : ring) {
    for (double value : {segment.u0, segment.u1, segment.v0, segment.v1}) {
      if (value < 1.5 || value > 4.5) inBounds = false;
    }
  }
  CHECK(inBounds);
  // Корональное и сагиттальное сечения по симметрии дают тот же контур.
  const auto coronalSlice = pet::voiContourSlice(local.data(), cube, 1, 3);
  CHECK(coronalSlice.size() == 16);
  const auto sagittalSlice = pet::voiContourSlice(local.data(), cube, 0, 3);
  CHECK(sagittalSlice.size() == 16);
  CHECK(pet::voiContourSlice(nullptr, cube, 2, 3).empty());
  CHECK(pet::voiContourSlice(local.data(), cube, 7, 3).empty());

  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "voi mask tests passed\n";
  return 0;
}
