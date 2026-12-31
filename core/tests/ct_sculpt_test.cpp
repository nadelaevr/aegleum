#include "pet/ct_sculpt.hpp"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace {

int failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

pet::VolumeGrid makeVolume(int w, int h, int d, std::int16_t fillHu) {
  pet::VolumeGrid g;
  g.width = w;
  g.height = h;
  g.depth = d;
  g.spacingX = 1.0;
  g.spacingY = 1.0;
  g.spacingZ = 1.0;
  g.voxels.assign(static_cast<std::size_t>(w) * h * d, fillHu);
  return g;
}

void setVox(pet::VolumeGrid& g, int x, int y, int z, std::int16_t val) {
  g.voxels[(static_cast<std::size_t>(z) * g.height + y) * g.width + x] = val;
}

void testRemoveCtTable() {
  // 64x64x32 synthetic CT in air (-1000 HU):
  // - Patient body cylinder centered at (32, 26), radius 16, HU = +40
  // - Disconnected CT table slab at y = 50..56, x = 8..56, HU = +120
  pet::VolumeGrid vol = makeVolume(64, 64, 32, -1000);
  for (int z = 0; z < 32; ++z) {
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        const double dx = x - 32.0;
        const double dy = y - 26.0;
        if (dx * dx + dy * dy <= 16.0 * 16.0) {
          setVox(vol, x, y, z, 40);
        } else if (y >= 50 && y <= 56 && x >= 8 && x <= 56) {
          setVox(vol, x, y, z, 120);
        }
      }
    }
  }

  pet::VrCutMask mask;
  const pet::CtSculptResult r = pet::removeCtTable(vol, mask);
  check(r.ok, "removeCtTable returned ok");
  check(r.removedVoxels > 0, "removeCtTable removed table voxels");
  check(mask.active(), "mask is active after removeCtTable");
  check(mask.canUndo(), "removeCtTable recorded undo snapshot");

  // Patient center must remain visible (255), table center must be cut out (0)
  auto maskAt = [&](int x, int y, int z) -> std::uint8_t {
    return mask.data[(static_cast<std::size_t>(z) * mask.maskH + y) * mask.maskW + x];
  };
  check(maskAt(32, 26, 16) == 255, "patient body center preserved");
  check(maskAt(32, 53, 16) == 0, "CT table center removed");

  // Undo restores unmasked state, Redo reapplies table removal
  check(mask.undo(), "undo after removeCtTable succeeded");
  check(!mask.active(), "mask inactive after undoing table removal");
  check(mask.canRedo(), "canRedo after undo");
  check(mask.redo(), "redo reapplied table removal");
  check(mask.active() && maskAt(32, 53, 16) == 0 && maskAt(32, 26, 16) == 255,
        "redo restored exact table removal mask");
}

void testRemoveCtBonePreservesArtery() {
  // 64x64x32 synthetic CTA in soft tissue (+40 HU):
  // - Vertebral body at (20, 32): cortical shell (950 HU) + trabecular interior (320 HU)
  // - Contrast-enhanced artery at (46, 32), radius 4, HU = 380 (disconnected from cortical bone)
  pet::VolumeGrid vol = makeVolume(64, 64, 32, 40);
  for (int z = 4; z < 28; ++z) {
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        const double bdx = x - 20.0;
        const double bdy = y - 32.0;
        const double br = std::sqrt(bdx * bdx + bdy * bdy);
        if (br <= 8.0 && br >= 6.0) {
          setVox(vol, x, y, z, 950);  // cortical shell
        } else if (br < 6.0) {
          setVox(vol, x, y, z, 320);  // trabecular bone inside shell
        }
        const double adx = x - 46.0;
        const double ady = y - 32.0;
        if (adx * adx + ady * ady <= 4.0 * 4.0) {
          setVox(vol, x, y, z, 380);  // CTA contrast artery
        }
      }
    }
  }

  pet::VrCutMask mask;
  const pet::CtSculptResult r = pet::removeCtBone(vol, mask);
  check(r.ok, "removeCtBone returned ok");
  check(r.removedVoxels > 0, "removeCtBone removed bone voxels");

  auto maskAt = [&](int x, int y, int z) -> std::uint8_t {
    return mask.data[(static_cast<std::size_t>(z) * mask.maskH + y) * mask.maskW + x];
  };
  check(maskAt(27, 32, 16) == 0, "cortical bone shell removed");
  check(maskAt(20, 32, 16) == 0, "trabecular bone interior removed");
  check(maskAt(46, 32, 16) == 255, "contrast-enhanced artery preserved");
}

