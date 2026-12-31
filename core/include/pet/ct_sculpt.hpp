#pragma once

// Fast, deterministic 1-click CT Table Removal and CTA Bone Removal algorithms
// operating on pet::VolumeGrid (or raw int16 volumes) and pet::VrCutMask.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "pet/vr_render.hpp"
#include "volume_grid.hpp"

namespace pet {

struct CtSculptResult {
  bool ok = false;
  std::size_t removedVoxels = 0;
  std::size_t totalMaskVoxels = 0;
};

namespace ct_sculpt_detail {

// Sample maximum HU inside the source voxel cell corresponding to mask voxel (mx, my, mz).
// Using cell max ensures thin CT couch shells and cortical bone walls are preserved when downsampled.
inline double sampleMaskCellMaxHu(const std::int16_t* voxels, int w, int h, int d,
                                  int mw, int mh, int md,
                                  int mx, int my, int mz,
                                  double slope, double intercept) {
  const int x0 = (mx * w) / mw;
  const int x1 = std::max(x0 + 1, std::min(w, ((mx + 1) * w) / mw));
  const int y0 = (my * h) / mh;
  const int y1 = std::max(y0 + 1, std::min(h, ((my + 1) * h) / mh));
  const int z0 = (mz * d) / md;
  const int z1 = std::max(z0 + 1, std::min(d, ((mz + 1) * d) / md));

  std::int16_t best = voxels[(static_cast<std::size_t>(z0) * h + y0) * w + x0];
  for (int z = z0; z < z1; ++z) {
    const std::size_t zOff = static_cast<std::size_t>(z) * h * w;
    for (int y = y0; y < y1; ++y) {
      const std::int16_t* row = voxels + zOff + static_cast<std::size_t>(y) * w;
      for (int x = x0; x < x1; ++x) {
        if (row[x] > best) best = row[x];
      }
    }
  }
  return static_cast<double>(best) * slope + intercept;
}

inline void buildMaskHuGrid(const std::int16_t* voxels, int w, int h, int d,
                            int mw, int mh, int md,
                            double slope, double intercept,
                            std::vector<float>& outHu) {
  const std::size_t total =
      static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh) * static_cast<std::size_t>(md);
  outHu.resize(total);
  const bool sameGrid = (w == mw && h == mh && d == md);
  if (sameGrid) {
    for (std::size_t i = 0; i < total; ++i) {
      outHu[i] = static_cast<float>(static_cast<double>(voxels[i]) * slope + intercept);
    }
    return;
  }
  for (int z = 0; z < md; ++z) {
    const std::size_t zOff = static_cast<std::size_t>(z) * mh * mw;
    for (int y = 0; y < mh; ++y) {
      const std::size_t yOff = zOff + static_cast<std::size_t>(y) * mw;
      for (int x = 0; x < mw; ++x) {
        outHu[yOff + x] = static_cast<float>(
            sampleMaskCellMaxHu(voxels, w, h, d, mw, mh, md, x, y, z, slope, intercept));
      }
    }
  }
}

}  // namespace ct_sculpt_detail

