#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <thread>
#include <utility>
#include <vector>

namespace pet {

struct VrRgba {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
};

struct VrWindowDefault {
  double width = 1500.0;
  double level = 300.0;
};

// Recommended clinical CT W/L defaults for each 3D VR preset:
// 0 = Bone (Кости), 1 = Angio (Ангио), 2 = Soft Tissue (Мягкие ткани),
// 3 = Lungs (Лёгкие), 4 = Skin (Кожа).
inline VrWindowDefault vrPresetDefaultWindow(int preset) {
  switch (preset) {
    case 0: return {1500.0, 350.0};   // Bone: crisp cortical bone, zero table/headrest
    case 1: return {900.0, 280.0};    // Angio (CTA): scarlet vessels + ivory bone/calcifications
    case 2: return {500.0, 80.0};     // Soft tissue
    case 3: return {410.0, -538.0};   // Lungs / Airways (RadiAnt-style band-pass: -743..-333 HU)
    case 5: return {900.0, 450.0};    // Brain (T1 MRI normalized W/L)
    default: return {600.0, -100.0};  // Skin / surface
  }
}

// Minimum normalized window t where each preset becomes opaque.
// Used for fast empty-space skipping in GPU and CPU raymarchers.
inline float vrPresetCutoffT(int preset) {
  switch (preset) {
    case 0: return 0.44f;  // Bone
    case 1: return 0.39f;  // Angio
    case 2: return 0.30f;  // Soft tissue
    case 3: return 0.12f;  // Lungs
    case 5: return 0.22f;  // Brain (T1 MRI)
    default: return 0.22f; // Skin
  }
}

// Step-size opacity correction: preserves identical visual density regardless of stepMm.
inline float correctStepOpacity(float alphaRef, float stepMm, float refStepMm = 1.0f) {
  const float a = std::clamp(alphaRef, 0.0f, 0.9995f);
  if (a <= 0.0f) return 0.0f;
  const float ratio = std::max(stepMm, 0.05f) / std::max(refStepMm, 0.05f);
  return 1.0f - std::pow(1.0f - a, ratio);
}

// Clinical piecewise-linear transfer function matching both HLSL and GLSL shaders.
// t = clamp((hu - lower) / windowWidth, 0, 1).
// Returns unpremultiplied RGB and reference opacity per 1.0 mm step (scaled by opacityScale).
inline VrRgba evalVrTransferFunction(float t, int preset, float opacityScale = 0.85f) {
  t = std::clamp(t, 0.0f, 1.0f);
  auto mix3 = [](float r0, float g0, float b0, float r1, float g1, float b1, float u) {
    return std::array<float, 3>{r0 + (r1 - r0) * u, g0 + (g1 - g0) * u, b0 + (b1 - b0) * u};
  };

  std::array<float, 3> rgb{0.0f, 0.0f, 0.0f};
  float a = 0.0f;

  if (preset <= 0) {
    // Кости (Bone): strictly transparent below t=0.44 (at W1500/L300: < +210 HU).
    if (t < 0.44f) {
      return {};
    } else if (t < 0.56f) {
      const float u = (t - 0.44f) / 0.12f;
      a = 0.45f * u * u;
      rgb = mix3(0.82f, 0.74f, 0.60f, 0.94f, 0.90f, 0.80f, u);
    } else if (t < 0.80f) {
      const float u = (t - 0.56f) / 0.24f;
      a = 0.45f + 0.47f * u;
      rgb = mix3(0.94f, 0.90f, 0.80f, 0.99f, 0.97f, 0.93f, u);
    } else {
      const float u = (t - 0.80f) / 0.20f;
      a = 0.92f + 0.08f * u;
      rgb = mix3(0.99f, 0.97f, 0.93f, 1.00f, 0.99f, 0.97f, u);
    }
  } else if (preset == 1) {
    // Ангио (CTA): transparent below t=0.39 (zero headrest/soft-tissue haze),
    // vivid crimson/scarlet arterial contrast -> warm ivory calcifications & bone.
    if (t < 0.39f) {
      return {};
    } else if (t < 0.52f) {
      const float u = (t - 0.39f) / 0.13f;
      a = 0.58f * u * u;
      rgb = mix3(0.68f, 0.08f, 0.06f, 0.94f, 0.16f, 0.12f, u);
    } else if (t < 0.68f) {
      const float u = (t - 0.52f) / 0.16f;
      a = 0.58f + 0.30f * u;
      rgb = mix3(0.94f, 0.16f, 0.12f, 1.00f, 0.42f, 0.24f, u);
    } else if (t < 0.82f) {
      const float u = (t - 0.68f) / 0.14f;
      a = 0.88f + 0.08f * u;
      rgb = mix3(1.00f, 0.42f, 0.24f, 0.96f, 0.91f, 0.82f, u);
    } else {
      const float u = (t - 0.82f) / 0.18f;
      a = 0.96f + 0.04f * u;
      rgb = mix3(0.96f, 0.91f, 0.82f, 1.00f, 0.99f, 0.96f, u);
    }
  } else if (preset == 2) {
    // Мягкие ткани (Soft tissue / organs)
    if (t < 0.30f) {
      return {};
    } else if (t < 0.55f) {
      const float u = (t - 0.30f) / 0.25f;
      a = 0.48f * u * u;
      rgb = mix3(0.74f, 0.34f, 0.28f, 0.91f, 0.62f, 0.50f, u);
    } else {
      const float u = (t - 0.55f) / 0.45f;
      a = 0.48f + 0.44f * u;
      rgb = mix3(0.91f, 0.62f, 0.50f, 0.98f, 0.94f, 0.86f, u);
    }
  } else if (preset == 3) {
    // Лёгкие / Airways (чистый бирюзовый band-pass как в RadiAnt, WL -538 / WW 410):
    // воздух/дымка (t < 0.12) и плотная грудная стенка (t >= 0.90) полностью прозрачны.
    if (t < 0.12f || t >= 0.90f) {
      return {};
    } else if (t < 0.52f) {
      const float u = (t - 0.12f) / 0.40f;
      a = 0.085f * u * u;
      rgb = mix3(0.06f, 0.68f, 0.78f, 0.26f, 0.92f, 0.95f, u);
    } else if (t < 0.76f) {
      const float u = (t - 0.52f) / 0.24f;
      a = 0.085f + 0.105f * u;
      rgb = mix3(0.26f, 0.92f, 0.95f, 0.52f, 1.00f, 1.00f, u);
    } else {
      const float u = (t - 0.76f) / 0.14f;
      a = 0.19f * (1.0f - u) * (1.0f - u);
      rgb = mix3(0.52f, 1.00f, 1.00f, 0.16f, 0.74f, 0.82f, u);
    }
  } else if (preset == 4) {
    // Кожа (Skin / surface)
    if (t < 0.22f) {
      return {};
    } else if (t < 0.45f) {
      const float u = (t - 0.22f) / 0.23f;
      a = 0.55f * u * u;
      rgb = mix3(0.82f, 0.58f, 0.46f, 0.94f, 0.78f, 0.66f, u);
    } else {
      const float u = (t - 0.45f) / 0.55f;
      a = 0.55f + 0.40f * u;
      rgb = mix3(0.94f, 0.78f, 0.66f, 0.99f, 0.92f, 0.84f, u);
    }
  } else {
    // Мозг (Brain — 3D T1 MRI after skull-strip: transparent CSF/sulci,
    // warm pinkish-beige cortical gray matter -> pale cream white matter)
    if (t < 0.22f) {
      return {};
    } else if (t < 0.50f) {
      const float u = (t - 0.22f) / 0.28f;
      a = 0.78f * u * u;
      rgb = mix3(0.80f, 0.58f, 0.52f, 0.90f, 0.74f, 0.67f, u);
    } else if (t < 0.85f) {
      const float u = (t - 0.50f) / 0.35f;
      a = 0.78f + 0.18f * u;
      rgb = mix3(0.90f, 0.74f, 0.67f, 0.97f, 0.92f, 0.87f, u);
    } else {
      const float u = (t - 0.85f) / 0.15f;
      a = 0.96f + 0.04f * u;
      rgb = mix3(0.97f, 0.92f, 0.87f, 0.99f, 0.96f, 0.92f, u);
    }
  }

  return {rgb[0], rgb[1], rgb[2], std::clamp(a * opacityScale, 0.0f, 1.0f)};
}

// ============================================================================
// RadiAnt-style 3D Scissor / Scalpel Cut Mask
// ============================================================================

struct VrCutPoint {
  float u = 0.0f;  // normalized [0..1] across 3D trace image width (left -> right)
  float v = 0.0f;  // normalized [0..1] across 3D trace image height (top -> bottom)
};

// Exact orthographic projection parameters matching pet_shader::buildTraceParams.
// Projects any voxel index (x, y, z) to normalized 2D trace image (u, v) in [0..1]^2.
struct VrCutProjection {
  double originMm[3] = {0.0, 0.0, 0.0};
  double projU[3] = {0.0, 0.0, 0.0};  // rightMm / (pixelSize * outWidth)
  double projV[3] = {0.0, 0.0, 0.0};  // -upMm   / (pixelSize * outHeight)
  double spacing[3] = {1.0, 1.0, 1.0};
  bool valid = false;

