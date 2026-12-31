#pragma once

// CPR Automatic Vessel Lumen Profiling & Stenosis (NASCET % diameter & % area stenosis).
// Pure C++20, header-only, MSVC-safe.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "volume_grid.hpp"

namespace pet {

struct VesselStation {
  double sMm = 0.0;              // cumulative arc-length along centerline (mm)
  double centerMm[3] = {0.0, 0.0, 0.0};
  double areaMm2 = 0.0;          // lumen cross-sectional area (mm^2)
  double equivDiameterMm = 0.0;  // 2 * sqrt(area / pi)
  double minDiameterMm = 0.0;    // minor-axis diameter (mm)
  double maxDiameterMm = 0.0;    // major-axis diameter (mm)
  double meanHu = 0.0;           // mean lumen HU
  double maxHu = 0.0;            // peak lumen HU (<= maxLumenHu)
  double thresholdHu = 0.0;      // adaptive half-maximum threshold used
  bool valid = false;
};

struct VesselStenosisOptions {
  double stepMm = 1.0;           // sampling interval along centerline (mm)
  double radiusMm = 9.0;         // perpendicular cross-section half-width (mm)
  double gridStepMm = 0.35;      // 2D cross-section pixel pitch (mm)
  double edgeExcludeMm = 4.0;    // exclude start/end margins when locating MLD
  double minLumenHu = 120.0;     // minimum CTA lumen HU floor
  double maxLumenHu = 900.0;     // upper HU cap to exclude dense calcified plaque
  int manualMinStation = -1;     // optional override (-1 = automatic)
  int manualRefStation = -1;     // optional override (-1 = automatic)
};

struct VesselStenosisResult {
  bool ok = false;
  double totalLengthMm = 0.0;
  std::vector<VesselStation> stations;
  int minStationIdx = -1;         // MLD / MLA station index
  int refStationIdx = -1;         // reference station index
  double minDiameterMm = 0.0;     // MLD (mm)
  double refDiameterMm = 0.0;     // D_ref (mm)
  double minAreaMm2 = 0.0;        // MLA (mm^2)
  double refAreaMm2 = 0.0;        // A_ref (mm^2)
  double nascetDiameterPct = 0.0; // clamp((1 - D_min / D_ref) * 100, 0, 100)
  double areaStenosisPct = 0.0;   // clamp((1 - A_min / A_ref) * 100, 0, 100)
};

namespace vessel_stenosis_detail {

using V3 = std::array<double, 3>;

inline V3 add(const V3& a, const V3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
inline V3 sub(const V3& a, const V3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline V3 mul(const V3& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
inline double dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline V3 cross(const V3& a, const V3& b) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
inline double len(const V3& a) { return std::sqrt(dot(a, a)); }
inline V3 norm(const V3& a) {
  const double l = len(a);
  return l > 1e-12 ? mul(a, 1.0 / l) : V3{1.0, 0.0, 0.0};
}

inline bool trilinearVoxelMm(const std::int16_t* voxels, int nx, int ny, int nz,
                             double sx, double sy, double sz,
                             double slope, double intercept,
                             const V3& ptMm, double& outHu) {
  const double fx = ptMm[0] / sx;
  const double fy = ptMm[1] / sy;
  const double fz = ptMm[2] / sz;
  if (fx < 0.0 || fy < 0.0 || fz < 0.0 ||
      fx > static_cast<double>(nx - 1) ||
      fy > static_cast<double>(ny - 1) ||
      fz > static_cast<double>(nz - 1)) {
    return false;
  }
  const int x0 = std::min(static_cast<int>(std::floor(fx)), nx - 2);
  const int y0 = std::min(static_cast<int>(std::floor(fy)), ny - 2);
  const int z0 = std::min(static_cast<int>(std::floor(fz)), nz - 2);
  const double tx = fx - x0;
  const double ty = fy - y0;
  const double tz = fz - z0;

  auto at = [&](int x, int y, int z) -> double {
    return static_cast<double>(
        voxels[(static_cast<std::size_t>(z) * ny + y) * nx + x]);
  };
  const double c00 = at(x0, y0, z0) * (1.0 - tx) + at(x0 + 1, y0, z0) * tx;
  const double c10 = at(x0, y0 + 1, z0) * (1.0 - tx) + at(x0 + 1, y0 + 1, z0) * tx;
  const double c01 = at(x0, y0, z0 + 1) * (1.0 - tx) + at(x0 + 1, y0, z0 + 1) * tx;
  const double c11 = at(x0, y0 + 1, z0 + 1) * (1.0 - tx) + at(x0 + 1, y0 + 1, z0 + 1) * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  outHu = (c0 * (1.0 - tz) + c1 * tz) * slope + intercept;
  return true;
}

template <typename SamplerFn>
inline VesselStenosisResult analyzeWithSampler(SamplerFn&& sampleHu,
                                               const std::vector<V3>& centerlineMm,
                                               const VesselStenosisOptions& opt) {
  VesselStenosisResult res;
  if (centerlineMm.size() < 2) return res;

  // Build cumulative arc-length table for input polyline
  std::vector<double> arc(centerlineMm.size(), 0.0);
  for (std::size_t i = 1; i < centerlineMm.size(); ++i) {
    arc[i] = arc[i - 1] + len(sub(centerlineMm[i], centerlineMm[i - 1]));
  }
  const double totalLen = arc.back();
  if (totalLen < 1.0) return res;
  res.totalLengthMm = totalLen;

  const double stepMm = std::clamp(opt.stepMm, 0.25, 5.0);
  const int nStations = std::max(2, static_cast<int>(std::floor(totalLen / stepMm)) + 1);

  std::vector<V3> pts(static_cast<std::size_t>(nStations));
  std::vector<double> sVals(static_cast<std::size_t>(nStations));
  std::size_t seg = 0;
  for (int i = 0; i < nStations; ++i) {
    const double s = (i == nStations - 1) ? totalLen : std::min(totalLen, i * stepMm);
    sVals[static_cast<std::size_t>(i)] = s;
    while (seg + 2 < centerlineMm.size() && arc[seg + 1] < s) ++seg;
    const double segLen = arc[seg + 1] - arc[seg];
    const double t = segLen > 1e-12 ? std::clamp((s - arc[seg]) / segLen, 0.0, 1.0) : 0.0;
    pts[static_cast<std::size_t>(i)] = add(centerlineMm[seg], mul(sub(centerlineMm[seg + 1], centerlineMm[seg]), t));
  }

  // Parallel-transport (Bishop) orthonormal frames along resampled centerline
  std::vector<V3> T(static_cast<std::size_t>(nStations));
  std::vector<V3> N(static_cast<std::size_t>(nStations));
  std::vector<V3> B(static_cast<std::size_t>(nStations));
  for (int i = 0; i < nStations; ++i) {
    const int i0 = std::max(0, i - 1);
    const int i1 = std::min(nStations - 1, i + 1);
    T[static_cast<std::size_t>(i)] = norm(sub(pts[static_cast<std::size_t>(i1)], pts[static_cast<std::size_t>(i0)]));
  }
  {
    const V3& t0 = T[0];
    const V3 ref = (std::abs(t0[0]) < 0.85) ? V3{1.0, 0.0, 0.0} : V3{0.0, 1.0, 0.0};
    N[0] = norm(sub(ref, mul(t0, dot(ref, t0))));
    B[0] = norm(cross(t0, N[0]));
  }
  for (int i = 1; i < nStations; ++i) {
    const V3& ti = T[static_cast<std::size_t>(i)];
    V3 ni = sub(N[static_cast<std::size_t>(i - 1)], mul(ti, dot(N[static_cast<std::size_t>(i - 1)], ti)));
    if (len(ni) < 1e-9) {
      const V3 ref = (std::abs(ti[0]) < 0.85) ? V3{1.0, 0.0, 0.0} : V3{0.0, 1.0, 0.0};
      ni = sub(ref, mul(ti, dot(ref, ti)));
    }
    N[static_cast<std::size_t>(i)] = norm(ni);
    B[static_cast<std::size_t>(i)] = norm(cross(ti, N[static_cast<std::size_t>(i)]));
  }

  const double gridStep = std::clamp(opt.gridStepMm, 0.15, 1.0);
  const double radiusMm = std::clamp(opt.radiusMm, 3.0, 20.0);
  const int halfGrid = std::max(4, static_cast<int>(std::ceil(radiusMm / gridStep)));
  const int gridDim = 2 * halfGrid + 1;
  const int gridCount = gridDim * gridDim;
  const double pixelArea = gridStep * gridStep;
  constexpr double kPi = 3.14159265358979323846;

  std::vector<double> patchHu(static_cast<std::size_t>(gridCount), -1024.0);
  std::vector<std::uint8_t> patchOk(static_cast<std::size_t>(gridCount), 0);
  std::vector<std::uint8_t> visited(static_cast<std::size_t>(gridCount), 0);
  std::vector<double> ringSamples;
  ringSamples.reserve(static_cast<std::size_t>(gridCount));
  std::vector<int> bfsQueue;
  bfsQueue.reserve(static_cast<std::size_t>(gridCount));

  res.stations.resize(static_cast<std::size_t>(nStations));

  for (int i = 0; i < nStations; ++i) {
    VesselStation& st = res.stations[static_cast<std::size_t>(i)];
    st.sMm = sVals[static_cast<std::size_t>(i)];
    st.centerMm[0] = pts[static_cast<std::size_t>(i)][0];
    st.centerMm[1] = pts[static_cast<std::size_t>(i)][1];
    st.centerMm[2] = pts[static_cast<std::size_t>(i)][2];

    const V3& c = pts[static_cast<std::size_t>(i)];
    const V3& ni = N[static_cast<std::size_t>(i)];
    const V3& bi = B[static_cast<std::size_t>(i)];

    double centerPeakHu = -1e9;
    int bestSeedIdx = -1;
    ringSamples.clear();

    const double innerR2 = 2.5 * 2.5;
    const double ringMinR2 = (0.65 * radiusMm) * (0.65 * radiusMm);
    const double ringMaxR2 = radiusMm * radiusMm;

    for (int gy = 0; gy < gridDim; ++gy) {
      const double vMm = (gy - halfGrid) * gridStep;
      const V3 rowBase = add(c, mul(bi, vMm));
      for (int gx = 0; gx < gridDim; ++gx) {
        const double uMm = (gx - halfGrid) * gridStep;
        const int idx = gy * gridDim + gx;
        const V3 p = add(rowBase, mul(ni, uMm));
        double hu = -1024.0;
        if (sampleHu(p, hu)) {
          patchOk[static_cast<std::size_t>(idx)] = 1;
          patchHu[static_cast<std::size_t>(idx)] = hu;
          const double r2 = uMm * uMm + vMm * vMm;
          if (r2 <= innerR2 && hu <= opt.maxLumenHu && hu > centerPeakHu) {
            centerPeakHu = hu;
            bestSeedIdx = idx;
          }
          if (r2 >= ringMinR2 && r2 <= ringMaxR2 && hu <= opt.maxLumenHu) {
            ringSamples.push_back(hu);
          }
        } else {
          patchOk[static_cast<std::size_t>(idx)] = 0;
          patchHu[static_cast<std::size_t>(idx)] = -1024.0;
        }
      }
    }

    if (bestSeedIdx < 0 || centerPeakHu < opt.minLumenHu) {
      st.valid = false;
      continue;
    }

    // Estimate surrounding soft-tissue wall HU from outer ring 25th percentile
    double wallHu = 40.0;
    if (!ringSamples.empty()) {
      const std::size_t nth = ringSamples.size() / 4;
      std::nth_element(ringSamples.begin(), ringSamples.begin() + static_cast<std::ptrdiff_t>(nth),
                       ringSamples.end());
      wallHu = std::clamp(ringSamples[nth], -150.0, std::min(centerPeakHu - 40.0, 180.0));
    }

    const double thresh = std::clamp(0.5 * (centerPeakHu + wallHu),
                                     opt.minLumenHu,
                                     std::min(centerPeakHu - 5.0, 500.0));
    st.thresholdHu = thresh;

    // Prefer exact center pixel as seed if it meets threshold, else highest-HU pixel in inner disk
    const int centerIdx = halfGrid * gridDim + halfGrid;
    int seedIdx = bestSeedIdx;
    if (patchOk[static_cast<std::size_t>(centerIdx)] != 0 &&
        patchHu[static_cast<std::size_t>(centerIdx)] >= thresh &&
        patchHu[static_cast<std::size_t>(centerIdx)] <= opt.maxLumenHu) {
      seedIdx = centerIdx;
    }

    std::fill(visited.begin(), visited.end(), 0);
    bfsQueue.clear();
    visited[static_cast<std::size_t>(seedIdx)] = 1;
    bfsQueue.push_back(seedIdx);

    double sumHu = 0.0;
    double maxHu = -1e9;
    double sumU = 0.0;
    double sumV = 0.0;

    std::size_t head = 0;
    while (head < bfsQueue.size()) {
      const int cur = bfsQueue[head++];
      const int cy = cur / gridDim;
      const int cx = cur - cy * gridDim;
      const double hu = patchHu[static_cast<std::size_t>(cur)];
      sumHu += hu;
      if (hu > maxHu) maxHu = hu;
      sumU += (cx - halfGrid) * gridStep;
      sumV += (cy - halfGrid) * gridStep;

      auto pushNb = [&](int nx, int ny) {
        const int nb = ny * gridDim + nx;
        if (visited[static_cast<std::size_t>(nb)] != 0) return;
        if (patchOk[static_cast<std::size_t>(nb)] == 0) return;
        const double nhu = patchHu[static_cast<std::size_t>(nb)];
        if (nhu >= thresh && nhu <= opt.maxLumenHu) {
          visited[static_cast<std::size_t>(nb)] = 1;
          bfsQueue.push_back(nb);
        }
      };
      if (cx > 0) pushNb(cx - 1, cy);
      if (cx + 1 < gridDim) pushNb(cx + 1, cy);
      if (cy > 0) pushNb(cx, cy - 1);
      if (cy + 1 < gridDim) pushNb(cx, cy + 1);
    }

    const int count = static_cast<int>(bfsQueue.size());
    if (count <= 0) {
      st.valid = false;
      continue;
    }

    st.areaMm2 = count * pixelArea;
    st.equivDiameterMm = 2.0 * std::sqrt(st.areaMm2 / kPi);
    st.meanHu = sumHu / count;
    st.maxHu = maxHu;

    // Principal-axis diameters from 2D lumen covariance matrix
    const double meanU = sumU / count;
    const double meanV = sumV / count;
    double cxx = 0.0, cyy = 0.0, cxy = 0.0;
    for (int cur : bfsQueue) {
      const int cy = cur / gridDim;
      const int cx = cur - cy * gridDim;
      const double du = (cx - halfGrid) * gridStep - meanU;
      const double dv = (cy - halfGrid) * gridStep - meanV;
      cxx += du * du;
      cyy += dv * dv;
      cxy += du * dv;
    }
    cxx /= count;
    cyy /= count;
    cxy /= count;
    // Add pixel variance (gridStep^2 / 12) for discrete grid accuracy
    const double pixVar = (gridStep * gridStep) / 12.0;
    cxx += pixVar;
    cyy += pixVar;
    const double tr = cxx + cyy;
    const double disc = std::sqrt(std::max(0.0, (cxx - cyy) * (cxx - cyy) + 4.0 * cxy * cxy));
    const double lamMax = std::max(0.0, 0.5 * (tr + disc));
    const double lamMin = std::max(0.0, 0.5 * (tr - disc));
    st.maxDiameterMm = std::max(gridStep, 4.0 * std::sqrt(lamMax));
    st.minDiameterMm = std::max(gridStep, 4.0 * std::sqrt(lamMin));
    st.valid = true;
  }

  // Collect valid interior stations (excluding start/end margin)
  const double marginMm = std::min(opt.edgeExcludeMm, totalLen * 0.15);
  std::vector<int> interiorValid;
  std::vector<int> allValid;
  for (int i = 0; i < nStations; ++i) {
    const auto& st = res.stations[static_cast<std::size_t>(i)];
    if (!st.valid) continue;
    allValid.push_back(i);
    if (st.sMm >= marginMm && st.sMm <= totalLen - marginMm) {
      interiorValid.push_back(i);
    }
  }
  const std::vector<int>& pool = interiorValid.empty() ? allValid : interiorValid;
  if (pool.empty()) return res;

  // Locate MLD station
  if (opt.manualMinStation >= 0 && opt.manualMinStation < nStations &&
      res.stations[static_cast<std::size_t>(opt.manualMinStation)].valid) {
    res.minStationIdx = opt.manualMinStation;
  } else {
    int bestMin = pool[0];
    for (int idx : pool) {
      if (res.stations[static_cast<std::size_t>(idx)].equivDiameterMm <
          res.stations[static_cast<std::size_t>(bestMin)].equivDiameterMm) {
        bestMin = idx;
      }
    }
    res.minStationIdx = bestMin;
  }

  // Locate Reference station (85th percentile diameter outside the narrowed zone)
  if (opt.manualRefStation >= 0 && opt.manualRefStation < nStations &&
      res.stations[static_cast<std::size_t>(opt.manualRefStation)].valid) {
    res.refStationIdx = opt.manualRefStation;
  } else {
    const double minS = res.stations[static_cast<std::size_t>(res.minStationIdx)].sMm;
    std::vector<int> refCandidates;
    for (int idx : pool) {
      if (std::abs(res.stations[static_cast<std::size_t>(idx)].sMm - minS) >= 3.0) {
        refCandidates.push_back(idx);
      }
    }
    if (refCandidates.empty()) refCandidates = pool;
    std::sort(refCandidates.begin(), refCandidates.end(), [&](int a, int b) {
      return res.stations[static_cast<std::size_t>(a)].equivDiameterMm <
             res.stations[static_cast<std::size_t>(b)].equivDiameterMm;
    });
    const std::size_t p85 =
        std::min(refCandidates.size() - 1,
                 static_cast<std::size_t>(std::floor(0.85 * static_cast<double>(refCandidates.size() - 1))));
    res.refStationIdx = refCandidates[p85];
  }

  const auto& minSt = res.stations[static_cast<std::size_t>(res.minStationIdx)];
  const auto& refSt = res.stations[static_cast<std::size_t>(res.refStationIdx)];
  res.minDiameterMm = minSt.equivDiameterMm;
  res.minAreaMm2 = minSt.areaMm2;
  res.refDiameterMm = refSt.equivDiameterMm;
  res.refAreaMm2 = refSt.areaMm2;
  res.nascetDiameterPct =
      res.refDiameterMm > 1e-6
          ? std::clamp((1.0 - res.minDiameterMm / res.refDiameterMm) * 100.0, 0.0, 100.0)
          : 0.0;
  res.areaStenosisPct =
      res.refAreaMm2 > 1e-6
          ? std::clamp((1.0 - res.minAreaMm2 / res.refAreaMm2) * 100.0, 0.0, 100.0)
          : 0.0;
  res.ok = true;
  return res;
}

}  // namespace vessel_stenosis_detail

// Analyze stenosis on a pet::VolumeGrid with centerline in DICOM LPS physical mm.
inline VesselStenosisResult analyzeVesselStenosis(
    const VolumeGrid& vol,
    const std::vector<std::array<double, 3>>& centerlineMm,
    const VesselStenosisOptions& opt = {}) {
  if (vol.empty()) return {};
  auto sampler = [&](const std::array<double, 3>& ptMm, double& hu) -> bool {
    return sampleVolumeMm(vol, ptMm.data(), hu);
  };
  return vessel_stenosis_detail::analyzeWithSampler(sampler, centerlineMm, opt);
}

// Analyze stenosis on a raw volume buffer with centerline in voxel-mm coordinates (ix*sx, iy*sy, iz*sz).
inline VesselStenosisResult analyzeVesselStenosisVoxelMm(
    const std::int16_t* voxels, int nx, int ny, int nz,
    double sx, double sy, double sz,
    double slope, double intercept,
    const std::vector<std::array<double, 3>>& centerlineVoxelMm,
    const VesselStenosisOptions& opt = {}) {
  if (!voxels || nx < 2 || ny < 2 || nz < 2 || sx <= 0.0 || sy <= 0.0 || sz <= 0.0) return {};
  auto sampler = [&](const std::array<double, 3>& ptMm, double& hu) -> bool {
    return vessel_stenosis_detail::trilinearVoxelMm(voxels, nx, ny, nz, sx, sy, sz, slope,
                                                    intercept, ptMm, hu);
  };
  return vessel_stenosis_detail::analyzeWithSampler(sampler, centerlineVoxelMm, opt);
}

}  // namespace pet
