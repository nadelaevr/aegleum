#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace pet {

struct MrSkullStripParams {
  float erodeRadiusMm = 4.5f;   // spherical erosion radius in mm to sever scalp/neck bridges
  float dilateExtraMm = 1.6f;   // extra dilation beyond erodeRadiusMm to recover full cortex/gyri
  int maxWorkDim = 128;         // downsample working grid if max(w,h,d) > maxWorkDim
};

struct MrSkullStripResult {
  int width = 0;
  int height = 0;
  int depth = 0;
  std::vector<std::uint8_t> mask;  // 255 = brain, 0 = stripped
  float foregroundThreshold = 0.0f;
  std::size_t brainVoxels = 0;
  bool ok = false;
};

namespace detail {

constexpr float kDtInf = 1e20f;

// Exact O(n) 1D squared Euclidean distance transform (Felzenszwalb & Huttenlocher 2012)
// with physical step size `step` (mm): out[q] = min_p (in[p] + step^2 * (q - p)^2).
inline void dt1dSquared(const float* in, float* out, int n, float step,
                        std::vector<int>& v, std::vector<float>& z) {
  if (n <= 0) return;
  const float invS2 = 1.0f / std::max(step * step, 1e-8f);
  const float s2 = std::max(step * step, 1e-8f);
  v.resize(static_cast<std::size_t>(n));
  z.resize(static_cast<std::size_t>(n + 1));

  int k = -1;
  for (int q = 0; q < n; ++q) {
    const float fq = in[q];
    if (fq >= kDtInf * 0.5f) continue;
    if (k < 0) {
      k = 0;
      v[0] = q;
      z[0] = -kDtInf;
      z[1] = kDtInf;
      continue;
    }
    while (true) {
      const int r = v[static_cast<std::size_t>(k)];
      const float fr = in[r];
      const float s = ((fq - fr) * invS2 + static_cast<float>(q * q - r * r)) /
                      static_cast<float>(2 * (q - r));
      if (s <= z[static_cast<std::size_t>(k)]) {
        --k;
        if (k < 0) {
          k = 0;
          v[0] = q;
          z[0] = -kDtInf;
          z[1] = kDtInf;
          break;
        }
      } else {
        ++k;
        v[static_cast<std::size_t>(k)] = q;
        z[static_cast<std::size_t>(k)] = s;
        z[static_cast<std::size_t>(k + 1)] = kDtInf;
        break;
      }
    }
  }

  if (k < 0) {
    for (int q = 0; q < n; ++q) out[q] = kDtInf;
    return;
  }

  int cur = 0;
  for (int q = 0; q < n; ++q) {
    const float fq = static_cast<float>(q);
    while (z[static_cast<std::size_t>(cur + 1)] < fq) ++cur;
    const int p = v[static_cast<std::size_t>(cur)];
    const float d = fq - static_cast<float>(p);
    out[q] = in[p] + s2 * d * d;
  }
}

// Separable 3D squared Euclidean distance transform in physical mm^2.
// `dist` is initialized to 0.0f on feature voxels and kDtInf elsewhere, and updated in-place.
inline void dt3dSquaredMm(std::vector<float>& dist, int w, int h, int d,
                          float sx, float sy, float sz) {
  const int maxDim = std::max({w, h, d});
  std::vector<float> lineIn(static_cast<std::size_t>(maxDim));
  std::vector<float> lineOut(static_cast<std::size_t>(maxDim));
  std::vector<int> v;
  std::vector<float> z;
  const std::size_t sliceStride = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);

  // Pass 1: X
  for (int iz = 0; iz < d; ++iz) {
    for (int iy = 0; iy < h; ++iy) {
      float* row = dist.data() + static_cast<std::size_t>(iz) * sliceStride +
                   static_cast<std::size_t>(iy) * w;
      for (int ix = 0; ix < w; ++ix) lineIn[static_cast<std::size_t>(ix)] = row[ix];
      dt1dSquared(lineIn.data(), row, w, sx, v, z);
    }
  }
  // Pass 2: Y
  for (int iz = 0; iz < d; ++iz) {
    float* slice = dist.data() + static_cast<std::size_t>(iz) * sliceStride;
    for (int ix = 0; ix < w; ++ix) {
      for (int iy = 0; iy < h; ++iy) {
        lineIn[static_cast<std::size_t>(iy)] = slice[static_cast<std::size_t>(iy) * w + ix];
      }
      dt1dSquared(lineIn.data(), lineOut.data(), h, sy, v, z);
      for (int iy = 0; iy < h; ++iy) {
        slice[static_cast<std::size_t>(iy) * w + ix] = lineOut[static_cast<std::size_t>(iy)];
      }
    }
  }
  // Pass 3: Z
  for (int iy = 0; iy < h; ++iy) {
    for (int ix = 0; ix < w; ++ix) {
      const std::size_t xy = static_cast<std::size_t>(iy) * w + ix;
      for (int iz = 0; iz < d; ++iz) {
        lineIn[static_cast<std::size_t>(iz)] = dist[static_cast<std::size_t>(iz) * sliceStride + xy];
      }
      dt1dSquared(lineIn.data(), lineOut.data(), d, sz, v, z);
      for (int iz = 0; iz < d; ++iz) {
        dist[static_cast<std::size_t>(iz) * sliceStride + xy] = lineOut[static_cast<std::size_t>(iz)];
      }
    }
  }
}

