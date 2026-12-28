#pragma once
// Нативный математический движок интерактивного просмотра DynPET:
// 1. Мгновенная выборка TAC-кривой в любом вокселе по 3D LPS-координате.
// 2. Живой пересчёт значимых вокселей, 3D-связных кластеров, классов кривых
//    (Тип I рост / Тип II плато / Тип III вымывание), BTV и PERCIST/EANM-метрик
//    при изменении порогов TBR, SULmax, ΔTBR, мин. кластера, окна анализа и метрики.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <queue>
#include <string>
#include <vector>

#include "nifti.hpp"

namespace pet::dynpet {

struct Thresholds {
  double tbrThreshold = 2.0;
  double sulThreshold = 2.0;
  double deltaTbr = 0.3;
  int minClusterSize = 45;
  double sigTimeFrom = 0.0;
  int maskMetric = 0;   // 0 = peak (сфера 1 см³), 1 = voxel (воксель)
  int curveMetric = 0;  // 0 = tbrmax, 1 = tbrpeak, 2 = sulmax
};

struct VoxelTac {
  bool valid = false;
  bool inBrain = true;
  int ijk[3] = {0, 0, 0};
  double lps[3] = {0.0, 0.0, 0.0};
  std::vector<double> tacTbr;
  std::vector<double> tacPeak;
  std::vector<double> tacSul;
  double tbrMax = 0.0;
  double tbrPeak = 0.0;
  double sulMax = 0.0;
  double slope = 0.0;       // TBR/мин (или SUL/мин)
  double slopePctPerH = 0.0;
  double slopeIntercept = 0.0;
  double slopeStartMin = 0.0;
  double slopeEndMin = 0.0;
  double deltaTbr = 0.0;
  double ttpMin = 0.0;
  int klass = 0;            // 1 = rising, 2 = falling, 3 = plateau
};

struct ClusterResult {
  std::string id;
  std::string label;
  std::string klass;       // "falling" / "plateau" / "rising"
  std::string classShort;  // "Вымывание" / "Плато" / "Рост"
  int classId = 0;         // 1=rising, 2=falling, 3=plateau
  int nVoxels = 0;
  double volumeMl = 0.0;
  double tbrMax = 0.0;
  double tbrPeak = 0.0;
  double tbrMean = 0.0;
  double sulMax = 0.0;
  double ttpMin = 0.0;
  double slopeTbrPerMin = 0.0;
  double slopePctPerH = 0.0;
  double deltaTbr = 0.0;
  double slopeIntercept = 0.0;
  double slopeStartMin = 0.0;
  double slopeEndMin = 0.0;
  double centerLps[3] = {0.0, 0.0, 0.0};
  int peakIjk[3] = {0, 0, 0};
  std::vector<double> tacTbrMean;
  std::vector<double> tacTbrMax;
  std::vector<double> tacSulMean;
};

struct RecomputeResult {
  bool ok = false;
  int dim[3] = {0, 0, 0};
  std::vector<std::uint8_t> classMask;  // 0=none, 1=rising, 2=falling, 3=plateau
  int nSignificant = 0;
  int nClustersTotal = 0;
  double voxelVolumeMl = 0.0;
  double btvMl = 0.0;
  int nRising = 0;
  int nFalling = 0;
  int nPlateau = 0;
  double btvRisingMl = 0.0;
  double btvFallingMl = 0.0;
  double btvPlateauMl = 0.0;
  double tbrMax = 0.0;
  double tbrPeak = 0.0;
  double sulPeak = 0.0;
  double top10Mean = 0.0;
  double peakTimeMin = 0.0;
  bool hasPeakTime = false;
  bool hasPeakLps = false;
  double peakLps[3] = {0.0, 0.0, 0.0};
  std::string dominantClass = "none";
  std::vector<ClusterResult> clusters;
};

struct LiveVolumes {
  NiftiVolume tbr4d;       // 4D (X,Y,Z,T), LPS affine
  NiftiVolume brainMask;   // 3D uint8/float, LPS affine
  NiftiVolume mapTbrmax;   // 3D, LPS affine
  NiftiVolume mapTbrpeak;  // 3D, LPS affine
  NiftiVolume mapSulmax;   // 3D, LPS affine
  NiftiVolume mapSlope;    // 3D, LPS affine

  std::vector<double> timePointsMin;
  std::vector<double> bgSulMean;
  bool hasSul = true;
  double peakVolumeMl = 1.0;
  double timeSpanMin = 40.0;

