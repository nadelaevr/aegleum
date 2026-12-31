// Accuracy + speed tests for rigid coregistration and signed subtraction.
// Synthetic phantoms: brain-like, whole-body-like, multimodal, subtraction.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "fusion.hpp"
#include "volume_grid.hpp"

namespace {

int failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  } else {
    std::printf("OK:   %s\n", what);
  }
}

pet::VolumeGrid makeEmpty(int w, int h, int d, double sx, double sy, double sz,
                          double ox, double oy, double oz) {
  pet::VolumeGrid g;
  g.width = w;
  g.height = h;
  g.depth = d;
  g.spacingX = sx;
  g.spacingY = sy;
  g.spacingZ = sz;
  g.origin[0] = ox;
  g.origin[1] = oy;
  g.origin[2] = oz;
  g.rowDirection[0] = 1; g.rowDirection[1] = 0; g.rowDirection[2] = 0;
  g.columnDirection[0] = 0; g.columnDirection[1] = 1; g.columnDirection[2] = 0;
  g.normalDirection[0] = 0; g.normalDirection[1] = 0; g.normalDirection[2] = 1;
  g.voxels.assign(static_cast<std::size_t>(w) * h * d, 0);
  return g;
}

void setAt(pet::VolumeGrid& g, int x, int y, int z, std::int16_t v) {
  g.voxels[(static_cast<std::size_t>(z) * g.height + y) * g.width + x] = v;
}

// Ellipsoid blob + optional satellite lesions.
void paintBlob(pet::VolumeGrid& g, double cx, double cy, double cz,
               double rx, double ry, double rz, std::int16_t value) {
  for (int z = 0; z < g.depth; ++z) {
    for (int y = 0; y < g.height; ++y) {
      for (int x = 0; x < g.width; ++x) {
        double mm[3];
        pet::volumePointMm(g, x, y, z, mm);
        const double nx = (mm[0] - cx) / rx;
        const double ny = (mm[1] - cy) / ry;
        const double nz = (mm[2] - cz) / rz;
        if (nx * nx + ny * ny + nz * nz <= 1.0) setAt(g, x, y, z, value);
      }
    }
  }
}

void paintBox(pet::VolumeGrid& g, double x0, double y0, double z0,
              double x1, double y1, double z1, std::int16_t value) {
  for (int z = 0; z < g.depth; ++z) {
    for (int y = 0; y < g.height; ++y) {
      for (int x = 0; x < g.width; ++x) {
        double mm[3];
        pet::volumePointMm(g, x, y, z, mm);
        if (mm[0] >= x0 && mm[0] <= x1 && mm[1] >= y0 && mm[1] <= y1 &&
            mm[2] >= z0 && mm[2] <= z1) {
          setAt(g, x, y, z, value);
        }
      }
    }
  }
}

// Build moving by resampling fixed through known rigid (inverse of apply convention).
// We want: applyFusionRigid(truth, center, fixed_point) ≈ corresponding moving anatomy point.
// So moving anatomy at P+t should match fixed at P when translate=t.
// Easiest: create moving content as shifted copy of fixed content in patient space.
pet::VolumeGrid shiftCopy(const pet::VolumeGrid& fixed, double tx, double ty, double tz,
                          double rxDeg, double ryDeg, double rzDeg) {
  pet::VolumeGrid moving = fixed;
  moving.voxels.assign(moving.voxels.size(), 0);
  pet::FusionParams truth;
  truth.translateX = tx;
  truth.translateY = ty;
  truth.translateZ = tz;
  truth.rotateXDeg = rxDeg;
  truth.rotateYDeg = ryDeg;
  truth.rotateZDeg = rzDeg;
  double center[3];
  pet::volumePointMm(fixed, fixed.width / 2, fixed.height / 2, fixed.depth / 2, center);
  // For each moving voxel, inverse-map to fixed and sample.
  for (int z = 0; z < moving.depth; ++z) {
    for (int y = 0; y < moving.height; ++y) {
      for (int x = 0; x < moving.width; ++x) {
        double mm[3];
        pet::volumePointMm(moving, x, y, z, mm);
        pet::applyInverseFusionRigid(truth, center, mm);
        double v = 0.0;
        if (pet::sampleVolumeMm(fixed, mm, v)) {
          setAt(moving, x, y, z,
                static_cast<std::int16_t>(std::lround(std::clamp(v, -32768.0, 32767.0))));
        }
      }
    }
  }
  return moving;
}

void reportParams(const char* label, const pet::FusionParams& p, double ms,
                  double tx, double ty, double tz, double rx, double ry, double rz) {
  std::printf("%s: recovered tx/ty/tz=%.3f/%.3f/%.3f rx/ry/rz=%.3f/%.3f/%.3f  "
              "err_t=%.3f/%.3f/%.3f mm  err_r=%.3f/%.3f/%.3f deg  time=%.1f ms\n",
              label, p.translateX, p.translateY, p.translateZ, p.rotateXDeg, p.rotateYDeg,
              p.rotateZDeg, p.translateX - tx, p.translateY - ty, p.translateZ - tz,
              p.rotateXDeg - rx, p.rotateYDeg - ry, p.rotateZDeg - rz, ms);
}

void testBrainRigid() {
  std::printf("\n=== Brain-like rigid (200mm FOV) ===\n");
  // ~1.5mm voxels, 128^3 → 192mm FOV
  pet::VolumeGrid fixed = makeEmpty(96, 96, 96, 2.0, 2.0, 2.0, -95.0, -95.0, -95.0);
  paintBlob(fixed, 0, 0, 0, 55, 45, 50, 800);
  paintBlob(fixed, 25, -10, 15, 12, 10, 10, 1200);  // "lesion" asymmetry
  paintBlob(fixed, -20, 20, -25, 8, 8, 8, 600);

  const double tx = 18.0, ty = -12.0, tz = 25.0;
  const double rx = 7.0, ry = -5.0, rz = 9.0;
  pet::VolumeGrid moving = shiftCopy(fixed, tx, ty, tz, rx, ry, rz);

  pet::FusionParams params;
  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = pet::estimateRigidCoregistration(fixed, moving, params, err, true);
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  reportParams("brain NCC", params, ms, tx, ty, tz, rx, ry, rz);
  std::printf("  msg: %s\n", err.c_str());
  check(ok, "brain registration returns ok");
  check(std::fabs(params.translateX - tx) < 1.5, "brain |tx| err < 1.5mm");
  check(std::fabs(params.translateY - ty) < 1.5, "brain |ty| err < 1.5mm");
  check(std::fabs(params.translateZ - tz) < 1.5, "brain |tz| err < 1.5mm");
  check(std::fabs(params.rotateXDeg - rx) < 1.5, "brain |rx| err < 1.5deg");
  check(std::fabs(params.rotateYDeg - ry) < 1.5, "brain |ry| err < 1.5deg");
  check(std::fabs(params.rotateZDeg - rz) < 1.5, "brain |rz| err < 1.5deg");
  check(ms < 8000.0, "brain runtime < 8s");
}

