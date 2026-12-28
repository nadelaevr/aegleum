// Тесты фьюжна PET/CT и геометрии объёма. Смысл: наложение должно попадать
// в ту же анатомическую точку, что и на снимке, а не «примерно туда».

#include <cmath>
#include <cstdio>
#include <string>

#include "fusion.hpp"
#include "volume_grid.hpp"

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

pet::VolumeGrid makeGrid(int width, int height, int depth, double spacing, double originX,
                         double originY, double originZ) {
  pet::VolumeGrid grid;
  grid.width = width;
  grid.height = height;
  grid.depth = depth;
  grid.spacingX = spacing;
  grid.spacingY = spacing;
  grid.spacingZ = spacing;
  grid.origin[0] = originX;
  grid.origin[1] = originY;
  grid.origin[2] = originZ;
  grid.voxels.assign(static_cast<std::size_t>(width) * height * depth, 0);
  return grid;
}

void testRoundTrip() {
  pet::VolumeGrid grid = makeGrid(8, 6, 4, 2.5, -10.0, 20.0, -40.0);
  double point[3];
  pet::volumePointMm(grid, 3, 4, 2, point);
  check(std::fabs(point[0] - (-10.0 + 3 * 2.5)) < 1e-9, "point x");
  check(std::fabs(point[1] - (20.0 + 4 * 2.5)) < 1e-9, "point y");
  check(std::fabs(point[2] - (-40.0 + 2 * 2.5)) < 1e-9, "point z");

  double index[3] = {0.0, 0.0, 0.0};
  check(pet::volumeIndex(grid, point, index), "index inside");
  check(std::fabs(index[0] - 3.0) < 1e-9, "index x");
  check(std::fabs(index[1] - 4.0) < 1e-9, "index y");
  check(std::fabs(index[2] - 2.0) < 1e-9, "index z");

  double outside[3] = {-100.0, 0.0, 0.0};
  check(!pet::volumeIndex(grid, outside, index), "index outside");
}

void testTrilinear() {
  pet::VolumeGrid grid = makeGrid(2, 2, 2, 1.0, 0.0, 0.0, 0.0);
  grid.voxels = {0, 100, 0, 0, 0, 0, 0, 0};
  double value = 0.0;
  const double corner[3] = {0.0, 0.0, 0.0};
  check(pet::sampleVolumeMm(grid, corner, value) && std::fabs(value - 0.0) < 1e-9, "corner 0");
  const double half[3] = {0.5, 0.0, 0.0};
  check(pet::sampleVolumeMm(grid, half, value) && std::fabs(value - 50.0) < 1e-9, "half way");
}

// Один и тот же объём: горячий воксель должен проявиться ровно в своём
// пикселе, а остальное остаться прозрачным.
void testOverlayAlignment() {
  pet::VolumeGrid ct = makeGrid(16, 16, 4, 1.0, 0.0, 0.0, 0.0);
  pet::VolumeGrid petv = makeGrid(16, 16, 4, 1.0, 0.0, 0.0, 0.0);
  for (int z = 0; z < 4; ++z) {
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        petv.voxels[(static_cast<std::size_t>(z) * 16 + y) * 16 + x] =
            static_cast<std::int16_t>(x == 5 && y == 9 ? 800 : 0);
      }
    }
  }
  pet::FusionParams params;
  std::vector<std::uint8_t> rgba;
  std::string error;
  check(pet::makeFusionOverlay(ct, petv, 2, params, rgba, error), "overlay builds");
  check(rgba.size() == 16 * 16 * 4, "overlay size");
  if (rgba.size() == 16 * 16 * 4) {
    const std::size_t hot = (static_cast<std::size_t>(9) * 16 + 5) * 4;
    check(rgba[hot + 3] > 0, "hot voxel opacity");
    check(rgba[hot] > 0 || rgba[hot + 1] > 0 || rgba[hot + 2] > 0, "hot voxel colour");
    const std::size_t cold = (static_cast<std::size_t>(2) * 16 + 12) * 4;
    check(rgba[cold + 3] == 0, "cold voxel transparent");
  }
}