  std::vector<std::array<int, 3>> sphereOffsets;

  const NiftiVolume* refVolume() const {
    if (tbr4d.valid()) return &tbr4d;
    if (mapTbrmax.valid()) return &mapTbrmax;
    if (mapTbrpeak.valid()) return &mapTbrpeak;
    if (mapSulmax.valid()) return &mapSulmax;
    if (mapSlope.valid()) return &mapSlope;
    return nullptr;
  }

  bool canRecompute() const {
    return refVolume() != nullptr && (tbr4d.valid() || mapTbrmax.valid() || mapTbrpeak.valid());
  }

  void buildSphereKernel() {
    sphereOffsets.clear();
    const NiftiVolume* ref = refVolume();
    if (!ref) return;
    const double volMm3 = std::max(0.05, peakVolumeMl) * 1000.0;
    const double radiusMm = std::cbrt(3.0 * volMm3 / (4.0 * 3.14159265358979323846));
    const double sx = std::max(0.1, static_cast<double>(std::fabs(ref->spacing[0])));
    const double sy = std::max(0.1, static_cast<double>(std::fabs(ref->spacing[1])));
    const double sz = std::max(0.1, static_cast<double>(std::fabs(ref->spacing[2])));
    const int rx = std::min(12, static_cast<int>(std::floor(radiusMm / sx)));
    const int ry = std::min(12, static_cast<int>(std::floor(radiusMm / sy)));
    const int rz = std::min(12, static_cast<int>(std::floor(radiusMm / sz)));
    const double r2 = radiusMm * radiusMm + 1e-6;
    for (int dz = -rz; dz <= rz; ++dz) {
      for (int dy = -ry; dy <= ry; ++dy) {
        for (int dx = -rx; dx <= rx; ++dx) {
          const double d2 = (dx * sx) * (dx * sx) + (dy * sy) * (dy * sy) + (dz * sz) * (dz * sz);
          if (d2 <= r2) sphereOffsets.push_back({dx, dy, dz});
        }
      }
    }
    if (sphereOffsets.empty()) sphereOffsets.push_back({0, 0, 0});
  }
};

inline bool lpsToVoxelIndex(const NiftiVolume& vol, const double mm[3], double outIdx[3]) {
  if (!vol.valid()) return false;
  // mm = origin + M * idx, где столбец a матрицы M = direction[a] * spacing[a]
  double M[3][3];
  for (int c = 0; c < 3; ++c) {
    for (int a = 0; a < 3; ++a) {
      M[c][a] = static_cast<double>(vol.direction[a][c]) * static_cast<double>(vol.spacing[a]);
    }
  }
  const double det =
      M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) -
      M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
      M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
  if (std::fabs(det) < 1e-12) return false;
  const double invDet = 1.0 / det;
  double inv[3][3];
  inv[0][0] = (M[1][1] * M[2][2] - M[1][2] * M[2][1]) * invDet;
  inv[0][1] = (M[0][2] * M[2][1] - M[0][1] * M[2][2]) * invDet;
  inv[0][2] = (M[0][1] * M[1][2] - M[0][2] * M[1][1]) * invDet;
  inv[1][0] = (M[1][2] * M[2][0] - M[1][0] * M[2][2]) * invDet;
  inv[1][1] = (M[0][0] * M[2][2] - M[0][2] * M[2][0]) * invDet;
  inv[1][2] = (M[0][2] * M[1][0] - M[0][0] * M[1][2]) * invDet;
  inv[2][0] = (M[1][0] * M[2][1] - M[1][1] * M[2][0]) * invDet;
  inv[2][1] = (M[0][1] * M[2][0] - M[0][0] * M[2][1]) * invDet;
  inv[2][2] = (M[0][0] * M[1][1] - M[0][1] * M[1][0]) * invDet;

  const double d[3] = {
      mm[0] - static_cast<double>(vol.origin[0]),
      mm[1] - static_cast<double>(vol.origin[1]),
      mm[2] - static_cast<double>(vol.origin[2]),
  };
  for (int a = 0; a < 3; ++a) {
    outIdx[a] = inv[a][0] * d[0] + inv[a][1] * d[1] + inv[a][2] * d[2];
  }
  return true;
}