void testWholeBodyRigid() {
  std::printf("\n=== Whole-body-like rigid (large Z offset) ===\n");
  // Anisotropic: 4x4x6 mm, FOV ~512x352x900 mm → 128x88x150
  pet::VolumeGrid fixed = makeEmpty(128, 88, 150, 4.0, 4.0, 6.0, -256.0, -176.0, -450.0);
  // Body trunk ellipsoid + head bump
  paintBlob(fixed, 0, 0, 0, 140, 90, 380, 500);
  paintBlob(fixed, 0, 0, 320, 70, 60, 70, 700);  // head
  paintBox(fixed, -30, -20, -50, 30, 20, 50, 900);  // spine-ish

  const double tx = 12.0, ty = -8.0, tz = 95.0;
  const double rx = 3.0, ry = -2.0, rz = 4.0;
  pet::VolumeGrid moving = shiftCopy(fixed, tx, ty, tz, rx, ry, rz);

  pet::FusionParams params;
  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = pet::estimateRigidCoregistration(fixed, moving, params, err, true);
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  reportParams("wholebody NCC", params, ms, tx, ty, tz, rx, ry, rz);
  std::printf("  msg: %s\n", err.c_str());
  check(ok, "wholebody registration returns ok");
  check(std::fabs(params.translateX - tx) < 3.0, "wholebody |tx| err < 3mm");
  check(std::fabs(params.translateY - ty) < 3.0, "wholebody |ty| err < 3mm");
  check(std::fabs(params.translateZ - tz) < 4.0, "wholebody |tz| err < 4mm");
  check(std::fabs(params.rotateZDeg - rz) < 2.5, "wholebody |rz| err < 2.5deg");
  check(ms < 12000.0, "wholebody runtime < 12s");
}

void testMultimodalNmi() {
  std::printf("\n=== Multimodal NMI (nonlinear / inverted intensities) ===\n");
  // Более «анатомичный» фантом: крупное тело + асимметричные структуры,
  // чтобы NMI имел однозначный максимум (не сферически симметричный шар).
  pet::VolumeGrid fixed = makeEmpty(96, 96, 72, 2.0, 2.0, 2.5, -95.0, -95.0, -90.0);
  paintBlob(fixed, 0, 0, 0, 55, 45, 50, 700);
  paintBox(fixed, -8, -40, -40, 8, 40, 40, 1100);          // «позвоночник»
  paintBlob(fixed, 28, -5, 10, 14, 12, 12, 1300);           // очаг справа
  paintBlob(fixed, -25, 18, -20, 10, 9, 9, 950);            // очаг слева
  paintBox(fixed, -50, 20, 25, 50, 35, 40, 500);            // «плечи»

  const double tx = 10.0, ty = -6.0, tz = 14.0;
  const double rz = 6.0;
  pet::VolumeGrid moving = shiftCopy(fixed, tx, ty, tz, 0, 0, rz);
  // Монотонно-нелинейное отображение + частичная инверсия контраста
  // (имитация PET/MR или T1/FLAIR): структура та же, яркости — нет.
  for (auto& v : moving.voxels) {
    if (v <= 0) continue;
    const double t = std::clamp(static_cast<double>(v) / 1300.0, 0.0, 1.0);
    // «Горячие» зоны на бывшей яркой анатомии + мягкая инверсия фона.
    const double petLike = 200.0 + 1600.0 * std::pow(t, 2.2);
    const double flairLike = 900.0 * (1.0 - t) + 100.0;
    v = static_cast<std::int16_t>(std::lround(0.65 * petLike + 0.35 * flairLike));
  }

  pet::FusionParams params;
  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = pet::estimateRigidCoregistration(fixed, moving, params, err, false);
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  reportParams("multimodal NMI", params, ms, tx, ty, tz, 0, 0, rz);
  std::printf("  msg: %s\n", err.c_str());
  check(ok, "multimodal registration returns ok");
  check(std::fabs(params.translateX - tx) < 3.0, "multimodal |tx| err < 3mm");
  check(std::fabs(params.translateY - ty) < 3.0, "multimodal |ty| err < 3mm");
  check(std::fabs(params.translateZ - tz) < 3.0, "multimodal |tz| err < 3mm");
  check(std::fabs(params.rotateZDeg - rz) < 3.0, "multimodal |rz| err < 3deg");
}

void testSubtractionSigned() {
  std::printf("\n=== Subtraction: new + disappeared lesions ===\n");
  pet::VolumeGrid fixed = makeEmpty(64, 64, 48, 2.0, 2.0, 2.0, -63.0, -63.0, -47.0);
  paintBlob(fixed, 0, 0, 0, 40, 35, 30, 500);
  paintBlob(fixed, 15, 0, 0, 6, 6, 6, 900);   // disappears in "old" moving... wait
  // fixed = NEW, moving = OLD (after shift). New lesion only in fixed, old-only lesion in moving.
  pet::VolumeGrid oldVol = fixed;
  // Remove new lesion from old, add old-only lesion
  paintBlob(oldVol, 15, 0, 0, 6, 6, 6, 500);  // fill with background body
  paintBlob(oldVol, -18, 5, 4, 6, 6, 6, 900);  // old-only lesion

  const double tz = 8.0;
  pet::VolumeGrid moving = shiftCopy(oldVol, 0, 0, tz, 0, 0, 0);

  pet::FusionParams params;
  std::string err;
  check(pet::estimateRigidCoregistration(fixed, moving, params, err, true), "sub-reg ok");
  std::printf("  sub-reg: tz=%.2f (truth %.1f) %s\n", params.translateZ, tz, err.c_str());

  pet::SubtractParams sp;
  sp.signedDiff = true;
  sp.normalize = false;
  std::vector<std::uint8_t> rgb;
  const int mid = fixed.depth / 2;
  check(pet::makeSubtractionSlice(fixed, moving, mid, params, rgb, err, nullptr, sp),
        "subtraction slice builds");

  // Sample around new lesion (15,0,0) and old lesion (-18,5,4) in fixed space.
  auto rgbAtMm = [&](double x, double y, double z, int& r, int& g, int& b) {
    double mm[3] = {x, y, z};
    double idx[3];
    if (!pet::volumeIndex(fixed, mm, idx)) {
      r = g = b = -1;
      return;
    }
    const int ix = std::clamp(static_cast<int>(std::lround(idx[0])), 0, fixed.width - 1);
    const int iy = std::clamp(static_cast<int>(std::lround(idx[1])), 0, fixed.height - 1);
    // use mid slice approximation for lesion z near 0
    (void)z;
    const std::size_t i = (static_cast<std::size_t>(iy) * fixed.width + ix) * 3;
    r = rgb[i];
    g = rgb[i + 1];
    b = rgb[i + 2];
  };
  int r = 0, g = 0, b = 0;
  rgbAtMm(15, 0, 0, r, g, b);
  std::printf("  new lesion RGB=(%d,%d,%d) expect hot/red\n", r, g, b);
  check(r > b + 30 && r > 40, "new lesion appears red/hot (positive)");
  rgbAtMm(-18, 5, 0, r, g, b);
  std::printf("  old lesion RGB=(%d,%d,%d) expect blue/cyan\n", r, g, b);
  check(b > r + 20 && b > 30, "disappeared lesion appears blue (negative)");

  // Background near center should be near zero (dark)
  rgbAtMm(0, 0, 0, r, g, b);
  std::printf("  body center RGB=(%d,%d,%d)\n", r, g, b);
  check(r + g + b < 120, "background cancels near dark");
}

