#include "pet/vessel_track.hpp"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace {

using pet::vessel::TrackOptions;
using pet::vessel::TrackResult;
using pet::vessel::Vec3;
using pet::vessel::VolumeView;

int failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

Vec3 sCurveAt(double zMm) {
  // Smooth S-shaped artery running from z = 10..90 mm in a 100x100x100 mm volume.
  const double t = (zMm - 10.0) / 80.0;  // 0..1
  const double x = 50.0 + 18.0 * std::sin(t * 2.0 * 3.14159265358979323846);
  const double y = 50.0 + 9.0 * std::cos(t * 3.14159265358979323846);
  return {x, y, zMm};
}

double minDistToCurve(Vec3 p) {
  double best = 1e30;
  for (int i = 0; i <= 400; ++i) {
    const double z = 10.0 + 80.0 * (i / 400.0);
    const Vec3 q = sCurveAt(z);
    const double d = std::sqrt((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) +
                               (p.z - q.z) * (p.z - q.z));
    if (d < best) best = d;
  }
  return best;
}

void testCurvedAnisotropicArtery() {
  // Anisotropic CTA volume: sx = 0.8, sy = 0.8, sz = 1.25 mm -> 125 x 125 x 80 voxels
  const int nx = 125, ny = 125, nz = 80;
  const double sx = 0.8, sy = 0.8, sz = 1.25;
  std::vector<std::int16_t> vox(static_cast<std::size_t>(nx) * ny * nz, 40);  // 40 HU soft tissue

  // Paint 350 HU artery of radius 2.6 mm along sCurveAt(z)
  for (int z = 0; z < nz; ++z) {
    const double zm = z * sz;
    if (zm < 7.0 || zm > 93.0) continue;
    for (int y = 0; y < ny; ++y) {
      const double ym = y * sy;
      for (int x = 0; x < nx; ++x) {
        const double xm = x * sx;
        const double d = minDistToCurve({xm, ym, zm});
        if (d <= 2.6) {
          vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = 350;
        }
      }
    }
  }

  VolumeView vol{vox.data(), nx, ny, nz, sx, sy, sz, 1.0, 0.0};
  // Slightly off-center clicks (~1.2 mm from true center) to test seed snapping too.
  Vec3 start = sCurveAt(12.0);
  start.x += 1.2;
  Vec3 end = sCurveAt(88.0);
  end.y -= 1.0;

  const TrackResult res = pet::vessel::trackVesselCenterline(vol, start, end);
  check(res.ok, "Test 1: curved artery track succeeded");
  check(res.controlPointsMm.size() >= 8 && res.controlPointsMm.size() <= 40,
        "Test 1: reasonable control point count");
  check(res.huTarget >= 300.0 && res.huTarget <= 400.0, "Test 1: adaptive huTarget near 350 HU");

  double maxErr = 0.0;
  for (const Vec3& p : res.controlPointsMm) {
    maxErr = std::max(maxErr, minDistToCurve(p));
  }
  std::printf("Test 1 (S-curve): pts=%zu, len=%.1f mm, visited=%d, maxErr=%.3f mm\n",
              res.controlPointsMm.size(), res.lengthMm, res.visitedNodes, maxErr);
  check(maxErr < 1.5, "Test 1: tracked centerline stays within 1.5 mm of true curve");
}