// 1-click CT Table Removal:
// Identifies the largest non-air connected component (the patient body, HU > -350),
// masks out disconnected couch/table/headrest/rail components, dilates the table mask by 1 voxel
// (without eroding the patient component), and writes it into VrCutMask with Undo snapshot support.
inline CtSculptResult removeCtTable(const std::int16_t* voxels, int w, int h, int d,
                                    double /*spacingX*/, double /*spacingY*/, double /*spacingZ*/,
                                    VrCutMask& mask,
                                    double slope = 1.0, double intercept = 0.0) {
  CtSculptResult res;
  if (!voxels || w <= 0 || h <= 0 || d <= 0) return res;

  if (mask.volW != w || mask.volH != h || mask.volD != d) {
    mask.resetForVolume(w, h, d);
  }
  const int mw = mask.maskW;
  const int mh = mask.maskH;
  const int md = mask.maskD;
  const std::size_t total = mask.totalVoxels();
  if (total == 0) return res;
  res.totalMaskVoxels = total;

  std::vector<float> hu;
  ct_sculpt_detail::buildMaskHuGrid(voxels, w, h, d, mw, mh, md, slope, intercept, hu);

  constexpr float kForegroundHu = -350.0f;
  std::vector<std::uint8_t> fg(total, 0);
  for (std::size_t i = 0; i < total; ++i) {
    if (hu[i] > kForegroundHu) fg[i] = 1;
  }

  // 3D 6-connected component labeling on foreground voxels
  std::vector<std::int32_t> compId(total, -1);
  std::vector<std::size_t> compSizes;
  std::vector<std::size_t> queue;
  queue.reserve(std::min<std::size_t>(total, 131072));

  const std::size_t strideY = static_cast<std::size_t>(mw);
  const std::size_t strideZ = static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh);

  for (std::size_t idx = 0; idx < total; ++idx) {
    if (fg[idx] == 0 || compId[idx] >= 0) continue;
    const std::int32_t cid = static_cast<std::int32_t>(compSizes.size());
    compId[idx] = cid;
    queue.clear();
    queue.push_back(idx);
    std::size_t head = 0;
    while (head < queue.size()) {
      const std::size_t cur = queue[head++];
      const int z = static_cast<int>(cur / strideZ);
      const std::size_t rem = cur - static_cast<std::size_t>(z) * strideZ;
      const int y = static_cast<int>(rem / strideY);
      const int x = static_cast<int>(rem - static_cast<std::size_t>(y) * strideY);

      auto visit = [&](std::size_t nb) {
        if (fg[nb] != 0 && compId[nb] < 0) {
          compId[nb] = cid;
          queue.push_back(nb);
        }
      };
      if (x > 0) visit(cur - 1);
      if (x + 1 < mw) visit(cur + 1);
      if (y > 0) visit(cur - strideY);
      if (y + 1 < mh) visit(cur + strideY);
      if (z > 0) visit(cur - strideZ);
      if (z + 1 < md) visit(cur + strideZ);
    }
    compSizes.push_back(queue.size());
  }

  if (compSizes.empty()) {
    res.ok = true;
    return res;
  }

  // Largest component is the patient body. Preserve a secondary component only if it is
  // comparable in volume (>= 65% of largest, e.g. separate contralateral leg in lower-extremity CT)
  // and is not sitting in the posterior couch zone (mean Y >= 72% of image height).
  std::int32_t largestCid = 0;
  std::size_t largestSize = compSizes[0];
  for (std::size_t c = 1; c < compSizes.size(); ++c) {
    if (compSizes[c] > largestSize) {
      largestSize = compSizes[c];
      largestCid = static_cast<std::int32_t>(c);
    }
  }

  std::vector<double> compSumY(compSizes.size(), 0.0);
  for (std::size_t i = 0; i < total; ++i) {
    const std::int32_t cid = compId[i];
    if (cid >= 0) {
      const std::size_t rem = i % strideZ;
      const int y = static_cast<int>(rem / strideY);
      compSumY[static_cast<std::size_t>(cid)] += static_cast<double>(y);
    }
  }

  std::vector<std::uint8_t> keepComp(compSizes.size(), 0);
  keepComp[static_cast<std::size_t>(largestCid)] = 1;
  const std::size_t secondaryThreshold = (largestSize * 65) / 100;
  for (std::size_t c = 0; c < compSizes.size(); ++c) {
    if (static_cast<std::int32_t>(c) == largestCid) continue;
    const double meanY = compSizes[c] > 0 ? (compSumY[c] / static_cast<double>(compSizes[c])) : 0.0;
    if (compSizes[c] >= secondaryThreshold && meanY < 0.72 * static_cast<double>(mh)) {
      keepComp[c] = 1;
    }
  }

  std::vector<std::uint8_t> tableMask(total, 0);
  bool anyTable = false;
  for (std::size_t i = 0; i < total; ++i) {
    const std::int32_t cid = compId[i];
    if (cid >= 0 && keepComp[static_cast<std::size_t>(cid)] == 0) {
      tableMask[i] = 1;
      anyTable = true;
    }
  }

  if (!anyTable) {
    res.ok = true;
    return res;
  }

  // Dilate table mask by 1 voxel (3x3x3) to strip fuzzy partial-volume couch edges,
  // while strictly protecting voxels that belong to the patient body.
  std::vector<std::uint8_t> dilated = tableMask;
  for (int z = 0; z < md; ++z) {
    const int z0 = std::max(0, z - 1);
    const int z1 = std::min(md - 1, z + 1);
    for (int y = 0; y < mh; ++y) {
      const int y0 = std::max(0, y - 1);
      const int y1 = std::min(mh - 1, y + 1);
      const std::size_t rowOff = static_cast<std::size_t>(z) * strideZ + static_cast<std::size_t>(y) * strideY;
      for (int x = 0; x < mw; ++x) {
        if (tableMask[rowOff + x] == 0) continue;
        const int x0 = std::max(0, x - 1);
        const int x1 = std::min(mw - 1, x + 1);
        for (int nz = z0; nz <= z1; ++nz) {
          const std::size_t nzOff = static_cast<std::size_t>(nz) * strideZ;
          for (int ny = y0; ny <= y1; ++ny) {
            const std::size_t nyOff = nzOff + static_cast<std::size_t>(ny) * strideY;
            for (int nx = x0; nx <= x1; ++nx) {
              const std::size_t nb = nyOff + static_cast<std::size_t>(nx);
              const std::int32_t nbCid = compId[nb];
              if (nbCid >= 0 && keepComp[static_cast<std::size_t>(nbCid)] != 0) continue;
              dilated[nb] = 1;
            }
          }
        }
      }
    }
  }

  // Count how many currently visible voxels will actually be removed
  const bool maskAllocated = (mask.data.size() == total);
  std::size_t willRemove = 0;
  for (std::size_t i = 0; i < total; ++i) {
    if (dilated[i] != 0 && (!maskAllocated || mask.data[i] != 0)) {
      ++willRemove;
    }
  }

  if (willRemove == 0) {
    res.ok = true;
    return res;
  }

  mask.pushUndoSnapshot();
  mask.ensureAllocated();
  for (std::size_t i = 0; i < total; ++i) {
    if (dilated[i] != 0 && mask.data[i] != 0) {
      mask.data[i] = 0;
      ++res.removedVoxels;
    }
  }
  mask.hasMaskEdits = true;
  ++mask.revision;
  res.ok = true;
  return res;
}