void testSubtractionNormalizedMr() {
  std::printf("\n=== Subtraction: MRI intensity scale 2.3x + offset ===\n");
  pet::VolumeGrid fixed = makeEmpty(64, 64, 40, 2.0, 2.0, 2.5, -63.0, -63.0, -50.0);
  paintBlob(fixed, 0, 0, 0, 35, 30, 28, 400);
  paintBlob(fixed, 12, -8, 0, 5, 5, 5, 700);  // new lesion

  pet::VolumeGrid oldVol = fixed;
  paintBlob(oldVol, 12, -8, 0, 5, 5, 5, 400);  // no lesion in old
  for (auto& v : oldVol.voxels) {
    if (v == 0) continue;
    v = static_cast<std::int16_t>(std::lround(v * 2.3 + 80.0));
  }
  pet::VolumeGrid moving = shiftCopy(oldVol, 0, 0, 5.0, 0, 0, 0);

  pet::FusionParams params;
  std::string err;
  check(pet::estimateRigidCoregistration(fixed, moving, params, err, true), "mr-sub-reg ok");

  pet::SubtractParams sp;
  sp.signedDiff = true;
  sp.normalize = true;
  std::vector<std::uint8_t> rgb;
  check(pet::makeSubtractionSlice(fixed, moving, fixed.depth / 2, params, rgb, err, nullptr, sp),
        "normalized subtraction builds");

  auto at = [&](int x, int y) {
    const std::size_t i = (static_cast<std::size_t>(y) * fixed.width + x) * 3;
    return std::make_tuple(rgb[i], rgb[i + 1], rgb[i + 2]);
  };
  // Convert mm lesion to index
  double idx[3];
  double mm[3] = {12, -8, 0};
  pet::volumeIndex(fixed, mm, idx);
  const int lx = std::clamp((int)std::lround(idx[0]), 0, fixed.width - 1);
  const int ly = std::clamp((int)std::lround(idx[1]), 0, fixed.height - 1);
  auto [r, g, b] = at(lx, ly);
  std::printf("  lesion RGB=(%d,%d,%d)\n", r, g, b);
  check(r > 40, "normalized MR keeps new lesion visible");

  double cmm[3] = {0, 0, 0};
  pet::volumeIndex(fixed, cmm, idx);
  const int cx = std::clamp((int)std::lround(idx[0]), 0, fixed.width - 1);
  const int cy = std::clamp((int)std::lround(idx[1]), 0, fixed.height - 1);
  auto [cr, cg, cb] = at(cx, cy);
  std::printf("  center RGB=(%d,%d,%d)\n", cr, cg, cb);
  check(cr + cg + cb < 150, "normalized MR cancels scaled background");
}

void testInverseRigidRoundtrip() {
  std::printf("\n=== Inverse rigid round-trip ===\n");
  pet::FusionParams p;
  p.translateX = 11;
  p.translateY = -7;
  p.translateZ = 19;
  p.rotateXDeg = 5;
  p.rotateYDeg = -4;
  p.rotateZDeg = 8;
  double c[3] = {1, 2, 3};
  double pt[3] = {40, -20, 15};
  double a[3] = {pt[0], pt[1], pt[2]};
  pet::applyFusionRigid(p, c, a);
  pet::applyInverseFusionRigid(p, c, a);
  const double err = std::hypot(std::hypot(a[0] - pt[0], a[1] - pt[1]), a[2] - pt[2]);
  std::printf("  roundtrip err=%.6f mm\n", err);
  check(err < 1e-6, "inverse rigid round-trips");
}


