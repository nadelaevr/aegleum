#include "mask_postproc.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      return 1;                                                            \
    }                                                                      \
  } while (0)

namespace {

pet::VolumeGrid makeGrid(int w, int h, int d, double sx = 2.0, double sy = 2.0, double sz = 5.0) {
  pet::VolumeGrid g;
  g.width = w;
  g.height = h;
  g.depth = d;
  g.spacingX = sx;
  g.spacingY = sy;
  g.spacingZ = sz;
  g.origin[0] = -20.0;
  g.origin[1] = -20.0;
  g.origin[2] = 0.0;
  g.rowDirection[0] = 1.0; g.rowDirection[1] = 0.0; g.rowDirection[2] = 0.0;
  g.columnDirection[0] = 0.0; g.columnDirection[1] = 1.0; g.columnDirection[2] = 0.0;
  g.normalDirection[0] = 0.0; g.normalDirection[1] = 0.0; g.normalDirection[2] = 1.0;
  return g;
}

pet::NiftiVolume makeNifti(int nx, int ny, int nz, float sx = 2.0f, float sy = 2.0f, float sz = 5.0f) {
  pet::NiftiVolume v;
  v.dim[0] = nx;
  v.dim[1] = ny;
  v.dim[2] = nz;
  v.frames = 1;
  v.activeFrame = 0;
  v.spacing[0] = sx;
  v.spacing[1] = sy;
  v.spacing[2] = sz;
  v.origin[0] = -20.0f;
  v.origin[1] = -20.0f;
  v.origin[2] = 0.0f;
  v.direction[0][0] = 1.0f; v.direction[0][1] = 0.0f; v.direction[0][2] = 0.0f;
  v.direction[1][0] = 0.0f; v.direction[1][1] = 1.0f; v.direction[1][2] = 0.0f;
  v.direction[2][0] = 0.0f; v.direction[2][1] = 0.0f; v.direction[2][2] = 1.0f;
  v.values.assign(static_cast<std::size_t>(nx) * ny * nz, 0.0f);
  return v;
}

std::size_t countOn(const std::vector<std::uint8_t>& m) {
  std::size_t c = 0;
  for (std::uint8_t v : m) if (v) ++c;
  return c;
}

}  // namespace