// ПЭТ сдвинут относительно КТ: очаг обязан переехать вместе с ним.
void testOverlayShift() {
  pet::VolumeGrid ct = makeGrid(16, 16, 4, 1.0, 0.0, 0.0, 0.0);
  pet::VolumeGrid petv = makeGrid(16, 16, 4, 1.0, 3.0, 0.0, 0.0);
  petv.voxels[(static_cast<std::size_t>(2) * 16 + 9) * 16 + 5] = 800;
  pet::FusionParams params;
  std::vector<std::uint8_t> rgba;
  std::string error;
  check(pet::makeFusionOverlay(ct, petv, 2, params, rgba, error), "shifted overlay builds");
  if (rgba.size() == 16 * 16 * 4) {
    // ПЭТ сдвинут на +3 мм: воксель x=5 ПЭТ соответствует x=8 в КТ.
    const std::size_t expected = (static_cast<std::size_t>(9) * 16 + 8) * 4;
    check(rgba[expected + 3] > 0, "shifted hot voxel moves");
    const std::size_t source = (static_cast<std::size_t>(9) * 16 + 5) * 4;
    check(rgba[source + 3] == 0, "original position stays empty");
  }
}

void testBlend() {
  const std::vector<std::uint8_t> gray = {100, 200};
  std::vector<std::uint8_t> rgba(8, 0);
  rgba[3] = 255;  // первый пиксель полностью перекрыт
  rgba[0] = 10;
  rgba[1] = 20;
  rgba[2] = 30;
  std::vector<std::uint8_t> rgb;
  pet::blendFusion(gray, rgba, rgb);
  check(rgb.size() == 6, "blend size");
  check(rgb[0] == 10 && rgb[1] == 20 && rgb[2] == 30, "blend full opacity");
  check(rgb[3] == 200 && rgb[4] == 200 && rgb[5] == 200, "blend keeps CT");
}

void testWindow() {
  pet::VolumeGrid petv = makeGrid(10, 10, 10, 1.0, 0.0, 0.0, 0.0);
  for (std::size_t i = 0; i < petv.voxels.size(); ++i) {
    petv.voxels[i] = static_cast<std::int16_t>(i % 100);
  }
  pet::FusionParams params;
  const pet::FusionWindow window = pet::computeFusionWindow(petv, params, 1);
  check(window.high > window.low, "window has span");
  check(window.low >= 0.0 && window.high <= 99.0, "window inside data");
  check(window.threshold >= window.low && window.threshold <= window.high, "threshold inside");
}

// Фьюжн в реформатированной плоскости: очаг должен лечь в тот же воксель,
// что и на КТ, а смена карты — перекрасить ПЭТ, а не анатомию.
void testFusionPlane() {
  pet::VolumeGrid ct = makeGrid(8, 6, 4, 2.0, 0.0, 0.0, 0.0);
  pet::VolumeGrid petv = makeGrid(8, 6, 4, 2.0, 0.0, 0.0, 0.0);
  // Горячий воксель x=3, y=2, z=2; остальной ПЭТ — нули.
  petv.voxels[(static_cast<std::size_t>(2) * 6 + 2) * 8 + 3] = 1000;
  pet::FusionParams params;
  params.opacity = 1.0;
  params.map = pet::ColourMap::HotIron;
  std::string error;
  std::vector<std::uint8_t> rgb;

  pet::FusionPlane coronal;
  coronal.fixedAxis = 1;      // фиксируем строки, плоскость L-R × H-F
  coronal.uAxis = 0;
  coronal.vAxis = 2;
  coronal.sliceIndex = 2;
  check(pet::makeFusionPlane(ct.voxels.data(), ct.voxels.size(), ct, petv, coronal, params,
                             1000.0, 0.0, rgb, error),
        "fusion plane builds");
  check(rgb.size() == 8 * 4 * 3, "fusion plane size");
  const std::size_t hot = (static_cast<std::size_t>(2) * 8 + 3) * 3;
  if (rgb.size() == 8 * 4 * 3) {
    check(rgb[hot] > 200, "hot voxel on coronal plane");
    check(std::fabs(static_cast<double>(rgb[0]) - 128.0) < 2.0, "CT gray kept outside PET");
    check(std::fabs(static_cast<double>(rgb[3]) - 128.0) < 2.0, "no PET bleed into neighbour");
  }

  pet::FusionPlane sagittal;
  sagittal.fixedAxis = 0;
  sagittal.uAxis = 1;
  sagittal.vAxis = 2;
  sagittal.sliceIndex = 3;
  std::vector<std::uint8_t> sag;
  check(pet::makeFusionPlane(ct.voxels.data(), ct.voxels.size(), ct, petv, sagittal, params,
                             1000.0, 0.0, sag, error),
        "sagittal fusion plane builds");
  check(sag.size() == 6 * 4 * 3, "sagittal plane size");
  if (sag.size() == 6 * 4 * 3) {
    const std::size_t sagHot = (static_cast<std::size_t>(2) * 6 + 2) * 3;
    check(sag[sagHot] > 200, "hot voxel on sagittal plane");
  }

  // Та же плоскость, другая карта: hot iron на максимуме белый, радужная —
  // красный, зелёный канал обязан измениться.
  std::vector<std::uint8_t> rainbow;
  pet::FusionParams rainbowParams = params;
  rainbowParams.map = pet::ColourMap::Rainbow;
  check(pet::makeFusionPlane(ct.voxels.data(), ct.voxels.size(), ct, petv, coronal,
                             rainbowParams, 1000.0, 0.0, rainbow, error),
        "rainbow fusion plane builds");
  if (rainbow.size() == rgb.size()) {
    check(static_cast<int>(rgb[hot + 1]) - static_cast<int>(rainbow[hot + 1]) > 100,
          "colour map changes PET overlay");
  }

  // Перевёрнутая плоскость: очаг обязан переехать на зеркальную позицию.
  pet::FusionPlane flipped = coronal;
  flipped.uFlip = true;
  std::vector<std::uint8_t> mirror;
  if (pet::makeFusionPlane(ct.voxels.data(), ct.voxels.size(), ct, petv, flipped, params,
                           1000.0, 0.0, mirror, error) && mirror.size() == rgb.size()) {
    const std::size_t mirrored = (static_cast<std::size_t>(2) * 8 + (8 - 1 - 3)) * 3;
    check(mirror[mirrored] > 200, "uFlip mirrors the overlay");
  }
}