// Build realistic whole-body MR T1 (head..mid-thighs) vs partial-FOV torso CT
// (neck/shoulders..upper thighs) with inverted MR↔CT contrast, arms down (MR)
// vs arms up (CT), CT couch, and large inter-scanner Z offset.
pet::VolumeGrid makeWholeBodyAnatomy(bool isCt, double zMinMm, double zMaxMm,
                                     double shiftX, double shiftY, double shiftZ) {
  const double sx = 6.0, sy = 6.0, sz = 8.0;
  const int w = 90, h = 72;
  const int d = std::max(10, static_cast<int>(std::llround((zMaxMm - zMinMm) / sz)) + 1);
  pet::VolumeGrid g = makeEmpty(w, h, d, sx, sy, sz, -0.5 * (w - 1) * sx + shiftX,
                                -0.5 * (h - 1) * sy + shiftY, zMinMm + shiftZ);

  const std::int16_t vAir   = isCt ? -1000 : 0;
  const std::int16_t vLung  = isCt ? -820  : 25;
  const std::int16_t vFat   = isCt ? -110  : 1100;  // bright in T1 MR, dark in CT!
  const std::int16_t vSoft  = isCt ? 45    : 460;
  const std::int16_t vLiver = isCt ? 68    : 540;
  const std::int16_t vBone  = isCt ? 920   : 40;    // dark in T1 MR, bright in CT!
  const std::int16_t vTable = 140;

  std::fill(g.voxels.begin(), g.voxels.end(), vAir);

  // Anatomy defined in canonical patient coords (x, y, z):
  //   z ∈ [-620, +630]: thighs [-620..-250], pelvis [-250..-80],
  //   abdomen [-80..+150], chest/lungs [+150..+370], neck [+370..+460], head [+460..+620].
  for (int iz = 0; iz < d; ++iz) {
    for (int iy = 0; iy < h; ++iy) {
      for (int ix = 0; ix < w; ++ix) {
        double mm[3];
        pet::volumePointMm(g, ix, iy, iz, mm);
        const double x = mm[0] - shiftX;
        const double y = mm[1] - shiftY;
        const double z = mm[2] - shiftZ;

        std::int16_t val = vAir;

        // CT couch/table posteriorly (only in CT)
        if (isCt && y > 132.0 && y < 146.0 && std::abs(x) < 160.0) {
          val = vTable;
        }

        // Head [+460..+620]
        if (z >= 460.0 && z <= 620.0) {
          const double r = (x * x) / (78.0 * 78.0) + (y * y) / (95.0 * 95.0) +
                           ((z - 540.0) * (z - 540.0)) / (85.0 * 85.0);
          if (r <= 1.0) val = (r > 0.78) ? vBone : vSoft;
        }
        // Neck [+370..+465] + raised arms beside neck in CT ([arm | neck | arm] trap!)
        if (z >= 370.0 && z <= 465.0) {
          const double r = (x * x) / (56.0 * 56.0) + (y * y) / (56.0 * 56.0);
          if (r <= 1.0) {
            val = (r > 0.80) ? vFat : vSoft;
            if ((x * x + (y - 18.0) * (y - 18.0)) < 16.0 * 16.0) val = vBone;
          }
          if (isCt) {
            const double rUpL = ((x + 190.0) * (x + 190.0)) / (36.0 * 36.0) +
                                ((y + 6.0) * (y + 6.0)) / (38.0 * 38.0);
            const double rUpR = ((x - 190.0) * (x - 190.0)) / (36.0 * 36.0) +
                                ((y + 6.0) * (y + 6.0)) / (38.0 * 38.0);
            if (rUpL <= 1.0 || rUpR <= 1.0) {
              val = vSoft;
              const double rHumL = ((x + 190.0) * (x + 190.0)) / (13.0 * 13.0) + ((y + 6.0) * (y + 6.0)) / (13.0 * 13.0);
              const double rHumR = ((x - 190.0) * (x - 190.0)) / (13.0 * 13.0) + ((y + 6.0) * (y + 6.0)) / (13.0 * 13.0);
              if (rHumL <= 1.0 || rHumR <= 1.0) val = vBone;
            }
          }
        }
        // Torso (chest + abdomen + pelvis) [-250..+375]
        if (z >= -250.0 && z <= 375.0) {
          // Width tapers slightly at waist, widens at shoulders & pelvis
          double rx = 152.0;
          double ry = 104.0;
          if (z > 290.0) {
            rx = 165.0 - 0.55 * (z - 290.0);
            ry = 98.0 - 0.30 * (z - 290.0);
          } else if (z > -60.0 && z < 140.0) {
            rx = 144.0;
            ry = 108.0;
          } else if (z <= -60.0) {
            rx = 158.0;
            ry = 98.0;
          }
          const double r = (x * x) / (rx * rx) + (y * y) / (ry * ry);
          if (r <= 1.0) {
            val = (r > 0.74) ? vFat : vSoft;
            // Spine posteriorly along torso
            if ((x * x) / (22.0 * 22.0) + ((y - 42.0) * (y - 42.0)) / (20.0 * 20.0) <= 1.0) {
              val = vBone;
            }
            // Chest bilateral dark lungs [+160..+350]
            if (z >= 160.0 && z <= 350.0) {
              const double nz = (z - 255.0) / 96.0;
              const double rL = ((x + 68.0) * (x + 68.0)) / (52.0 * 52.0) +
                                ((y + 4.0) * (y + 4.0)) / (64.0 * 64.0) + nz * nz * 0.75;
              const double rR = ((x - 68.0) * (x - 68.0)) / (52.0 * 52.0) +
                                ((y + 4.0) * (y + 4.0)) / (64.0 * 64.0) + nz * nz * 0.75;
              if (rL <= 1.0 || rR <= 1.0) val = vLung;
              // Heart in anterior-left mediastinum
              const double rH = ((x - 16.0) * (x - 16.0)) / (42.0 * 42.0) +
                                ((y + 22.0) * (y + 22.0)) / (38.0 * 38.0) +
                                ((z - 210.0) * (z - 210.0)) / (50.0 * 50.0);
              if (rH <= 1.0) val = vSoft;
            }
            // Liver right upper abdomen [+30..+155]
            if (z >= 30.0 && z <= 155.0) {
              const double rLiv = ((x + 56.0) * (x + 56.0)) / (66.0 * 66.0) +
                                  ((y + 6.0) * (y + 6.0)) / (60.0 * 60.0) +
                                  ((z - 95.0) * (z - 95.0)) / (62.0 * 62.0);
              if (rLiv <= 1.0) val = vLiver;
            }
            // Pelvis iliac wings [-220..-90]
            if (z >= -220.0 && z <= -90.0) {
              const double rIlL = ((x + 88.0) * (x + 88.0)) / (30.0 * 30.0) +
                                  ((y - 10.0) * (y - 10.0)) / (46.0 * 46.0);
              const double rIlR = ((x - 88.0) * (x - 88.0)) / (30.0 * 30.0) +
                                  ((y - 10.0) * (y - 10.0)) / (46.0 * 46.0);
              if (rIlL <= 1.0 || rIlR <= 1.0) val = vBone;
            }
          }
          // Arms down at sides ONLY in MR (absent in CT where arms are raised)
          if (!isCt && z >= -40.0 && z <= 330.0) {
            const double rArmL = ((x + 204.0) * (x + 204.0)) / (34.0 * 34.0) +
                                 ((y - 4.0) * (y - 4.0)) / (34.0 * 34.0);
            const double rArmR = ((x - 204.0) * (x - 204.0)) / (34.0 * 34.0) +
                                 ((y - 4.0) * (y - 4.0)) / (34.0 * 34.0);
            if (rArmL <= 1.0 || rArmR <= 1.0) val = vSoft;
          }
        }
        // Two thighs [-620..-245]
        if (z >= -620.0 && z <= -245.0) {
          const double rTL = ((x + 76.0) * (x + 76.0)) / (64.0 * 64.0) +
                             (y * y) / (68.0 * 68.0);
          const double rTR = ((x - 76.0) * (x - 76.0)) / (64.0 * 64.0) +
                             (y * y) / (68.0 * 68.0);
          if (rTL <= 1.0 || rTR <= 1.0) {
            val = (std::min(rTL, rTR) > 0.72) ? vFat : vSoft;
            const double rFemL = ((x + 76.0) * (x + 76.0)) / (18.0 * 18.0) + (y * y) / (18.0 * 18.0);
            const double rFemR = ((x - 76.0) * (x - 76.0)) / (18.0 * 18.0) + (y * y) / (18.0 * 18.0);
            if (rFemL <= 1.0 || rFemR <= 1.0) val = vBone;
          }
        }
        setAt(g, ix, iy, iz, val);
      }
    }
  }
  return g;
}

void testCrossModalityPartialFovMrCt() {
  std::printf("\n=== Cross-modality partial-FOV: Whole-body MR T1 <-> Torso CT ===\n");
  // Fixed: whole-body MR T1 (head to mid-thighs, 1280 mm)
  pet::VolumeGrid fixedMr = makeWholeBodyAnatomy(false, -640.0, 640.0, 0.0, 0.0, 0.0);

  // Case 1: Torso CT (neck to upper thighs, 660 mm = 51% of MR), large +310 mm Z offset
  {
    const double trueTx = -18.0, trueTy = 14.0, trueTz = 310.0;
    pet::VolumeGrid movingCt = makeWholeBodyAnatomy(true, -270.0, 390.0, trueTx, trueTy, trueTz);
    pet::FusionParams params;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = pet::estimateRigidCoregistration(fixedMr, movingCt, params, err, false);
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0).count();
    const double ex = params.translateX - trueTx;
    const double ey = params.translateY - trueTy;
    const double ez = params.translateZ - trueTz;
    std::printf("  Case 1 (+310mm Z): recovered=%.2f/%.2f/%.2f mm  err=%.2f/%.2f/%.2f mm  time=%.1f ms\n",
                params.translateX, params.translateY, params.translateZ, ex, ey, ez, ms);
    std::printf("  msg: %s\n", err.c_str());
    check(ok, "partial-FOV MR<->CT (+310mm) ok");
    check(std::abs(ex) < 6.0, "partial-FOV MR<->CT (+310mm) |tx| err < 6mm");
    check(std::abs(ey) < 6.0, "partial-FOV MR<->CT (+310mm) |ty| err < 6mm");
    check(std::abs(ez) < 8.0, "partial-FOV MR<->CT (+310mm) |tz| err < 8mm");
    check(ms < 12000.0, "partial-FOV MR<->CT (+310mm) runtime < 12s");
  }

  // Case 2: Huge inter-scanner Z-origin offset (-480 mm, beyond old +-420 mm clamp!)
  {
    const double trueTx = 22.0, trueTy = -16.0, trueTz = -480.0;
    pet::VolumeGrid movingCt = makeWholeBodyAnatomy(true, -260.0, 380.0, trueTx, trueTy, trueTz);
    pet::FusionParams params;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = pet::estimateRigidCoregistration(fixedMr, movingCt, params, err, false);
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0).count();
    const double ex = params.translateX - trueTx;
    const double ey = params.translateY - trueTy;
    const double ez = params.translateZ - trueTz;
    std::printf("  Case 2 (-480mm Z): recovered=%.2f/%.2f/%.2f mm  err=%.2f/%.2f/%.2f mm  time=%.1f ms\n",
                params.translateX, params.translateY, params.translateZ, ex, ey, ez, ms);
    std::printf("  msg: %s\n", err.c_str());
    check(ok, "partial-FOV MR<->CT (-480mm) ok");
    check(std::abs(ex) < 6.0, "partial-FOV MR<->CT (-480mm) |tx| err < 6mm");
    check(std::abs(ey) < 6.0, "partial-FOV MR<->CT (-480mm) |ty| err < 6mm");
    check(std::abs(ez) < 8.0, "partial-FOV MR<->CT (-480mm) |tz| err < 8mm");
    check(ms < 12000.0, "partial-FOV MR<->CT (-480mm) runtime < 12s");
  }
}