  void projectVoxel(double x, double y, double z, float& outU, float& outV) const {
    const double px = (x + 0.5) * spacing[0] - originMm[0];
    const double py = (y + 0.5) * spacing[1] - originMm[1];
    const double pz = (z + 0.5) * spacing[2] - originMm[2];
    outU = static_cast<float>(px * projU[0] + py * projU[1] + pz * projU[2]);
    outV = static_cast<float>(px * projV[0] + py * projV[1] + pz * projV[2]);
  }
};

// Build exact orthographic projection from volume geometry + camera view parameters.
inline VrCutProjection buildVrCutProjection(
    int volW, int volH, int volD, double spacingX, double spacingY, double spacingZ,
    const double rowDir[3], const double colDir[3], const double normDir[3],
    double yawDegrees, double pitchDegrees, double zoom, int outW, int outH) {
  VrCutProjection proj;
  if (volW <= 0 || volH <= 0 || volD <= 0 || outW <= 0 || outH <= 0) return proj;
  const double sx = spacingX > 0.0 ? spacingX : 1.0;
  const double sy = spacingY > 0.0 ? spacingY : 1.0;
  const double sz = spacingZ > 0.0 ? spacingZ : 1.0;
  proj.spacing[0] = sx;
  proj.spacing[1] = sy;
  proj.spacing[2] = sz;

  const double sizeX = volW * sx;
  const double sizeY = volH * sy;
  const double sizeZ = volD * sz;
  const double cx = sizeX * 0.5;
  const double cy = sizeY * 0.5;
  const double cz = sizeZ * 0.5;
  const double radius = 0.5 * std::sqrt(sizeX * sizeX + sizeY * sizeY + sizeZ * sizeZ);
  if (radius <= 0.0) return proj;

  constexpr double kPi = 3.14159265358979323846;
  const double yaw = yawDegrees * kPi / 180.0;
  const double pitch = pitchDegrees * kPi / 180.0;

  auto norm3 = [](double& x, double& y, double& z) {
    const double l = std::sqrt(x * x + y * y + z * z);
    if (l > 1e-9) { x /= l; y /= l; z /= l; }
    return l;
  };

  double fx = std::cos(pitch) * std::sin(yaw);
  double fy = std::cos(pitch) * std::cos(yaw);
  double fz = std::sin(pitch);
  norm3(fx, fy, fz);

  // cross(forward, (0,0,1)) = (fy, -fx, 0)
  double rx = fy, ry = -fx, rz = 0.0;
  if (norm3(rx, ry, rz) < 0.5) {
    // cross(forward, (1,0,0)) = (0, fz, -fy)
    rx = 0.0; ry = fz; rz = -fy;
    norm3(rx, ry, rz);
  }
  // up = cross(right, forward)
  double ux = ry * fz - rz * fy;
  double uy = rz * fx - rx * fz;
  double uz = rx * fy - ry * fx;
  norm3(ux, uy, uz);

  auto toVol = [&](double vx, double vy, double vz, double out[3]) {
    out[0] = vx * rowDir[0] + vy * rowDir[1] + vz * rowDir[2];
    out[1] = vx * colDir[0] + vy * colDir[1] + vz * colDir[2];
    out[2] = vx * normDir[0] + vy * normDir[1] + vz * normDir[2];
  };
  double rVol[3], uVol[3];
  toVol(rx, ry, rz, rVol);
  toVol(ux, uy, uz, uVol);

  const double zClamped = zoom > 0.05 ? zoom : 1.0;
  const double pixelSize =
      2.0 * radius / (static_cast<double>(std::min(outW, outH)) * zClamped);
  const double spanU = pixelSize * static_cast<double>(outW);
  const double spanV = pixelSize * static_cast<double>(outH);

  // Top-left corner of the image plane (u=0, v=0) in volume mm space.
  proj.originMm[0] = cx - rVol[0] * (spanU * 0.5) + uVol[0] * (spanV * 0.5);
  proj.originMm[1] = cy - rVol[1] * (spanU * 0.5) + uVol[1] * (spanV * 0.5);
  proj.originMm[2] = cz - rVol[2] * (spanU * 0.5) + uVol[2] * (spanV * 0.5);

  for (int i = 0; i < 3; ++i) {
    proj.projU[i] = rVol[i] / spanU;
    proj.projV[i] = -uVol[i] / spanV;
  }
  proj.valid = true;
  return proj;
}

struct VrCutOp {
  VrCutProjection proj;
  std::vector<VrCutPoint> polygon;
  bool keepInside = false;  // false: cut inside polygon; true: keep only inside polygon
};

// Scanline-rasterizes a normalized [0..1]^2 polygon into a 2D bitmap (0 = outside, 1 = inside).
inline void rasterizeCutPolygon(const std::vector<VrCutPoint>& poly, int gridW, int gridH,
                                std::vector<std::uint8_t>& outBitmap) {
  outBitmap.assign(static_cast<std::size_t>(gridW) * static_cast<std::size_t>(gridH), 0);
  const std::size_t n = poly.size();
  if (n < 3 || gridW <= 0 || gridH <= 0) return;

  std::vector<float> xs;
  xs.reserve(n);
  for (int y = 0; y < gridH; ++y) {
    const float fy = (static_cast<float>(y) + 0.5f) / static_cast<float>(gridH);
    xs.clear();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
      const float y0 = poly[j].v;
      const float y1 = poly[i].v;
      if ((y0 <= fy && y1 > fy) || (y1 <= fy && y0 > fy)) {
        const float t = (fy - y0) / (y1 - y0);
        xs.push_back(poly[j].u + t * (poly[i].u - poly[j].u));
      }
    }
    if (xs.size() < 2) continue;
    std::sort(xs.begin(), xs.end());
    std::uint8_t* row = outBitmap.data() + static_cast<std::size_t>(y) * gridW;
    for (std::size_t k = 0; k + 1 < xs.size(); k += 2) {
      const int x0 = std::clamp(static_cast<int>(std::floor(xs[k] * gridW)), 0, gridW);
      const int x1 = std::clamp(static_cast<int>(std::ceil(xs[k + 1] * gridW)), 0, gridW);
      for (int x = x0; x < x1; ++x) row[x] = 1;
    }
  }
}

