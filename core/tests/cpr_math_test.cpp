#include "pet/cpr_math.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

int failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}

using pet::cpr::Vec3;
using pet::cpr::add;
using pet::cpr::cross;
using pet::cpr::dot;
using pet::cpr::len;
using pet::cpr::mul;
using pet::cpr::norm;
using pet::cpr::sub;

void testStraightLine3D() {
  const Vec3 p0{10.0, 20.0, 30.0};
  const Vec3 p1{40.0, 60.0, 80.0};
  const double expectedLen = len(sub(p1, p0));
  const Vec3 expectedDir = norm(sub(p1, p0));

  const auto cf = pet::cpr::buildCurveAndFrames(
      {p0, p1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);

  check(cf.curve.size() >= 100, "straight line resampled densely");
  check(std::fabs(cf.lengthMm - expectedLen) < 1e-6, "straight line exact arc length");

  for (std::size_t i = 0; i < cf.curve.size(); ++i) {
    check(dot(cf.frameT[i], expectedDir) > 0.999999, "straight line tangent exact");
    check(std::fabs(len(cf.frameN[i]) - 1.0) < 1e-6, "straight line N unit length");
    check(std::fabs(len(cf.frameB[i]) - 1.0) < 1e-6, "straight line B unit length");
    check(std::fabs(dot(cf.frameT[i], cf.frameN[i])) < 1e-6, "straight line T perp N");
    check(std::fabs(dot(cf.frameT[i], cf.frameB[i])) < 1e-6, "straight line T perp B");
    check(std::fabs(dot(cf.frameN[i], cf.frameB[i])) < 1e-6, "straight line N perp B");
    check(dot(cross(cf.frameT[i], cf.frameN[i]), cf.frameB[i]) > 0.999999, "right-handed frame");
    if (i > 0) {
      check(dot(cf.frameN[i - 1], cf.frameN[i]) > 0.999999, "straight line constant N");
    }
  }

  // Sample synthetic cylinder of radius 2.5 mm along the 3D line.
  const double radius = 2.5;
  for (double s = 5.0; s <= expectedLen - 5.0; s += 5.0) {
    Vec3 pt, tn, nr, bn;
    pet::cpr::sampleAt(cf, s, pt, tn, nr, bn);
    for (double t = -10.0; t <= 10.0; t += 1.0) {
      const Vec3 q = add(pt, mul(nr, t));
      const Vec3 rel = sub(q, p0);
      const double along = dot(rel, expectedDir);
      const Vec3 perp = sub(rel, mul(expectedDir, along));
      const double dist = len(perp);
      check(std::fabs(dist - std::fabs(t)) < 1e-5, "straightened 1:1 transverse distance");
      const bool inside = dist <= radius;
      check(inside == (std::fabs(t) <= radius), "straightened cylinder boundary exact");
    }
  }
}

void testHelixAndSCurveRmf() {
  // 3D helix with inflection-like pitch
  std::vector<Vec3> helix;
  for (int i = 0; i <= 24; ++i) {
    const double a = i * (3.141592653589793 * 2.0 / 16.0);
    helix.push_back({15.0 * std::cos(a), 15.0 * std::sin(a), i * 3.0});
  }
  const auto cf = pet::cpr::buildCurveAndFrames(
      helix, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);

  check(cf.curve.size() > 100, "helix curve generated");
  double minDotN = 1.0;
  double minDs = 1e9, maxDs = 0.0;
  for (std::size_t i = 0; i < cf.curve.size(); ++i) {
    check(std::fabs(len(cf.frameT[i]) - 1.0) < 1e-6, "helix T unit");
    check(std::fabs(len(cf.frameN[i]) - 1.0) < 1e-6, "helix N unit");
    check(std::fabs(len(cf.frameB[i]) - 1.0) < 1e-6, "helix B unit");
    check(std::fabs(dot(cf.frameT[i], cf.frameN[i])) < 1e-6, "helix T perp N");
    check(dot(cross(cf.frameT[i], cf.frameN[i]), cf.frameB[i]) > 0.9999, "helix right-handed");
    if (i > 0) {
      minDotN = std::min(minDotN, dot(cf.frameN[i - 1], cf.frameN[i]));
      const double ds = cf.cum[i] - cf.cum[i - 1];
      minDs = std::min(minDs, ds);
      maxDs = std::max(maxDs, ds);
    }
  }
  check(minDotN > 0.995, "helix RMF continuous without flips (dot > 0.995)");
  check((maxDs - minDs) < 0.02, "helix uniform arc-length resampling");

  // 3D S-curve with inflection point (where Frenet frame flips 180 deg!)
  std::vector<Vec3> scurve;
  for (int i = 0; i <= 16; ++i) {
    const double u = -1.0 + 2.0 * i / 16.0;
    scurve.push_back({10.0 * std::sin(u * 3.141592653589793), u * 25.0, 4.0 * u * u});
  }
  const auto cfS = pet::cpr::buildCurveAndFrames(
      scurve, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);
  double minDotS = 1.0;
  for (std::size_t i = 1; i < cfS.curve.size(); ++i) {
    minDotS = std::min(minDotS, dot(cfS.frameN[i - 1], cfS.frameN[i]));
  }
  check(minDotS > 0.99, "S-curve inflection point has zero RMF flip (dot > 0.99)");
}

void testDuplicateAndJitteredClicks() {
  // 32.6 mm curved vessel with duplicate clicks (<0.5 mm) and hand jitter
  std::vector<Vec3> pts;
  const double jitter[] = {0.0, 0.4, -0.5, 0.35, -0.45, 0.3, -0.35, 0.2, 0.0};
  for (int i = 0; i < 9; ++i) {
    const double u = i / 8.0;
    const Vec3 p{5.0 * std::sin(u * 2.2) + jitter[i], u * 31.0, 2.0 * std::cos(u * 1.8)};
    pts.push_back(p);
    if (i == 3) pts.push_back(add(p, {0.1, 0.1, 0.0}));  // duplicate < 0.5 mm
  }
  const auto cf = pet::cpr::buildCurveAndFrames(
      pts, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);
  check(cf.lengthMm > 28.0 && cf.lengthMm < 40.0, "jittered curve length reasonable");
  double minDot = 1.0;
  for (std::size_t i = 1; i < cf.curve.size(); ++i) {
    minDot = std::min(minDot, dot(cf.frameN[i - 1], cf.frameN[i]));
  }
  check(minDot > 0.99, "jittered hand-clicked curve RMF stays smooth (dot > 0.99)");
}

void testClinicalFovAndFraming() {
  // Case 1: 32.6 mm vessel on 1920x1024 viewport (matching user's screenshot)
  const double fov32 = pet::cpr::defaultStraightenedFovMm(32.6);
  check(fov32 >= 25.0 && fov32 <= 45.0, "32.6 mm vessel gets clinical ~30 mm FOV");
  const double px32 = pet::cpr::fitStraightenedPixel(32.6, fov32, 1920, 1024);
  const double heightPx = 32.6 / px32;
  const double widthPx = fov32 / px32;
  check(heightPx >= 1024 * 0.80 && heightPx <= 1024 * 0.92, "32.6 mm strip fills ~88% of viewport height");
  check(widthPx <= 1920 * 0.92 && widthPx >= 400.0, "32.6 mm strip has balanced width");

  // Case 2: 120 mm aorta on 1920x1024 viewport
  const double fov120 = pet::cpr::defaultStraightenedFovMm(120.0);
  check(fov120 >= 60.0 && fov120 <= 85.0, "120 mm vessel gets ~80 mm FOV");
  const double px120 = pet::cpr::fitStraightenedPixel(120.0, fov120, 1920, 1024);
  check(120.0 / px120 >= 1024 * 0.80, "120 mm vessel fills ~88% of height");
  check(fov120 / px120 <= 1920 * 0.92, "120 mm vessel fits horizontally");
}

void testSyntheticCurvedVesselNoZebra() {
  // Curved vessel (arc of radius R = 35 mm, length ~35 mm) with a focal
  // 50% stenosis in the middle, surrounded by a smooth background gradient.
  const double R = 35.0;
  std::vector<Vec3> pts;
  for (int i = 0; i <= 10; ++i) {
    const double a = -0.5 + 1.0 * i / 10.0;  // 1 rad -> arc length 35 mm
    pts.push_back({R * (std::cos(a) - 1.0), R * std::sin(a), 0.0});
  }
  const auto cf = pet::cpr::buildCurveAndFrames(
      pts, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);

  const double fov = pet::cpr::defaultStraightenedFovMm(cf.lengthMm);
  const double halfFov = fov * 0.5;
  // Every transverse sample in [-halfFov, +halfFov] must advance monotonically
  // along the volume (no normal-ray reversal / folding!): dot(P(s+ds,t)-P(s,t), T(s)) > 0.
  int reversals = 0;
  for (double s = 1.0; s <= cf.lengthMm - 1.5; s += 1.0) {
    Vec3 p0, t0, n0, b0, p1, t1, n1, b1;
    pet::cpr::sampleAt(cf, s, p0, t0, n0, b0);
    pet::cpr::sampleAt(cf, s + 0.5, p1, t1, n1, b1);
    for (double t = -halfFov; t <= halfFov; t += 2.0) {
      const Vec3 q0 = add(p0, mul(n0, t));
      const Vec3 q1 = add(p1, mul(n1, t));
      if (dot(sub(q1, q0), t0) <= 0.0) ++reversals;
    }
  }
  check(reversals == 0, "zero normal-ray reversals across clinical transverse FOV");
}


void testSuperiorUpOrientation() {
  // Case A: Standard Foot-to-Head axial stack (nrmDir = {0, 0, +1})
  const double row[3] = {1.0, 0.0, 0.0};
  const double col[3] = {0.0, 1.0, 0.0};
  const double nrmFootToHead[3] = {0.0, 0.0, 1.0};
  const Vec3 supF2H = pet::cpr::superiorDirection(row, col, nrmFootToHead);
  check(dot(supF2H, {0, 0, 1}) > 0.999, "foot-to-head supDir is +Z");

  // User clicks bottom-to-top (caudal z=10 -> cranial z=220)
  std::vector<Vec3> bottomToTop = {{50, 50, 10}, {52, 48, 110}, {55, 45, 220}};
  check(pet::cpr::shouldReverseForSuperiorUp(bottomToTop, supF2H),
        "bottom-to-top clicks reversed for superior-up");
  pet::cpr::orientControlPointsSuperiorFirst(bottomToTop, supF2H, false);
  check(bottomToTop.front().z > bottomToTop.back().z,
        "after orient: cranial (z=220) is at s=0 (top)");

  // User clicks top-to-bottom (cranial z=220 -> caudal z=10)
  std::vector<Vec3> topToBottom = {{55, 45, 220}, {52, 48, 110}, {50, 50, 10}};
  check(!pet::cpr::shouldReverseForSuperiorUp(topToBottom, supF2H),
        "top-to-bottom clicks already superior-up");
  pet::cpr::orientControlPointsSuperiorFirst(topToBottom, supF2H, false);
  check(topToBottom.front().z > topToBottom.back().z,
        "top-to-bottom keeps cranial at s=0 (top)");

  // Manual flip (hotkey V) reverses superior-up to inferior-up
  pet::cpr::orientControlPointsSuperiorFirst(topToBottom, supF2H, true);
  check(topToBottom.front().z < topToBottom.back().z,
        "manual flip reverses orientation");

  // Case B: Head-to-Foot axial stack (nrmDir = {0, 0, -1}, common in CT!)
  const double nrmHeadToFoot[3] = {0.0, 0.0, -1.0};
  const Vec3 supH2F = pet::cpr::superiorDirection(row, col, nrmHeadToFoot);
  check(dot(supH2F, {0, 0, -1}) > 0.999, "head-to-foot supDir is -Z");
  // In head-to-foot stack, voxel z=10 is cranial (higher patient Z) and z=220 is caudal.
  std::vector<Vec3> h2fBottomUp = {{50, 50, 220}, {52, 48, 110}, {55, 45, 10}};
  check(pet::cpr::shouldReverseForSuperiorUp(h2fBottomUp, supH2F),
        "head-to-foot stack: clicking caudal(z=220)->cranial(z=10) reverses so cranial is at top");
  pet::cpr::orientControlPointsSuperiorFirst(h2fBottomUp, supH2F, false);
  check(h2fBottomUp.front().z < h2fBottomUp.back().z,
        "head-to-foot stack: cranial (z=10) placed at s=0 (top)");
}

void testStraightened2DTo3DMapping() {
  std::vector<Vec3> pts;
  for (int i = 0; i <= 12; ++i) {
    const double u = i / 12.0;
    pts.push_back({10.0 * std::sin(u * 3.141592653589793), 6.0 * std::cos(u * 2.0), u * 120.0});
  }
  const auto cf = pet::cpr::buildCurveAndFrames(
      pts, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);

  const double angles[] = {0.0, 0.65, 1.57079632679, 2.4};
  for (double ang : angles) {
    for (double s = 5.0; s <= cf.lengthMm - 5.0; s += 15.0) {
      Vec3 c, tVec, nVec, bVec;
      pet::cpr::sampleAt(cf, s, c, tVec, nVec, bVec);
      for (double t = -20.0; t <= 20.0; t += 10.0) {
        const Vec3 p3d = pet::cpr::straightenedPoint3D(cf, s, t, ang);
        const Vec3 diff = sub(p3d, c);
        check(std::fabs(len(diff) - std::fabs(t)) < 1e-6,
              "straightenedPoint3D exact transverse distance |t|");
        check(std::fabs(dot(diff, tVec)) < 1e-6,
              "straightenedPoint3D strictly orthogonal to tangent T(s)");
      }
    }
  }
}

void testPcaProjectionAndOverlap() {
  // Simulate a 215 mm vertical carotid artery (with mild S-curve in X/Y)
  // where the user clicked points starting in the Axial pane (refN = {0, 0, 1}).
  std::vector<Vec3> carotid;
  for (int i = 0; i <= 20; ++i) {
    const double u = i / 20.0;
    carotid.push_back({50.0 + 8.0 * std::sin(u * 4.0),
                       50.0 + 4.0 * std::cos(u * 3.0),
                       215.0 * (1.0 - u)});
  }
  const auto cf = pet::cpr::buildCurveAndFrames(
      carotid, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 0.25);

  const auto pca = pet::cpr::computeCurvePca(cf.curve);
  check(pca.ok, "PCA succeeds on carotid");
  check(std::fabs(dot(pca.e1, {0, 0, 1})) > 0.95,
        "PCA principal axis aligns with vertical carotid (Z)");

  // Even with Axial refN = {0,0,1}, computeProjectionBasis must pick a side-view
  // perpendicular to e1 (NOT down the barrel!) and put Superior UP (V ~ -Z).
  const auto basis = pet::cpr::computeProjectionBasis(
      cf.curve, {1, 0, 0}, {0, 0, 1}, {0, 0, 1}, {0, 1, 0}, {1, 0, 0}, 0.0);
  check(basis.ok, "projection basis ok");
  check(std::fabs(dot(basis.N, pca.e1)) < 1e-6,
        "default projection normal strictly perpendicular to principal axis");
  check(dot(basis.V, {0, 0, -1}) > 0.9,
        "projected view orients Superior UP (screen V downward toward -Z)");

  const auto goodQ = pet::cpr::evaluateProjectionQuality(
      cf.curve, cf.lengthMm, basis.U, basis.V);
  check(goodQ.projectedLengthRatio > 0.90,
        "PCA side-view preserves >90% of carotid length");
  check(!goodQ.heavyOverlap, "PCA side-view has no heavy overlap");

  // Contrast: looking straight down the barrel (Axial projection U={1,0,0}, V={0,1,0})
  // MUST flag heavyOverlap!
  const auto badQ = pet::cpr::evaluateProjectionQuality(
      cf.curve, cf.lengthMm, {1, 0, 0}, {0, 1, 0});
  check(badQ.projectedLengthRatio < 0.30,
        "down-the-barrel axial view severely foreshortens vertical carotid");
  check(badQ.heavyOverlap, "down-the-barrel axial view flags heavyOverlap");
}

}  // namespace

int main() {
  testStraightLine3D();
  testHelixAndSCurveRmf();
  testDuplicateAndJitteredClicks();
  testClinicalFovAndFraming();
  testSyntheticCurvedVesselNoZebra();
  testSuperiorUpOrientation();
  testStraightened2DTo3DMapping();
  testPcaProjectionAndOverlap();
  if (failures > 0) {
    std::fprintf(stderr, "cpr_math_test: %d failure(s)\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("cpr_math_test: all checks passed\n");
  return EXIT_SUCCESS;
}