void testPetSiblingScoring() {
  std::printf("\n=== PET sibling scoring for fusion/SUV ===\n");
  const int sNac = pet::scorePetSeriesForFusion("PET WB NAC", 837);
  const int sMac = pet::scorePetSeriesForFusion("PET WB MAC Q.Clear", 837);
  const int sAc  = pet::scorePetSeriesForFusion("PET AC Body", 359);
  const int sMip = pet::scorePetSeriesForFusion("PET MIP 3D", 100);
  check(sMac > sNac, "MAC Q.Clear beats NAC with same slice count");
  check(sAc > sNac, "AC beats NAC even with fewer slices");
  check(sNac > sMip, "NAC beats MIP");
  check(pet::scorePetSeriesForFusion("PET Non-AC", 500) <
        pet::scorePetSeriesForFusion("PET OSEM TOF", 300), "OSEM TOF beats Non-AC");
}

void testManualSyncCrossStudy() {
  std::printf("\n=== Manual sync across different studies / FoR ===\n");
  // Study A (MR): z in [-600..+600], spacing 2.0 mm, normal +Z (601 slices).
  // Study B (CT): z in [+1000..+1500], spacing 2.5 mm, normal -Z (reversed! 201 slices).
  pet::VolumeGrid ct = makeEmpty(64, 64, 201, 1.0, 1.0, 2.5, 0.0, 0.0, 1500.0);
  ct.normalDirection[2] = -1.0;  // slice 0 = +1500 mm (head), slice 200 = +1000 mm (pelvis)

  // Anchor CT at slice 100 -> LPS Z = 1500 - 100 * 2.5 = 1250 mm.
  const double ctAnchorZ = 1250.0;
  // Scroll MR +50 mm Superior -> CT must move +50 mm Superior -> Z = 1300 mm -> slice 80!
  const int idxUp = pet::computeManualSyncSliceIndex(ct, 2, 2, ctAnchorZ, +50.0, 200);
  check(idxUp == 80, "reversed-normal CT moves Superior (+50mm) to slice 80");
  // Scroll MR -125 mm Inferior -> CT must move -125 mm Inferior -> Z = 1125 mm -> slice 150!
  const int idxDown = pet::computeManualSyncSliceIndex(ct, 2, 2, ctAnchorZ, -125.0, 200);
  check(idxDown == 150, "reversed-normal CT moves Inferior (-125mm) to slice 150");
  // Scroll past top of CT (+400 mm) -> clamps to 0, then return to 0 delta -> exact anchor 100!
  const int idxClamp = pet::computeManualSyncSliceIndex(ct, 2, 2, ctAnchorZ, +400.0, 200);
  const int idxBack = pet::computeManualSyncSliceIndex(ct, 2, 2, ctAnchorZ, 0.0, 200);
  check(idxClamp == 0, "manual sync clamps at boundary");
  check(idxBack == 100, "returning to anchor delta lands exactly on anchor slice 100");
}


// Brutal real-world pathology test matching GE AutoBind M3D/LAVA T1 [-3024..1619]
// vs torso CT [-3024..1101]:
// - Circular out-of-FOV -3024 padding in corners (~21% of every slice) in BOTH volumes
// - Bright vertical stitching border frame in AutoBind MR
// - 4 MR bed-station intensity gain jumps (0.65x, 1.35x, 0.85x, 1.25x)
// - Arms down at sides in MR vs arms raised in CT
// - Curved bright CT table underneath patient in CT
// - Partial Z-FOV (50%) and large arbitrary scanner Z offsets (+450mm and -550mm)
void applyCircularPaddingAndArtifacts(pet::VolumeGrid& g, bool isCt) {
  const double cx = 0.5 * (g.width - 1);
  const double cy = 0.5 * (g.height - 1);
  const double rad = 0.48 * std::min(g.width, g.height);
  for (int z = 0; z < g.depth; ++z) {
    // Per-station MR gain jump (4 stations along Z)
    double gain = 1.0;
    if (!isCt) {
      const int station = (z * 4) / std::max(1, g.depth);
      const double gains[4] = {0.65, 1.35, 0.85, 1.25};
      gain = gains[std::clamp(station, 0, 3)];
    }
    for (int y = 0; y < g.height; ++y) {
      for (int x = 0; x < g.width; ++x) {
        const double dx = x - cx, dy = y - cy;
        if (dx * dx + dy * dy > rad * rad) {
          setAt(g, x, y, z, -3024);  // circular out-of-FOV padding!
          continue;
        }
        if (!isCt) {
          // Bright vertical stitching border in AutoBind MR
          if (x == 2 || x == g.width - 3) {
            setAt(g, x, y, z, 320);
            continue;
          }
          const std::int16_t v = g.at(x, y, z);
          if (v > 0) {
            setAt(g, x, y, z, static_cast<std::int16_t>(std::clamp(v * gain, 0.0, 3071.0)));
          } else if (std::abs(x - cx) < 0.30 * g.width) {
            // Faint vertical phase-encode ghosting in MR air (v ~ 12..24)
            setAt(g, x, y, z, static_cast<std::int16_t>(12 + ((x * 7 + y * 3 + z) % 13)));
          }
        }
      }
    }
  }
}