// 3D R8 cut mask (255 = visible, 0 = cut out) with multi-step RLE Undo/Redo (up to 16 steps).
// Downsamples axes > 256 by 2x (max ~256x256x364 = 24 MB) for <5 ms CPU bake and <3 ms GPU upload.
struct VrCutMaskSnapshot {
  // Each uint32 packs bit 31 = non-zero flag (1 => 255, 0 => 0) and bits 0..30 = run length.
  std::vector<std::uint32_t> runs;
  bool hasData = false;
  bool hasMaskEdits = false;
};

struct VrCutMask {
  static constexpr std::size_t kMaxHistory = 16;

  int volW = 0, volH = 0, volD = 0;
  int maskW = 0, maskH = 0, maskD = 0;
  std::vector<std::uint8_t> data;
  std::vector<std::uint8_t> baseMask;  // optional anatomical mask (e.g. MR skull-strip)
  bool baseMaskActive = false;
  bool hasMaskEdits = false;
  std::vector<VrCutOp> ops;
  std::vector<VrCutMaskSnapshot> undoStack;
  std::vector<VrCutMaskSnapshot> redoStack;
  std::uint64_t revision = 0;

  std::size_t totalVoxels() const {
    return static_cast<std::size_t>(std::max(maskW, 0)) *
           static_cast<std::size_t>(std::max(maskH, 0)) *
           static_cast<std::size_t>(std::max(maskD, 0));
  }

