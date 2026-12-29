#pragma once

// Fast 2-click CTA artery centerline auto-tracker for Curved Planar Reformation (CPR).
// Uses an adaptive lumen intensity model from clicked seeds, 26-connected A* minimum-cost
// geodesic pathfinding in a padded 3D ROI (with medialness bonus and strong cortical-bone/air
// penalties), cross-sectional lumen centroid re-centering, smoothing, and control-point thinning.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <queue>
#include <vector>

namespace pet::vessel {

struct Vec3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

struct VolumeView {
  const std::int16_t* voxels = nullptr;
  int nx = 0;
  int ny = 0;
  int nz = 0;
  double sx = 1.0;
  double sy = 1.0;
  double sz = 1.0;
  double slope = 1.0;
  double intercept = 0.0;
};

struct TrackOptions {
  double padMm = 30.0;
  double snapRadiusMm = 3.5;
  double resampleStepMm = 5.0;
  int maxRoiVoxels = 12000000;
  double simplifyEpsMm = 0.55;
  double maxSegmentMm = 7.5;
};

struct TrackResult {
  bool ok = false;
  std::vector<Vec3> controlPointsMm;
  Vec3 snappedStartMm{};
  Vec3 snappedEndMm{};
  double huTarget = 300.0;
  double lengthMm = 0.0;
  int visitedNodes = 0;
  int stride = 1;
};

namespace detail {

inline Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 mul(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double len(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 norm(Vec3 a) {
  const double l = len(a);
  return l > 1e-12 ? mul(a, 1.0 / l) : Vec3{1.0, 0.0, 0.0};
}

inline double huAt(const VolumeView& vol, int ix, int iy, int iz) {
  ix = std::clamp(ix, 0, vol.nx - 1);
  iy = std::clamp(iy, 0, vol.ny - 1);
  iz = std::clamp(iz, 0, vol.nz - 1);
  const std::size_t idx =
      (static_cast<std::size_t>(iz) * static_cast<std::size_t>(vol.ny) +
       static_cast<std::size_t>(iy)) *
          static_cast<std::size_t>(vol.nx) +
      static_cast<std::size_t>(ix);
  return static_cast<double>(vol.voxels[idx]) * vol.slope + vol.intercept;
}

inline double huAtMmTrilinear(const VolumeView& vol, Vec3 p) {
  const double fx = std::clamp(p.x / std::max(vol.sx, 1e-6), 0.0, static_cast<double>(vol.nx - 1));
  const double fy = std::clamp(p.y / std::max(vol.sy, 1e-6), 0.0, static_cast<double>(vol.ny - 1));
  const double fz = std::clamp(p.z / std::max(vol.sz, 1e-6), 0.0, static_cast<double>(vol.nz - 1));
  const int x0 = static_cast<int>(std::floor(fx));
  const int y0 = static_cast<int>(std::floor(fy));
  const int z0 = static_cast<int>(std::floor(fz));
  const int x1 = std::min(x0 + 1, vol.nx - 1);
  const int y1 = std::min(y0 + 1, vol.ny - 1);
  const int z1 = std::min(z0 + 1, vol.nz - 1);
  const double tx = fx - x0;
  const double ty = fy - y0;
  const double tz = fz - z0;
  const double c000 = huAt(vol, x0, y0, z0);
  const double c100 = huAt(vol, x1, y0, z0);
  const double c010 = huAt(vol, x0, y1, z0);
  const double c110 = huAt(vol, x1, y1, z0);
  const double c001 = huAt(vol, x0, y0, z1);
  const double c101 = huAt(vol, x1, y0, z1);
  const double c011 = huAt(vol, x0, y1, z1);
  const double c111 = huAt(vol, x1, y1, z1);
  const double c00 = c000 * (1.0 - tx) + c100 * tx;
  const double c10 = c010 * (1.0 - tx) + c110 * tx;
  const double c01 = c001 * (1.0 - tx) + c101 * tx;
  const double c11 = c011 * (1.0 - tx) + c111 * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  return c0 * (1.0 - tz) + c1 * tz;
}

inline std::array<int, 3> snapSeedToLumen(const VolumeView& vol, Vec3 pMm, double radiusMm) {
  const int cx = std::clamp(static_cast<int>(std::lround(pMm.x / std::max(vol.sx, 1e-6))), 0, vol.nx - 1);
  const int cy = std::clamp(static_cast<int>(std::lround(pMm.y / std::max(vol.sy, 1e-6))), 0, vol.ny - 1);
  const int cz = std::clamp(static_cast<int>(std::lround(pMm.z / std::max(vol.sz, 1e-6))), 0, vol.nz - 1);

  const int rx = std::max(1, static_cast<int>(std::ceil(radiusMm / std::max(vol.sx, 1e-6))));
  const int ry = std::max(1, static_cast<int>(std::ceil(radiusMm / std::max(vol.sy, 1e-6))));
  const int rz = std::max(1, static_cast<int>(std::ceil(radiusMm / std::max(vol.sz, 1e-6))));

  const int x0 = std::max(0, cx - rx), x1 = std::min(vol.nx - 1, cx + rx);
  const int y0 = std::max(0, cy - ry), y1 = std::min(vol.ny - 1, cy + ry);
  const int z0 = std::max(0, cz - rz), z1 = std::min(vol.nz - 1, cz + rz);

  bool foundArterial = false;
  double bestScore = -1e30;
  std::array<int, 3> best = {cx, cy, cz};

  // Pass 1: prefer true contrast-enhanced arterial lumen voxels [130, 750] HU
  // with strong lumen neighbor support (pulls seed to vessel center, away from wall & bone).
  for (int z = z0; z <= z1; ++z) {
    const double dz = (z - cz) * vol.sz;
    for (int y = y0; y <= y1; ++y) {
      const double dy = (y - cy) * vol.sy;
      for (int x = x0; x <= x1; ++x) {
        const double dx = (x - cx) * vol.sx;
        const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist > radiusMm + 1e-6) continue;
        const double hu = huAt(vol, x, y, z);
        if (hu < 130.0 || hu > 750.0) continue;

        int lumenNbr = 0;
        int boneNbr = 0;
        static constexpr int kDirs[6][3] = {
            {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
        for (const auto& d : kDirs) {
          const double nh = huAt(vol, x + d[0], y + d[1], z + d[2]);
          if (nh >= 115.0 && nh <= 780.0) ++lumenNbr;
          if (nh > 850.0) ++boneNbr;
        }
        // Favor centered lumen voxels near the user's click, with mild preference for strong contrast.
        const double huScore = std::min(hu, 520.0) * 0.015;
        const double score = lumenNbr * 3.0 - boneNbr * 4.0 + huScore - dist * 1.8;
        if (!foundArterial || score > bestScore) {
          foundArterial = true;
          bestScore = score;
          best = {x, y, z};
        }
      }
    }
  }
  if (foundArterial) return best;

  // Fallback (e.g. MRA / weak contrast): pick highest non-bone voxel within radius.
  double bestVal = huAt(vol, cx, cy, cz);
  for (int z = z0; z <= z1; ++z) {
    const double dz = (z - cz) * vol.sz;
    for (int y = y0; y <= y1; ++y) {
      const double dy = (y - cy) * vol.sy;
      for (int x = x0; x <= x1; ++x) {
        const double dx = (x - cx) * vol.sx;
        const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist > radiusMm + 1e-6) continue;
        const double hu = huAt(vol, x, y, z);
        if (hu > 850.0) continue;
        const double score = hu - dist * 10.0;
        if (score > bestVal) {
          bestVal = score;
          best = {x, y, z};
        }
      }
    }
  }
  return best;
}

inline float computeVoxelCost(const VolumeView& vol,
                              int ix,
                              int iy,
                              int iz,
                              int stride,
                              double huTarget,
                              double huMin,
                              double huMax) {
  const double hu = huAt(vol, ix, iy, iz);
  if (hu < -150.0) return 120.0f;
  if (hu > 850.0) {
    return static_cast<float>(60.0 + std::min(40.0, (hu - 850.0) * 0.05));
  }
  if (hu >= huMin && hu <= huMax) {
    const double scale = std::max(120.0, huTarget * 0.5);
    const double dev = std::abs(hu - huTarget) / scale;
    double cost = 1.0 + 0.55 * dev * dev;

    static constexpr int kDirs[6][3] = {
        {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
    int nbr1 = 0;
    int nbr2 = 0;
    int boneNbr = 0;
    const int s1 = std::max(1, stride);
    const int s2 = s1 * 2;
    for (const auto& d : kDirs) {
      const double h1 = huAt(vol, ix + d[0] * s1, iy + d[1] * s1, iz + d[2] * s1);
      if (h1 >= huMin - 20.0 && h1 <= huMax + 30.0) ++nbr1;
      if (h1 > 850.0) ++boneNbr;
      const double h2 = huAt(vol, ix + d[0] * s2, iy + d[1] * s2, iz + d[2] * s2);
      if (h2 >= huMin - 20.0 && h2 <= huMax + 30.0) ++nbr2;
    }
    // Medialness bonus: voxels surrounded by lumen on all sides get lowest cost (~0.52),
    // wall-grazing voxels get higher cost (~1.6), keeping the geodesic strictly centered.
    const double medialFactor = 1.65 - 0.14 * nbr1 - 0.045 * nbr2;
    cost *= std::clamp(medialFactor, 0.52, 1.8);
    if (boneNbr > 0) cost += 1.5 * boneNbr;
    return static_cast<float>(std::max(0.5, cost));
  }
  if (hu > huMax) {
    // Transition between upper lumen bound and cortical bone (850 HU)
    const double t = (hu - huMax) / std::max(1.0, 850.0 - huMax);
    return static_cast<float>(2.5 + 57.5 * t * t);
  }
  if (hu >= 30.0) {
    // Soft tissue / non-calcified plaque / severe stenosis
    const double t = (huMin - hu) / std::max(1.0, huMin - 30.0);
    return static_cast<float>(10.0 + 14.0 * t);
  }
  // Low-attenuation fat / tissue (-150 .. 30 HU)
  const double t = (30.0 - hu) / 180.0;
  return static_cast<float>(24.0 + 56.0 * t);
}

inline void recenterCrossSection(const VolumeView& vol,
                                 std::vector<Vec3>& pts,
                                 double huTarget,
                                 double huMin,
                                 double huMax) {
  if (pts.size() < 3) return;
  std::vector<Vec3> out = pts;
  const double maxRadius = 3.5;
  const double step = 0.7;
  const int nSteps = static_cast<int>(std::floor(maxRadius / step));

  for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
    const Vec3 tan = norm(sub(pts[i + 1], pts[i - 1]));
    const Vec3 ref = std::abs(tan.z) < 0.9 ? Vec3{0.0, 0.0, 1.0} : Vec3{1.0, 0.0, 0.0};
    const Vec3 u = norm(cross(tan, ref));
    const Vec3 v = norm(cross(tan, u));

    double wSum = 0.0;
    double duSum = 0.0;
    double dvSum = 0.0;
    for (int iu = -nSteps; iu <= nSteps; ++iu) {
      const double du = iu * step;
      for (int iv = -nSteps; iv <= nSteps; ++iv) {
        const double dv = iv * step;
        const double r2 = du * du + dv * dv;
        if (r2 > maxRadius * maxRadius) continue;
        const Vec3 samplePt = add(pts[i], add(mul(u, du), mul(v, dv)));
        const double hu = huAtMmTrilinear(vol, samplePt);
        if (hu < huMin - 15.0 || hu > std::min(830.0, huMax + 25.0)) continue;
        const double prox = std::exp(-r2 / (2.0 * 2.2 * 2.2));
        const double huDiff = std::abs(hu - huTarget) / std::max(140.0, huTarget * 0.6);
        const double w = prox * std::exp(-0.5 * huDiff * huDiff);
        wSum += w;
        duSum += w * du;
        dvSum += w * dv;
      }
    }
    if (wSum > 0.35) {
      const double meanU = duSum / wSum;
      const double meanV = dvSum / wSum;
      Vec3 shift = add(mul(u, meanU * 0.65), mul(v, meanV * 0.65));
      const double sLen = len(shift);
      if (sLen > 2.2) shift = mul(shift, 2.2 / sLen);
      out[i] = add(pts[i], shift);
    }
  }
  pts = std::move(out);
}

inline void smoothCenterline(std::vector<Vec3>& pts, int passes) {
  if (pts.size() < 3) return;
  std::vector<Vec3> tmp(pts.size());
  for (int p = 0; p < passes; ++p) {
    tmp.front() = pts.front();
    tmp.back() = pts.back();
    for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
      tmp[i] = {
          0.25 * pts[i - 1].x + 0.5 * pts[i].x + 0.25 * pts[i + 1].x,
          0.25 * pts[i - 1].y + 0.5 * pts[i].y + 0.25 * pts[i + 1].y,
          0.25 * pts[i - 1].z + 0.5 * pts[i].z + 0.25 * pts[i + 1].z,
      };
    }
    pts.swap(tmp);
  }
}

inline double pointToSegmentDist(Vec3 p, Vec3 a, Vec3 b) {
  const Vec3 ab = sub(b, a);
  const double ab2 = dot(ab, ab);
  if (ab2 < 1e-12) return len(sub(p, a));
  const double t = std::clamp(dot(sub(p, a), ab) / ab2, 0.0, 1.0);
  return len(sub(p, add(a, mul(ab, t))));
}

inline void douglasPeuckerRec(const std::vector<Vec3>& pts,
                              std::size_t first,
                              std::size_t last,
                              double eps,
                              std::vector<std::uint8_t>& keep) {
  if (last <= first + 1) return;
  double maxDist = -1.0;
  std::size_t bestIdx = first;
  for (std::size_t i = first + 1; i < last; ++i) {
    const double d = pointToSegmentDist(pts[i], pts[first], pts[last]);
    if (d > maxDist) {
      maxDist = d;
      bestIdx = i;
    }
  }
  if (maxDist > eps && bestIdx > first && bestIdx < last) {
    keep[bestIdx] = 1;
    douglasPeuckerRec(pts, first, bestIdx, eps, keep);
    douglasPeuckerRec(pts, bestIdx, last, eps, keep);
  }
}

inline std::vector<Vec3> resampleAndThin(const std::vector<Vec3>& raw,
                                         double epsMm,
                                         double maxSegmentMm,
                                         double& outLengthMm) {
  outLengthMm = 0.0;
  if (raw.size() < 2) return raw;

  std::vector<double> cum(raw.size(), 0.0);
  for (std::size_t i = 1; i < raw.size(); ++i) {
    cum[i] = cum[i - 1] + len(sub(raw[i], raw[i - 1]));
  }
  outLengthMm = cum.back();
  if (outLengthMm < 1e-6) return {raw.front(), raw.back()};

  // Step 1: Douglas-Peucker keeps all curvature-defining points within epsMm.
  std::vector<std::uint8_t> keep(raw.size(), 0);
  keep.front() = 1;
  keep.back() = 1;
  douglasPeuckerRec(raw, 0, raw.size() - 1, epsMm, keep);

  // Step 2: Ensure no kept span exceeds maxSegmentMm so the Catmull-Rom CPR spline
  // stays well-conditioned and easy to drag/edit.
  std::vector<std::size_t> keptIdx;
  keptIdx.reserve(raw.size());
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (keep[i]) keptIdx.push_back(i);
  }

  std::vector<Vec3> out;
  out.reserve(keptIdx.size() * 2);
  out.push_back(raw[keptIdx.front()]);
  for (std::size_t k = 1; k < keptIdx.size(); ++k) {
    const std::size_t a = keptIdx[k - 1];
    const std::size_t b = keptIdx[k];
    const double span = cum[b] - cum[a];
    if (span > maxSegmentMm && maxSegmentMm > 1e-3) {
      const int subDivs = static_cast<int>(std::ceil(span / maxSegmentMm));
      for (int s = 1; s < subDivs; ++s) {
        const double targetS = cum[a] + span * (static_cast<double>(s) / subDivs);
        auto it = std::lower_bound(cum.begin() + static_cast<std::ptrdiff_t>(a),
                                   cum.begin() + static_cast<std::ptrdiff_t>(b), targetS);
        const std::size_t idx = static_cast<std::size_t>(it - cum.begin());
        if (idx > a && idx < b) {
          const double seg = cum[idx] - cum[idx - 1];
          const double frac = seg > 1e-9 ? (targetS - cum[idx - 1]) / seg : 0.0;
          out.push_back(add(mul(raw[idx - 1], 1.0 - frac), mul(raw[idx], frac)));
        }
      }
    }
    out.push_back(raw[b]);
  }
  return out;
}

}  // namespace detail

inline TrackResult trackVesselCenterline(const VolumeView& vol,
                                         Vec3 startMm,
                                         Vec3 endMm,
                                         const TrackOptions& opt = {}) {
  TrackResult res;
  if (!vol.voxels || vol.nx < 2 || vol.ny < 2 || vol.nz < 2) return res;
  if (vol.sx <= 0.0 || vol.sy <= 0.0 || vol.sz <= 0.0) return res;

  // 1. Snap seeds to local lumen center.
  const auto sVox = detail::snapSeedToLumen(vol, startMm, opt.snapRadiusMm);
  const auto eVox = detail::snapSeedToLumen(vol, endMm, opt.snapRadiusMm);
  res.snappedStartMm = {sVox[0] * vol.sx, sVox[1] * vol.sy, sVox[2] * vol.sz};
  res.snappedEndMm = {eVox[0] * vol.sx, eVox[1] * vol.sy, eVox[2] * vol.sz};

  if (sVox == eVox) {
    res.ok = true;
    res.controlPointsMm = {res.snappedStartMm, res.snappedEndMm};
    return res;
  }

  // 2. Adaptive lumen HU model from snapped seeds.
  const double huA = detail::huAt(vol, sVox[0], sVox[1], sVox[2]);
  const double huB = detail::huAt(vol, eVox[0], eVox[1], eVox[2]);
  const bool aArt = (huA >= 120.0 && huA <= 800.0);
  const bool bArt = (huB >= 120.0 && huB <= 800.0);
  double huTarget = 320.0;
  if (aArt && bArt) {
    huTarget = std::clamp(0.5 * (huA + huB), 180.0, 650.0);
  } else if (aArt) {
    huTarget = std::clamp(huA, 180.0, 650.0);
  } else if (bArt) {
    huTarget = std::clamp(huB, 180.0, 650.0);
  } else {
    const double hi = std::max(huA, huB);
    huTarget = hi > 100.0 ? std::clamp(hi, 150.0, 650.0) : 300.0;
  }
  res.huTarget = huTarget;
  const double huMin = std::max(110.0, huTarget - 180.0);
  const double huMax = std::min(800.0, huTarget + 220.0);

  // 3. Build padded 3D ROI around start & end.
  const double straightDist = detail::len(detail::sub(res.snappedEndMm, res.snappedStartMm));
  const double padMm = std::clamp(std::max(opt.padMm, straightDist * 0.22), 20.0, 55.0);
  const int padX = static_cast<int>(std::ceil(padMm / vol.sx));
  const int padY = static_cast<int>(std::ceil(padMm / vol.sy));
  const int padZ = static_cast<int>(std::ceil(padMm / vol.sz));

  const int x0 = std::max(0, std::min(sVox[0], eVox[0]) - padX);
  const int x1 = std::min(vol.nx - 1, std::max(sVox[0], eVox[0]) + padX);
  const int y0 = std::max(0, std::min(sVox[1], eVox[1]) - padY);
  const int y1 = std::min(vol.ny - 1, std::max(sVox[1], eVox[1]) + padY);
  const int z0 = std::max(0, std::min(sVox[2], eVox[2]) - padZ);
  const int z1 = std::min(vol.nz - 1, std::max(sVox[2], eVox[2]) + padZ);

  int stride = 1;
  while (true) {
    const std::int64_t rx = (x1 - x0) / stride + 1;
    const std::int64_t ry = (y1 - y0) / stride + 1;
    const std::int64_t rz = (z1 - z0) / stride + 1;
    if (rx * ry * rz <= opt.maxRoiVoxels || stride >= 4) break;
    ++stride;
  }
  res.stride = stride;

  const int rx = (x1 - x0) / stride + 1;
  const int ry = (y1 - y0) / stride + 1;
  const int rz = (z1 - z0) / stride + 1;
  const std::size_t total =
      static_cast<std::size_t>(rx) * static_cast<std::size_t>(ry) * static_cast<std::size_t>(rz);

  const int sxIdx = std::clamp((sVox[0] - x0 + stride / 2) / stride, 0, rx - 1);
  const int syIdx = std::clamp((sVox[1] - y0 + stride / 2) / stride, 0, ry - 1);
  const int szIdx = std::clamp((sVox[2] - z0 + stride / 2) / stride, 0, rz - 1);
  const int exIdx = std::clamp((eVox[0] - x0 + stride / 2) / stride, 0, rx - 1);
  const int eyIdx = std::clamp((eVox[1] - y0 + stride / 2) / stride, 0, ry - 1);
  const int ezIdx = std::clamp((eVox[2] - z0 + stride / 2) / stride, 0, rz - 1);

  auto pack = [&](int lx, int ly, int lz) -> std::uint32_t {
    return static_cast<std::uint32_t>((static_cast<std::size_t>(lz) * ry + ly) * rx + lx);
  };

  const std::uint32_t startNode = pack(sxIdx, syIdx, szIdx);
  const std::uint32_t goalNode = pack(exIdx, eyIdx, ezIdx);

  const double stepX = vol.sx * stride;
  const double stepY = vol.sy * stride;
  const double stepZ = vol.sz * stride;
  const double goalX = exIdx * stepX;
  const double goalY = eyIdx * stepY;
  const double goalZ = ezIdx * stepZ;

  // Admissible heuristic: kMinVoxelCost = 0.5f matches the strict floor of computeVoxelCost.
  constexpr float kMinVoxelCost = 0.5f;
  auto heuristic = [&](int lx, int ly, int lz) -> float {
    const double dx = lx * stepX - goalX;
    const double dy = ly * stepY - goalY;
    const double dz = lz * stepZ - goalZ;
    return kMinVoxelCost * static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
  };

  // Lazy per-voxel cost cache (-1 = uncomputed).
  std::vector<float> vCost(total, -1.0f);
  auto getCost = [&](std::uint32_t node, int lx, int ly, int lz) -> float {
    float c = vCost[node];
    if (c < 0.0f) {
      c = detail::computeVoxelCost(vol, x0 + lx * stride, y0 + ly * stride, z0 + lz * stride,
                                   stride, huTarget, huMin, huMax);
      vCost[node] = c;
    }
    return c;
  };

  // Precompute 26-connected offsets and their physical mm step lengths.
  struct Neighbor {
    int dx, dy, dz;
    float distMm;
  };
  std::array<Neighbor, 26> nbrs{};
  int ni = 0;
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        if (dx == 0 && dy == 0 && dz == 0) continue;
        const double d = std::sqrt((dx * stepX) * (dx * stepX) + (dy * stepY) * (dy * stepY) +
                                   (dz * stepZ) * (dz * stepZ));
        nbrs[static_cast<std::size_t>(ni++)] = {dx, dy, dz, static_cast<float>(d)};
      }
    }
  }

  constexpr float kInf = std::numeric_limits<float>::infinity();
  constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();
  std::vector<float> gScore(total, kInf);
  std::vector<std::uint32_t> parent(total, kNone);

  struct OpenItem {
    float f;
    std::uint32_t node;
    bool operator>(const OpenItem& o) const { return f > o.f; }
  };
  std::priority_queue<OpenItem, std::vector<OpenItem>, std::greater<OpenItem>> open;

  gScore[startNode] = 0.0f;
  open.push({heuristic(sxIdx, syIdx, szIdx), startNode});

  const std::uint32_t planeStride = static_cast<std::uint32_t>(rx * ry);
  int visited = 0;
  bool reached = false;

  while (!open.empty()) {
    const OpenItem cur = open.top();
    open.pop();
    const std::uint32_t u = cur.node;
    if (u == goalNode) {
      reached = true;
      break;
    }

    const int lz = static_cast<int>(u / planeStride);
    const std::uint32_t rem = u - static_cast<std::uint32_t>(lz) * planeStride;
    const int ly = static_cast<int>(rem / static_cast<std::uint32_t>(rx));
    const int lx = static_cast<int>(rem - static_cast<std::uint32_t>(ly) * rx);

    const float gu = gScore[u];
    if (cur.f > gu + heuristic(lx, ly, lz) + 1e-4f) continue;

    ++visited;
    const float cu = getCost(u, lx, ly, lz);

    for (const Neighbor& nb : nbrs) {
      const int nxL = lx + nb.dx;
      const int nyL = ly + nb.dy;
      const int nzL = lz + nb.dz;
      if (nxL < 0 || nxL >= rx || nyL < 0 || nyL >= ry || nzL < 0 || nzL >= rz) continue;
      const std::uint32_t v = pack(nxL, nyL, nzL);
      const float cv = getCost(v, nxL, nyL, nzL);
      const float candG = gu + nb.distMm * 0.5f * (cu + cv);
      if (candG < gScore[v]) {
        gScore[v] = candG;
        parent[v] = u;
        open.push({candG + heuristic(nxL, nyL, nzL), v});
      }
    }
  }

  res.visitedNodes = visited;
  if (!reached) return res;

  // 4. Reconstruct voxel path in mm.
  std::vector<Vec3> raw;
  std::uint32_t cur = goalNode;
  while (cur != kNone) {
    const int lz = static_cast<int>(cur / planeStride);
    const std::uint32_t rem = cur - static_cast<std::uint32_t>(lz) * planeStride;
    const int ly = static_cast<int>(rem / static_cast<std::uint32_t>(rx));
    const int lx = static_cast<int>(rem - static_cast<std::uint32_t>(ly) * rx);
    raw.push_back({(x0 + lx * stride) * vol.sx, (y0 + ly * stride) * vol.sy,
                   (z0 + lz * stride) * vol.sz});
    if (cur == startNode) break;
    cur = parent[cur];
  }
  std::reverse(raw.begin(), raw.end());
  if (raw.size() >= 2) {
    raw.front() = res.snappedStartMm;
    raw.back() = res.snappedEndMm;
  }

  // 5. Cross-sectional centroid re-centering + Laplacian smoothing + thinning.
  detail::recenterCrossSection(vol, raw, huTarget, huMin, huMax);
  detail::smoothCenterline(raw, 4);
  res.controlPointsMm =
      detail::resampleAndThin(raw, opt.simplifyEpsMm, opt.maxSegmentMm, res.lengthMm);
  res.ok = res.controlPointsMm.size() >= 2;
  return res;
}

}  // namespace pet::vessel