void testAutoBindPaddingMrCt() {
  std::printf("\n=== Brutal AutoBind MR [-3024..1619] <-> CT [-3024..1101] ===\n");
  pet::VolumeGrid fixedMr = makeWholeBodyAnatomy(false, -640.0, 640.0, 0.0, 0.0, 0.0);
  applyCircularPaddingAndArtifacts(fixedMr, false);

  for (int tc = 0; tc < 2; ++tc) {
    const double trueTx = tc == 0 ? -24.0 : 19.0;
    const double trueTy = tc == 0 ? 18.0 : -15.0;
    const double trueTz = tc == 0 ? 450.0 : -550.0;
    pet::VolumeGrid movingCt = makeWholeBodyAnatomy(true, -270.0, 380.0, trueTx, trueTy, trueTz);
    applyCircularPaddingAndArtifacts(movingCt, true);

    pet::FusionParams params;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = pet::estimateRigidCoregistration(fixedMr, movingCt, params, err, false);
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0).count();
    const double ex = params.translateX - trueTx;
    const double ey = params.translateY - trueTy;
    const double ez = params.translateZ - trueTz;
    std::printf("  AutoBind Case %d (%+.0fmm Z): recovered=%.2f/%.2f/%.2f mm  err=%.2f/%.2f/%.2f mm  time=%.1f ms\n",
                tc + 1, trueTz, params.translateX, params.translateY, params.translateZ,
                ex, ey, ez, ms);
    std::printf("  msg: %s\n", err.c_str());
    check(ok, "AutoBind -3024 MR<->CT ok");
    check(std::abs(ex) < 5.0, "AutoBind -3024 MR<->CT |tx| err < 5mm");
    check(std::abs(ey) < 5.0, "AutoBind -3024 MR<->CT |ty| err < 5mm");
    check(std::abs(ez) < 5.0, "AutoBind -3024 MR<->CT |tz| err < 5mm");
    check(ms < 12000.0, "AutoBind -3024 MR<->CT runtime < 12s");
  }
}

}  // namespace


void testSmartMetricSelection() {
  std::printf("\n=== Smart metric selection (shouldUseNccForSeries) ===\n");
  check(pet::shouldUseNccForSeries("MR", "T1 MPRAGE sag", "MR", "Ax T1 FSPGR"),
        "MR T1 vs T1 -> NCC");
  check(!pet::shouldUseNccForSeries("MR", "T1 MPRAGE", "MR", "T1+C MPRAGE"),
        "MR T1 vs T1+C -> NMI");
  check(!pet::shouldUseNccForSeries("MR", "T1 native", "MR", "T1 post Gd"),
        "MR T1 native vs T1 post Gd -> NMI");
  check(!pet::shouldUseNccForSeries("MR", "T2 FLAIR", "MR", "T1 MPRAGE"),
        "MR FLAIR vs T1 -> NMI");
  check(!pet::shouldUseNccForSeries("MR", "Ax T2 TSE", "MR", "Ax T1 SE"),
        "MR T2 vs T1 -> NMI");
  check(!pet::shouldUseNccForSeries("MR", "DWI b1000", "MR", "T1 MPRAGE"),
        "MR DWI vs T1 -> NMI");
  check(pet::shouldUseNccForSeries("MR", "T1+C MPRAGE", "MR", "T1 post contrast"),
        "MR T1+C vs T1+C -> NCC");
  check(pet::shouldUseNccForSeries("CT", "Chest CT", "CT", "Thorax CT"),
        "CT vs CT -> NCC");
  check(!pet::shouldUseNccForSeries("CT", "Native CT", "CT", "CT Venous Contrast"),
        "CT native vs CT contrast -> NMI");
  check(!pet::shouldUseNccForSeries("MR", "T1", "CT", "CT"),
        "MR vs CT -> NMI");
  check(pet::shouldUseNccForSeries("PT", "PET AC", "PT", "PET Q.Clear"),
        "PT vs PT -> NCC");
}

void testT1VsT1CEnhancingLesion() {
  std::printf("\n=== T1 vs T1+C enhancing lesion (NMI + CoregReport) ===\n");
  const int w = 72, h = 72, d = 56;
  const double sp = 2.5;
  pet::VolumeGrid fixed = makeEmpty(w, h, d, sp, sp, sp, -90, -90, -70);
  // T1 pre-contrast brain anatomy
  auto fillBrain = [&](pet::VolumeGrid& g, double tx, double ty, double tz, double rzDeg,
                       bool withContrast) {
    pet::FusionParams inv;
    inv.translateX = tx; inv.translateY = ty; inv.translateZ = tz; inv.rotateZDeg = rzDeg;
    double center[3];
    pet::volumePointMm(fixed, w / 2, h / 2, d / 2, center);
    for (int z = 0; z < g.depth; ++z) {
      for (int y = 0; y < g.height; ++y) {
        for (int x = 0; x < g.width; ++x) {
          double p[3];
          pet::volumePointMm(g, x, y, z, p);
          pet::applyInverseFusionRigid(inv, center, p);
          const double rSkull = (p[0] * p[0]) / (68.0 * 68.0) + (p[1] * p[1]) / (76.0 * 76.0) +
                                (p[2] * p[2]) / (56.0 * 56.0);
          if (rSkull > 1.0) { setAt(g, x, y, z, 0); continue; }
          double v = 420.0;  // brain parenchyma
          // Ventricles (dark on T1)
          const double rVent = ((p[0] - 8.0) * (p[0] - 8.0) + (p[1] - 5.0) * (p[1] - 5.0)) / (14.0 * 14.0) +
                               (p[2] * p[2]) / (18.0 * 18.0);
          if (rVent < 1.0) v = 120.0;
          // Asymmetric cortical fold
          if (p[0] < -15.0 && std::abs(p[1] + 18.0) < 12.0 && std::abs(p[2] - 8.0) < 15.0) v = 560.0;
          // Strong enhancing tumor + bright vessels on T1+C (breaks linear NCC assumption)
          if (withContrast) {
            const double dLes = (p[0] - 22.0) * (p[0] - 22.0) + (p[1] + 14.0) * (p[1] + 14.0) +
                                (p[2] - 4.0) * (p[2] - 4.0);
            if (dLes < 18.0 * 18.0) v = 1850.0;
            // Nonlinear contrast shift across brain
            v = 0.85 * v + 45.0;
          }
          setAt(g, x, y, z, static_cast<std::int16_t>(std::lround(v)));
        }
      }
    }
  };
  fillBrain(fixed, 0, 0, 0, 0, false);
  pet::VolumeGrid moving = makeEmpty(w, h, d, sp, sp, sp, -90, -90, -70);
  const double trueTx = 12.0, trueTy = -9.0, trueTz = 10.0, trueRz = 6.0;
  fillBrain(moving, trueTx, trueTy, trueTz, trueRz, true);

  pet::FusionParams params;
  pet::CoregReport report;
  std::string err;
  const bool useNcc = pet::shouldUseNccForSeries("MR", "T1 MPRAGE", "MR", "T1+C MPRAGE");
  check(!useNcc, "T1 vs T1+C auto-selects NMI");
  const bool ok = pet::estimateRigidCoregistration(fixed, moving, params, err, useNcc, {}, &report);
  std::printf("  T1 vs T1+C NMI: err=%.2f/%.2f/%.2f mm rz=%.2f deg, score %.3f->%.3f, overlap=%.0f%%\n",
              params.translateX - trueTx, params.translateY - trueTy, params.translateZ - trueTz,
              params.rotateZDeg - trueRz, report.scoreBefore, report.scoreAfter,
              report.overlapAfter * 100.0);
  check(ok, "T1 vs T1+C NMI ok");
  check(std::abs(params.translateX - trueTx) < 2.0, "T1+C |tx| err < 2mm");
  check(std::abs(params.translateY - trueTy) < 2.0, "T1+C |ty| err < 2mm");
  check(std::abs(params.translateZ - trueTz) < 2.0, "T1+C |tz| err < 2mm");
  check(std::abs(params.rotateZDeg - trueRz) < 2.0, "T1+C |rz| err < 2deg");
  check(report.scoreAfter > report.scoreBefore, "CoregReport score improves");
  check(report.overlapAfter > 0.65, "CoregReport overlap > 65%");
}