  bool active() const {
    return !data.empty() &&
           (hasMaskEdits || !ops.empty() || (baseMaskActive && baseMask.size() == data.size()));
  }

  bool hasBaseMask() const {
    const std::size_t total = totalVoxels();
    return total > 0 && baseMask.size() == total;
  }

  bool canUndo() const { return !undoStack.empty(); }
  bool canRedo() const { return !redoStack.empty(); }
  std::size_t undoDepth() const { return undoStack.size(); }
  std::size_t redoDepth() const { return redoStack.size(); }

  static VrCutMaskSnapshot encodeSnapshot(const std::vector<std::uint8_t>& buf, bool edits) {
    VrCutMaskSnapshot snap;
    snap.hasMaskEdits = edits;
    if (buf.empty()) {
      snap.hasData = false;
      return snap;
    }
    snap.hasData = true;
    constexpr std::uint32_t kMaxRun = 0x7FFFFFFFu;
    std::size_t i = 0;
    const std::size_t n = buf.size();
    while (i < n) {
      const std::uint32_t bit = (buf[i] != 0) ? 0x80000000u : 0u;
      std::uint32_t run = 1;
      ++i;
      while (i < n && ((buf[i] != 0) ? 0x80000000u : 0u) == bit && run < kMaxRun) {
        ++run;
        ++i;
      }
      snap.runs.push_back(bit | run);
    }
    return snap;
  }

