#include "pet/vessel_stenosis.hpp"

#include <array>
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

void testSynthetic50PercentStenosis() {
  // Synthetic CTA volume: 60x60x100 voxels at 0.5 x 0.5 x 0.5 mm (30 x 30 x 50 mm).
  // Straight contrast artery (360 HU) in soft tissue (40 HU) along z = 2..48 mm at (x=15, y=15):
  // - Normal reference diameter = 6.0 mm (radius = 3.0 mm)
  // - Smooth focal stenosis centered at z = 25.0 mm with minimum diameter = 3.0 mm (radius = 1.5 mm)
  //   => True NASCET diameter stenosis = 50.0%, true area stenosis = 75.0%.
  pet::VolumeGrid vol;
  vol.width = 60;
  vol.height = 60;
  vol.depth = 100;
  vol.spacingX = 0.5;
  vol.spacingY = 0.5;
  vol.spacingZ = 0.5;
  vol.origin[0] = 0.0;
  vol.origin[1] = 0.0;
  vol.origin[2] = 0.0;
  vol.voxels.assign(static_cast<std::size_t>(vol.width) * vol.height * vol.depth, 40);

  for (int z = 0; z < vol.depth; ++z) {
    const double zm = z * vol.spacingZ;
    // Smooth Gaussian narrowing centered at z = 25 mm (sigma = 3.0 mm)
    const double dz = zm - 25.0;
    const double radiusMm = 3.0 - 1.5 * std::exp(-(dz * dz) / (2.0 * 3.0 * 3.0));
    for (int y = 0; y < vol.height; ++y) {
      const double ym = y * vol.spacingY;
      for (int x = 0; x < vol.width; ++x) {
        const double xm = x * vol.spacingX;
        const double r = std::hypot(xm - 15.0, ym - 15.0);
        if (r <= radiusMm) {
          vol.voxels[(static_cast<std::size_t>(z) * vol.height + y) * vol.width + x] = 360;
        }
      }
    }
  }

  std::vector<std::array<double, 3>> centerline;
  for (int i = 0; i <= 40; ++i) {
    centerline.push_back({15.0, 15.0, 5.0 + i * 1.0});  // z = 5..45 mm (length 40 mm)
  }

  pet::VesselStenosisOptions opt;
  opt.stepMm = 1.0;
  opt.radiusMm = 8.0;
  opt.gridStepMm = 0.3;

  const pet::VesselStenosisResult r = pet::analyzeVesselStenosis(vol, centerline, opt);
  check(r.ok, "analyzeVesselStenosis returned ok");
  check(r.stations.size() >= 35, "expected >= 35 stations");
  check(r.minStationIdx >= 0 && r.refStationIdx >= 0, "valid min and ref station indices");

  const double minZ = r.stations[static_cast<std::size_t>(r.minStationIdx)].centerMm[2];
  std::printf("  minZ=%.2f mm (expect ~25), MLD=%.2f mm (expect ~3.0), D_ref=%.2f mm (expect ~6.0), "
              "NASCET=%.1f%% (expect ~50%%), Area=%.1f%% (expect ~75%%)\n",
              minZ, r.minDiameterMm, r.refDiameterMm, r.nascetDiameterPct, r.areaStenosisPct);

  check(std::abs(minZ - 25.0) <= 1.5, "MLD located within 1.5 mm of z=25 mm");
  check(std::abs(r.minDiameterMm - 3.0) <= 0.45, "MLD within 0.45 mm of 3.0 mm");
  check(std::abs(r.refDiameterMm - 6.0) <= 0.45, "D_ref within 0.45 mm of 6.0 mm");
  check(std::abs(r.nascetDiameterPct - 50.0) <= 7.0, "NASCET % within 7% of 50%");
  check(std::abs(r.areaStenosisPct - 75.0) <= 8.0, "Area stenosis % within 8% of 75%");
}

void testVoxelMmOverloadWithRescale() {
  // Verify analyzeVesselStenosisVoxelMm with slope/intercept matches on a uniform 5 mm vessel (~0% stenosis)
  const int nx = 40, ny = 40, nz = 60;
  const double sx = 0.6, sy = 0.6, sz = 0.6;
  const double slope = 1.0, intercept = -1024.0;
  std::vector<std::int16_t> vox(static_cast<std::size_t>(nx) * ny * nz, 1064);  // +40 HU

  for (int z = 0; z < nz; ++z) {
    for (int y = 0; y < ny; ++y) {
      for (int x = 0; x < nx; ++x) {
        const double r = std::hypot(x * sx - 12.0, y * sy - 12.0);
        if (r <= 2.5) {
          vox[(static_cast<std::size_t>(z) * ny + y) * nx + x] = 1424;  // +400 HU
        }
      }
    }
  }

  std::vector<std::array<double, 3>> line = {{12.0, 12.0, 4.0}, {12.0, 12.0, 32.0}};
  const pet::VesselStenosisResult r =
      pet::analyzeVesselStenosisVoxelMm(vox.data(), nx, ny, nz, sx, sy, sz, slope, intercept, line);
  check(r.ok, "voxel-mm overload returned ok");
  check(r.nascetDiameterPct <= 8.0, "uniform vessel has near-0% stenosis");
  check(std::abs(r.refDiameterMm - 5.0) <= 0.5, "uniform 5mm vessel diameter measured accurately");
}

}  // namespace

int main() {
  testSynthetic50PercentStenosis();
  testVoxelMmOverloadWithRescale();
  if (failures == 0) {
    std::printf("vessel_stenosis_test: ALL PASSED\n");
    return 0;
  }
  std::fprintf(stderr, "vessel_stenosis_test: %d FAILURES\n", failures);
  return 1;
}