void testFineNoisyBrainPyramid() {
  std::printf("\n=== Fine noisy 1mm brain MRI with smoothed pyramid ===\n");
  const int w = 96, h = 96, d = 72;
  const double sp = 1.0;
  pet::VolumeGrid fixed = makeEmpty(w, h, d, sp, sp, sp, -48, -48, -36);
  pet::VolumeGrid moving = makeEmpty(w, h, d, sp, sp, sp, -48, -48, -36);
  auto hashNoise = [](int x, int y, int z, int seed) -> double {
    std::uint32_t h1 = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u + static_cast<std::uint32_t>(z) * 2147483647u + static_cast<std::uint32_t>(seed) * 1597334677u;
    h1 = (h1 ^ (h1 >> 13)) * 1274126177u;
    h1 ^= (h1 >> 16);
    return (static_cast<double>(h1 & 0xFFFFu) / 32768.0 - 1.0) * 65.0;  // ±65 noise
  };
  double center[3];
  pet::volumePointMm(fixed, w / 2, h / 2, d / 2, center);
  const double trueTx = 7.5, trueTy = -6.0, trueTz = 8.0, trueRz = 5.0;
  pet::FusionParams inv;
  inv.translateX = trueTx; inv.translateY = trueTy; inv.translateZ = trueTz; inv.rotateZDeg = trueRz;

  auto evalBrain = [](const double p[3]) -> double {
    const double r = (p[0] * p[0]) / (34.0 * 34.0) + (p[1] * p[1]) / (38.0 * 38.0) +
                     (p[2] * p[2]) / (26.0 * 26.0);
    if (r > 1.0) return 0.0;
    double v = 500.0;
    if ((p[0] - 8.0) * (p[0] - 8.0) + (p[1] - 4.0) * (p[1] - 4.0) + p[2] * p[2] < 81.0) v = 160.0;
    if ((p[0] + 10.0) * (p[0] + 10.0) + (p[1] + 9.0) * (p[1] + 9.0) + (p[2] - 3.0) * (p[2] - 3.0) < 64.0) v = 780.0;
    return v;
  };
  for (int z = 0; z < d; ++z) {
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        double pf[3], pm[3];
        pet::volumePointMm(fixed, x, y, z, pf);
        pet::volumePointMm(moving, x, y, z, pm);
        pet::applyInverseFusionRigid(inv, center, pm);
        const double vf = std::max(0.0, evalBrain(pf) + hashNoise(x, y, z, 1));
        const double vm = std::max(0.0, evalBrain(pm) + hashNoise(x, y, z, 2));
        setAt(fixed, x, y, z, static_cast<std::int16_t>(std::lround(vf)));
        setAt(moving, x, y, z, static_cast<std::int16_t>(std::lround(vm)));
      }
    }
  }
  pet::FusionParams params;
  std::string err;
  const bool ok = pet::estimateRigidCoregistration(fixed, moving, params, err, true);
  std::printf("  noisy 1mm pyramid: err=%.2f/%.2f/%.2f mm rz=%.2f deg (%s)\n",
              params.translateX - trueTx, params.translateY - trueTy, params.translateZ - trueTz,
              params.rotateZDeg - trueRz, err.c_str());
  check(ok, "noisy 1mm pyramid ok");
  check(std::abs(params.translateX - trueTx) < 1.2, "noisy 1mm |tx| err < 1.2mm");
  check(std::abs(params.translateY - trueTy) < 1.2, "noisy 1mm |ty| err < 1.2mm");
  check(std::abs(params.translateZ - trueTz) < 1.2, "noisy 1mm |tz| err < 1.2mm");
  check(std::abs(params.rotateZDeg - trueRz) < 1.5, "noisy 1mm |rz| err < 1.5deg");
}

void testAntiAliasResamplingAndFloat32() {
  std::printf("\n=== Anti-aliasing + Float32 resampling (0.5mm -> 4mm) ===\n");
  // Thin-slice source (0.5 mm Z) with alternating bright/dark high-frequency Z stripes
  // (period = 1 mm, above Nyquist of 4 mm target). Without anti-aliasing, sampling at
  // 4 mm aliases strongly; with anti-aliasing, high-frequency ripple is strongly damped.
  pet::VolumeGrid src = makeEmpty(16, 16, 64, 1.0, 1.0, 0.5, 0, 0, 0);
  for (int z = 0; z < src.depth; ++z) {
    const std::int16_t val = (z % 2 == 0) ? 1000 : 200;  // mean = 600, amplitude = 400
    for (int y = 0; y < src.height; ++y)
      for (int x = 0; x < src.width; ++x) setAt(src, x, y, z, val);
  }
  pet::VolumeGrid tgt = makeEmpty(16, 16, 8, 1.0, 1.0, 4.0, 0, 0, 0);
  pet::ResampledVolume resNoAA, resAA;
  check(pet::resampleOnto(src, tgt, resNoAA, false), "resample without AA ok");
  check(pet::resampleOnto(src, tgt, resAA, true), "resample with AA ok");

  // Check interior slices (z = 2..5)
  double errNoAA = 0.0, errAA = 0.0;
  for (int z = 2; z <= 5; ++z) {
    const std::size_t idx = (static_cast<std::size_t>(z) * 16 + 8) * 16 + 8;
    errNoAA += std::abs(static_cast<double>(resNoAA.values[idx]) - 600.0);
    errAA += std::abs(static_cast<double>(resAA.values[idx]) - 600.0);
  }
  errNoAA /= 4.0;
  errAA /= 4.0;
  std::printf("  mean |val - 600|: noAA=%.1f vs AA=%.1f\n", errNoAA, errAA);
  check(errNoAA > 200.0, "without AA high-frequency stripes alias heavily");
  check(errAA < 35.0, "with AA high-frequency ripple is strongly attenuated");

  // Verify Float32 preserves fractional values (no int16 rounding)
  pet::VolumeGrid ramp = makeEmpty(8, 8, 4, 1.0, 1.0, 1.0, 0, 0, 0);
  for (int z = 0; z < 4; ++z)
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x) setAt(ramp, x, y, z, static_cast<std::int16_t>(x * 10));
  pet::VolumeGrid halfShift = makeEmpty(8, 8, 4, 1.0, 1.0, 1.0, 0.25, 0, 0);
  pet::ResampledVolume fRes;
  check(pet::resampleOnto(ramp, halfShift, fRes, false), "fractional resample ok");
  const float fVal = fRes.values[(1 * 8 + 4) * 8 + 2];  // expected 22.5f
  std::printf("  Float32 fractional sample = %.3f (expected 22.500)\n", fVal);
  check(std::abs(fVal - 22.5f) < 0.05f, "Float32 preserves sub-integer precision");
}