// Compute Otsu threshold over [lo, hi] using a 256-bin histogram.
inline float computeOtsu(const std::vector<float>& samples, float lo, float hi) {
  if (samples.empty() || hi <= lo + 1e-6f) return lo;
  constexpr int kBins = 256;
  std::size_t hist[kBins] = {};
  const float invSpan = static_cast<float>(kBins - 1) / (hi - lo);
  std::size_t total = 0;
  for (float v : samples) {
    if (v < lo || v > hi) continue;
    const int b = std::clamp(static_cast<int>((v - lo) * invSpan + 0.5f), 0, kBins - 1);
    ++hist[b];
    ++total;
  }
  if (total == 0) return 0.5f * (lo + hi);

  double sumAll = 0.0;
  for (int i = 0; i < kBins; ++i) sumAll += static_cast<double>(i) * static_cast<double>(hist[i]);

  double sumBg = 0.0;
  std::size_t wBg = 0;
  double bestVar = -1.0;
  int bestBin = kBins / 4;
  for (int i = 0; i < kBins - 1; ++i) {
    wBg += hist[i];
    if (wBg == 0) continue;
    const std::size_t wFg = total - wBg;
    if (wFg == 0) break;
    sumBg += static_cast<double>(i) * static_cast<double>(hist[i]);
    const double mBg = sumBg / static_cast<double>(wBg);
    const double mFg = (sumAll - sumBg) / static_cast<double>(wFg);
    const double diff = mBg - mFg;
    const double var = static_cast<double>(wBg) * static_cast<double>(wFg) * diff * diff;
    if (var > bestVar) {
      bestVar = var;
      bestBin = i;
    }
  }
  return lo + (static_cast<float>(bestBin) / static_cast<float>(kBins - 1)) * (hi - lo);
}

}  // namespace detail