inline void voxelIndexToLps(const NiftiVolume& vol, int i, int j, int k, double outMm[3]) {
  const double idx[3] = {static_cast<double>(i), static_cast<double>(j), static_cast<double>(k)};
  for (int c = 0; c < 3; ++c) {
    double v = static_cast<double>(vol.origin[c]);
    for (int a = 0; a < 3; ++a) {
      v += static_cast<double>(vol.direction[a][c]) * static_cast<double>(vol.spacing[a]) * idx[a];
    }
    outMm[c] = v;
  }
}

inline std::vector<int> activeFramesFor(const std::vector<double>& times, double sigTimeFrom) {
  std::vector<int> frames;
  const int n = static_cast<int>(times.size());
  for (int t = 0; t < n; ++t) {
    if (times[static_cast<std::size_t>(t)] >= sigTimeFrom - 1e-6) frames.push_back(t);
  }
  if (frames.size() < 2) {
    frames.clear();
    for (int t = 0; t < n; ++t) frames.push_back(t);
  }
  return frames;
}

inline void fitLinearOls(const std::vector<double>& times, const std::vector<double>& vals,
                         const std::vector<int>& frames, double& slope, double& intercept,
                         double& delta, double& pctPerH, double& startMin, double& endMin) {
  slope = 0.0;
  intercept = 0.0;
  delta = 0.0;
  pctPerH = 0.0;
  startMin = 0.0;
  endMin = 0.0;
  if (frames.size() < 2) return;
  double sumT = 0.0, sumY = 0.0;
  int cnt = 0;
  for (int f : frames) {
    if (f < 0 || static_cast<std::size_t>(f) >= times.size() ||
        static_cast<std::size_t>(f) >= vals.size()) continue;
    sumT += times[static_cast<std::size_t>(f)];
    sumY += vals[static_cast<std::size_t>(f)];
    ++cnt;
  }
  if (cnt < 2) return;
  const double meanT = sumT / cnt;
  const double meanY = sumY / cnt;
  double num = 0.0, den = 0.0;
  for (int f : frames) {
    if (f < 0 || static_cast<std::size_t>(f) >= times.size() ||
        static_cast<std::size_t>(f) >= vals.size()) continue;
    const double dt = times[static_cast<std::size_t>(f)] - meanT;
    num += dt * (vals[static_cast<std::size_t>(f)] - meanY);
    den += dt * dt;
  }
  if (den > 1e-12) slope = num / den;
  intercept = meanY - slope * meanT;
  startMin = times[static_cast<std::size_t>(frames.front())];
  endMin = times[static_cast<std::size_t>(frames.back())];
  delta = slope * (endMin - startMin);
  if (std::fabs(meanY) > 1e-6) pctPerH = (slope / meanY) * 60.0 * 100.0;
}

inline double sphereMeanAtFrame(const NiftiVolume& vol4d, int frame, int x, int y, int z,
                                const std::vector<std::array<int, 3>>& offsets) {
  const int nx = vol4d.dim[0], ny = vol4d.dim[1], nz = vol4d.dim[2];
  const std::size_t stride = vol4d.voxelCount();
  const float* base = vol4d.values.data() + static_cast<std::size_t>(frame) * stride;
  double sum = 0.0;
  int cnt = 0;
  for (const auto& off : offsets) {
    const int xi = x + off[0];
    const int yi = y + off[1];
    const int zi = z + off[2];
    if (xi < 0 || xi >= nx || yi < 0 || yi >= ny || zi < 0 || zi >= nz) continue;
    const std::size_t idx = (static_cast<std::size_t>(zi) * static_cast<std::size_t>(ny) +
                             static_cast<std::size_t>(yi)) *
                                static_cast<std::size_t>(nx) +
                            static_cast<std::size_t>(xi);
    sum += static_cast<double>(base[idx]);
    ++cnt;
  }
  return cnt > 0 ? (sum / cnt) : 0.0;
}

