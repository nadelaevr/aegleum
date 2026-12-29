#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "pet/mr_skull_strip.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
  if (!cond) {
    std::printf("FAIL: %s\n", msg);
    ++g_failures;
  }
}

}  // namespace

int main() {
  // Synthetic 3D T1 MRI head phantom (anisotropic spacing):
  // - Bright outer scalp/fat shell (radius 48..54 mm, intensity 850..1050)
  // - Dark cortical bone + CSF shell (radius 42..48 mm, intensity 30..60)
  // - Thin anatomical bridge (optic nerve / brainstem-to-scalp, radius 2.5 mm, intensity 600)
  // - Inner brain sphere with sulcal indentations (radius ~40 mm, GM 520, WM 720)
  // - Dark central ventricles (radius 8 mm, intensity 40)
  constexpr int W = 128, H = 128, D = 104;
  constexpr double sx = 1.0, sy = 1.0, sz = 1.2;
  const double cx = W * 0.5 * sx;
  const double cy = H * 0.5 * sy;
  const double cz = D * 0.5 * sz;

  std::vector<float> vol(static_cast<std::size_t>(W) * H * D, 0.0f);
  std::vector<std::uint8_t> gtBrain(vol.size(), 0);
  std::vector<std::uint8_t> gtScalp(vol.size(), 0);
  std::size_t totalBrain = 0;
  std::size_t totalScalp = 0;

  for (int z = 0; z < D; ++z) {
    const double pz = (z + 0.5) * sz - cz;
    for (int y = 0; y < H; ++y) {
      const double py = (y + 0.5) * sy - cy;
      for (int x = 0; x < W; ++x) {
        const double px = (x + 0.5) * sx - cx;
        const double r = std::sqrt(px * px + py * py + pz * pz);
        const std::size_t idx = (static_cast<std::size_t>(z) * H + y) * W + x;

        // Cortical sulcal undulation on outer brain surface
        const double theta = std::atan2(py, px);
        const double phi = std::atan2(pz, std::sqrt(px * px + py * py));
        const double sulci = 1.8 * std::sin(8.0 * theta) * std::cos(6.0 * phi);
        const double brainR = 39.5 + sulci;

        if (r <= brainR) {
          gtBrain[idx] = 1;
          ++totalBrain;
          if (r < 8.0) {
            vol[idx] = 40.0f;   // dark central ventricle CSF
          } else if (r < brainR - 4.0) {
            vol[idx] = 720.0f;  // white matter
          } else {
            vol[idx] = 520.0f;  // cortical gray matter
          }
        } else if (r <= 48.0) {
          // Dark skull + subarachnoid CSF gap, with a thin 2.5 mm bridge along +Y
          const double bridgeDist = std::sqrt(px * px + pz * pz);
          if (py > 0.0 && bridgeDist < 2.5) {
            vol[idx] = 600.0f;
          } else {
            vol[idx] = 45.0f;
          }
        } else if (r <= 54.0) {
          gtScalp[idx] = 1;
          ++totalScalp;
          vol[idx] = (r > 51.5) ? 980.0f : 820.0f;  // bright scalp & subcutaneous fat
        } else {
          vol[idx] = 8.0f;  // background air noise
        }
      }
    }
  }

  const auto t0 = std::chrono::steady_clock::now();
  const auto res = pet::mrSkullStrip(vol.data(), W, H, D, sx, sy, sz);
  const auto t1 = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

  check(res.ok, "mrSkullStrip succeeded");
  check(res.width == W && res.height == H && res.depth == D, "Output dimensions match");
  check(res.mask.size() == vol.size(), "Mask size matches");

  std::size_t brainKept = 0;
  std::size_t scalpKept = 0;
  for (std::size_t i = 0; i < vol.size(); ++i) {
    if (res.mask[i] != 0) {
      if (gtBrain[i]) ++brainKept;
      if (gtScalp[i]) ++scalpKept;
    }
  }

  const double brainRecall = static_cast<double>(brainKept) / static_cast<double>(totalBrain);
  const double scalpRemoved = 1.0 - static_cast<double>(scalpKept) / static_cast<double>(totalScalp);
  std::printf("mrSkullStrip: brainRecall=%.3f scalpRemoved=%.3f time=%.1f ms\n",
              brainRecall, scalpRemoved, ms);

  check(brainRecall > 0.90, "Brain preservation > 90%");
  check(scalpRemoved > 0.90, "Scalp removal > 90%");
  check(ms < 1500.0, "Skull-strip fast (< 1.5 s even in debug)");

  // Also verify downsampled/upsampled output mask dimensions (matching VrCutMask).
  const auto resHalf = pet::mrSkullStrip(vol.data(), W, H, D, sx, sy, sz, 64, 64, 52);
  check(resHalf.ok && resHalf.width == 64 && resHalf.height == 64 && resHalf.depth == 52,
        "Custom output dimensions work");

  return g_failures == 0 ? 0 : 1;
}