void testSubtractionUpgrades() {
  std::printf("\n=== Subtraction: masked RobustNorm, Windowed, Slab, Checker, Volume Scale ===\n");
  // 1. Masked RobustNorm with 80% air background (0) + scaled tissue (2.5x + 100)
  const int w = 64, h = 64, d = 32;
  pet::VolumeGrid fixed = makeEmpty(w, h, d, 2.0, 2.0, 2.0, -64, -64, -32);
  pet::VolumeGrid moving = makeEmpty(w, h, d, 2.0, 2.0, 2.0, -64, -64, -32);
  for (int z = 0; z < d; ++z) {
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        const double dx = x - 32.0, dy = y - 32.0, dz = z - 16.0;
        const bool inBody = (dx * dx + dy * dy) < 14.0 * 14.0 && std::abs(dz) < 12.0;
        if (!inBody) {
          setAt(fixed, x, y, z, 0);
          setAt(moving, x, y, z, 0);
          continue;
        }
        // Varied tissue intensity inside small body (400..800)
        const double base = 500.0 + 180.0 * std::sin(dx * 0.25) + 120.0 * std::cos(dy * 0.25);
        setAt(fixed, x, y, z, static_cast<std::int16_t>(std::lround(base)));
        setAt(moving, x, y, z, static_cast<std::int16_t>(std::lround(base * 2.5 + 100.0)));
      }
    }
  }
  // Add an identical lesion on slice 10 and slice 22, PLUS a huge artifact ONLY on slice 14
  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      setAt(fixed, 32 + dx, 32 + dy, 10, static_cast<std::int16_t>(fixed.at(32 + dx, 32 + dy, 10) + 250));
      setAt(fixed, 32 + dx, 32 + dy, 22, static_cast<std::int16_t>(fixed.at(32 + dx, 32 + dy, 22) + 250));
      setAt(fixed, 26 + dx, 28 + dy, 14, static_cast<std::int16_t>(fixed.at(26 + dx, 28 + dy, 14) + 900));
    }
  }
  pet::FusionParams id;
  pet::SubtractParams sp;
  sp.mode = pet::SubtractMode::RobustNorm;
  sp.noiseThreshold = 0.15;
  std::vector<std::uint8_t> rgb10, rgb22;
  std::string err;
  check(pet::makeSubtractionSlice(fixed, moving, 10, id, rgb10, err, nullptr, sp), "masked norm slice 10 ok");
  check(pet::makeSubtractionSlice(fixed, moving, 22, id, rgb22, err, nullptr, sp), "masked norm slice 22 ok");
  const std::size_t cIdx = (32 * w + 32) * 3;
  const std::size_t bgIdx = (32 * w + 24) * 3;  // normal tissue inside body
  std::printf("  slice10 lesion RGB=(%d,%d,%d), slice22 lesion RGB=(%d,%d,%d), tissue RGB=(%d,%d,%d)\n",
              rgb10[cIdx], rgb10[cIdx + 1], rgb10[cIdx + 2],
              rgb22[cIdx], rgb22[cIdx + 1], rgb22[cIdx + 2],
              rgb10[bgIdx], rgb10[bgIdx + 1], rgb10[bgIdx + 2]);
  check(rgb10[cIdx] > 180, "masked RobustNorm preserves lesion");
  check(rgb10[bgIdx] < 30 && rgb10[bgIdx + 2] < 30, "masked RobustNorm cancels 2.5x+100 scaled tissue despite 80% air");
  // Volume-wide scale stability: slice 10 and slice 22 must render identically!
  check(std::abs(int(rgb10[cIdx]) - int(rgb22[cIdx])) <= 2 &&
            std::abs(int(rgb10[cIdx + 1]) - int(rgb22[cIdx + 1])) <= 2,
        "volume-wide display scale keeps identical lesion brightness across slices");

  // 2. Windowed subtraction W(A) - W(B')
  pet::SubtractParams spWin;
  spWin.mode = pet::SubtractMode::Windowed;
  spWin.fixedWindowWidth = 600.0;
  spWin.fixedWindowLevel = 600.0;
  spWin.movingWindowWidth = 1500.0;  // 2.5x window matches 2.5x intensity scale!
  spWin.movingWindowLevel = 1600.0;  // 2.5 * 600 + 100
  spWin.noiseThreshold = 0.15;
  std::vector<std::uint8_t> rgbWin;
  check(pet::makeSubtractionSlice(fixed, moving, 10, id, rgbWin, err, nullptr, spWin), "windowed subtraction ok");
  check(rgbWin[cIdx] > 150, "windowed subtraction shows lesion");
  check(rgbWin[bgIdx] < 25, "windowed subtraction cancels matching W/L background");

  // 3. Slab averaging (slabCount = 3) reduces single-slice spike
  pet::SubtractParams spRef = sp;
  spRef.displayScale = 300.0;
  std::vector<std::uint8_t> rgbRef;
  check(pet::makeSubtractionSlice(fixed, moving, 10, id, rgbRef, err, nullptr, spRef), "slab=1 ref ok");
  pet::SubtractParams spSlab = spRef;
  spSlab.slabCount = 3;
  std::vector<std::uint8_t> rgbSlab;
  check(pet::makeSubtractionSlice(fixed, moving, 10, id, rgbSlab, err, nullptr, spSlab), "slab=3 subtraction ok");
  check(rgbSlab[cIdx] < rgbRef[cIdx], "slab=3 attenuates 1-slice-thick spike as expected");

  // 4. Non-overlap 8-px checker hatch
  pet::FusionParams shifted;
  shifted.translateX = -80.0;  // shifts (0,0) and (8,0) outside moving FOV
  std::vector<std::uint8_t> rgbCheck;
  check(pet::makeSubtractionSlice(fixed, moving, 10, shifted, rgbCheck, err, nullptr, sp), "checker slice ok");
  // Pixel (0, 0) vs (8, 0) are outside overlap -> checker light (44) vs dark (30)
  const int p0 = rgbCheck[0];
  const int p8 = rgbCheck[8 * 3];
  std::printf("  non-overlap checker (0,0)=%d vs (8,0)=%d\n", p0, p8);
  check((p0 == 44 && p8 == 30) || (p0 == 30 && p8 == 44), "non-overlap renders 8-px gray checker");

  // 5. Reveal window («форточка») renders grayscale aligned B inside rect
  pet::SubtractParams spRev = sp;
  spRev.revealEnabled = true;
  spRev.revealNormX = 0.5;
  spRev.revealNormY = 0.5;
  spRev.revealSizeFrac = 0.30;
  std::vector<std::uint8_t> rgbRev;
  check(pet::makeSubtractionSlice(fixed, moving, 10, id, rgbRev, err, nullptr, spRev), "reveal slice ok");
  check(rgbRev[cIdx] == rgbRev[cIdx + 1] && rgbRev[cIdx + 1] == rgbRev[cIdx + 2] && rgbRev[cIdx] > 40,
        "reveal window renders grayscale B' at center");
}

int main() {
  testInverseRigidRoundtrip();
  testBrainRigid();
  testWholeBodyRigid();
  testMultimodalNmi();
  testCrossModalityPartialFovMrCt();
  testAutoBindPaddingMrCt();
  testSubtractionSigned();
  testSubtractionNormalizedMr();
  testPetSiblingScoring();
  testManualSyncCrossStudy();
  testSmartMetricSelection();
  testT1VsT1CEnhancingLesion();
  testFineNoisyBrainPyramid();
  testAntiAliasResamplingAndFloat32();
  testSubtractionUpgrades();
  std::printf("\n%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