inline VoxelTac sampleVoxelTacAtLps(const LiveVolumes& lv, const double lps[3],
                                    const Thresholds& thr) {
  VoxelTac out;
  const NiftiVolume* ref = lv.refVolume();
  if (!ref) return out;

  double fidx[3] = {0.0, 0.0, 0.0};
  if (!lpsToVoxelIndex(*ref, lps, fidx)) return out;
  const int ix = static_cast<int>(std::llround(fidx[0]));
  const int iy = static_cast<int>(std::llround(fidx[1]));
  const int iz = static_cast<int>(std::llround(fidx[2]));
  if (ix < 0 || ix >= ref->dim[0] || iy < 0 || iy >= ref->dim[1] || iz < 0 || iz >= ref->dim[2]) {
    return out;
  }

  out.valid = true;
  out.ijk[0] = ix;
  out.ijk[1] = iy;
  out.ijk[2] = iz;
  voxelIndexToLps(*ref, ix, iy, iz, out.lps);

  const std::size_t voxIdx =
      (static_cast<std::size_t>(iz) * static_cast<std::size_t>(ref->dim[1]) +
       static_cast<std::size_t>(iy)) *
          static_cast<std::size_t>(ref->dim[0]) +
      static_cast<std::size_t>(ix);

  if (lv.brainMask.valid() && lv.brainMask.voxelCount() == ref->voxelCount()) {
    out.inBrain = lv.brainMask.values[voxIdx] > 0.5f;
  }
  if (lv.mapTbrmax.valid() && lv.mapTbrmax.voxelCount() == ref->voxelCount()) {
    out.tbrMax = static_cast<double>(lv.mapTbrmax.values[voxIdx]);
  }
  if (lv.mapTbrpeak.valid() && lv.mapTbrpeak.voxelCount() == ref->voxelCount()) {
    out.tbrPeak = static_cast<double>(lv.mapTbrpeak.values[voxIdx]);
  }
  if (lv.mapSulmax.valid() && lv.mapSulmax.voxelCount() == ref->voxelCount()) {
    out.sulMax = static_cast<double>(lv.mapSulmax.values[voxIdx]);
  }

  const int nFrames = lv.tbr4d.valid() ? lv.tbr4d.frames : 0;
  const std::size_t stride = ref->voxelCount();
  if (nFrames > 0) {
    out.tacTbr.resize(static_cast<std::size_t>(nFrames), 0.0);
    out.tacPeak.resize(static_cast<std::size_t>(nFrames), 0.0);
    if (lv.bgSulMean.size() == static_cast<std::size_t>(nFrames)) {
      out.tacSul.resize(static_cast<std::size_t>(nFrames), 0.0);
    }
    for (int f = 0; f < nFrames; ++f) {
      const double tv = static_cast<double>(lv.tbr4d.values[static_cast<std::size_t>(f) * stride + voxIdx]);
      out.tacTbr[static_cast<std::size_t>(f)] = tv;
      out.tacPeak[static_cast<std::size_t>(f)] =
          sphereMeanAtFrame(lv.tbr4d, f, ix, iy, iz, lv.sphereOffsets);
      if (!out.tacSul.empty()) {
        out.tacSul[static_cast<std::size_t>(f)] = tv * lv.bgSulMean[static_cast<std::size_t>(f)];
      }
    }
    const std::vector<int> frames = activeFramesFor(lv.timePointsMin, thr.sigTimeFrom);
    double bestTbr = -1e18;
    double bestPeak = -1e18;
    double bestTtp = 0.0;
    for (int f : frames) {
      if (f < 0 || f >= nFrames) continue;
      const double tv = out.tacTbr[static_cast<std::size_t>(f)];
      const double pv = out.tacPeak[static_cast<std::size_t>(f)];
      if (tv > bestTbr) {
        bestTbr = tv;
        if (static_cast<std::size_t>(f) < lv.timePointsMin.size()) {
          bestTtp = lv.timePointsMin[static_cast<std::size_t>(f)];
        }
      }
      if (pv > bestPeak) bestPeak = pv;
    }
    if (bestTbr > -1e17) out.tbrMax = bestTbr;
    if (bestPeak > -1e17) out.tbrPeak = bestPeak;
    out.ttpMin = bestTtp;

    const std::vector<double>& curve =
        (thr.curveMetric == 1 && !out.tacPeak.empty())
            ? out.tacPeak
            : ((thr.curveMetric == 2 && !out.tacSul.empty()) ? out.tacSul : out.tacTbr);
    fitLinearOls(lv.timePointsMin, curve, frames, out.slope, out.slopeIntercept, out.deltaTbr,
                 out.slopePctPerH, out.slopeStartMin, out.slopeEndMin);
  } else if (lv.mapSlope.valid() && lv.mapSlope.voxelCount() == ref->voxelCount()) {
    out.slope = static_cast<double>(lv.mapSlope.values[voxIdx]);
  }

  const double span = std::max(lv.timeSpanMin, 1e-6);
  const double slopeThr = thr.deltaTbr / span;
  if (out.slope > slopeThr) out.klass = 1;
  else if (out.slope < -slopeThr) out.klass = 2;
  else out.klass = 3;

  return out;
}