void testBoneAvoidance() {
  // C-shaped artery detouring around a 1200 HU cortical bone bridge that sits directly
  // on the straight line between start and end.
  const int nx = 90, ny = 90, nz = 90;
  const double sx = 1.0, sy = 1.0, sz = 1.0;
  std::vector<std::int16_t> vox(static_cast<std::size_t>(nx) * ny * nz, 45);

  // Paint a thick 1200 HU bone bar directly between (45, 45, 15) and (45, 45, 75)
  for (int z = 20; z <= 70; ++z) {
    for (int y = 40; y <= 50; ++y) {
      for (int x = 40; x <= 50; ++x) {
        vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = 1200;
      }
    }
  }

  // Paint a 350 HU artery curving around the bone (x = 45 + 16*sin(pi*t))
  auto arcAt = [](double z) -> Vec3 {
    const double t = (z - 15.0) / 60.0;
    const double x = 45.0 + 16.0 * std::sin(t * 3.14159265358979323846);
    return {x, 45.0, z};
  };
  for (int z = 12; z <= 78; ++z) {
    for (int y = 38; y <= 52; ++y) {
      for (int x = 40; x <= 68; ++x) {
        double best = 1e30;
        for (int s = 0; s <= 120; ++s) {
          const Vec3 q = arcAt(15.0 + 60.0 * (s / 120.0));
          const double d = std::sqrt((x - q.x) * (x - q.x) + (y - q.y) * (y - q.y) +
                                     (z - q.z) * (z - q.z));
          if (d < best) best = d;
        }
        if (best <= 2.5) {
          vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = 350;
        }
      }
    }
  }

  VolumeView vol{vox.data(), nx, ny, nz, sx, sy, sz, 1.0, 0.0};
  const TrackResult res = pet::vessel::trackVesselCenterline(vol, arcAt(15.0), arcAt(75.0));
  check(res.ok, "Test 2: bone avoidance track succeeded");

  bool touchedBone = false;
  double maxX = 0.0;
  for (const Vec3& p : res.controlPointsMm) {
    const int ix = std::clamp(static_cast<int>(std::lround(p.x)), 0, nx - 1);
    const int iy = std::clamp(static_cast<int>(std::lround(p.y)), 0, ny - 1);
    const int iz = std::clamp(static_cast<int>(std::lround(p.z)), 0, nz - 1);
    if (vox[(static_cast<std::size_t>(iz) * ny + iy) * nx + ix] > 850) touchedBone = true;
    maxX = std::max(maxX, p.x);
  }
  std::printf("Test 2 (bone avoidance): pts=%zu, maxX=%.1f mm, touchedBone=%d\n",
              res.controlPointsMm.size(), maxX, touchedBone ? 1 : 0);
  check(!touchedBone, "Test 2: never cuts through 1200 HU cortical bone");
  check(maxX > 57.0, "Test 2: followed the 350 HU artery arc around the bone");
}

void testFocalStenosisBridging() {
  // Straight-ish artery with a 4 mm focal 90 HU soft-plaque stenosis gap, flanked by air (-900 HU)
  // on one side and cortical bone (1100 HU) on the other.
  const int nx = 80, ny = 80, nz = 80;
  std::vector<std::int16_t> vox(static_cast<std::size_t>(nx) * ny * nz, 40);

  for (int z = 10; z <= 70; ++z) {
    for (int y = 0; y < ny; ++y) {
      for (int x = 0; x < nx; ++x) {
        if (x < 33) {
          vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = -900;  // air
        } else if (x > 47) {
          vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = 1100;  // bone
        }
        const double d = std::hypot(x - 40.0, y - 40.0);
        if (d <= 2.5) {
          const bool inStenosis = (z >= 38 && z <= 42);
          vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = inStenosis ? 90 : 340;
        }
      }
    }
  }

  VolumeView vol{vox.data(), nx, ny, nz, 1.0, 1.0, 1.0, 1.0, 0.0};
  const TrackResult res =
      pet::vessel::trackVesselCenterline(vol, {40.0, 40.0, 14.0}, {40.0, 40.0, 66.0});
  check(res.ok, "Test 3: focal stenosis track succeeded");

  double maxRadialErr = 0.0;
  for (const Vec3& p : res.controlPointsMm) {
    maxRadialErr = std::max(maxRadialErr, std::hypot(p.x - 40.0, p.y - 40.0));
  }
  std::printf("Test 3 (focal stenosis): pts=%zu, maxRadialErr=%.3f mm\n",
              res.controlPointsMm.size(), maxRadialErr);
  check(maxRadialErr < 1.5, "Test 3: cleanly bridged stenosis without jumping to air or bone");
}

}  // namespace

int main() {
  testCurvedAnisotropicArtery();
  testBoneAvoidance();
  testFocalStenosisBridging();
  if (failures > 0) {
    std::fprintf(stderr, "%d test(s) failed.\n", failures);
    return 1;
  }
  std::printf("All vessel_track_test checks passed.\n");
  return 0;
}