  static void decodeSnapshot(const VrCutMaskSnapshot& snap, std::size_t expectedTotal,
                             std::vector<std::uint8_t>& outBuf, bool& outEdits) {
    outEdits = snap.hasMaskEdits;
    if (!snap.hasData || expectedTotal == 0) {
      outBuf.clear();
      return;
    }
    outBuf.assign(expectedTotal, 255);
    std::size_t pos = 0;
    for (std::uint32_t packed : snap.runs) {
      const std::uint8_t val = (packed & 0x80000000u) ? 255 : 0;
      const std::uint32_t run = packed & 0x7FFFFFFFu;
      const std::size_t end = std::min(expectedTotal, pos + static_cast<std::size_t>(run));
      if (val == 0 && end > pos) {
        std::fill(outBuf.begin() + static_cast<std::ptrdiff_t>(pos),
                  outBuf.begin() + static_cast<std::ptrdiff_t>(end), std::uint8_t{0});
      }
      pos = end;
      if (pos >= expectedTotal) break;
    }
  }

  void pushUndoSnapshot() {
    undoStack.push_back(encodeSnapshot(data, hasMaskEdits));
    if (undoStack.size() > kMaxHistory) {
      undoStack.erase(undoStack.begin());
    }
    redoStack.clear();
  }

  void resetForVolume(int w, int h, int d) {
    volW = w;
    volH = h;
    volD = d;
    maskW = (w > 256) ? (w + 1) / 2 : std::max(w, 0);
    maskH = (h > 256) ? (h + 1) / 2 : std::max(h, 0);
    maskD = (d > 384) ? (d + 1) / 2 : std::max(d, 0);
    ops.clear();
    undoStack.clear();
    redoStack.clear();
    baseMask.clear();
    baseMaskActive = false;
    hasMaskEdits = false;
    data.clear();
    ++revision;
  }

  void ensureAllocated() {
    const std::size_t total = totalVoxels();
    if (total == 0) return;
    if (data.size() != total) {
      if (baseMaskActive && baseMask.size() == total) {
        data = baseMask;
      } else {
        data.assign(total, 255);
      }
    }
  }

  void applyOpToData(const VrCutOp& op) {
    if (!op.proj.valid || op.polygon.size() < 3 || maskW <= 0 || maskH <= 0 || maskD <= 0) return;
    ensureAllocated();

    constexpr int kGrid = 512;
    std::vector<std::uint8_t> bitmap;
    rasterizeCutPolygon(op.polygon, kGrid, kGrid, bitmap);

    const double scaleX = static_cast<double>(volW) / static_cast<double>(maskW);
    const double scaleY = static_cast<double>(volH) / static_cast<double>(maskH);
    const double scaleZ = static_cast<double>(volD) / static_cast<double>(maskD);

    const double sx = op.proj.spacing[0];
    const double sy = op.proj.spacing[1];
    const double sz = op.proj.spacing[2];

    const double duDx = scaleX * sx * op.proj.projU[0];
    const double duDy = scaleY * sy * op.proj.projU[1];
    const double duDz = scaleZ * sz * op.proj.projU[2];
    const double dvDx = scaleX * sx * op.proj.projV[0];
    const double dvDy = scaleY * sy * op.proj.projV[1];
    const double dvDz = scaleZ * sz * op.proj.projV[2];

    // Base (u, v) at mask voxel (0, 0, 0) center -> volume index (0.5*scaleX, 0.5*scaleY, 0.5*scaleZ)
    const double bx = 0.5 * scaleX * sx - op.proj.originMm[0];
    const double by = 0.5 * scaleY * sy - op.proj.originMm[1];
    const double bz = 0.5 * scaleZ * sz - op.proj.originMm[2];
    const double u0 = bx * op.proj.projU[0] + by * op.proj.projU[1] + bz * op.proj.projU[2];
    const double v0 = bx * op.proj.projV[0] + by * op.proj.projV[1] + bz * op.proj.projV[2];

    const bool keepInside = op.keepInside;
    auto worker = [&](int zBegin, int zEnd) {
      for (int z = zBegin; z < zEnd; ++z) {
        const double uz = u0 + z * duDz;
        const double vz = v0 + z * dvDz;
        std::uint8_t* slice =
            data.data() + static_cast<std::size_t>(z) * maskH * maskW;
        for (int y = 0; y < maskH; ++y) {
          double u = uz + y * duDy;
          double v = vz + y * dvDy;
          std::uint8_t* row = slice + static_cast<std::size_t>(y) * maskW;
          for (int x = 0; x < maskW; ++x) {
            if (row[x] != 0) {
              const int iu = static_cast<int>(u * kGrid);
              const int iv = static_cast<int>(v * kGrid);
              const bool inside =
                  (iu >= 0 && iu < kGrid && iv >= 0 && iv < kGrid) &&
                  (bitmap[static_cast<std::size_t>(iv) * kGrid + iu] != 0);
              const bool shouldCut = keepInside ? !inside : inside;
              if (shouldCut) row[x] = 0;
            }
            u += duDx;
            v += dvDx;
          }
        }
      }
    };

    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const int nThreads = std::min<int>(static_cast<int>(hw), std::max(1, maskD / 16));
    if (nThreads <= 1) {
      worker(0, maskD);
    } else {
      std::vector<std::thread> pool;
      pool.reserve(static_cast<std::size_t>(nThreads));
      for (int t = 0; t < nThreads; ++t) {
        const int z0 = (maskD * t) / nThreads;
        const int z1 = (maskD * (t + 1)) / nThreads;
        pool.emplace_back(worker, z0, z1);
      }
      for (auto& th : pool) th.join();
    }
  }

