#pragma once

#include "measurements.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace pet {

struct Point2D {
  double x = 0.0;
  double y = 0.0;
};

struct ArrowHead {
  Point2D left;
  Point2D right;
};

// Площадь замкнутого многоугольника по формуле шнурования (Shoelace) в мм²
// с учётом физического шага пикселя spacingX × spacingY (мм/пиксель).
inline double polygonAreaMm2(const std::vector<Point2D>& pts, double spacingX,
                             double spacingY) {
  if (pts.size() < 3 || spacingX <= 0.0 || spacingY <= 0.0) return 0.0;
  double sum = 0.0;
  const std::size_t n = pts.size();
  for (std::size_t i = 0; i < n; ++i) {
    const Point2D& a = pts[i];
    const Point2D& b = pts[(i + 1) % n];
    const double ax = a.x * spacingX;
    const double ay = a.y * spacingY;
    const double bx = b.x * spacingX;
    const double by = b.y * spacingY;
    sum += ax * by - bx * ay;
  }
  return 0.5 * std::fabs(sum);
}

// Проверка принадлежности точки замкнутому многоугольнику (ray casting).
inline bool pointInPolygon(double x, double y, const std::vector<Point2D>& poly) {
  const std::size_t n = poly.size();
  if (n < 3) return false;
  bool inside = false;
  for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
    const double xi = poly[i].x;
    const double yi = poly[i].y;
    const double xj = poly[j].x;
    const double yj = poly[j].y;
    const bool crosses = ((yi > y) != (yj > y));
    if (crosses) {
      const double xIntersect = xj + (y - yj) * (xi - xj) / (yi - yj);
      if (x < xIntersect) inside = !inside;
    }
  }
  return inside;
}

// Статистика значений пикселей внутри произвольного замкнутого контура (ROI).
// extent хранит физическую площадь многоугольника в мм².
template <typename PixelT>
inline MeasurementStats roiPolygon(const PixelT* pixels, std::size_t count,
                                   int width, int height,
                                   const std::vector<Point2D>& poly,
                                   double spacingX, double spacingY) {
  MeasurementStats empty;
  if (!pixels || width <= 0 || height <= 0 || poly.size() < 3 ||
      spacingX <= 0.0 || spacingY <= 0.0) {
    return empty;
  }
  const std::size_t expected =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  if (count < expected) return empty;

  const double areaMm2 = polygonAreaMm2(poly, spacingX, spacingY);
  if (areaMm2 <= 0.0) return empty;

  double minX = poly[0].x, maxX = poly[0].x;
  double minY = poly[0].y, maxY = poly[0].y;
  for (const Point2D& p : poly) {
    minX = std::min(minX, p.x);
    maxX = std::max(maxX, p.x);
    minY = std::min(minY, p.y);
    maxY = std::max(maxY, p.y);
  }
  const int ix0 = std::clamp(static_cast<int>(std::floor(minX)), 0, width - 1);
  const int ix1 = std::clamp(static_cast<int>(std::ceil(maxX)), 0, width - 1);
  const int iy0 = std::clamp(static_cast<int>(std::floor(minY)), 0, height - 1);
  const int iy1 = std::clamp(static_cast<int>(std::ceil(maxY)), 0, height - 1);

  std::vector<double> values;
  values.reserve(static_cast<std::size_t>((ix1 - ix0 + 1) * (iy1 - iy0 + 1)));
  for (int y = iy0; y <= iy1; ++y) {
    const double py = static_cast<double>(y) + 0.5;
    for (int x = ix0; x <= ix1; ++x) {
      const double px = static_cast<double>(x) + 0.5;
      if (pointInPolygon(px, py, poly)) {
        values.push_back(static_cast<double>(
            pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                   static_cast<std::size_t>(x)]));
      }
    }
  }
  if (values.empty()) {
    empty.extent = areaMm2;
    return empty;
  }
  MeasurementStats stats = collectValues(values, spacingX * spacingY);
  stats.extent = areaMm2;
  return stats;
}

// Угол ABC в градусах [0..180] в физических координатах мм (с учётом анизотропии).
inline double angleDegrees(Point2D a, Point2D vertex, Point2D c,
                           double spacingX, double spacingY) {
  if (spacingX <= 0.0 || spacingY <= 0.0) return 0.0;
  const double ux = (a.x - vertex.x) * spacingX;
  const double uy = (a.y - vertex.y) * spacingY;
  const double vx = (c.x - vertex.x) * spacingX;
  const double vy = (c.y - vertex.y) * spacingY;
  const double lu = std::hypot(ux, uy);
  const double lv = std::hypot(vx, vy);
  if (lu < 1e-12 || lv < 1e-12) return 0.0;
  const double cosTheta = std::clamp((ux * vx + uy * vy) / (lu * lv), -1.0, 1.0);
  constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
  return std::acos(cosTheta) * kRadToDeg;
}

// Крылья наконечника стрелки в точке tip по направлению tail → tip.
inline ArrowHead computeArrowHead(Point2D tail, Point2D tip,
                                  double lengthPx = 14.0,
                                  double halfAngleRad = 0.42) {
  ArrowHead head{tip, tip};
  const double dx = tip.x - tail.x;
  const double dy = tip.y - tail.y;
  const double len = std::hypot(dx, dy);
  if (len < 1e-6) return head;
  const double actualLen = std::min(lengthPx, std::max(6.0, len * 0.45));
  const double angle = std::atan2(dy, dx);
  const double pi = 3.14159265358979323846;
  head.left.x = tip.x + actualLen * std::cos(angle + pi - halfAngleRad);
  head.left.y = tip.y + actualLen * std::sin(angle + pi - halfAngleRad);
  head.right.x = tip.x + actualLen * std::cos(angle + pi + halfAngleRad);
  head.right.y = tip.y + actualLen * std::sin(angle + pi + halfAngleRad);
  return head;
}

inline double pointToSegmentDistance(double px, double py, Point2D a, Point2D b) {
  const double dx = b.x - a.x;
  const double dy = b.y - a.y;
  const double len2 = dx * dx + dy * dy;
  if (len2 < 1e-9) return std::hypot(px - a.x, py - a.y);
  const double t = std::clamp(((px - a.x) * dx + (py - a.y) * dy) / len2, 0.0, 1.0);
  return std::hypot(px - (a.x + t * dx), py - (a.y + t * dy));
}

inline double pointPolylineDistance(double px, double py,
                                    const std::vector<Point2D>& pts,
                                    bool closed = false) {
  if (pts.empty()) return 1e9;
  if (pts.size() == 1) return std::hypot(px - pts[0].x, py - pts[0].y);
  double best = 1e9;
  for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
    best = std::min(best, pointToSegmentDistance(px, py, pts[i], pts[i + 1]));
  }
  if (closed && pts.size() >= 3) {
    best = std::min(best, pointToSegmentDistance(px, py, pts.back(), pts.front()));
  }
  return best;
}

inline bool shouldAppendStrokePoint(const std::vector<Point2D>& pts,
                                    Point2D candidate,
                                    double minStepPx = 1.5) {
  if (pts.empty()) return true;
  return std::hypot(candidate.x - pts.back().x, candidate.y - pts.back().y) >= minStepPx;
}

inline std::string formatAreaMm2(double areaMm2) {
  char buf[64];
  if (areaMm2 >= 100.0) {
    std::snprintf(buf, sizeof(buf), "%.2f cm^2", areaMm2 / 100.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%.1f mm^2", areaMm2);
  }
  return buf;
}

}  // namespace pet