inline CtSculptResult removeCtTable(const VolumeGrid& vol, VrCutMask& mask) {
  if (vol.empty()) return {};
  return removeCtTable(vol.voxels.data(), vol.width, vol.height, vol.depth,
                       vol.spacingX, vol.spacingY, vol.spacingZ, mask, 1.0, 0.0);
}

// 1-click CTA Bone Removal:
// Seeds definite cortical bone (HU >= 750) and grows 3D connected regions into trabecular bone
// (HU >= 260) up to a bounded geodesic depth from cortical shell, protecting lower-HU
// contrast-enhanced arteries (~180-550 HU), then dilates by 1 voxel to strip partial-volume halo.
inline CtSculptResult removeCtBone(const std::int16_t* voxels, int w, int h, int d,
                                   double spacingX, double spacingY, double spacingZ,
                                   VrCutMask& mask,
                                   double slope = 1.0, double intercept = 0.0) {
  CtSculptResult res;
  if (!voxels || w <= 0 || h <= 0 || d <= 0) return res;

  if (mask.volW != w || mask.volH != h || mask.volD != d) {
    mask.resetForVolume(w, h, d);
  }
  const int mw = mask.maskW;
  const int mh = mask.maskH;
  const int md = mask.maskD;
  const std::size_t total = mask.totalVoxels();
  if (total == 0) return res;
  res.totalMaskVoxels = total;

  std::vector<float> hu;
  ct_sculpt_detail::buildMaskHuGrid(voxels, w, h, d, mw, mh, md, slope, intercept, hu);

  constexpr float kCorticalSeedHu = 750.0f;
  constexpr float kTrabecularGrowHu = 260.0f;

  const double sx = (spacingX > 0.0 ? spacingX : 1.0) * (static_cast<double>(w) / mw);
  const double sy = (spacingY > 0.0 ? spacingY : 1.0) * (static_cast<double>(h) / mh);
  const double sz = (spacingZ > 0.0 ? spacingZ : 1.0) * (static_cast<double>(d) / md);
  const double minMaskStepMm = std::max(0.4, std::min({sx, sy, sz}));
  const int maxTrabecularSteps = std::clamp(static_cast<int>(std::lround(10.0 / minMaskStepMm)), 4, 12);

  std::vector<std::int16_t> dist(total, -1);
  std::vector<std::size_t> queue;
  queue.reserve(std::min<std::size_t>(total / 8 + 64, 524288));

  for (std::size_t i = 0; i < total; ++i) {
    if (hu[i] >= kCorticalSeedHu) {
      dist[i] = 0;
      queue.push_back(i);
    }
  }

  if (queue.empty()) {
    res.ok = true;
    return res;
  }

  const std::size_t strideY = static_cast<std::size_t>(mw);
  const std::size_t strideZ = static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh);

  // Bounded multi-source BFS from cortical seeds into trabecular bone
  std::size_t head = 0;
  while (head < queue.size()) {
    const std::size_t cur = queue[head++];
    const int dCur = dist[cur];
    if (dCur >= maxTrabecularSteps) continue;

    const int z = static_cast<int>(cur / strideZ);
    const std::size_t rem = cur - static_cast<std::size_t>(z) * strideZ;
    const int y = static_cast<int>(rem / strideY);
    const int x = static_cast<int>(rem - static_cast<std::size_t>(y) * strideY);

    auto grow = [&](std::size_t nb) {
      if (dist[nb] >= 0) return;
      if (hu[nb] >= kTrabecularGrowHu) {
        dist[nb] = static_cast<std::int16_t>(dCur + 1);
        queue.push_back(nb);
      }
    };
    if (x > 0) grow(cur - 1);
    if (x + 1 < mw) grow(cur + 1);
    if (y > 0) grow(cur - strideY);
    if (y + 1 < mh) grow(cur + strideY);
    if (z > 0) grow(cur - strideZ);
    if (z + 1 < md) grow(cur + strideZ);
  }

  // Conservative 1-voxel 6-connected dilation to strip partial-volume cortical rim
  std::vector<std::uint8_t> boneMask(total, 0);
  for (std::size_t i = 0; i < total; ++i) {
    if (dist[i] >= 0) boneMask[i] = 1;
  }
  std::vector<std::uint8_t> dilated = boneMask;
  for (int z = 0; z < md; ++z) {
    const std::size_t zOff = static_cast<std::size_t>(z) * strideZ;
    for (int y = 0; y < mh; ++y) {
      const std::size_t yOff = zOff + static_cast<std::size_t>(y) * strideY;
      for (int x = 0; x < mw; ++x) {
        const std::size_t cur = yOff + static_cast<std::size_t>(x);
        if (boneMask[cur] == 0) continue;
        if (x > 0) dilated[cur - 1] = 1;
        if (x + 1 < mw) dilated[cur + 1] = 1;
        if (y > 0) dilated[cur - strideY] = 1;
        if (y + 1 < mh) dilated[cur + strideY] = 1;
        if (z > 0) dilated[cur - strideZ] = 1;
        if (z + 1 < md) dilated[cur + strideZ] = 1;
      }
    }
  }

  const bool maskAllocated = (mask.data.size() == total);
  std::size_t willRemove = 0;
  for (std::size_t i = 0; i < total; ++i) {
    if (dilated[i] != 0 && (!maskAllocated || mask.data[i] != 0)) {
      ++willRemove;
    }
  }

  if (willRemove == 0) {
    res.ok = true;
    return res;
  }

  mask.pushUndoSnapshot();
  mask.ensureAllocated();
  for (std::size_t i = 0; i < total; ++i) {
    if (dilated[i] != 0 && mask.data[i] != 0) {
      mask.data[i] = 0;
      ++res.removedVoxels;
    }
  }
  mask.hasMaskEdits = true;
  ++mask.revision;
  res.ok = true;
  return res;
}

inline CtSculptResult removeCtBone(const VolumeGrid& vol, VrCutMask& mask) {
  if (vol.empty()) return {};
  return removeCtBone(vol.voxels.data(), vol.width, vol.height, vol.depth,
                      vol.spacingX, vol.spacingY, vol.spacingZ, mask, 1.0, 0.0);
}

}  // namespace pet