  void rebuild() {
    const std::size_t total = totalVoxels();
    const bool useBase = baseMaskActive && total > 0 && baseMask.size() == total;
    if (!useBase && ops.empty()) {
      data.clear();
      hasMaskEdits = false;
      ++revision;
      return;
    }
    if (useBase) {
      data = baseMask;
    } else {
      data.assign(total, 255);
    }
    for (const auto& op : ops) applyOpToData(op);
    hasMaskEdits = !ops.empty();
    ++revision;
  }

  void setBaseMask(std::vector<std::uint8_t> mask, bool activate = true) {
    const std::size_t total = totalVoxels();
    if (total == 0 || mask.size() != total) return;
    baseMask = std::move(mask);
    baseMaskActive = activate;
    undoStack.clear();
    redoStack.clear();
    rebuild();
  }

  bool setBaseMaskActive(bool activate) {
    if (!hasBaseMask() && activate) return false;
    if (baseMaskActive == activate) return false;
    baseMaskActive = activate;
    undoStack.clear();
    redoStack.clear();
    rebuild();
    return true;
  }

  void pushCut(VrCutOp op) {
    if (!op.proj.valid || op.polygon.size() < 3) return;
    pushUndoSnapshot();
    ensureAllocated();
    applyOpToData(op);
    ops.push_back(std::move(op));
    hasMaskEdits = true;
    ++revision;
  }

  bool undo() {
    if (undoStack.empty()) return false;
    redoStack.push_back(encodeSnapshot(data, hasMaskEdits));
    if (redoStack.size() > kMaxHistory) {
      redoStack.erase(redoStack.begin());
    }
    const VrCutMaskSnapshot prev = std::move(undoStack.back());
    undoStack.pop_back();
    decodeSnapshot(prev, totalVoxels(), data, hasMaskEdits);
    if (!ops.empty()) ops.pop_back();
    ++revision;
    return true;
  }

  bool redo() {
    if (redoStack.empty()) return false;
    undoStack.push_back(encodeSnapshot(data, hasMaskEdits));
    if (undoStack.size() > kMaxHistory) {
      undoStack.erase(undoStack.begin());
    }
    const VrCutMaskSnapshot next = std::move(redoStack.back());
    redoStack.pop_back();
    decodeSnapshot(next, totalVoxels(), data, hasMaskEdits);
    ++revision;
    return true;
  }

  bool clearAll() {
    if (!hasMaskEdits && ops.empty()) return false;
    pushUndoSnapshot();
    ops.clear();
    hasMaskEdits = false;
    const std::size_t total = totalVoxels();
    if (baseMaskActive && total > 0 && baseMask.size() == total) {
      data = baseMask;
    } else {
      data.clear();
    }
    ++revision;
    return true;
  }
};

}  // namespace pet