int main() {
  // 1. Non-destructive erosion: erode=0 -> 1 -> 2 -> 0 restores exact original voxels.
  {
    const int nx = 15, ny = 15, nz = 3;
    pet::NiftiVolume vol = makeNifti(nx, ny, nz);
    // 7x7 filled square on slice k=1: i in [4..10], j in [4..10] -> 49 voxels.
    for (int j = 4; j <= 10; ++j) {
      for (int i = 4; i <= 10; ++i) {
        vol.values[(1 * ny + j) * nx + i] = 1.0f;
      }
    }
    vol.minValue = 0.0f;
    vol.maxValue = 1.0f;

    std::vector<std::uint8_t> raw;
    pet::extractBinaryMask(vol, 0.5, raw);
    CHECK(countOn(raw) == 49);

    std::vector<std::uint8_t> e0, e1, e2, e0Again;
    pet::erodeMask2D(raw, nx, ny, nz, 0, e0);
    CHECK(countOn(e0) == 49);
    CHECK(e0 == raw);

    pet::erodeMask2D(raw, nx, ny, nz, 1, e1);
    // 7x7 square eroded once with 4-connected cross -> 5x5 = 25 voxels.
    CHECK(countOn(e1) == 25);

    pet::erodeMask2D(raw, nx, ny, nz, 2, e2);
    // 5x5 eroded again -> 3x3 = 9 voxels.
    CHECK(countOn(e2) == 9);

    pet::erodeMask2D(raw, nx, ny, nz, 0, e0Again);
    CHECK(e0Again == raw);
    CHECK(countOn(e0Again) == 49);
  }

  // 2. Brush add + Eraser remove + Undo restores exact prior mask.
  {
    const int nx = 20, ny = 20, nz = 3;
    pet::NiftiVolume vol = makeNifti(nx, ny, nz);
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(nx) * ny * nz, 0);
    const std::vector<std::uint8_t> initial = raw;

    pet::MaskStrokeBuilder stroke;
    stroke.clear(0);
    const double p0[3] = {5.0, 5.0, 1.0};
    const double p1[3] = {10.0, 5.0, 1.0};
    const int added = pet::paintMaskSegmentOnPlane(raw, &vol, nx, ny, nz, p0, p1, 2, 2, 1u, &stroke);
    CHECK(added > 10);
    const std::vector<std::uint8_t> afterBrush = raw;
    const pet::MaskUndoEntry undoBrush = stroke.finalize();

    // Erase a disk inside the painted strip.
    stroke.clear(0);
    const double e0[3] = {7.0, 5.0, 1.0};
    const int erased = pet::paintMaskSegmentOnPlane(raw, &vol, nx, ny, nz, e0, e0, 2, 1, 0u, &stroke);
    CHECK(erased == 5);  // radius 1 circle = 4-connected cross = 5 pixels
    CHECK(countOn(raw) == countOn(afterBrush) - 5);
    const pet::MaskUndoEntry undoErase = stroke.finalize();

    // Undo erase -> exact afterBrush.
    CHECK(pet::applyMaskUndo(raw, undoErase));
    CHECK(raw == afterBrush);

    // Undo brush -> exact initial empty mask.
    CHECK(pet::applyMaskUndo(raw, undoBrush));
    CHECK(raw == initial);
  }

  // 3. Live volume (cm3) and median/mean/SD metric recomputation on synthetic volumes.
  {
    const int nx = 10, ny = 10, nz = 4;
    // Voxel = 2 * 2 * 5 = 20 mm3 = 0.02 cm3.
    pet::VolumeGrid grid = makeGrid(nx, ny, nz, 2.0, 2.0, 5.0);
    pet::NiftiVolume maskVol = makeNifti(nx, ny, nz, 2.0f, 2.0f, 5.0f);
    std::vector<std::int16_t> base(static_cast<std::size_t>(nx) * ny * nz, 0);
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(nx) * ny * nz, 0);

    // Put a 5x5 square on slice k=2 (25 voxels -> 0.5 cm3), border value=100 (10.0%),
    // inner 3x3 (9 voxels -> 0.18 cm3) value=40 (4.0%) with one center voxel=70 (7.0%).
    for (int j = 2; j <= 6; ++j) {
      for (int i = 2; i <= 6; ++i) {
        const std::size_t idx = (2 * ny + j) * nx + i;
        raw[idx] = 1u;
        const bool inner = (i >= 3 && i <= 5 && j >= 3 && j <= 5);
        base[idx] = inner ? static_cast<std::int16_t>(40) : static_cast<std::int16_t>(100);
      }
    }
    base[(2 * ny + 4) * nx + 4] = 70;

    // Without erosion: 25 voxels, 16x10% + 8x4% + 1x7% -> median = 10.0%, mean = (160+32+7)/25 = 7.96%
    std::vector<std::uint8_t> active0;
    pet::erodeMask2D(raw, nx, ny, nz, 0, active0);
    const pet::MaskLiveStats s0 = pet::computeMaskLiveStats(
        maskVol, raw, active0, grid, base.data(), base.size(), 0.1, 0.0);
    CHECK(s0.rawVoxels == 25);
    CHECK(s0.activeVoxels == 25);
    CHECK(std::abs(s0.rawVolumeCm3 - 0.5) < 1e-6);
    CHECK(std::abs(s0.activeVolumeCm3 - 0.5) < 1e-6);
    CHECK(s0.hasIntensity);
    CHECK(std::abs(s0.median - 10.0) < 1e-6);
    CHECK(std::abs(s0.mean - 7.96) < 1e-6);

    // With erosion=1: 9 inner voxels, 8x4% + 1x7% -> activeVol = 0.18 cm3, rawVol still 0.5 cm3,
    // median = 4.0%, mean = 39/9 = 4.3333...%
    std::vector<std::uint8_t> active1;
    pet::erodeMask2D(raw, nx, ny, nz, 1, active1);
    const pet::MaskLiveStats s1 = pet::computeMaskLiveStats(
        maskVol, raw, active1, grid, base.data(), base.size(), 0.1, 0.0);
    CHECK(s1.rawVoxels == 25);
    CHECK(s1.activeVoxels == 9);
    CHECK(std::abs(s1.rawVolumeCm3 - 0.5) < 1e-6);
    CHECK(std::abs(s1.activeVolumeCm3 - 0.18) < 1e-6);
    CHECK(std::abs(s1.median - 4.0) < 1e-6);
    CHECK(std::abs(s1.mean - (39.0 / 9.0)) < 1e-6);
    CHECK(s1.sd > 0.9 && s1.sd < 1.0);
  }

  std::printf("mask_edit_test: OK\n");
  return 0;
}
