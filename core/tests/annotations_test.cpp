#include "annotations.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

bool near(double a, double b, double tolerance = 1e-4) {
  return std::fabs(a - b) <= tolerance;
}

}  // namespace

int main() {
  // 1. Shoelace polygon area in mm^2 & cm^2 with isotropic & anisotropic pixel spacing.
  {
    // 10 x 20 px rectangle
    const std::vector<pet::Point2D> rect = {{0, 0}, {10, 0}, {10, 20}, {0, 20}};
    check(near(pet::polygonAreaMm2(rect, 1.0, 1.0), 200.0), "rect area isotropic 200 mm2");
    check(near(pet::polygonAreaMm2(rect, 0.5, 2.0), 200.0), "rect area anisotropic 0.5x2.0");
    check(near(pet::polygonAreaMm2(rect, 1.5, 0.5), 150.0), "rect area anisotropic 1.5x0.5");

    // Right triangle with legs 6 px (dx=2 mm -> 12 mm) and 8 px (dy=0.5 mm -> 4 mm) -> area 24 mm2
    const std::vector<pet::Point2D> tri = {{1, 1}, {7, 1}, {1, 9}};
    check(near(pet::polygonAreaMm2(tri, 2.0, 0.5), 24.0), "triangle area anisotropic 24 mm2");

    // Reversed winding gives same positive area
    const std::vector<pet::Point2D> triRev = {{1, 9}, {7, 1}, {1, 1}};
    check(near(pet::polygonAreaMm2(triRev, 2.0, 0.5), 24.0), "triangle reversed winding");

    // Degenerate polygon
    check(near(pet::polygonAreaMm2({{0, 0}, {5, 5}}, 1.0, 1.0), 0.0), "degenerate <3 pts");

    // Formatting: cm^2 vs mm^2
    check(pet::formatAreaMm2(250.0) == "2.50 cm^2", "format cm^2 >= 100 mm2");
    check(pet::formatAreaMm2(42.5) == "42.5 mm^2", "format mm^2 < 100 mm2");
  }

  // 2. Point-in-polygon ROI intensity stats (mean & SD).
  {
    // 10x10 image where pixel(x, y) = x * 10 + y
    std::vector<std::int16_t> img(10 * 10, 0);
    for (int y = 0; y < 10; ++y) {
      for (int x = 0; x < 10; ++x) {
        img[static_cast<std::size_t>(y * 10 + x)] = static_cast<std::int16_t>(x * 10);
      }
    }
    // Square covering x in [2, 5) -> pixel centers 2.5, 3.5, 4.5 (values 20, 30, 40)
    // and y in [2, 4) -> pixel centers 2.5, 3.5 (2 rows => 6 pixels total)
    const std::vector<pet::Point2D> sq = {{2.0, 2.0}, {5.0, 2.0}, {5.0, 4.0}, {2.0, 4.0}};
    check(pet::pointInPolygon(2.5, 2.5, sq), "point inside square");
    check(!pet::pointInPolygon(1.5, 2.5, sq), "point outside square");

    const auto stats = pet::roiPolygon(img.data(), img.size(), 10, 10, sq, 1.5, 2.0);
    check(stats.valid, "roiPolygon valid");
    check(stats.count == 6, "roiPolygon count == 6");
    check(near(stats.mean, 30.0), "roiPolygon mean == 30");
    // Variance of {20, 30, 40} = (100 + 0 + 100)/3 = 66.6667 -> sd = sqrt(200/3)
    check(near(stats.sd, std::sqrt(200.0 / 3.0), 1e-3), "roiPolygon sd");
    check(near(stats.extent, 3.0 * 1.5 * 2.0 * 2.0), "roiPolygon physical area 18 mm2");

    // Concave L-shaped polygon: [0,4]x[0,4] minus [2,4]x[2,4] => 12 pixels
    std::vector<float> fimg(6 * 6, 100.0f);
    const std::vector<pet::Point2D> lshape = {
        {0, 0}, {4, 0}, {4, 2}, {2, 2}, {2, 4}, {0, 4}};
    const auto lstats = pet::roiPolygon(fimg.data(), fimg.size(), 6, 6, lshape, 1.0, 1.0);
    check(lstats.valid && lstats.count == 12, "concave L-shape count == 12");
    check(near(lstats.extent, 12.0), "concave L-shape area == 12 mm2");
    check(near(lstats.mean, 100.0) && near(lstats.sd, 0.0), "concave L-shape constant stats");
  }

  // 3. 3-point angle calculation (90, 45, 180, anisotropic spacing).
  {
    check(near(pet::angleDegrees({10, 0}, {0, 0}, {0, 10}, 1.0, 1.0), 90.0), "angle 90 deg");
    check(near(pet::angleDegrees({10, 0}, {0, 0}, {10, 10}, 1.0, 1.0), 45.0), "angle 45 deg");
    check(near(pet::angleDegrees({-5, 0}, {0, 0}, {5, 0}, 1.0, 1.0), 180.0), "angle 180 deg");
    check(near(pet::angleDegrees({5, 0}, {0, 0}, {5, 0}, 1.0, 1.0), 0.0), "angle 0 deg");

    // Anisotropic: A=(2,0), B=(0,0), C=(2,4) with sx=2.0, sy=1.0 -> u=(4,0), v=(4,4) -> 45 deg!
    check(near(pet::angleDegrees({2, 0}, {0, 0}, {2, 4}, 2.0, 1.0), 45.0),
          "angle 45 deg anisotropic");
    // Same points with isotropic spacing -> atan(2) ~= 63.4349 deg
    check(near(pet::angleDegrees({2, 0}, {0, 0}, {2, 4}, 1.0, 1.0),
               std::atan2(4.0, 2.0) * 180.0 / 3.14159265358979323846, 1e-3),
          "angle atan(2) isotropic");
  }

  // 4. Arrowhead & polyline hit-test & stroke subsampling.
  {
    const auto head = pet::computeArrowHead({0, 0}, {100, 0}, 14.0, 0.42);
    check(head.left.x < 100.0 && head.right.x < 100.0, "arrowhead points back from tip");
    check(near(head.left.y, -head.right.y, 1e-5), "arrowhead symmetric");

    const std::vector<pet::Point2D> poly = {{0, 0}, {10, 0}, {10, 10}};
    check(near(pet::pointPolylineDistance(5, 3, poly, false), 3.0), "polyline distance");
    check(pet::shouldAppendStrokePoint(poly, {12, 10}, 1.5), "append >= 1.5 px");
    check(!pet::shouldAppendStrokePoint(poly, {10.5, 10.5}, 1.5), "skip < 1.5 px");
  }

  if (failures == 0) {
    std::printf("annotations_test: ALL PASSED\n");
    return 0;
  }
  std::printf("annotations_test: %d FAILED\n", failures);
  return 1;
}