// Fast, deterministic C++ 3D morphological skull-stripper for 3D T1 MRI volumes
// (Sag IR-FSPGR / MPRAGE / BRAVO). Runs in <150 ms on 256x256x164 volumes.
template <typename VoxelT>
inline MrSkullStripResult mrSkullStrip(
    const VoxelT* volume, int volW, int volH, int volD,
    double spacingX, double spacingY, double spacingZ,
    int outW = 0, int outH = 0, int outD = 0,
    const MrSkullStripParams& params = {}) {
  MrSkullStripResult res;
  if (!volume || volW <= 4 || volH <= 4 || volD <= 4) return res;

  const int targetW = outW > 0 ? outW : volW;
  const int targetH = outH > 0 ? outH : volH;
  const int targetD = outD > 0 ? outD : volD;
  const float sx = spacingX > 1e-4 ? static_cast<float>(spacingX) : 1.0f;
  const float sy = spacingY > 1e-4 ? static_cast<float>(spacingY) : 1.0f;
  const float sz = spacingZ > 1e-4 ? static_cast<float>(spacingZ) : 1.0f;

  // 1. Robust intensity statistics on positive finite voxels (strided for speed).
  const std::size_t totalVol =
      static_cast<std::size_t>(volW) * static_cast<std::size_t>(volH) * static_cast<std::size_t>(volD);
  const std::size_t sampleStride = std::max<std::size_t>(1, totalVol / 262144);
  std::vector<float> samples;
  samples.reserve(totalVol / sampleStride + 1);
  for (std::size_t i = 0; i < totalVol; i += sampleStride) {
    const float v = static_cast<float>(volume[i]);
    if (std::isfinite(v) && v > 0.0f) samples.push_back(v);
  }
  if (samples.size() < 64) return res;

  std::sort(samples.begin(), samples.end());
  auto pct = [&](double p) -> float {
    const std::size_t idx = std::min<std::size_t>(
        samples.size() - 1,
        static_cast<std::size_t>(p * static_cast<double>(samples.size() - 1)));
    return samples[idx];
  };
  const float p05 = pct(0.05);
  const float p95 = pct(0.95);
  const float p985 = pct(0.985);
  if (p95 <= 1e-4f) return res;

  const float otsu = detail::computeOtsu(samples, p05, p985);
  const float fgThresh = std::clamp(std::max(otsu * 0.62f, p95 * 0.22f),
                                    p95 * 0.16f, p95 * 0.38f);
  // Exclude extreme hyperintense subcutaneous scalp fat from the erosion seed mask
  // so the scalp shell stays thin and separates cleanly from cortex.
  const float fatThresh = std::max(p985 * 1.02f, p95 * 1.18f);
  res.foregroundThreshold = fgThresh;

  // 2. Downsample to working grid (<= maxWorkDim) for fast 3D distance transforms.
  const int maxDim = std::max({volW, volH, volD});
  const int maxWork = std::max(32, params.maxWorkDim);
  const double scale = (maxDim > maxWork)
                           ? (static_cast<double>(maxWork) / static_cast<double>(maxDim))
                           : 1.0;
  const int wW = std::max(16, static_cast<int>(std::lround(volW * scale)));
  const int wH = std::max(16, static_cast<int>(std::lround(volH * scale)));
  const int wD = std::max(16, static_cast<int>(std::lround(volD * scale)));
  const float wsx = sx * static_cast<float>(volW) / static_cast<float>(wW);
  const float wsy = sy * static_cast<float>(volH) / static_cast<float>(wH);
  const float wsz = sz * static_cast<float>(volD) / static_cast<float>(wD);

  const std::size_t wTotal =
      static_cast<std::size_t>(wW) * static_cast<std::size_t>(wH) * static_cast<std::size_t>(wD);
  std::vector<std::uint8_t> fg(wTotal, 0);
  std::vector<std::uint8_t> seed(wTotal, 0);
  std::size_t fgCount = 0;

  const std::size_t volSlice = static_cast<std::size_t>(volW) * static_cast<std::size_t>(volH);
  for (int z = 0; z < wD; ++z) {
    const int vz = std::clamp(static_cast<int>((z + 0.5) * volD / wD), 0, volD - 1);
    const VoxelT* vSlice = volume + static_cast<std::size_t>(vz) * volSlice;
    for (int y = 0; y < wH; ++y) {
      const int vy = std::clamp(static_cast<int>((y + 0.5) * volH / wH), 0, volH - 1);
      const VoxelT* vRow = vSlice + static_cast<std::size_t>(vy) * volW;
      const std::size_t rowOff = (static_cast<std::size_t>(z) * wH + y) * wW;
      for (int x = 0; x < wW; ++x) {
        const int vx = std::clamp(static_cast<int>((x + 0.5) * volW / wW), 0, volW - 1);
        const float val = static_cast<float>(vRow[vx]);
        if (std::isfinite(val) && val >= fgThresh) {
          fg[rowOff + x] = 1;
          ++fgCount;
          if (val <= fatThresh) seed[rowOff + x] = 1;
        }
      }
    }
  }
  if (fgCount < 64) return res;

  // 3. 3D spherical erosion via exact separable squared Euclidean distance transform.
  std::vector<float> dt(wTotal, detail::kDtInf);
  for (std::size_t i = 0; i < wTotal; ++i) {
    if (seed[i] == 0) dt[i] = 0.0f;
  }
  detail::dt3dSquaredMm(dt, wW, wH, wD, wsx, wsy, wsz);

  // Pick erosion radius (adaptive fallback if the head/brain is unusually small).
  float usedErodeMm = params.erodeRadiusMm;
  std::vector<std::uint8_t> eroded(wTotal, 0);
  const float tryRadii[4] = {params.erodeRadiusMm,
                             params.erodeRadiusMm * 0.72f,
                             params.erodeRadiusMm * 0.50f,
                             std::max(1.5f, std::min({wsx, wsy, wsz}))};
  std::size_t erodedCount = 0;
  for (float r : tryRadii) {
    const float r2 = r * r;
    erodedCount = 0;
    for (std::size_t i = 0; i < wTotal; ++i) {
      if (dt[i] > r2) {
        eroded[i] = 1;
        ++erodedCount;
      } else {
        eroded[i] = 0;
      }
    }
    usedErodeMm = r;
    if (erodedCount >= std::max<std::size_t>(32, fgCount / 80)) break;
  }
  if (erodedCount == 0) return res;

  // 4. 3D 6-connected components on eroded mask; pick the largest interior brain component.
  std::vector<std::int32_t> labels(wTotal, 0);
  std::vector<std::size_t> queue;
  queue.reserve(erodedCount);
  const std::size_t wSlice = static_cast<std::size_t>(wW) * static_cast<std::size_t>(wH);

  std::int32_t nextLabel = 1;
  std::int32_t bestLabel = 0;
  double bestScore = -1.0;

  for (std::size_t i = 0; i < wTotal; ++i) {
    if (eroded[i] == 0 || labels[i] != 0) continue;
    const std::int32_t lbl = nextLabel++;
    labels[i] = lbl;
    queue.clear();
    queue.push_back(i);
    std::size_t head = 0;
    double sumX = 0.0, sumY = 0.0, sumZ = 0.0;
    std::size_t boundaryCount = 0;

    while (head < queue.size()) {
      const std::size_t idx = queue[head++];
      const int z = static_cast<int>(idx / wSlice);
      const std::size_t rem = idx - static_cast<std::size_t>(z) * wSlice;
      const int y = static_cast<int>(rem / wW);
      const int x = static_cast<int>(rem - static_cast<std::size_t>(y) * wW);
      sumX += x;
      sumY += y;
      sumZ += z;
      if (x == 0 || x == wW - 1 || y == 0 || y == wH - 1 || z == 0 || z == wD - 1) {
        ++boundaryCount;
      }

      auto pushNb = [&](std::size_t nIdx) {
        if (eroded[nIdx] != 0 && labels[nIdx] == 0) {
          labels[nIdx] = lbl;
          queue.push_back(nIdx);
        }
      };
      if (x > 0) pushNb(idx - 1);
      if (x + 1 < wW) pushNb(idx + 1);
      if (y > 0) pushNb(idx - wW);
      if (y + 1 < wH) pushNb(idx + wW);
      if (z > 0) pushNb(idx - wSlice);
      if (z + 1 < wD) pushNb(idx + wSlice);
    }

    const double cnt = static_cast<double>(queue.size());
    const double cx = (sumX / cnt) / static_cast<double>(wW) - 0.5;
    const double cy = (sumY / cnt) / static_cast<double>(wH) - 0.5;
    const double cz = (sumZ / cnt) / static_cast<double>(wD) - 0.5;
    const double centerWeight = 1.0 / (1.0 + 3.0 * (cx * cx + cy * cy + cz * cz));
    const double bFrac = static_cast<double>(boundaryCount) / cnt;
    const double boundaryPenalty = (bFrac > 0.08) ? 0.35 : 1.0;
    const double score = cnt * centerWeight * boundaryPenalty;
    if (score > bestScore) {
      bestScore = score;
      bestLabel = lbl;
    }
  }
  if (bestLabel == 0) return res;

  // 5. Dilate selected core brain back by (usedErodeMm + dilateExtraMm) and intersect with fg.
  for (std::size_t i = 0; i < wTotal; ++i) {
    dt[i] = (labels[i] == bestLabel) ? 0.0f : detail::kDtInf;
  }
  detail::dt3dSquaredMm(dt, wW, wH, wD, wsx, wsy, wsz);

  const float dilateR = usedErodeMm + params.dilateExtraMm;
  const float dilateR2 = dilateR * dilateR;
  std::vector<std::uint8_t> brain(wTotal, 0);
  for (std::size_t i = 0; i < wTotal; ++i) {
    if (dt[i] <= dilateR2 && fg[i] != 0) brain[i] = 1;
  }

  // 6. Fill interior holes (ventricles / deep CSF) via 6-connected exterior flood fill.
  std::vector<std::uint8_t> exterior(wTotal, 0);
  queue.clear();
  auto trySeedExt = [&](int x, int y, int z) {
    const std::size_t idx = (static_cast<std::size_t>(z) * wH + y) * wW + x;
    if (brain[idx] == 0 && exterior[idx] == 0) {
      exterior[idx] = 1;
      queue.push_back(idx);
    }
  };
  for (int y = 0; y < wH; ++y) {
    for (int x = 0; x < wW; ++x) {
      trySeedExt(x, y, 0);
      trySeedExt(x, y, wD - 1);
    }
  }
  for (int z = 0; z < wD; ++z) {
    for (int x = 0; x < wW; ++x) {
      trySeedExt(x, 0, z);
      trySeedExt(x, wH - 1, z);
    }
    for (int y = 0; y < wH; ++y) {
      trySeedExt(0, y, z);
      trySeedExt(wW - 1, y, z);
    }
  }
  std::size_t head = 0;
  while (head < queue.size()) {
    const std::size_t idx = queue[head++];
    const int z = static_cast<int>(idx / wSlice);
    const std::size_t rem = idx - static_cast<std::size_t>(z) * wSlice;
    const int y = static_cast<int>(rem / wW);
    const int x = static_cast<int>(rem - static_cast<std::size_t>(y) * wW);
    auto pushExt = [&](std::size_t nIdx) {
      if (brain[nIdx] == 0 && exterior[nIdx] == 0) {
        exterior[nIdx] = 1;
        queue.push_back(nIdx);
      }
    };
    if (x > 0) pushExt(idx - 1);
    if (x + 1 < wW) pushExt(idx + 1);
    if (y > 0) pushExt(idx - wW);
    if (y + 1 < wH) pushExt(idx + wW);
    if (z > 0) pushExt(idx - wSlice);
    if (z + 1 < wD) pushExt(idx + wSlice);
  }
  for (std::size_t i = 0; i < wTotal; ++i) {
    if (exterior[i] == 0) brain[i] = 1;
  }

  // 7. Smoothly upsample to target (outW, outH, outD) with full-res cortical boundary refinement.
  res.width = targetW;
  res.height = targetH;
  res.depth = targetD;
  const std::size_t outTotal =
      static_cast<std::size_t>(targetW) * static_cast<std::size_t>(targetH) *
      static_cast<std::size_t>(targetD);
  res.mask.assign(outTotal, 0);

  auto sampleBrain = [&](float fx, float fy, float fz) -> float {
    const float cx = std::clamp(fx, 0.0f, static_cast<float>(wW - 1));
    const float cy = std::clamp(fy, 0.0f, static_cast<float>(wH - 1));
    const float cz = std::clamp(fz, 0.0f, static_cast<float>(wD - 1));
    const int x0 = static_cast<int>(cx);
    const int y0 = static_cast<int>(cy);
    const int z0 = static_cast<int>(cz);
    const int x1 = std::min(x0 + 1, wW - 1);
    const int y1 = std::min(y0 + 1, wH - 1);
    const int z1 = std::min(z0 + 1, wD - 1);
    const float tx = cx - static_cast<float>(x0);
    const float ty = cy - static_cast<float>(y0);
    const float tz = cz - static_cast<float>(z0);

    auto at = [&](int x, int y, int z) -> float {
      return static_cast<float>(brain[(static_cast<std::size_t>(z) * wH + y) * wW + x]);
    };
    const float c00 = at(x0, y0, z0) * (1.0f - tx) + at(x1, y0, z0) * tx;
    const float c10 = at(x0, y1, z0) * (1.0f - tx) + at(x1, y1, z0) * tx;
    const float c01 = at(x0, y0, z1) * (1.0f - tx) + at(x1, y0, z1) * tx;
    const float c11 = at(x0, y1, z1) * (1.0f - tx) + at(x1, y1, z1) * tx;
    const float c0 = c00 * (1.0f - ty) + c10 * ty;
    const float c1 = c01 * (1.0f - ty) + c11 * ty;
    return c0 * (1.0f - tz) + c1 * tz;
  };

  std::size_t kept = 0;
  const float edgeThresh = fgThresh * 0.85f;
  for (int z = 0; z < targetD; ++z) {
    const float fz = (static_cast<float>(z) + 0.5f) * static_cast<float>(wD) / static_cast<float>(targetD) - 0.5f;
    const int vz = std::clamp(static_cast<int>((z + 0.5) * volD / targetD), 0, volD - 1);
    const VoxelT* vSlice = volume + static_cast<std::size_t>(vz) * volSlice;
    for (int y = 0; y < targetH; ++y) {
      const float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(wH) / static_cast<float>(targetH) - 0.5f;
      const int vy = std::clamp(static_cast<int>((y + 0.5) * volH / targetH), 0, volH - 1);
      const VoxelT* vRow = vSlice + static_cast<std::size_t>(vy) * volW;
      std::uint8_t* outRow = res.mask.data() + (static_cast<std::size_t>(z) * targetH + y) * targetW;
      for (int x = 0; x < targetW; ++x) {
        const float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(wW) / static_cast<float>(targetW) - 0.5f;
        const float m = sampleBrain(fx, fy, fz);
        if (m >= 0.75f) {
          outRow[x] = 255;
          ++kept;
        } else if (m >= 0.30f) {
          const int vx = std::clamp(static_cast<int>((x + 0.5) * volW / targetW), 0, volW - 1);
          if (static_cast<float>(vRow[vx]) >= edgeThresh) {
            outRow[x] = 255;
            ++kept;
          }
        }
      }
    }
  }

  res.brainVoxels = kept;
  res.ok = (kept >= 32);
  return res;
}

}  // namespace pet