void testMultiStepUndoRedoAndCutInsideOutside() {
  pet::VrCutMask mask;
  mask.resetForVolume(32, 32, 32);

  const double rowDir[3] = {1.0, 0.0, 0.0};
  const double colDir[3] = {0.0, 1.0, 0.0};
  const double nrmDir[3] = {0.0, 0.0, 1.0};
  const pet::VrCutProjection proj = pet::buildVrCutProjection(
      32, 32, 32, 1.0, 1.0, 1.0, rowDir, colDir, nrmDir, 0.0, 0.0, 1.0, 256, 256);

  // Step 1: Cut Inside a small central box
  pet::VrCutOp cutInside;
  cutInside.proj = proj;
  cutInside.keepInside = false;
  cutInside.polygon = {{0.40f, 0.40f}, {0.60f, 0.40f}, {0.60f, 0.60f}, {0.40f, 0.60f}};
  mask.pushCut(cutInside);

  auto countVisible = [&]() -> std::size_t {
    if (!mask.active()) return mask.totalVoxels();
    std::size_t n = 0;
    for (std::uint8_t v : mask.data) {
      if (v != 0) ++n;
    }
    return n;
  };

  const std::size_t visAfter1 = countVisible();
  check(visAfter1 < mask.totalVoxels() && visAfter1 > 0, "Cut Inside removed central voxels");
  check(mask.undoDepth() == 1 && !mask.canRedo(), "undoDepth == 1 after first cut");

  // Step 2: Keep Inside a wider box
  pet::VrCutOp keepInside;
  keepInside.proj = proj;
  keepInside.keepInside = true;
  keepInside.polygon = {{0.25f, 0.25f}, {0.75f, 0.25f}, {0.75f, 0.75f}, {0.25f, 0.75f}};
  mask.pushCut(keepInside);

  const std::size_t visAfter2 = countVisible();
  check(visAfter2 < visAfter1 && visAfter2 > 0, "Keep Inside removed outer voxels");
  check(mask.undoDepth() == 2, "undoDepth == 2 after second cut");

  // Undo step 2 -> matches visAfter1
  check(mask.undo(), "undo step 2");
  check(countVisible() == visAfter1, "visible count matches step 1 after undo");
  check(mask.canRedo(), "canRedo after undo step 2");

  // Undo step 1 -> all visible
  check(mask.undo(), "undo step 1");
  check(!mask.active(), "inactive after undoing all cuts");
  check(mask.redoDepth() == 2, "redoDepth == 2");

  // Redo step 1 -> matches visAfter1
  check(mask.redo(), "redo step 1");
  check(countVisible() == visAfter1, "visible count matches step 1 after redo");

  // Redo step 2 -> matches visAfter2
  check(mask.redo(), "redo step 2");
  check(countVisible() == visAfter2, "visible count matches step 2 after redo");
  check(!mask.canRedo(), "no more redo after reaching latest state");
}

}  // namespace

int main() {
  testRemoveCtTable();
  testRemoveCtBonePreservesArtery();
  testMultiStepUndoRedoAndCutInsideOutside();
  if (failures == 0) {
    std::printf("ct_sculpt_test: ALL PASSED\n");
    return 0;
  }
  std::fprintf(stderr, "ct_sculpt_test: %d FAILURES\n", failures);
  return 1;
}