inline RecomputeResult recomputeClusters(const LiveVolumes& lv, const Thresholds& thr) {
  RecomputeResult res;
  const NiftiVolume* ref = lv.refVolume();
  if (!ref) return res;

  const int nx = ref->dim[0], ny = ref->dim[1], nz = ref->dim[2];
  const std::size_t nVox = ref->voxelCount();
  res.ok = true;
  res.dim[0] = nx;
  res.dim[1] = ny;
  res.dim[2] = nz;
  res.voxelVolumeMl = ref->voxelMm3() / 1000.0;
  res.classMask.assign(nVox, 0u);

  const bool has4d = lv.tbr4d.valid() && lv.tbr4d.voxelCount() == nVox &&
                     lv.timePointsMin.size() == static_cast<std::size_t>(lv.tbr4d.frames);
  const bool hasBrain = lv.brainMask.valid() && lv.brainMask.voxelCount() == nVox;
  const bool hasSulMap = lv.hasSul && lv.mapSulmax.valid() && lv.mapSulmax.voxelCount() == nVox;
  const bool hasPeakMap = lv.mapTbrpeak.valid() && lv.mapTbrpeak.voxelCount() == nVox;
  const bool hasMaxMap = lv.mapTbrmax.valid() && lv.mapTbrmax.voxelCount() == nVox;
  const bool hasSlopeMap = lv.mapSlope.valid() && lv.mapSlope.voxelCount() == nVox;
  const bool hasBgSul = has4d && lv.bgSulMean.size() == static_cast<std::size_t>(lv.tbr4d.frames);

  const std::vector<int> frames = activeFramesFor(lv.timePointsMin, thr.sigTimeFrom);
  double meanT = 0.0, varT = 0.0;
  if (has4d && frames.size() >= 2) {
    for (int f : frames) meanT += lv.timePointsMin[static_cast<std::size_t>(f)];
    meanT /= static_cast<double>(frames.size());
    for (int f : frames) {
      const double dt = lv.timePointsMin[static_cast<std::size_t>(f)] - meanT;
      varT += dt * dt;
    }
  }

  // 1. Маска значимых вокселей sig и оценка наклона/класса на значимых вокселях
  std::vector<std::uint8_t> sig(nVox, 0u);
  std::vector<float> sigTbrMax;
  sigTbrMax.reserve(4096);

  const double span = std::max(lv.timeSpanMin, 1e-6);
  const double slopeThr = thr.deltaTbr / span;

  for (std::size_t v = 0; v < nVox; ++v) {
    if (hasBrain && lv.brainMask.values[v] <= 0.5f) continue;
    if (hasSulMap && static_cast<double>(lv.mapSulmax.values[v]) <= thr.sulThreshold) continue;

    double vTbrMax = hasMaxMap ? static_cast<double>(lv.mapTbrmax.values[v]) : 0.0;
    if (has4d && !frames.empty()) {
      double m = -1e18;
      for (int f : frames) {
        const double tv = static_cast<double>(lv.tbr4d.values[static_cast<std::size_t>(f) * nVox + v]);
        if (tv > m) m = tv;
      }
      if (m > -1e17) vTbrMax = m;
    }

    bool tbrOk = false;
    if (thr.maskMetric == 0 && hasPeakMap) {
      tbrOk = static_cast<double>(lv.mapTbrpeak.values[v]) > thr.tbrThreshold;
    } else {
      tbrOk = vTbrMax > thr.tbrThreshold;
    }
    if (!tbrOk) continue;

    sig[v] = 1u;
    sigTbrMax.push_back(static_cast<float>(vTbrMax));

    double sl = hasSlopeMap ? static_cast<double>(lv.mapSlope.values[v]) : 0.0;
    if (has4d && frames.size() >= 2 && varT > 1e-12) {
      if (thr.curveMetric == 1 && !lv.sphereOffsets.empty()) {
        const int z = static_cast<int>(v / (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny)));
        const std::size_t rem = v % (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny));
        const int y = static_cast<int>(rem / static_cast<std::size_t>(nx));
        const int x = static_cast<int>(rem % static_cast<std::size_t>(nx));
        double sumY = 0.0;
        std::vector<double> ys;
        ys.reserve(frames.size());
        for (int f : frames) {
          const double pv = sphereMeanAtFrame(lv.tbr4d, f, x, y, z, lv.sphereOffsets);
          ys.push_back(pv);
          sumY += pv;
        }
        const double meanY = sumY / static_cast<double>(frames.size());
        double num = 0.0;
        for (std::size_t fi = 0; fi < frames.size(); ++fi) {
          num += (lv.timePointsMin[static_cast<std::size_t>(frames[fi])] - meanT) * (ys[fi] - meanY);
        }
        sl = num / varT;
      } else {
        double sumY = 0.0;
        for (int f : frames) {
          double yv = static_cast<double>(lv.tbr4d.values[static_cast<std::size_t>(f) * nVox + v]);
          if (thr.curveMetric == 2 && hasBgSul) yv *= lv.bgSulMean[static_cast<std::size_t>(f)];
          sumY += yv;
        }
        const double meanY = sumY / static_cast<double>(frames.size());
        double num = 0.0;
        for (int f : frames) {
          double yv = static_cast<double>(lv.tbr4d.values[static_cast<std::size_t>(f) * nVox + v]);
          if (thr.curveMetric == 2 && hasBgSul) yv *= lv.bgSulMean[static_cast<std::size_t>(f)];
          num += (lv.timePointsMin[static_cast<std::size_t>(f)] - meanT) * (yv - meanY);
        }
        sl = num / varT;
      }
    }

    if (sl > slopeThr) res.classMask[v] = 1u;
    else if (sl < -slopeThr) res.classMask[v] = 2u;
    else res.classMask[v] = 3u;
  }

  // 2. 3D 18-связные компоненты (как scipy.ndimage.generate_binary_structure(3, 2))
  static constexpr int kOff18[18][3] = {
      {1, 0, 0},  {-1, 0, 0}, {0, 1, 0},  {0, -1, 0}, {0, 0, 1},  {0, 0, -1},
      {1, 1, 0},  {1, -1, 0}, {-1, 1, 0}, {-1, -1, 0},
      {1, 0, 1},  {1, 0, -1}, {-1, 0, 1}, {-1, 0, -1},
      {0, 1, 1},  {0, 1, -1}, {0, -1, 1}, {0, -1, -1},
  };

  std::vector<int> compId(nVox, 0);
  std::vector<std::vector<std::size_t>> components;
  std::queue<std::size_t> q;

  for (std::size_t v = 0; v < nVox; ++v) {
    if (res.classMask[v] == 0u || compId[v] != 0) continue;
    const int cid = static_cast<int>(components.size()) + 1;
    std::vector<std::size_t> members;
    compId[v] = cid;
    q.push(v);
    while (!q.empty()) {
      const std::size_t cur = q.front();
      q.pop();
      members.push_back(cur);
      const int z = static_cast<int>(cur / (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny)));
      const std::size_t rem = cur % (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny));
      const int y = static_cast<int>(rem / static_cast<std::size_t>(nx));
      const int x = static_cast<int>(rem % static_cast<std::size_t>(nx));
      for (const auto& d : kOff18) {
        const int xn = x + d[0], yn = y + d[1], zn = z + d[2];
        if (xn < 0 || xn >= nx || yn < 0 || yn >= ny || zn < 0 || zn >= nz) continue;
        const std::size_t nv =
            (static_cast<std::size_t>(zn) * static_cast<std::size_t>(ny) +
             static_cast<std::size_t>(yn)) *
                static_cast<std::size_t>(nx) +
            static_cast<std::size_t>(xn);
        if (res.classMask[nv] != 0u && compId[nv] == 0) {
          compId[nv] = cid;
          q.push(nv);
        }
      }
    }
    if (static_cast<int>(members.size()) < std::max(0, thr.minClusterSize)) {
      for (std::size_t mv : members) res.classMask[mv] = 0u;
    } else {
      components.push_back(std::move(members));
    }
  }

  // 3. Глобальная статистика по прошедшим фильтр кластерам
  double globalTbrMax = 0.0;
  double globalTbrPeak = 0.0;
  double globalSulPeak = 0.0;
  double globalPeakTime = 0.0;
  bool hasGlobalPeakTime = false;
  std::size_t globalPeakVox = 0;
  bool hasGlobalPeakVox = false;
  std::vector<float> keptTbrMax;

  for (std::size_t v = 0; v < nVox; ++v) {
    const std::uint8_t c = res.classMask[v];
    if (c == 0u) continue;
    ++res.nSignificant;
    if (c == 1u) ++res.nRising;
    else if (c == 2u) ++res.nFalling;
    else if (c == 3u) ++res.nPlateau;

    double vm = hasMaxMap ? static_cast<double>(lv.mapTbrmax.values[v]) : 0.0;
    if (has4d && !frames.empty()) {
      double m = -1e18;
      for (int f : frames) {
        const double tv = static_cast<double>(lv.tbr4d.values[static_cast<std::size_t>(f) * nVox + v]);
        if (tv > m) m = tv;
      }
      if (m > -1e17) vm = m;
    }
    keptTbrMax.push_back(static_cast<float>(vm));
    if (vm > globalTbrMax) globalTbrMax = vm;

    const double vp = hasPeakMap ? static_cast<double>(lv.mapTbrpeak.values[v]) : vm;
    if (vp > globalTbrPeak) {
      globalTbrPeak = vp;
      globalPeakVox = v;
      hasGlobalPeakVox = true;
    }
  }

  if (!keptTbrMax.empty()) {
    std::sort(keptTbrMax.begin(), keptTbrMax.end(), std::greater<float>());
    const std::size_t topN = std::max<std::size_t>(1, keptTbrMax.size() / 10);
    double sumTop = 0.0;
    for (std::size_t i = 0; i < topN; ++i) sumTop += keptTbrMax[i];
    res.top10Mean = sumTop / static_cast<double>(topN);
  }

  if (hasGlobalPeakVox) {
    const int z = static_cast<int>(globalPeakVox / (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny)));
    const std::size_t rem = globalPeakVox % (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny));
    const int y = static_cast<int>(rem / static_cast<std::size_t>(nx));
    const int x = static_cast<int>(rem % static_cast<std::size_t>(nx));
    voxelIndexToLps(*ref, x, y, z, res.peakLps);
    res.hasPeakLps = true;
    if (has4d && !frames.empty()) {
      double bestP = -1e18;
      int bestF = frames.front();
      for (int f : frames) {
        const double pv = sphereMeanAtFrame(lv.tbr4d, f, x, y, z, lv.sphereOffsets);
        if (pv > bestP) {
          bestP = pv;
          bestF = f;
        }
      }
      if (bestP > -1e17) {
        globalTbrPeak = bestP;
        globalPeakTime = lv.timePointsMin[static_cast<std::size_t>(bestF)];
        hasGlobalPeakTime = true;
        if (hasBgSul) {
          globalSulPeak = bestP * lv.bgSulMean[static_cast<std::size_t>(bestF)];
        }
      }
    } else if (hasSulMap) {
      globalSulPeak = static_cast<double>(lv.mapSulmax.values[globalPeakVox]);
    }
  }

  res.nClustersTotal = static_cast<int>(components.size());
  res.btvMl = res.nSignificant * res.voxelVolumeMl;
  res.btvRisingMl = res.nRising * res.voxelVolumeMl;
  res.btvFallingMl = res.nFalling * res.voxelVolumeMl;
  res.btvPlateauMl = res.nPlateau * res.voxelVolumeMl;
  res.tbrMax = globalTbrMax;
  res.tbrPeak = globalTbrPeak;
  res.sulPeak = globalSulPeak;
  res.peakTimeMin = globalPeakTime;
  res.hasPeakTime = hasGlobalPeakTime;

  if (res.nSignificant == 0) res.dominantClass = "none";
  else if (res.nFalling >= res.nPlateau && res.nFalling >= res.nRising) res.dominantClass = "falling";
  else if (res.nPlateau >= res.nRising) res.dominantClass = "plateau";
  else res.dominantClass = "rising";

  // 4. Детальные метрики и TAC для каждого кластера (топ-8)
  std::vector<ClusterResult> rawClusters;
  rawClusters.reserve(components.size());
  const int nFrames = has4d ? lv.tbr4d.frames : 0;

  for (const auto& members : components) {
    ClusterResult cr;
    cr.nVoxels = static_cast<int>(members.size());
    cr.volumeMl = cr.nVoxels * res.voxelVolumeMl;

    int cRise = 0, cFall = 0, cPlat = 0;
    double bestM = -1e18, bestP = -1e18, sumM = 0.0, bestS = 0.0;
    std::size_t bestV = members.front();

    for (std::size_t v : members) {
      const std::uint8_t cls = res.classMask[v];
      if (cls == 1u) ++cRise;
      else if (cls == 2u) ++cFall;
      else ++cPlat;

      const double vm = hasMaxMap ? static_cast<double>(lv.mapTbrmax.values[v]) : 0.0;
      const double vp = hasPeakMap ? static_cast<double>(lv.mapTbrpeak.values[v]) : vm;
      const double vs = hasSulMap ? static_cast<double>(lv.mapSulmax.values[v]) : 0.0;
      sumM += vm;
      if (vm > bestM) {
        bestM = vm;
        bestV = v;
      }
      if (vp > bestP) bestP = vp;
      if (vs > bestS) bestS = vs;
    }

    if (cFall >= cPlat && cFall >= cRise) {
      cr.classId = 2; cr.klass = "falling"; cr.classShort = "Вымывание";
    } else if (cPlat >= cRise) {
      cr.classId = 3; cr.klass = "plateau"; cr.classShort = "Плато";
    } else {
      cr.classId = 1; cr.klass = "rising"; cr.classShort = "Рост";
    }

    cr.tbrMax = bestM > -1e17 ? bestM : 0.0;
    cr.tbrPeak = bestP > -1e17 ? bestP : cr.tbrMax;
    cr.tbrMean = cr.nVoxels > 0 ? (sumM / cr.nVoxels) : 0.0;
    cr.sulMax = bestS;

    const int pz = static_cast<int>(bestV / (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny)));
    const std::size_t prem = bestV % (static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny));
    const int py = static_cast<int>(prem / static_cast<std::size_t>(nx));
    const int px = static_cast<int>(prem % static_cast<std::size_t>(nx));
    cr.peakIjk[0] = px; cr.peakIjk[1] = py; cr.peakIjk[2] = pz;
    voxelIndexToLps(*ref, px, py, pz, cr.centerLps);

    if (has4d && nFrames > 0) {
      cr.tacTbrMean.assign(static_cast<std::size_t>(nFrames), 0.0);
      cr.tacTbrMax.assign(static_cast<std::size_t>(nFrames), 0.0);
      if (hasBgSul) cr.tacSulMean.assign(static_cast<std::size_t>(nFrames), 0.0);

      for (int f = 0; f < nFrames; ++f) {
        const float* framePtr = lv.tbr4d.values.data() + static_cast<std::size_t>(f) * nVox;
        double sum = 0.0;
        double mx = -1e18;
        for (std::size_t v : members) {
          const double tv = static_cast<double>(framePtr[v]);
          sum += tv;
          if (tv > mx) mx = tv;
        }
        const double meanVal = sum / static_cast<double>(members.size());
        cr.tacTbrMean[static_cast<std::size_t>(f)] = meanVal;
        cr.tacTbrMax[static_cast<std::size_t>(f)] = mx > -1e17 ? mx : 0.0;
        if (hasBgSul) {
          cr.tacSulMean[static_cast<std::size_t>(f)] = meanVal * lv.bgSulMean[static_cast<std::size_t>(f)];
        }
      }

      double bestLate = -1e18;
      double ttp = 0.0;
      for (int f : frames) {
        const double v = cr.tacTbrMean[static_cast<std::size_t>(f)];
        if (v > bestLate) {
          bestLate = v;
          ttp = lv.timePointsMin[static_cast<std::size_t>(f)];
        }
      }
      cr.ttpMin = ttp;

      const std::vector<double>& fitCurve =
          (thr.curveMetric == 2 && !cr.tacSulMean.empty()) ? cr.tacSulMean : cr.tacTbrMean;
      fitLinearOls(lv.timePointsMin, fitCurve, frames, cr.slopeTbrPerMin, cr.slopeIntercept,
                   cr.deltaTbr, cr.slopePctPerH, cr.slopeStartMin, cr.slopeEndMin);
    }

    rawClusters.push_back(std::move(cr));
  }

  std::sort(rawClusters.begin(), rawClusters.end(), [](const ClusterResult& a, const ClusterResult& b) {
    return (a.nVoxels * std::max(1.0, a.tbrMax)) > (b.nVoxels * std::max(1.0, b.tbrMax));
  });
  const std::size_t keep = std::min<std::size_t>(rawClusters.size(), 8);
  res.clusters.reserve(keep);
  for (std::size_t i = 0; i < keep; ++i) {
    ClusterResult c = std::move(rawClusters[i]);
    c.id = "C" + std::to_string(i + 1);
    c.label = c.id + " · " + c.classShort;
    res.clusters.push_back(std::move(c));
  }

  return res;
}

}  // namespace pet::dynpet