void testResampleOnto() {
  pet::VolumeGrid petv = makeGrid(4, 4, 4, 2.0, 0.0, 0.0, 0.0);
  petv.voxels[(static_cast<std::size_t>(1) * 4 + 1) * 4 + 1] = 400;
  // КТ чуть больше ПЭТ: крайний воксель должен остаться без наложения.
  pet::VolumeGrid ct = makeGrid(10, 10, 10, 1.0, 0.0, 0.0, 0.0);
  pet::ResampledVolume aligned;
  std::string error;
  check(pet::resampleOnto(petv, ct, aligned), "resample builds");
  check(aligned.width == 10 && aligned.covered.size() == 10u * 10u * 10u, "resample size");
  double direct = 0.0;
  const double point[3] = {2.0, 2.0, 2.0};
  check(pet::sampleVolumeMm(petv, point, direct), "direct sample");
  const std::size_t index = (static_cast<std::size_t>(2) * 10 + 2) * 10 + 2;
  check(aligned.covered[index] != 0, "aligned covers the pet voxel");
  check(std::abs(static_cast<double>(aligned.values[index]) - direct) < 0.6, "aligned matches sample");
  const std::size_t outside = (static_cast<std::size_t>(9) * 10 + 9) * 10 + 9;
  check(aligned.covered[outside] == 0, "outside pet is not covered");

  pet::FusionParams params;
  std::vector<std::uint8_t> slow;
  std::vector<std::uint8_t> fast;
  check(pet::makeFusionOverlay(ct, petv, 2, params, slow, error), "slow overlay");
  check(pet::makeFusionOverlay(ct, petv, 2, params, fast, error, &aligned), "fast overlay");
  check(slow.size() == fast.size() && slow.size() == 10u * 10u * 4u, "overlay bytes");
  if (slow.size() == fast.size() && !slow.empty()) {
    const std::size_t hot = (static_cast<std::size_t>(2) * 10 + 2) * 4;
    check(slow[hot + 3] > 0 && fast[hot + 3] > 0, "both overlays show the hot voxel");
    check(slow[3] == 0 && fast[3] == 0, "both overlays leave the corner clear");
  }
}

}  // namespace

int main() {
  testRoundTrip();
  testTrilinear();
  testOverlayAlignment();
  testOverlayShift();
  testBlend();
  testWindow();
  testFusionPlane();
  testResampleOnto();
  if (failures != 0) {
    std::printf("%d fusion checks failed\n", failures);
    return 1;
  }
  std::printf("fusion tests passed\n");
  return 0;
}
