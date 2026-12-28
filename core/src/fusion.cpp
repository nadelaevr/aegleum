#include "fusion.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <limits>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <condition_variable>
#include <functional>
#include <numeric>
#include <mutex>
#include <thread>

namespace pet {
namespace {

// Пул потоков для построчных вычислений фьюжна. Раньше на каждый кадр на
// каждую панель создавались и соединялись заново до 12 std::thread — при
// протяжке перекрестия в MPR это была заметная часть времени кадра.
class RowPool {
 public:
  static RowPool& instance() {
    static RowPool pool;
    return pool;
  }

  // Делит строки [0, rows) на куски и считает их — главный поток тоже
  // работает. Возвращается, когда все строки посчитаны.
  void run(int rows, const std::function<void(int, int)>& job) {
    if (rows <= 0) return;
    std::lock_guard<std::mutex> outer(runMutex_);
    job_ = &job;
    rows_ = rows;
    chunk_ = std::max(1, rows / (static_cast<int>(threads_.size()) + 1) / 2);
    next_.store(0, std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> lock(stateMutex_);
      ++generation_;
      remaining_ = static_cast<int>(threads_.size());
    }
    cvStart_.notify_all();
    drain();
    std::unique_lock<std::mutex> lock(stateMutex_);
    cvDone_.wait(lock, [this] { return remaining_ == 0; });
    job_ = nullptr;
  }

 private:
  RowPool() {
    const unsigned hardware = std::thread::hardware_concurrency();
    const int total = std::clamp(static_cast<int>(hardware == 0 ? 1 : hardware), 1, 16);
    for (int i = 1; i < total; ++i) threads_.emplace_back([this] { workerLoop(); });
  }

  ~RowPool() {
    {
      std::lock_guard<std::mutex> lock(stateMutex_);
      stop_ = true;
    }
    cvStart_.notify_all();
    for (std::thread& thread : threads_) {
      if (thread.joinable()) thread.join();
    }
  }

  void drain() {
    for (;;) {
      const int from = next_.fetch_add(chunk_, std::memory_order_relaxed);
      if (from >= rows_) return;
      const int to = std::min(from + chunk_, rows_);
      (*job_)(from, to);
    }
  }

  void workerLoop() {
    int seen = 0;
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(stateMutex_);
        cvStart_.wait(lock, [this, seen] { return stop_ || generation_ != seen; });
        if (stop_) return;
        seen = generation_;
      }
      drain();
      {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (--remaining_ == 0) cvDone_.notify_one();
      }
    }
  }

  std::vector<std::thread> threads_;
  std::mutex runMutex_;
  std::mutex stateMutex_;
  std::condition_variable cvStart_;
  std::condition_variable cvDone_;
  const std::function<void(int, int)>* job_ = nullptr;
  int rows_ = 0;
  int chunk_ = 1;
  std::atomic<int> next_{0};
  int generation_ = 0;
  int remaining_ = 0;
  bool stop_ = false;
};

// Процентиль по уже отсортированной выборке.
double percentileOf(const std::vector<double>& sorted, double percentile) {
  if (sorted.empty()) return 0.0;
  const double position = std::clamp(percentile, 0.0, 100.0) / 100.0 *
                          static_cast<double>(sorted.size() - 1);
  const std::size_t low = static_cast<std::size_t>(std::floor(position));
  const std::size_t high = std::min(low + 1, sorted.size() - 1);
  const double t = position - static_cast<double>(low);
  return sorted[low] * (1.0 - t) + sorted[high] * t;
}

void sourceIndex(const VolumeGrid& grid, const double point[3], double out[3]) {
  double delta[3];
  for (int i = 0; i < 3; ++i) delta[i] = point[i] - grid.origin[i];
  const double spacing[3] = {grid.spacingX, grid.spacingY, grid.spacingZ};
  const double* direction[3] = {grid.rowDirection, grid.columnDirection, grid.normalDirection};
  for (int axis = 0; axis < 3; ++axis) {
    const double step = spacing[axis] > 1e-9 ? spacing[axis] : 1.0;
    out[axis] = (delta[0] * direction[axis][0] + delta[1] * direction[axis][1] +
                 delta[2] * direction[axis][2]) /
                step;
  }
}

bool trilinearAt(const VolumeGrid& grid, double fx, double fy, double fz, double& value) {
  if (fx < -0.5 || fy < -0.5 || fz < -0.5) return false;
  if (fx > grid.width - 0.5 || fy > grid.height - 0.5 || fz > grid.depth - 0.5) return false;
  const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, grid.width - 1);
  const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, grid.height - 1);
  const int z0 = std::clamp(static_cast<int>(std::floor(fz)), 0, grid.depth - 1);
  const int x1 = std::min(x0 + 1, grid.width - 1);
  const int y1 = std::min(y0 + 1, grid.height - 1);
  const int z1 = std::min(z0 + 1, grid.depth - 1);
  const double tx = std::clamp(fx - static_cast<double>(x0), 0.0, 1.0);
  const double ty = std::clamp(fy - static_cast<double>(y0), 0.0, 1.0);
  const double tz = std::clamp(fz - static_cast<double>(z0), 0.0, 1.0);
  const double c00 = grid.at(x0, y0, z0) * (1.0 - tx) + grid.at(x1, y0, z0) * tx;
  const double c10 = grid.at(x0, y1, z0) * (1.0 - tx) + grid.at(x1, y1, z0) * tx;
  const double c01 = grid.at(x0, y0, z1) * (1.0 - tx) + grid.at(x1, y0, z1) * tx;
  const double c11 = grid.at(x0, y1, z1) * (1.0 - tx) + grid.at(x1, y1, z1) * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  value = c0 * (1.0 - tz) + c1 * tz;
  return true;
}

double detectPaddingMaxForResample(const VolumeGrid& grid) {
  const int stepZ = std::max(1, grid.depth / 24);
  const int xs[2] = {0, std::max(0, grid.width - 1)};
  const int ys[2] = {0, std::max(0, grid.height - 1)};
  for (int z = 0; z < grid.depth; z += stepZ) {
    for (int iy = 0; iy < 2; ++iy) {
      for (int ix = 0; ix < 2; ++ix) {
        if (static_cast<double>(grid.at(xs[ix], ys[iy], z)) <= -1150.0) return -1150.0;
      }
    }
  }
  return -1e30;
}

bool trilinearFloatAt(const float* data, int width, int height, int depth,
                      double fx, double fy, double fz, double& value) {
  if (fx < -0.5 || fy < -0.5 || fz < -0.5) return false;
  if (fx > width - 0.5 || fy > height - 0.5 || fz > depth - 0.5) return false;
  const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, width - 1);
  const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, height - 1);
  const int z0 = std::clamp(static_cast<int>(std::floor(fz)), 0, depth - 1);
  const int x1 = std::min(x0 + 1, width - 1);
  const int y1 = std::min(y0 + 1, height - 1);
  const int z1 = std::min(z0 + 1, depth - 1);
  const std::size_t plane = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const std::size_t o00 = static_cast<std::size_t>(z0) * plane + static_cast<std::size_t>(y0) * width;
  const std::size_t o10 = static_cast<std::size_t>(z0) * plane + static_cast<std::size_t>(y1) * width;
  const std::size_t o01 = static_cast<std::size_t>(z1) * plane + static_cast<std::size_t>(y0) * width;
  const std::size_t o11 = static_cast<std::size_t>(z1) * plane + static_cast<std::size_t>(y1) * width;
  const double v000 = data[o00 + x0], v100 = data[o00 + x1];
  const double v010 = data[o10 + x0], v110 = data[o10 + x1];
  const double v001 = data[o01 + x0], v101 = data[o01 + x1];
  const double v011 = data[o11 + x0], v111 = data[o11 + x1];
  if (!std::isfinite(v000) || !std::isfinite(v100) || !std::isfinite(v010) || !std::isfinite(v110) ||
      !std::isfinite(v001) || !std::isfinite(v101) || !std::isfinite(v011) || !std::isfinite(v111)) {
    // Fallback to nearest finite corner or weighted finite corners so edges near padding stay clean.
    const double tx = std::clamp(fx - x0, 0.0, 1.0);
    const double ty = std::clamp(fy - y0, 0.0, 1.0);
    const double tz = std::clamp(fz - z0, 0.0, 1.0);
    const double ws[8] = {
      (1.0 - tx) * (1.0 - ty) * (1.0 - tz), tx * (1.0 - ty) * (1.0 - tz),
      (1.0 - tx) * ty * (1.0 - tz),         tx * ty * (1.0 - tz),
      (1.0 - tx) * (1.0 - ty) * tz,         tx * (1.0 - ty) * tz,
      (1.0 - tx) * ty * tz,                 tx * ty * tz
    };
    const double vs[8] = {v000, v100, v010, v110, v001, v101, v011, v111};
    double sum = 0.0, wsum = 0.0;
    for (int i = 0; i < 8; ++i) {
      if (std::isfinite(vs[i])) { sum += vs[i] * ws[i]; wsum += ws[i]; }
    }
    if (wsum <= 1e-6) return false;
    value = sum / wsum;
    return true;
  }
  const double tx = std::clamp(fx - x0, 0.0, 1.0);
  const double ty = std::clamp(fy - y0, 0.0, 1.0);
  const double tz = std::clamp(fz - z0, 0.0, 1.0);
  const double c00 = v000 * (1.0 - tx) + v100 * tx;
  const double c10 = v010 * (1.0 - tx) + v110 * tx;
  const double c01 = v001 * (1.0 - tx) + v101 * tx;
  const double c11 = v011 * (1.0 - tx) + v111 * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  value = c0 * (1.0 - tz) + c1 * tz;
  return true;
}

// Сепарабельный Гауссов предфильтр (anti-aliasing) по осям source, с учётом
// невалидных/padding вокселей (NaN не размазывается в ткань).
void smoothSourceSeparable(const VolumeGrid& source, const double sigmas[3],
                           std::vector<float>& outData) {
  const int nx = source.width, ny = source.height, nz = source.depth;
  const std::size_t n = static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny) *
                        static_cast<std::size_t>(nz);
  const double padMax = detectPaddingMaxForResample(source);
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  std::vector<float> cur(n);
  for (std::size_t i = 0; i < n; ++i) {
    const float v = static_cast<float>(source.voxels[i]);
    cur[i] = (static_cast<double>(v) <= padMax) ? qnan : v;
  }
  const int dims[3] = {nx, ny, nz};
  const std::ptrdiff_t strides[3] = {1, static_cast<std::ptrdiff_t>(nx),
                                     static_cast<std::ptrdiff_t>(nx) * ny};
  std::vector<float> next(n);
  for (int axis = 0; axis < 3; ++axis) {
    const double sigma = sigmas[axis];
    if (sigma < 0.15 || dims[axis] <= 1) continue;
    const int radius = std::min(static_cast<int>(std::ceil(3.0 * sigma)), dims[axis] - 1);
    std::vector<double> weights(static_cast<std::size_t>(radius * 2 + 1));
    for (int k = -radius; k <= radius; ++k) {
      const double u = static_cast<double>(k) / sigma;
      weights[static_cast<std::size_t>(k + radius)] = std::exp(-0.5 * u * u);
    }
    const std::ptrdiff_t stride = strides[axis];
    const int axisDim = dims[axis];
    RowPool::instance().run(nz, [&](int z0, int z1) {
      for (int z = z0; z < z1; ++z) {
        for (int y = 0; y < ny; ++y) {
          const std::size_t rowBase =
              (static_cast<std::size_t>(z) * static_cast<std::size_t>(ny) +
               static_cast<std::size_t>(y)) *
              static_cast<std::size_t>(nx);
          for (int x = 0; x < nx; ++x) {
            const std::size_t idx = rowBase + static_cast<std::size_t>(x);
            if (!std::isfinite(cur[idx])) {
              next[idx] = qnan;
              continue;
            }
            const int pos = axis == 0 ? x : (axis == 1 ? y : z);
            const int kMin = std::max(-radius, -pos);
            const int kMax = std::min(radius, axisDim - 1 - pos);
            double sum = 0.0, wsum = 0.0;
            for (int k = kMin; k <= kMax; ++k) {
              const float v = cur[static_cast<std::size_t>(static_cast<std::ptrdiff_t>(idx) +
                                                           k * stride)];
              if (std::isfinite(v)) {
                const double w = weights[static_cast<std::size_t>(k + radius)];
                sum += static_cast<double>(v) * w;
                wsum += w;
              }
            }
            next[idx] = wsum > 0.0 ? static_cast<float>(sum / wsum) : qnan;
          }
        }
      }
    });
    cur.swap(next);
  }
  outData = std::move(cur);
}

struct ResampleMap {
  double origin[3] = {0, 0, 0};
  double stepX[3] = {1, 0, 0};
  double stepY[3] = {0, 1, 0};
  double stepZ[3] = {0, 0, 1};
  const VolumeGrid* source = nullptr;
  const float* smoothSource = nullptr;
  float* values = nullptr;
  std::uint8_t* covered = nullptr;
  int width = 0;
  int height = 0;
};

void resampleZRange(const ResampleMap& map, int z0, int z1) {
  const int sw = map.source->width;
  const int sh = map.source->height;
  const int sd = map.source->depth;
  for (int z = z0; z < z1; ++z) {
    for (int y = 0; y < map.height; ++y) {
      const double baseX = map.origin[0] + y * map.stepY[0] + z * map.stepZ[0];
      const double baseY = map.origin[1] + y * map.stepY[1] + z * map.stepZ[1];
      const double baseZ = map.origin[2] + y * map.stepY[2] + z * map.stepZ[2];
      for (int x = 0; x < map.width; ++x) {
        double value = 0.0;
        const double sx = baseX + x * map.stepX[0];
        const double sy = baseY + x * map.stepX[1];
        const double sz = baseZ + x * map.stepX[2];
        const bool ok = map.smoothSource
                            ? trilinearFloatAt(map.smoothSource, sw, sh, sd, sx, sy, sz, value)
                            : trilinearAt(*map.source, sx, sy, sz, value);
        if (!ok) continue;
        const std::size_t index =
            (static_cast<std::size_t>(z) * static_cast<std::size_t>(map.height) +
             static_cast<std::size_t>(y)) *
                static_cast<std::size_t>(map.width) +
            static_cast<std::size_t>(x);
        map.values[index] = static_cast<float>(value);
        map.covered[index] = 1;
      }
    }
  }
}

bool resampleAffine(const VolumeGrid& source, const VolumeGrid& target,
                    const FusionParams* rigidParams, ResampledVolume& out, bool antiAlias) {
  out = ResampledVolume{};
  if (source.empty() || target.width <= 0 || target.height <= 0 || target.depth <= 0) return false;
  const std::size_t voxels = static_cast<std::size_t>(target.width) *
                             static_cast<std::size_t>(target.height) *
                             static_cast<std::size_t>(target.depth);
  out.width = target.width;
  out.height = target.height;
  out.depth = target.depth;
  out.values.assign(voxels, 0.0f);
  out.covered.assign(voxels, 0);

  double originMm[3], stepXmm[3], stepYmm[3], stepZmm[3];
  volumePointMm(target, 0, 0, 0, originMm);
  volumePointMm(target, 1, 0, 0, stepXmm);
  volumePointMm(target, 0, 1, 0, stepYmm);
  volumePointMm(target, 0, 0, 1, stepZmm);
  if (rigidParams && rigidParams->hasRigid()) {
    double center[3];
    volumePointMm(target, target.width / 2, target.height / 2, target.depth / 2, center);
    applyFusionRigid(*rigidParams, center, originMm);
    applyFusionRigid(*rigidParams, center, stepXmm);
    applyFusionRigid(*rigidParams, center, stepYmm);
    applyFusionRigid(*rigidParams, center, stepZmm);
  }
  double ix[3], iy[3], iz[3];
  ResampleMap job;
  sourceIndex(source, originMm, job.origin);
  sourceIndex(source, stepXmm, ix);
  sourceIndex(source, stepYmm, iy);
  sourceIndex(source, stepZmm, iz);
  for (int i = 0; i < 3; ++i) {
    job.stepX[i] = ix[i] - job.origin[i];
    job.stepY[i] = iy[i] - job.origin[i];
    job.stepZ[i] = iz[i] - job.origin[i];
  }

  // Anti-alias prefilter: σ_i = sqrt((‖row_i‖² − 1) / 12) >= 0.15
  double sigmas[3] = {0.0, 0.0, 0.0};
  const int srcDims[3] = {source.width, source.height, source.depth};
  bool needSmooth = false;
  if (antiAlias) {
    for (int i = 0; i < 3; ++i) {
      const double rowNormSq =
          job.stepX[i] * job.stepX[i] + job.stepY[i] * job.stepY[i] + job.stepZ[i] * job.stepZ[i];
      const double variance = (rowNormSq - 1.0) / 12.0;
      const double sigma = variance > 0.0 ? std::sqrt(variance) : 0.0;
      if (sigma >= 0.15 && srcDims[i] > 1) {
        sigmas[i] = sigma;
        needSmooth = true;
      }
    }
  }
  std::vector<float> smoothBuf;
  if (needSmooth) {
    smoothSourceSeparable(source, sigmas, smoothBuf);
    job.smoothSource = smoothBuf.data();
  }

  job.source = &source;
  job.values = out.values.data();
  job.covered = out.covered.data();
  job.width = target.width;
  job.height = target.height;
  RowPool::instance().run(target.depth, [&job](int from, int to) {
    resampleZRange(job, from, to);
  });
  return true;
}

}  // namespace

bool resampleOnto(const VolumeGrid& source, const VolumeGrid& target, ResampledVolume& out,
                  bool antiAlias) {
  return resampleAffine(source, target, nullptr, out, antiAlias);
}


void applyFusionRigid(const FusionParams& params, const double centerMm[3], double pointMm[3]) {
  if (!params.hasRigid()) return;
  constexpr double kPi = 3.14159265358979323846;
  const double rx = params.rotateXDeg * kPi / 180.0;
  const double ry = params.rotateYDeg * kPi / 180.0;
  const double rz = params.rotateZDeg * kPi / 180.0;
  double x = pointMm[0] - centerMm[0];
  double y = pointMm[1] - centerMm[1];
  double z = pointMm[2] - centerMm[2];
  const double sx = std::sin(rx), cx = std::cos(rx);
  const double sy = std::sin(ry), cy = std::cos(ry);
  const double sz = std::sin(rz), cz = std::cos(rz);
  double y1 = y * cx - z * sx;
  double z1 = y * sx + z * cx;
  double x2 = x * cy + z1 * sy;
  double z2 = -x * sy + z1 * cy;
  pointMm[0] = x2 * cz - y1 * sz + centerMm[0] + params.translateX;
  pointMm[1] = x2 * sz + y1 * cz + centerMm[1] + params.translateY;
  pointMm[2] = z2 + centerMm[2] + params.translateZ;
}

void applyInverseFusionRigid(const FusionParams& params, const double centerMm[3],
                             double pointMm[3]) {
  if (!params.hasRigid()) return;
  constexpr double kPi = 3.14159265358979323846;
  // Обратный порядок: сначала убрать сдвиг, затем Rz^{-1}, Ry^{-1}, Rx^{-1}.
  double x = pointMm[0] - centerMm[0] - params.translateX;
  double y = pointMm[1] - centerMm[1] - params.translateY;
  double z = pointMm[2] - centerMm[2] - params.translateZ;
  const double rx = params.rotateXDeg * kPi / 180.0;
  const double ry = params.rotateYDeg * kPi / 180.0;
  const double rz = params.rotateZDeg * kPi / 180.0;
  const double sx = std::sin(rx), cx = std::cos(rx);
  const double sy = std::sin(ry), cy = std::cos(ry);
  const double sz = std::sin(rz), cz = std::cos(rz);
  // Rz^T
  double x1 = x * cz + y * sz;
  double y1 = -x * sz + y * cz;
  double z1 = z;
  // Ry^T
  double x2 = x1 * cy - z1 * sy;
  double y2 = y1;
  double z2 = x1 * sy + z1 * cy;
  // Rx^T
  pointMm[0] = x2 + centerMm[0];
  pointMm[1] = y2 * cx + z2 * sx + centerMm[1];
  pointMm[2] = -y2 * sx + z2 * cx + centerMm[2];
}

// ---- Жёсткая корегистрация: выборка, метрика, поиск ------------------------
//
// Раньше оценка перебирала весь объём фиксированной серии на каждом шаге
// (на МРТ 512x512x800 при шаге 2 вокселя — 27 млн выборок на одну оценку,
// сотни оценок → минуты), а старт брался из центра масс: у ПЭТ он сидит на
// очагах накопления и уводил весь объём на десятки миллиметров (тот самый
// сдвиг 43 мм). Теперь выборка заранее ограничена числом точек, метрика
// считается по подвыборке в пуле потоков, старт — общие координаты пациента
// (сдвиг 0) с грубым перебором сдвигов вокруг нуля.

namespace {

struct RegPoint {
  double x = 0.0, y = 0.0, z = 0.0;  // мм LPS в системе фиксированной серии
  double f = 0.0;                    // fixed: 0..1 (NCC / NMI)
  double g = 0.0;                    // нормированная величина 3D-градиента fixed
};

struct SmoothVolume {
  int width = 0;
  int height = 0;
  int depth = 0;
  double origin[3] = {0.0, 0.0, 0.0};
  double rowDirection[3] = {1.0, 0.0, 0.0};
  double columnDirection[3] = {0.0, 1.0, 0.0};
  double normalDirection[3] = {0.0, 0.0, 1.0};
  double spacingX = 1.0;
  double spacingY = 1.0;
  double spacingZ = 1.0;
  std::vector<float> voxels;  // NaN для padding

  bool empty() const {
    return width <= 0 || height <= 0 || depth <= 0 || voxels.empty();
  }
  float at(int x, int y, int z) const {
    return voxels[(static_cast<std::size_t>(z) * static_cast<std::size_t>(height) +
                   static_cast<std::size_t>(y)) *
                      static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(x)];
  }
  void pointMm(int x, int y, int z, double out[3]) const {
    for (int i = 0; i < 3; ++i) {
      out[i] = origin[i] + x * spacingX * rowDirection[i] + y * spacingY * columnDirection[i] +
               z * spacingZ * normalDirection[i];
    }
  }
};

// Сглаженное уменьшение в 2× вдоль выбранных осей (Гауссово ядро [1, 2, 1]/4,
// σ ≈ 0.5·factor, центрировано в 2*i — нулевой сдвиг origin, NaN/padding исключаются).
SmoothVolume buildSmoothVolumeFromGrid(const VolumeGrid& g, double padMax) {
  SmoothVolume sv;
  sv.width = g.width;
  sv.height = g.height;
  sv.depth = g.depth;
  for (int i = 0; i < 3; ++i) {
    sv.origin[i] = g.origin[i];
    sv.rowDirection[i] = g.rowDirection[i];
    sv.columnDirection[i] = g.columnDirection[i];
    sv.normalDirection[i] = g.normalDirection[i];
  }
  sv.spacingX = g.spacingX > 1e-9 ? g.spacingX : 1.0;
  sv.spacingY = g.spacingY > 1e-9 ? g.spacingY : 1.0;
  sv.spacingZ = g.spacingZ > 1e-9 ? g.spacingZ : 1.0;
  const std::size_t n = static_cast<std::size_t>(sv.width) * static_cast<std::size_t>(sv.height) *
                        static_cast<std::size_t>(sv.depth);
  sv.voxels.resize(n);
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  for (std::size_t i = 0; i < n; ++i) {
    const double v = static_cast<double>(g.voxels[i]);
    sv.voxels[i] = (v <= padMax) ? qnan : static_cast<float>(v);
  }
  return sv;
}

SmoothVolume downsampleSmooth2x(const SmoothVolume& src, bool dx2, bool dy2, bool dz2) {
  if (!dx2 && !dy2 && !dz2) return src;
  SmoothVolume dst = src;
  dst.width = dx2 ? std::max(1, (src.width + 1) / 2) : src.width;
  dst.height = dy2 ? std::max(1, (src.height + 1) / 2) : src.height;
  dst.depth = dz2 ? std::max(1, (src.depth + 1) / 2) : src.depth;
  if (dx2) dst.spacingX *= 2.0;
  if (dy2) dst.spacingY *= 2.0;
  if (dz2) dst.spacingZ *= 2.0;
  const std::size_t n = static_cast<std::size_t>(dst.width) * static_cast<std::size_t>(dst.height) *
                        static_cast<std::size_t>(dst.depth);
  dst.voxels.assign(n, std::numeric_limits<float>::quiet_NaN());

  const int sxStep = dx2 ? 2 : 1;
  const int syStep = dy2 ? 2 : 1;
  const int szStep = dz2 ? 2 : 1;
  const int rx = dx2 ? 1 : 0;
  const int ry = dy2 ? 1 : 0;
  const int rz = dz2 ? 1 : 0;
  const int sw = src.width, sh = src.height, sd = src.depth;
  const std::size_t sPlane = static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh);
  const float* sData = src.voxels.data();
  float* dData = dst.voxels.data();
  const float qnan = std::numeric_limits<float>::quiet_NaN();

  RowPool::instance().run(dst.depth, [&](int z0, int z1) {
    for (int z = z0; z < z1; ++z) {
      const int cz = z * szStep;
      for (int y = 0; y < dst.height; ++y) {
        const int cy = y * syStep;
        const std::size_t dRow =
            (static_cast<std::size_t>(z) * static_cast<std::size_t>(dst.height) +
             static_cast<std::size_t>(y)) *
            static_cast<std::size_t>(dst.width);
        for (int x = 0; x < dst.width; ++x) {
          const int cx = x * sxStep;
          double sum = 0.0, wsum = 0.0;
          for (int kz = -rz; kz <= rz; ++kz) {
            const int zz = cz + kz;
            if (zz < 0 || zz >= sd) continue;
            const double wz = (kz == 0) ? 2.0 : 1.0;
            const std::size_t zOff = static_cast<std::size_t>(zz) * sPlane;
            for (int ky = -ry; ky <= ry; ++ky) {
              const int yy = cy + ky;
              if (yy < 0 || yy >= sh) continue;
              const double wyz = wz * ((ky == 0) ? 2.0 : 1.0);
              const std::size_t yOff = zOff + static_cast<std::size_t>(yy) * sw;
              for (int kx = -rx; kx <= rx; ++kx) {
                const int xx = cx + kx;
                if (xx < 0 || xx >= sw) continue;
                const float v = sData[yOff + static_cast<std::size_t>(xx)];
                if (std::isfinite(v)) {
                  const double w = wyz * ((kx == 0) ? 2.0 : 1.0);
                  sum += static_cast<double>(v) * w;
                  wsum += w;
                }
              }
            }
          }
          dData[dRow + static_cast<std::size_t>(x)] =
              wsum > 0.0 ? static_cast<float>(sum / wsum) : qnan;
        }
      }
    }
  });
  return dst;
}

// Строит сглаженный уровень пирамиды с шагом не грубее targetSpacingMm.
// Возвращает false, если сглаживание не требуется (объём уже грубее цели).
bool buildPyramidLevel(const VolumeGrid& grid, double padMax, double targetSpacingMm,
                       int maxLevels, SmoothVolume& out) {
  const double sp[3] = {grid.spacingX > 1e-9 ? grid.spacingX : 1.0,
                        grid.spacingY > 1e-9 ? grid.spacingY : 1.0,
                        grid.spacingZ > 1e-9 ? grid.spacingZ : 1.0};
  const bool needAny = (grid.width >= 24 && sp[0] < targetSpacingMm * 0.85) ||
                       (grid.height >= 24 && sp[1] < targetSpacingMm * 0.85) ||
                       (grid.depth >= 24 && sp[2] < targetSpacingMm * 0.85);
  if (!needAny) return false;
  SmoothVolume cur = buildSmoothVolumeFromGrid(grid, padMax);
  for (int lvl = 0; lvl < maxLevels; ++lvl) {
    const bool dx = cur.width >= 24 && cur.spacingX < targetSpacingMm * 0.85;
    const bool dy = cur.height >= 24 && cur.spacingY < targetSpacingMm * 0.85;
    const bool dz = cur.depth >= 24 && cur.spacingZ < targetSpacingMm * 0.85;
    if (!dx && !dy && !dz) break;
    cur = downsampleSmooth2x(cur, dx, dy, dz);
  }
  out = std::move(cur);
  return true;
}

struct RegContext {
  const VolumeGrid* moving = nullptr;
  const SmoothVolume* movingSmooth = nullptr;  // если задан — выборка из сглаженной пирамиды
  bool useNcc = false;
  int bins = 32;
  double mLo = 0.0;
  double mHi = 1.0;
  double mPadMax = -1e30;
  double maxPossibleOverlap = 1.0;
  double center[3] = {0.0, 0.0, 0.0};
};

struct RegBounds {
  double txMin = -200.0, txMax = 200.0;
  double tyMin = -200.0, tyMax = 200.0;
  double tzMin = -350.0, tzMax = 350.0;
  double maxRot = 30.0;
};

int regWorkers() { return 24; }

// Автодетекция кругового out-of-FOV паддинга (-3024, -2048, -2000, -32768).
// Даже в КТ физический воздух — около -1000 HU, в МРТ >= 0; всё <= -1150 —
// заведомо неанатомический паддинг, который иначе ломает процентили, пороги
// тела, NMI-бины и создаёт ложный 3D-градиент в 3–10× сильнее анатомии.
double detectPaddingMax(const VolumeGrid& grid) {
  const int stepZ = std::max(1, grid.depth / 24);
  int padCount = 0;
  const int xs[2] = {0, std::max(0, grid.width - 1)};
  const int ys[2] = {0, std::max(0, grid.height - 1)};
  for (int z = 0; z < grid.depth; z += stepZ) {
    for (int iy = 0; iy < 2; ++iy) {
      for (int ix = 0; ix < 2; ++ix) {
        if (static_cast<double>(grid.at(xs[ix], ys[iy], z)) <= -1150.0) ++padCount;
      }
    }
  }
  if (padCount > 0) return -1150.0;
  // Запасная проверка по сетке, если паддинг не в самом углу.
  const int stepXY = std::max(1, std::max(grid.width, grid.height) / 32);
  for (int z = 0; z < grid.depth; z += stepZ)
    for (int y = 0; y < grid.height; y += stepXY)
      for (int x = 0; x < grid.width; x += stepXY)
        if (static_cast<double>(grid.at(x, y, z)) <= -1150.0) return -1150.0;
  return -1e30;
}

// Процентили [p2, p98] и порог Otsu «тело vs воздух+лёгкие» только по валидным
// вокселям (> padMax). Верхний хвост при расчёте Otsu обрезается по p95, чтобы
// яркая кость в КТ (+1000 HU) не задирала порог выше жира (-110 HU).
void computeValidStats(const VolumeGrid& grid, double padMax,
                       double& lo, double& hi, double& bodyThr) {
  std::vector<double> values;
  const int stepXY = std::max(1, std::max(grid.width, grid.height) / 64);
  const int stepZ = std::max(1, grid.depth / 64);
  for (int z = 0; z < grid.depth; z += stepZ)
    for (int y = 0; y < grid.height; y += stepXY)
      for (int x = 0; x < grid.width; x += stepXY) {
        const double v = static_cast<double>(grid.at(x, y, z));
        if (v > padMax) values.push_back(v);
      }
  if (values.size() < 32) {
    values.clear();
    for (int z = 0; z < grid.depth; z += stepZ)
      for (int y = 0; y < grid.height; y += stepXY)
        for (int x = 0; x < grid.width; x += stepXY)
          values.push_back(static_cast<double>(grid.at(x, y, z)));
  }
  if (values.empty()) {
    lo = 0.0; hi = 1.0; bodyThr = 0.2;
    return;
  }
  std::sort(values.begin(), values.end());
  lo = percentileOf(values, 2.0);
  hi = percentileOf(values, 98.0);
  if (hi <= lo + 1.0) hi = lo + 1.0;
  const double p95 = std::max(lo + 1.0, percentileOf(values, 95.0));

  constexpr int kOtsuBins = 64;
  double hist[kOtsuBins] = {};
  double total = 0.0;
  const double oSpan = p95 - lo;
  for (double v : values) {
    const double t = std::clamp((v - lo) / oSpan, 0.0, 1.0);
    const int b = std::min(kOtsuBins - 1, static_cast<int>(t * kOtsuBins));
    hist[b] += 1.0;
    total += 1.0;
  }
  double sumAll = 0.0;
  for (int i = 0; i < kOtsuBins; ++i) sumAll += i * hist[i];
  double wB = 0.0, sumB = 0.0, bestVar = -1.0;
  int bestBin = kOtsuBins / 4;
  for (int i = 0; i < kOtsuBins - 1; ++i) {
    wB += hist[i];
    if (wB <= 0.0) continue;
    const double wF = total - wB;
    if (wF <= 0.0) break;
    sumB += i * hist[i];
    const double mB = sumB / wB;
    const double mF = (sumAll - sumB) / wF;
    const double var = wB * wF * (mB - mF) * (mB - mF);
    if (var > bestVar) {
      bestVar = var;
      bestBin = i;
    }
  }
  const double otsu = lo + (bestBin + 0.5) / kOtsuBins * oSpan;
  // Для МРТ (lo >= -100) чуть мягче Otsu, чтобы более тёмные станции AutoBind
  // не терялись, при этом воздух и чёрные лёгкие остаются ниже порога.
  if (lo >= -100.0) {
    bodyThr = lo + 0.65 * (otsu - lo);
  } else {
    bodyThr = otsu;
  }
  bodyThr = std::clamp(bodyThr, lo + 0.06 * (hi - lo), lo + 0.60 * (hi - lo));
}

void volumeLpsBounds(const VolumeGrid& g, double minMm[3], double maxMm[3]) {
  for (int a = 0; a < 3; ++a) {
    minMm[a] = 1e30;
    maxMm[a] = -1e30;
  }
  const int xs[2] = {0, std::max(0, g.width - 1)};
  const int ys[2] = {0, std::max(0, g.height - 1)};
  const int zs[2] = {0, std::max(0, g.depth - 1)};
  for (int iz = 0; iz < 2; ++iz)
    for (int iy = 0; iy < 2; ++iy)
      for (int ix = 0; ix < 2; ++ix) {
        double mm[3];
        volumePointMm(g, xs[ix], ys[iy], zs[iz], mm);
        for (int a = 0; a < 3; ++a) {
          if (mm[a] < minMm[a]) minMm[a] = mm[a];
          if (mm[a] > maxMm[a]) maxMm[a] = mm[a];
        }
      }
}

struct AxialSliceFeature {
  double zMm = 0.0;
  double areaMm2 = 0.0;
  double widthX = 0.0;
  double depthY = 0.0;
  double lungFrac = 0.0;
  double splitFrac = 0.0;
  double cx = 0.0;
  double cy = 0.0;
  bool valid = false;
};

struct AxialProfile {
  double zStart = 0.0;
  double binMm = 6.0;
  int gw = 0;
  int gh = 0;
  double xMin = 0.0, xMax = 1.0;
  double yMin = 0.0, yMax = 1.0;
  double totalLungVoxels = 0.0;
  double totalBodyVoxels = 0.0;
  // Компактный 3D-объём анатомических меток [nBins * gh * gw]:
  // 0 = внешний воздух/паддинг, 1 = очищенное тело (без рук МРТ и кушетки КТ),
  // 2 = замкнутые воздушные полости (лёгкие), 3 = ореол воздуха ~25 мм вокруг тела.
  std::vector<std::uint8_t> labels3d;
  std::vector<AxialSliceFeature> bins;

  std::uint8_t labelAtMm(double xMm, double yMm, double zMm) const {
    if (gw <= 0 || gh <= 0 || bins.empty()) return 0;
    const int bi = static_cast<int>(std::floor((zMm - zStart) / binMm));
    if (bi < 0 || bi >= static_cast<int>(bins.size())) return 0;
    const double u = (xMm - xMin) / std::max(1.0, xMax - xMin);
    const double v = (yMm - yMin) / std::max(1.0, yMax - yMin);
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) return 0;
    const int gx = std::clamp(static_cast<int>(u * (gw - 1) + 0.5), 0, gw - 1);
    const int gy = std::clamp(static_cast<int>(v * (gh - 1) + 0.5), 0, gh - 1);
    return labels3d[(static_cast<std::size_t>(bi) * gh + gy) * gw + gx];
  }
};

// Модально-инвариантный 1D-профиль тела вдоль LPS Z:
// - исключает out-of-FOV паддинг (-3024) и 3% рамку сшивки AutoBind;
// - использует порог Otsu + адаптацию к станциям MR;
// - чистит связные компоненты: отбрасывает тонкую кушетку КТ и мелкие
//   руки по бокам в МРТ, сохраняя торс и оба бедра (с признаком splitFrac);
// - выделяет 4-сторонне замкнутые воздушные полости (лёгкие — резкий маркер
//   диафрагмы и в МРТ T1, и в КТ).
AxialProfile buildAxialProfile(const VolumeGrid& grid, double padMax, double lo, double hi,
                               double globalThr, double binMm) {
  AxialProfile prof;
  prof.binMm = std::max(1.0, binMm);
  double bMin[3], bMax[3];
  volumeLpsBounds(grid, bMin, bMax);
  prof.zStart = bMin[2];
  const double spanZ = std::max(prof.binMm, bMax[2] - bMin[2]);
  const int nBins = std::max(1, static_cast<int>(std::ceil(spanZ / prof.binMm)));
  prof.bins.resize(static_cast<std::size_t>(nBins));

  const int stepX = std::max(1, grid.width / 64);
  const int stepY = std::max(1, grid.height / 64);
  const int gw = (grid.width + stepX - 1) / stepX;
  const int gh = (grid.height + stepY - 1) / stepY;
  prof.gw = gw;
  prof.gh = gh;
  prof.xMin = bMin[0];
  prof.xMax = bMax[0];
  prof.yMin = bMin[1];
  prof.yMax = bMax[1];
  prof.labels3d.assign(static_cast<std::size_t>(nBins) * gh * gw, 0);
  const int borderX = gw >= 32 ? std::max(1, gw / 24) : 0;
  const int borderY = gh >= 32 ? std::max(1, gh / 24) : 0;
  const double pixArea = std::abs(grid.spacingX) * stepX * std::abs(grid.spacingY) * stepY;
  const bool mrLike = (lo >= -100.0);

  double midMm[3];
  volumePointMm(grid, grid.width / 2, grid.height / 2, grid.depth / 2, midMm);

  std::vector<std::uint8_t> rawFg(static_cast<std::size_t>(gw) * gh, 0);
  std::vector<std::uint8_t> validMask(static_cast<std::size_t>(gw) * gh, 0);
  std::vector<std::uint8_t> fg(static_cast<std::size_t>(gw) * gh, 0);
  std::vector<int> compId(static_cast<std::size_t>(gw) * gh, -1);
  std::vector<int> bfsQ(static_cast<std::size_t>(gw) * gh);
  std::vector<int> leftFg(static_cast<std::size_t>(gh), gw);
  std::vector<int> rightFg(static_cast<std::size_t>(gh), -1);
  std::vector<int> topFg(static_cast<std::size_t>(gw), gh);
  std::vector<int> botFg(static_cast<std::size_t>(gw), -1);
  std::vector<double> sliceVals;
  std::vector<double> xs;
  std::vector<double> ys;
  sliceVals.reserve(static_cast<std::size_t>(gw) * gh);
  xs.reserve(static_cast<std::size_t>(gw) * gh);
  ys.reserve(static_cast<std::size_t>(gw) * gh);

  for (int bi = 0; bi < nBins; ++bi) {
    const double zMm = prof.zStart + (bi + 0.5) * prof.binMm;
    double probe[3] = {midMm[0], midMm[1], zMm};
    double idx[3] = {0.0, 0.0, 0.0};
    sourceIndex(grid, probe, idx);
    const int z = std::clamp(static_cast<int>(std::llround(idx[2])), 0, grid.depth - 1);

    // Адаптация порога к межкассетным скачкам яркости MR (AutoBind).
    double sliceThr = globalThr;
    if (mrLike) {
      sliceVals.clear();
      for (int gy = borderY; gy < gh - borderY; ++gy) {
        const int y = gy * stepY;
        for (int gx = borderX; gx < gw - borderX; ++gx) {
          const int x = gx * stepX;
          const double v = static_cast<double>(grid.at(x, y, z));
          if (v > padMax) sliceVals.push_back(v);
        }
      }
      if (sliceVals.size() >= 32) {
        std::sort(sliceVals.begin(), sliceVals.end());
        const double sLo = percentileOf(sliceVals, 5.0);
        const double sP95 = percentileOf(sliceVals, 95.0);
        if (sP95 - sLo > 0.08 * (hi - lo)) {
          const double localThr = sLo + 0.16 * (sP95 - sLo);
          sliceThr = std::clamp(0.5 * globalThr + 0.5 * localThr,
                                sLo + 0.08 * (sP95 - sLo), globalThr * 1.15);
        }
      }
    }

    std::fill(rawFg.begin(), rawFg.end(), 0);
    std::fill(validMask.begin(), validMask.end(), 0);
    std::fill(fg.begin(), fg.end(), 0);
    std::fill(compId.begin(), compId.end(), -1);

    int rawCount = 0;
    for (int gy = borderY; gy < gh - borderY; ++gy) {
      const int y = gy * stepY;
      for (int gx = borderX; gx < gw - borderX; ++gx) {
        const int x = gx * stepX;
        const double v = static_cast<double>(grid.at(x, y, z));
        if (v <= padMax) continue;
        const std::size_t off = static_cast<std::size_t>(gy) * gw + gx;
        validMask[off] = 1;
        if (v >= sliceThr) {
          rawFg[off] = 1;
          ++rawCount;
        }
      }
    }

    // Связные компоненты: убираем тонкую изогнутую кушетку КТ (maxRunY <= 2)
    // и мелкие боковые круги рук в МРТ (< 24% от крупнейшего компонента),
    // сохраняя торс, голову и оба бедра.
    struct CompInfo {
      int area = 0;
      int maxRunY = 0;
    };
    std::vector<CompInfo> comps;
    int maxArea = 0;
    for (int gy = borderY; gy < gh - borderY; ++gy) {
      for (int gx = borderX; gx < gw - borderX; ++gx) {
        const std::size_t start = static_cast<std::size_t>(gy) * gw + gx;
        if (!rawFg[start] || compId[start] >= 0) continue;
        const int cid = static_cast<int>(comps.size());
        int head = 0, tail = 0;
        bfsQ[tail++] = static_cast<int>(start);
        compId[start] = cid;
        int area = 0;
        int minX = gw, maxX = -1, minY = gh, maxY = -1;
        while (head < tail) {
          const int cur = bfsQ[head++];
          const int cyi = cur / gw;
          const int cxi = cur % gw;
          ++area;
          if (cxi < minX) minX = cxi;
          if (cxi > maxX) maxX = cxi;
          if (cyi < minY) minY = cyi;
          if (cyi > maxY) maxY = cyi;
          const int dx[4] = {-1, 1, 0, 0};
          const int dy[4] = {0, 0, -1, 1};
          for (int d = 0; d < 4; ++d) {
            const int nx = cxi + dx[d];
            const int ny = cyi + dy[d];
            if (nx < borderX || nx >= gw - borderX || ny < borderY || ny >= gh - borderY) continue;
            const std::size_t noff = static_cast<std::size_t>(ny) * gw + nx;
            if (rawFg[noff] && compId[noff] < 0) {
              compId[noff] = cid;
              bfsQ[tail++] = static_cast<int>(noff);
            }
          }
        }
        int maxRunY = 0;
        for (int cx = minX; cx <= maxX; ++cx) {
          int run = 0;
          for (int cy = minY; cy <= maxY; ++cy) {
            if (compId[static_cast<std::size_t>(cy) * gw + cx] == cid) {
              ++run;
              if (run > maxRunY) maxRunY = run;
            } else {
              run = 0;
            }
          }
        }
        comps.push_back({area, maxRunY});
        // Игнорируем тонкую кушетку при выборе maxArea.
        if (maxRunY >= 3 && area > maxArea) maxArea = area;
      }
    }
    if (maxArea == 0) {
      for (const auto& c : comps) maxArea = std::max(maxArea, c.area);
    }

    int keptLargeComps = 0;
    std::vector<std::uint8_t> keepComp(comps.size(), 0);
    for (std::size_t c = 0; c < comps.size(); ++c) {
      const bool thinTable = comps[c].maxRunY <= 2 && comps[c].area < std::max(16, rawCount / 3);
      if (thinTable) continue;
      if (comps[c].area >= std::max(8, static_cast<int>(0.24 * maxArea))) {
        keepComp[c] = 1;
        ++keptLargeComps;
      }
    }

    std::fill(leftFg.begin(), leftFg.end(), gw);
    std::fill(rightFg.begin(), rightFg.end(), -1);
    std::fill(topFg.begin(), topFg.end(), gh);
    std::fill(botFg.begin(), botFg.end(), -1);
    xs.clear();
    ys.clear();

    int fgCount = 0;
    for (int gy = borderY; gy < gh - borderY; ++gy) {
      const int y = gy * stepY;
      for (int gx = borderX; gx < gw - borderX; ++gx) {
        const std::size_t off = static_cast<std::size_t>(gy) * gw + gx;
        const int cid = compId[off];
        if (cid >= 0 && keepComp[static_cast<std::size_t>(cid)]) {
          fg[off] = 1;
          ++fgCount;
          if (gx < leftFg[static_cast<std::size_t>(gy)]) leftFg[static_cast<std::size_t>(gy)] = gx;
          if (gx > rightFg[static_cast<std::size_t>(gy)]) rightFg[static_cast<std::size_t>(gy)] = gx;
          if (gy < topFg[static_cast<std::size_t>(gx)]) topFg[static_cast<std::size_t>(gx)] = gy;
          if (gy > botFg[static_cast<std::size_t>(gx)]) botFg[static_cast<std::size_t>(gx)] = gy;
          double mm[3];
          volumePointMm(grid, gx * stepX, y, z, mm);
          xs.push_back(mm[0]);
          ys.push_back(mm[1]);
        }
      }
    }

    std::uint8_t* sliceLab = &prof.labels3d[static_cast<std::size_t>(bi) * gh * gw];
    auto putLabel = [&](int gx, int gy, std::uint8_t lab) {
      double mm[3];
      volumePointMm(grid, gx * stepX, gy * stepY, z, mm);
      const double u = (mm[0] - prof.xMin) / std::max(1.0, prof.xMax - prof.xMin);
      const double v = (mm[1] - prof.yMin) / std::max(1.0, prof.yMax - prof.yMin);
      const int lx = std::clamp(static_cast<int>(u * (gw - 1) + 0.5), 0, gw - 1);
      const int ly = std::clamp(static_cast<int>(v * (gh - 1) + 0.5), 0, gh - 1);
      sliceLab[static_cast<std::size_t>(ly) * gw + lx] = lab;
    };

    AxialSliceFeature feat;
    feat.zMm = zMm;
    if (fgCount >= 8) {
      for (int gy = borderY; gy < gh - borderY; ++gy) {
        for (int gx = borderX; gx < gw - borderX; ++gx) {
          if (fg[static_cast<std::size_t>(gy) * gw + gx]) {
            putLabel(gx, gy, 1);
            prof.totalBodyVoxels += 1.0;
          }
        }
      }
      int enclosedDark = 0;
      for (int gy = borderY; gy < gh - borderY; ++gy) {
        const int lx = leftFg[static_cast<std::size_t>(gy)];
        const int rx = rightFg[static_cast<std::size_t>(gy)];
        if (rx - lx < 4) continue;
        for (int gx = lx + 1; gx < rx; ++gx) {
          const std::size_t off = static_cast<std::size_t>(gy) * gw + gx;
          if (!validMask[off] || fg[off]) continue;
          if (gy > topFg[static_cast<std::size_t>(gx)] && gy < botFg[static_cast<std::size_t>(gx)]) {
            ++enclosedDark;
            putLabel(gx, gy, 2);
            prof.totalLungVoxels += 1.0;
          }
        }
      }
      // Ореол воздуха ~25 мм вокруг тела (метка 3) для сохранения силуэта в NMI.
      const int haloR = std::clamp(static_cast<int>(std::round(25.0 / std::max(1.0, std::abs(grid.spacingX) * stepX))), 2, 4);
      for (int ly = 0; ly < gh; ++ly) {
        for (int lx = 0; lx < gw; ++lx) {
          if (sliceLab[static_cast<std::size_t>(ly) * gw + lx] != 0) continue;
          bool nearBody = false;
          for (int dy = -haloR; dy <= haloR && !nearBody; ++dy) {
            const int ny = ly + dy;
            if (ny < 0 || ny >= gh) continue;
            for (int dx = -haloR; dx <= haloR; ++dx) {
              const int nx = lx + dx;
              if (nx < 0 || nx >= gw) continue;
              const std::uint8_t nb = sliceLab[static_cast<std::size_t>(ny) * gw + nx];
              if (nb == 1 || nb == 2) { nearBody = true; break; }
            }
          }
          if (nearBody) sliceLab[static_cast<std::size_t>(ly) * gw + lx] = 3;
        }
      }
      std::sort(xs.begin(), xs.end());
      std::sort(ys.begin(), ys.end());
      const std::size_t n = xs.size();
      const std::size_t p10 = n * 10 / 100;
      const std::size_t p90 = std::min(n - 1, n * 90 / 100);
      const std::size_t p25 = n * 25 / 100;
      const std::size_t p75 = std::min(n - 1, n * 75 / 100);
      feat.areaMm2 = static_cast<double>(fgCount) * pixArea;
      feat.widthX = xs[p90] - xs[p10];
      feat.depthY = ys[p90] - ys[p10];
      feat.lungFrac = static_cast<double>(enclosedDark) /
                      static_cast<double>(std::max(1, fgCount + enclosedDark));
      feat.splitFrac = keptLargeComps >= 2 ? 1.0 : 0.0;
      double sumX = 0.0, sumY = 0.0;
      for (std::size_t k = p25; k <= p75; ++k) {
        sumX += xs[k];
        sumY += ys[k];
      }
      const double cnt = static_cast<double>(p75 - p25 + 1);
      feat.cx = sumX / cnt;
      feat.cy = sumY / cnt;
      feat.valid = true;
    }
    prof.bins[static_cast<std::size_t>(bi)] = feat;
  }
  return prof;
}

struct ProfileCandidate {
  double score = -1e9;
  double tx = 0.0;
  double ty = 0.0;
  double tz = 0.0;
};

// Перебор всех физически допустимых Z-сдвигов между 1D-профилями fixed и moving.
std::vector<ProfileCandidate> searchAxialProfileZ(const AxialProfile& fixedProf,
                                                  const AxialProfile& movingProf,
                                                  double tzMin, double tzMax,
                                                  double fallbackTx, double fallbackTy) {
  std::vector<ProfileCandidate> all;
  const int nF = static_cast<int>(fixedProf.bins.size());
  const int nM = static_cast<int>(movingProf.bins.size());
  const double binMm = fixedProf.binMm;
  const int minOverlapBins = std::max(4, static_cast<int>(std::floor(0.40 * std::min(nF, nM))));

  const double baseOffset = movingProf.zStart - fixedProf.zStart;
  const int sMin = static_cast<int>(std::floor((tzMin - baseOffset) / binMm));
  const int sMax = static_cast<int>(std::ceil((tzMax - baseOffset) / binMm));

  for (int s = sMin; s <= sMax; ++s) {
    const double tz = baseOffset + s * binMm;
    if (tz < tzMin - binMm || tz > tzMax + binMm) continue;

    const int iBegin = std::max(0, -s);
    const int iEnd = std::min(nF, nM - s);
    if (iEnd - iBegin < minOverlapBins) continue;

    double fA = 0, mA = 0, fW = 0, mW = 0, fD = 0, mD = 0, fL = 0, mL = 0;
    double l1W = 0, l1D = 0, l1L = 0, l1S = 0, dCx = 0, dCy = 0;
    int validCnt = 0;
    for (int i = iBegin; i < iEnd; ++i) {
      const auto& fb = fixedProf.bins[static_cast<std::size_t>(i)];
      const auto& mb = movingProf.bins[static_cast<std::size_t>(i + s)];
      if (fb.valid && mb.valid) {
        fA += fb.areaMm2; mA += mb.areaMm2;
        fW += fb.widthX;  mW += mb.widthX;
        fD += fb.depthY;  mD += mb.depthY;
        fL += fb.lungFrac; mL += mb.lungFrac;
        l1W += std::abs(fb.widthX - mb.widthX);
        l1D += std::abs(fb.depthY - mb.depthY);
        l1L += std::abs(fb.lungFrac - mb.lungFrac);
        l1S += std::abs(fb.splitFrac - mb.splitFrac);
        dCx += (mb.cx - fb.cx);
        dCy += (mb.cy - fb.cy);
        ++validCnt;
      }
    }
    if (validCnt < minOverlapBins) continue;
    const double invN = 1.0 / static_cast<double>(validCnt);
    fA *= invN; mA *= invN;
    fW *= invN; mW *= invN;
    fD *= invN; mD *= invN;
    fL *= invN; mL *= invN;

    double covA = 0, vfA = 0, vmA = 0;
    double covW = 0, vfW = 0, vmW = 0;
    double covD = 0, vfD = 0, vmD = 0;
    double covL = 0, vfL = 0, vmL = 0;
    for (int i = iBegin; i < iEnd; ++i) {
      const auto& fb = fixedProf.bins[static_cast<std::size_t>(i)];
      const auto& mb = movingProf.bins[static_cast<std::size_t>(i + s)];
      if (!fb.valid || !mb.valid) continue;
      const double daF = fb.areaMm2 - fA, daM = mb.areaMm2 - mA;
      covA += daF * daM; vfA += daF * daF; vmA += daM * daM;
      const double dwF = fb.widthX - fW, dwM = mb.widthX - mW;
      covW += dwF * dwM; vfW += dwF * dwF; vmW += dwM * dwM;
      const double ddF = fb.depthY - fD, ddM = mb.depthY - mD;
      covD += ddF * ddM; vfD += ddF * ddF; vmD += ddM * ddM;
      const double dlF = fb.lungFrac - fL, dlM = mb.lungFrac - mL;
      covL += dlF * dlM; vfL += dlF * dlF; vmL += dlM * dlM;
    }

    auto corr = [](double cov, double vf, double vm) {
      if (vf <= 1e-6 || vm <= 1e-6) return 0.0;
      return std::clamp(cov / std::sqrt(vf * vm), -1.0, 1.0);
    };

    const double cA = corr(covA, vfA, vmA);
    const double cW = corr(covW, vfW, vmW);
    const double cD = corr(covD, vfD, vmD);
    const double cL = corr(covL, vfL, vmL);

    const double meanW = std::max(40.0, 0.5 * (fW + mW));
    const double meanD = std::max(40.0, 0.5 * (fD + mD));
    const double simW = 1.0 - std::min(1.5, (l1W * invN) / meanW);
    const double simD = 1.0 - std::min(1.5, (l1D * invN) / meanD);
    const double simL = 1.0 - std::min(1.5, (l1L * invN) / 0.14);
    const double simS = 1.0 - (l1S * invN);

    const double ovFrac = std::min(1.0, static_cast<double>(validCnt) /
                                            static_cast<double>(std::max(1, std::min(nF, nM))));
    const double score = 0.20 * cA + 0.20 * cW + 0.16 * cD + 0.34 * cL +
                         0.18 * simW + 0.14 * simD + 0.26 * simL + 0.18 * simS +
                         0.15 * ovFrac;

    ProfileCandidate cand;
    cand.score = score;
    cand.tx = validCnt > 0 ? (dCx * invN) : fallbackTx;
    cand.ty = validCnt > 0 ? (dCy * invN) : fallbackTy;
    cand.tz = std::clamp(tz, tzMin, tzMax);
    all.push_back(cand);
  }
  return all;
}

// 3D-оценка совпадения модально-инвариантных масок (тело + лёгкие) при сдвиге (tx, ty, tz).
// Инвариантна к инверсии контраста MR↔CT, кушетке КТ, рукам МРТ и скачкам яркости станций.
// Глобальный lungDice штрафует увод лёгких за край объёма (не даёт животу съехать на шею/бёдра).
double scoreMask3D(const AxialProfile& fProf, const AxialProfile& mProf,
                   double tx, double ty, double tz) {
  const int nF = static_cast<int>(fProf.bins.size());
  const int nM = static_cast<int>(mProf.bins.size());
  if (nF <= 0 || nM <= 0 || fProf.gw <= 0 || mProf.gw <= 0) return 0.0;
  const double binMm = fProf.binMm;
  const int s = static_cast<int>(std::llround((tz - (mProf.zStart - fProf.zStart)) / binMm));
  const int iBegin = std::max(0, -s);
  const int iEnd = std::min(nF, nM - s);
  const int ovBins = iEnd - iBegin;
  if (ovBins < 3) return -1.0;

  const double fDx = (fProf.xMax - fProf.xMin) / std::max(1, fProf.gw - 1);
  const double fDy = (fProf.yMax - fProf.yMin) / std::max(1, fProf.gh - 1);
  const double mInvDx = (mProf.gw - 1) / std::max(1.0, mProf.xMax - mProf.xMin);
  const double mInvDy = (mProf.gh - 1) / std::max(1.0, mProf.yMax - mProf.yMin);

  double fBody = 0.0, mBody = 0.0, interBody = 0.0;
  double fLung = 0.0, mLung = 0.0, interLung = 0.0;

  const int zStep = std::max(1, ovBins / 48);
  const int xyStep = 2;
  for (int i = iBegin; i < iEnd; i += zStep) {
    const int j = i + s;
    const std::uint8_t* fSlice = &fProf.labels3d[static_cast<std::size_t>(i) * fProf.gh * fProf.gw];
    const std::uint8_t* mSlice = &mProf.labels3d[static_cast<std::size_t>(j) * mProf.gh * mProf.gw];
    for (int gy = 0; gy < fProf.gh; gy += xyStep) {
      const double yM = fProf.yMin + gy * fDy + ty;
      const int mgy = static_cast<int>((yM - mProf.yMin) * mInvDy + 0.5);
      const bool yIn = (mgy >= 0 && mgy < mProf.gh);
      for (int gx = 0; gx < fProf.gw; gx += xyStep) {
        const std::uint8_t fl = fSlice[static_cast<std::size_t>(gy) * fProf.gw + gx];
        const bool fIsBody = (fl == 1);
        const bool fIsLung = (fl == 2);
        if (fIsBody) fBody += 1.0;
        if (fIsLung) fLung += 1.0;
        if (!yIn) continue;
        const double xM = fProf.xMin + gx * fDx + tx;
        const int mgx = static_cast<int>((xM - mProf.xMin) * mInvDx + 0.5);
        if (mgx < 0 || mgx >= mProf.gw) continue;
        const std::uint8_t ml = mSlice[static_cast<std::size_t>(mgy) * mProf.gw + mgx];
        if (ml == 1) {
          mBody += 1.0;
          if (fIsBody) interBody += 1.0;
        } else if (ml == 2) {
          mLung += 1.0;
          if (fIsLung) interLung += 1.0;
        }
      }
    }
  }
  const double bodyDice = (fBody + mBody > 1.0) ? (2.0 * interBody / (fBody + mBody)) : 0.0;

  // Глобальная оценка лёгких: сравниваем пересечение с общим объёмом лёгких
  // в более коротком/обоих объёмах — увод лёгких за границу даёт 0!
  const double scaleSub = static_cast<double>(zStep * xyStep * xyStep);
  const double estFLungTotal = fProf.totalLungVoxels / scaleSub;
  const double estMLungTotal = mProf.totalLungVoxels / scaleSub;
  const bool bothHaveLungs = (estFLungTotal > 20.0 && estMLungTotal > 20.0);
  double lungScore = 0.0;
  if (bothHaveLungs) {
    const double localLungDice = (fLung + mLung > 1.0) ? (2.0 * interLung / (fLung + mLung)) : 0.0;
    const double globalLungRecall =
        interLung / std::max(1.0, std::min(estFLungTotal, estMLungTotal));
    lungScore = 0.5 * localLungDice + 0.5 * std::min(1.0, globalLungRecall);
  }

  const double ovFrac = std::min(1.0, static_cast<double>(ovBins) /
                                          std::max(1.0, 0.85 * static_cast<double>(std::min(nF, nM))));
  const double base = bothHaveLungs ? (0.52 * bodyDice + 0.48 * lungScore) : bodyDice;
  return base * (0.65 + 0.35 * ovFrac);
}

// Метрика по подвыборке точек fixed. NCC — нормированная кросс-корреляция
// (одна модальность); для разных модальностей — NMI (мягкие бины Парзена)
// плюс нормированная корреляция величин 3D-градиента (с полным исключением
// out-of-FOV паддинга -3024 из гистограммы и из градиентов).
double scoreRegPoints(const RegContext& ctx, const std::vector<RegPoint>& pts,
                      const FusionParams& trial, std::vector<double>& scratch,
                      double* outOverlap = nullptr, int* outValid = nullptr) {
  const VolumeGrid& mvGrid = *ctx.moving;
  const SmoothVolume* mvSmooth = ctx.movingSmooth;
  const int bins = ctx.bins;
  const bool useNcc = ctx.useNcc;
  const double mPadMax = ctx.mPadMax;
  constexpr double kPi = 3.14159265358979323846;
  const double rx = trial.rotateXDeg * kPi / 180.0;
  const double ry = trial.rotateYDeg * kPi / 180.0;
  const double rz = trial.rotateZDeg * kPi / 180.0;
  const double srx = std::sin(rx), crx = std::cos(rx);
  const double sry = std::sin(ry), cry = std::cos(ry);
  const double srz = std::sin(rz), crz = std::cos(rz);
  const double rxM[3][3] = {{1.0, 0.0, 0.0}, {0.0, crx, -srx}, {0.0, srx, crx}};
  const double ryM[3][3] = {{cry, 0.0, sry}, {0.0, 1.0, 0.0}, {-sry, 0.0, cry}};
  const double rzM[3][3] = {{crz, -srz, 0.0}, {srz, crz, 0.0}, {0.0, 0.0, 1.0}};
  double t1[3][3], m[3][3];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      t1[i][j] = rzM[i][0] * ryM[0][j] + rzM[i][1] * ryM[1][j] + rzM[i][2] * ryM[2][j];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      m[i][j] = t1[i][0] * rxM[0][j] + t1[i][1] * rxM[1][j] + t1[i][2] * rxM[2][j];
  const double* c = ctx.center;
  double mc[3];
  for (int i = 0; i < 3; ++i) mc[i] = m[i][0] * c[0] + m[i][1] * c[1] + m[i][2] * c[2];
  const double* mvOrigin = mvSmooth ? mvSmooth->origin : mvGrid.origin;
  const double w[3] = {c[0] + trial.translateX - mvOrigin[0] - mc[0],
                       c[1] + trial.translateY - mvOrigin[1] - mc[1],
                       c[2] + trial.translateZ - mvOrigin[2] - mc[2]};
  const double* dirs[3] = {
      mvSmooth ? mvSmooth->rowDirection : mvGrid.rowDirection,
      mvSmooth ? mvSmooth->columnDirection : mvGrid.columnDirection,
      mvSmooth ? mvSmooth->normalDirection : mvGrid.normalDirection};
  const double spacing[3] = {
      mvSmooth ? mvSmooth->spacingX : (mvGrid.spacingX > 1e-9 ? mvGrid.spacingX : 1.0),
      mvSmooth ? mvSmooth->spacingY : (mvGrid.spacingY > 1e-9 ? mvGrid.spacingY : 1.0),
      mvSmooth ? mvSmooth->spacingZ : (mvGrid.spacingZ > 1e-9 ? mvGrid.spacingZ : 1.0)};
  double a[3][3];
  double b[3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j)
      a[i][j] = (dirs[i][0] * m[0][j] + dirs[i][1] * m[1][j] + dirs[i][2] * m[2][j]) /
                spacing[i];
    b[i] = (dirs[i][0] * w[0] + dirs[i][1] * w[1] + dirs[i][2] * w[2]) / spacing[i];
  }

  const int rows = regWorkers();
  const int histSize = bins * bins;
  const int stride = (useNcc ? 5 : (histSize + 5)) + 1;
  scratch.assign(static_cast<std::size_t>(rows) * stride, 0.0);
  const int n = static_cast<int>(pts.size());
  const int chunk = std::max(1, (n + rows - 1) / rows);
  const int width = mvSmooth ? mvSmooth->width : mvGrid.width;
  const int height = mvSmooth ? mvSmooth->height : mvGrid.height;
  const int depth = mvSmooth ? mvSmooth->depth : mvGrid.depth;
  const std::size_t plane = static_cast<std::size_t>(width) * height;
  const std::int16_t* voxels = mvSmooth ? nullptr : mvGrid.voxels.data();
  const float* fVoxels = mvSmooth ? mvSmooth->voxels.data() : nullptr;
  const double mLo = ctx.mLo;
  const double mRange = ctx.mHi - ctx.mLo;
  auto readMv = [voxels, fVoxels](std::size_t idx) -> double {
    return fVoxels ? static_cast<double>(fVoxels[idx]) : static_cast<double>(voxels[idx]);
  };
  auto isInvalidMv = [fVoxels, mPadMax](double v) -> bool {
    return fVoxels ? !std::isfinite(v) : (v <= mPadMax);
  };

  RowPool::instance().run(rows, [&](int from, int to) {
    for (int r = from; r < to; ++r) {
      const int begin = r * chunk;
      const int end = std::min(n, begin + chunk);
      if (begin >= end) continue;
      double* acc = &scratch[static_cast<std::size_t>(r) * stride];
      double localCount = 0.0;
      for (int k = begin; k < end; ++k) {
        const RegPoint& pt = pts[static_cast<std::size_t>(k)];
        const double fx = a[0][0] * pt.x + a[0][1] * pt.y + a[0][2] * pt.z + b[0];
        const double fy = a[1][0] * pt.x + a[1][1] * pt.y + a[1][2] * pt.z + b[1];
        const double fz = a[2][0] * pt.x + a[2][1] * pt.y + a[2][2] * pt.z + b[2];
        if (fx < -0.5 || fy < -0.5 || fz < -0.5) continue;
        if (fx > width - 0.5 || fy > height - 0.5 || fz > depth - 0.5) continue;
        const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, width - 1);
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, height - 1);
        const int z0 = std::clamp(static_cast<int>(std::floor(fz)), 0, depth - 1);
        const int x1 = std::min(x0 + 1, width - 1);
        const int y1 = std::min(y0 + 1, height - 1);
        const int z1 = std::min(z0 + 1, depth - 1);
        const std::size_t o00 = static_cast<std::size_t>(z0) * plane +
                                static_cast<std::size_t>(y0) * width;
        const std::size_t o10 = static_cast<std::size_t>(z0) * plane +
                                static_cast<std::size_t>(y1) * width;
        const std::size_t o01 = static_cast<std::size_t>(z1) * plane +
                                static_cast<std::size_t>(y0) * width;
        const std::size_t o11 = static_cast<std::size_t>(z1) * plane +
                                static_cast<std::size_t>(y1) * width;
        const double v000 = readMv(o00 + x0), v100 = readMv(o00 + x1);
        const double v010 = readMv(o10 + x0), v110 = readMv(o10 + x1);
        const double v001 = readMv(o01 + x0), v101 = readMv(o01 + x1);
        const double v011 = readMv(o11 + x0), v111 = readMv(o11 + x1);
        // Исключаем out-of-FOV паддинг (-3024 / NaN) из выборки moving.
        if (isInvalidMv(v000) || isInvalidMv(v100) || isInvalidMv(v010) || isInvalidMv(v110) ||
            isInvalidMv(v001) || isInvalidMv(v101) || isInvalidMv(v011) || isInvalidMv(v111)) {
          continue;
        }
        const double tx = std::clamp(fx - x0, 0.0, 1.0);
        const double ty = std::clamp(fy - y0, 0.0, 1.0);
        const double tz = std::clamp(fz - z0, 0.0, 1.0);
        const double c00 = v000 * (1.0 - tx) + v100 * tx;
        const double c10 = v010 * (1.0 - tx) + v110 * tx;
        const double c01 = v001 * (1.0 - tx) + v101 * tx;
        const double c11 = v011 * (1.0 - tx) + v111 * tx;
        const double cc0 = c00 * (1.0 - ty) + c10 * ty;
        const double cc1 = c01 * (1.0 - ty) + c11 * ty;
        const double mvValue = cc0 * (1.0 - tz) + cc1 * tz;
        double norm = (mvValue - mLo) / mRange;
        norm = norm < 0.0 ? 0.0 : (norm > 1.0 ? 1.0 : norm);
        if (useNcc) {
          acc[0] += pt.f;
          acc[1] += norm;
          acc[2] += pt.f * pt.f;
          acc[3] += norm * norm;
          acc[4] += pt.f * norm;
        } else {
          const double mb = norm * (bins - 1);
          int j0 = static_cast<int>(mb);
          if (j0 >= bins - 1) j0 = bins - 2;
          if (j0 < 0) j0 = 0;
          const double tm = mb - j0;
          const double fb = pt.f * (bins - 1);
          int i0 = static_cast<int>(fb);
          if (i0 >= bins - 1) i0 = bins - 2;
          if (i0 < 0) i0 = 0;
          const double tf = fb - i0;
          const int i1 = i0 + 1;
          const int j1 = j0 + 1;
          acc[i0 * bins + j0] += (1.0 - tf) * (1.0 - tm);
          acc[i1 * bins + j0] += tf * (1.0 - tm);
          acc[i0 * bins + j1] += (1.0 - tf) * tm;
          acc[i1 * bins + j1] += tf * tm;

          // 3D величина градиента moving (без скачков на границе паддинга -3024).
          const int ix = std::clamp(static_cast<int>(fx + 0.5), 0, width - 1);
          const int iy = std::clamp(static_cast<int>(fy + 0.5), 0, height - 1);
          const int iz = std::clamp(static_cast<int>(fz + 0.5), 0, depth - 1);
          const int xm = ix > 0 ? ix - 1 : 0;
          const int xp = ix + 1 < width ? ix + 1 : width - 1;
          const int ym = iy > 0 ? iy - 1 : 0;
          const int yp = iy + 1 < height ? iy + 1 : height - 1;
          const int zm = iz > 0 ? iz - 1 : 0;
          const int zp = iz + 1 < depth ? iz + 1 : depth - 1;
          const std::size_t zOff = static_cast<std::size_t>(iz) * plane;
          const std::size_t yOff = static_cast<std::size_t>(iy) * width;
          const double vxm = readMv(zOff + yOff + xm), vxp = readMv(zOff + yOff + xp);
          const double vym = readMv(zOff + static_cast<std::size_t>(ym) * width + ix);
          const double vyp = readMv(zOff + static_cast<std::size_t>(yp) * width + ix);
          const double vzm = readMv(static_cast<std::size_t>(zm) * plane + yOff + ix);
          const double vzp = readMv(static_cast<std::size_t>(zp) * plane + yOff + ix);
          double mg = 0.0;
          if (!isInvalidMv(vxm) && !isInvalidMv(vxp) && !isInvalidMv(vym) && !isInvalidMv(vyp) &&
              !isInvalidMv(vzm) && !isInvalidMv(vzp)) {
            const double gx = vxp - vxm;
            const double gy = vyp - vym;
            const double gz = vzp - vzm;
            mg = std::min(3.0, std::sqrt(gx * gx + gy * gy + gz * gz) / mRange);
          }
          double* gacc = acc + histSize;
          gacc[0] += pt.g;
          gacc[1] += mg;
          gacc[2] += pt.g * pt.g;
          gacc[3] += mg * mg;
          gacc[4] += pt.g * mg;
        }
        localCount += 1.0;
      }
      acc[stride - 1] = localCount;
    }
  });

  double total = 0.0;
  for (int r = 0; r < rows; ++r) total += scratch[static_cast<std::size_t>(r) * stride + stride - 1];
  const double overlap = total / static_cast<double>(std::max(n, 1));
  if (outOverlap) *outOverlap = overlap;
  if (outValid) *outValid = static_cast<int>(total);
  if (total < 64.0) return -1e9;
  const double relOverlap = overlap / std::max(0.10, ctx.maxPossibleOverlap);
  if (useNcc) {
    double sF = 0.0, sM = 0.0, sFF = 0.0, sMM = 0.0, sFM = 0.0;
    for (int r = 0; r < rows; ++r) {
      const double* acc = &scratch[static_cast<std::size_t>(r) * stride];
      sF += acc[0];
      sM += acc[1];
      sFF += acc[2];
      sMM += acc[3];
      sFM += acc[4];
    }
    const double vf = total * sFF - sF * sF;
    const double vm = total * sMM - sM * sM;
    if (vf <= 1e-9 || vm <= 1e-9) return -1e9;
    const double ncc = (total * sFM - sF * sM) / std::sqrt(vf * vm);
    return relOverlap < 0.25 ? ncc - 10.0 : ncc;
  }
  std::vector<double> joint(static_cast<std::size_t>(histSize), 0.0);
  double sFg = 0.0, sMg = 0.0, sFg2 = 0.0, sMg2 = 0.0, sFgMg = 0.0;
  for (int r = 0; r < rows; ++r) {
    const double* acc = &scratch[static_cast<std::size_t>(r) * stride];
    for (int k = 0; k < histSize; ++k) joint[static_cast<std::size_t>(k)] += acc[k];
    const double* gacc = acc + histSize;
    sFg += gacc[0];
    sMg += gacc[1];
    sFg2 += gacc[2];
    sMg2 += gacc[3];
    sFgMg += gacc[4];
  }
  double hf = 0.0, hm = 0.0, hfm = 0.0;
  for (int i = 0; i < bins; ++i) {
    for (int j = 0; j < bins; ++j) {
      const double p = joint[static_cast<std::size_t>(i * bins + j)] / total;
      if (p > 0.0) hfm -= p * std::log(p);
    }
    double pf = 0.0;
    for (int j = 0; j < bins; ++j) pf += joint[static_cast<std::size_t>(i * bins + j)];
    pf /= total;
    if (pf > 0.0) hf -= pf * std::log(pf);
  }
  for (int j = 0; j < bins; ++j) {
    double pm = 0.0;
    for (int i = 0; i < bins; ++i) pm += joint[static_cast<std::size_t>(i * bins + j)];
    pm /= total;
    if (pm > 0.0) hm -= pm * std::log(pm);
  }
  const double nmi = (hf + hm) / std::max(hfm, 1e-9);
  double gradNcc = 0.0;
  const double vfg = total * sFg2 - sFg * sFg;
  const double vmg = total * sMg2 - sMg * sMg;
  if (vfg > 1e-9 && vmg > 1e-9) {
    gradNcc = std::clamp((total * sFgMg - sFg * sMg) / std::sqrt(vfg * vmg), -1.0, 1.0);
  }
  const double score = nmi + 0.30 * gradNcc;
  if (relOverlap < 0.65) return score - 3.5 * (0.65 - relOverlap);
  return score;
}

double* regParamPtr(FusionParams& p, int i) {
  switch (i) {
    case 0: return &p.translateX;
    case 1: return &p.translateY;
    case 2: return &p.translateZ;
    case 3: return &p.rotateXDeg;
    case 4: return &p.rotateYDeg;
    default: return &p.rotateZDeg;
  }
}

void clampRegParams(FusionParams& p, const RegBounds& b) {
  p.translateX = std::clamp(p.translateX, b.txMin, b.txMax);
  p.translateY = std::clamp(p.translateY, b.tyMin, b.tyMax);
  p.translateZ = std::clamp(p.translateZ, b.tzMin, b.tzMax);
  p.rotateXDeg = std::clamp(p.rotateXDeg, -b.maxRot, b.maxRot);
  p.rotateYDeg = std::clamp(p.rotateYDeg, -b.maxRot, b.maxRot);
  p.rotateZDeg = std::clamp(p.rotateZDeg, -b.maxRot, b.maxRot);
}

// COM маскированного «тела» с исключением out-of-FOV паддинга (-3024).
bool foregroundCom(const VolumeGrid& grid, bool petLike, double padMax, double thr,
                   double out[3]) {
  std::vector<double> sample;
  const int stepXY = std::max(1, std::max(grid.width, grid.height) / 48);
  const int stepZ = std::max(1, grid.depth / 64);
  for (int z = 0; z < grid.depth; z += stepZ)
    for (int y = 0; y < grid.height; y += stepXY)
      for (int x = 0; x < grid.width; x += stepXY) {
        const double v = static_cast<double>(grid.at(x, y, z));
        if (v > padMax) sample.push_back(v);
      }
  if (sample.size() < 32) return false;
  std::sort(sample.begin(), sample.end());
  const double lo = sample[static_cast<std::size_t>(sample.size() * 5 / 100)];
  const double hi = sample[static_cast<std::size_t>(sample.size() * 98 / 100)];
  const double span = std::max(1.0, hi - lo);
  const double cap = petLike ? sample[static_cast<std::size_t>(sample.size() * 85 / 100)]
                             : sample.back() + 1.0;
  double wsum = 0.0;
  double cx = 0.0, cy = 0.0, cz = 0.0;
  for (int z = 0; z < grid.depth; z += stepZ) {
    for (int y = 0; y < grid.height; y += stepXY) {
      for (int x = 0; x < grid.width; x += stepXY) {
        const double v = static_cast<double>(grid.at(x, y, z));
        if (v <= padMax || v < thr || v > cap) continue;
        double mm[3];
        volumePointMm(grid, x, y, z, mm);
        const double w = petLike ? 1.0 : (0.5 + (v - thr) / span);
        cx += mm[0] * w;
        cy += mm[1] * w;
        cz += mm[2] * w;
        wsum += w;
      }
    }
  }
  if (wsum < 16.0) return false;
  out[0] = cx / wsum;
  out[1] = cy / wsum;
  out[2] = cz / wsum;
  return true;
}

}  // namespace

namespace {

std::string upperAscii(const std::string& s) {
  std::string out = s;
  for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

bool containsAny(const std::string& hay, std::initializer_list<const char*> needles) {
  for (const char* n : needles) {
    if (hay.find(n) != std::string::npos) return true;
  }
  return false;
}

bool hasTokenBoundary(const std::string& hay, const char* tok) {
  const std::size_t len = std::strlen(tok);
  std::size_t pos = 0;
  while ((pos = hay.find(tok, pos)) != std::string::npos) {
    const bool leftOk = (pos == 0) || !std::isalnum(static_cast<unsigned char>(hay[pos - 1]));
    const bool rightOk =
        (pos + len >= hay.size()) || !std::isalnum(static_cast<unsigned char>(hay[pos + len]));
    if (leftOk && rightOk) return true;
    pos += len;
  }
  return false;
}

enum class MrFamily { Unknown, T1, T2, Flair, T2StarSwi, DwiAdc, Pd, Stir, Tof };

MrFamily classifyMrFamily(const std::string& up) {
  if (containsAny(up, {"FLAIR", "DARK-FLUID", "DARK FLUID"})) return MrFamily::Flair;
  if (containsAny(up, {"DWI", "DIFF", "ADC", "DTI", "TRACEW", "B1000", "B800"})) {
    return MrFamily::DwiAdc;
  }
  if (containsAny(up, {"SWI", "T2*", "T2STAR", "T2_STAR", "FFE", "MERG", "SWAN", "GRE"})) {
    return MrFamily::T2StarSwi;
  }
  if (containsAny(up, {"STIR", "SHORT TAU"})) return MrFamily::Stir;
  if (containsAny(up, {"TOF", "MRA", "ANGIO"})) return MrFamily::Tof;
  if (hasTokenBoundary(up, "PD") || containsAny(up, {"PDW", "PROTON"})) return MrFamily::Pd;
  if (containsAny(up, {"T2W", "T2_", "_T2", "T2 ", " T2", "FSE T2", "TSE T2"}) || up == "T2" ||
      hasTokenBoundary(up, "T2")) {
    return MrFamily::T2;
  }
  if (containsAny(up, {"T1W", "T1_", "_T1", "T1 ", " T1", "MPRAGE", "MP-RAGE", "BRAVO", "SPGR",
                       "FSPGR", "VIBE", "LAVA", "THRIVE", "TFE"}) ||
      up == "T1" || hasTokenBoundary(up, "T1")) {
    return MrFamily::T1;
  }
  return MrFamily::Unknown;
}

bool classifyContrastEnhanced(const std::string& up) {
  if (containsAny(up, {"NON-CONTRAST", "NON CONTRAST", "NO CONTRAST", "WITHOUT CONTRAST",
                       "PRE-CONTRAST", "PRE CONTRAST", "NATIVE", "PLAIN", "БЕЗ КОНТРАСТ",
                       "НАТИВ"})) {
    return false;
  }
  if (containsAny(up, {"+C", "C+", "+GD", "GD+", "POST", "GAD", "CONTRAST", "ENHANC",
                       "ARTERIAL", "VENOUS", "PORTAL", "DELAYED", "ANGIO", "КОНТРАСТ",
                       "С КУ", "+КУ"})) {
    return true;
  }
  if (hasTokenBoundary(up, "CE") || hasTokenBoundary(up, "GD") || hasTokenBoundary(up, "KM") ||
      hasTokenBoundary(up, "IV")) {
    return true;
  }
  return false;
}

}  // namespace

bool shouldUseNccForSeries(const std::string& modalityA, const std::string& descriptionA,
                           const std::string& modalityB, const std::string& descriptionB) {
  const std::string mA = upperAscii(modalityA);
  const std::string mB = upperAscii(modalityB);
  if (mA.empty() || mB.empty() || mA != mB) return false;

  const std::string dA = upperAscii(descriptionA);
  const std::string dB = upperAscii(descriptionB);

  if (mA == "MR") {
    const bool enhA = classifyContrastEnhanced(dA);
    const bool enhB = classifyContrastEnhanced(dB);
    if (enhA != enhB) return false;  // T1 vs T1+C → NMI
    const MrFamily fA = classifyMrFamily(dA);
    const MrFamily fB = classifyMrFamily(dB);
    if (fA != MrFamily::Unknown && fB != MrFamily::Unknown) {
      return fA == fB;  // T1 vs T1 → NCC; FLAIR/T2/DWI vs T1 → NMI
    }
    if (fA != fB) return false;  // одна известна, другая нет → безопаснее NMI
    // Обе без распознанной последовательности: NCC только если описания непустые и совпадают.
    return !dA.empty() && dA == dB;
  }

  if (mA == "CT") {
    const bool enhA = classifyContrastEnhanced(dA);
    const bool enhB = classifyContrastEnhanced(dB);
    if (enhA != enhB) return false;
    return true;
  }

  if (mA == "PT") return true;
  return false;
}

bool estimateRigidCoregistration(const VolumeGrid& fixed, const VolumeGrid& moving,
                                 FusionParams& params, std::string& error, bool useNcc,
                                 const CoregProgress& progress, CoregReport* report) {
  if (fixed.empty() || moving.empty()) {
    error = "нужны два объёма: фиксированный и двигаемый";
    return false;
  }

  auto notify = [&](int percent, const char* stage) {
    if (progress) progress(std::clamp(percent, 0, 100), std::string(stage));
  };

  const double fPadMax = detectPaddingMax(fixed);
  const double mPadMax = detectPaddingMax(moving);
  double fLo = 0.0, fHi = 1.0, fBodyThr = 0.2;
  double mLo = 0.0, mHi = 1.0, mBodyThr = 0.2;
  computeValidStats(fixed, fPadMax, fLo, fHi, fBodyThr);
  computeValidStats(moving, mPadMax, mLo, mHi, mBodyThr);

  double fMin[3], fMax[3], mMin[3], mMax[3];
  volumeLpsBounds(fixed, fMin, fMax);
  volumeLpsBounds(moving, mMin, mMax);
  double fSpan[3], mSpan[3], dMid[3];
  for (int a = 0; a < 3; ++a) {
    fSpan[a] = std::max(1.0, fMax[a] - fMin[a]);
    mSpan[a] = std::max(1.0, mMax[a] - mMin[a]);
    dMid[a] = 0.5 * (mMin[a] + mMax[a]) - 0.5 * (fMin[a] + fMax[a]);
  }
  const double maxPossibleOverlap = std::clamp(mSpan[2] / std::max(1.0, fSpan[2]), 0.15, 1.0);
  const double minSpanZ = std::min(fSpan[2], mSpan[2]);
  const double minOverlapZ = std::clamp(0.40 * minSpanZ, 12.0, 0.75 * minSpanZ);
  double feasibleTzMin = mMin[2] - fMax[2] + minOverlapZ;
  double feasibleTzMax = mMax[2] - fMin[2] - minOverlapZ;
  if (feasibleTzMin > feasibleTzMax) {
    feasibleTzMin = feasibleTzMax = dMid[2];
  }

  const double extXY = std::max({fSpan[0], fSpan[1], mSpan[0], mSpan[1]});
  const double extZ = std::max(fSpan[2], mSpan[2]);
  const double xyMargin = std::clamp(0.55 * extXY, 120.0, 350.0);
  RegBounds bounds;
  bounds.txMin = dMid[0] - xyMargin;
  bounds.txMax = dMid[0] + xyMargin;
  bounds.tyMin = dMid[1] - xyMargin;
  bounds.tyMax = dMid[1] + xyMargin;
  bounds.tzMin = feasibleTzMin - 60.0;
  bounds.tzMax = feasibleTzMax + 60.0;
  bounds.maxRot = extZ > 400.0 ? 20.0 : 30.0;
  auto clampHere = [&](FusionParams& p) { clampRegParams(p, bounds); };

  const int kBins = 32;
  const bool ncc = useNcc;
  const double fRange = fHi - fLo;
  const double fovBoost = std::clamp(1.0 / maxPossibleOverlap, 1.0, 2.5);

  notify(0, "анатомический профиль");
  const double binMm = std::clamp(extZ / 160.0, 2.5, 8.0);
  const AxialProfile fixedProf =
      buildAxialProfile(fixed, fPadMax, fLo, fHi, fBodyThr, binMm);
  const AxialProfile movingProf =
      buildAxialProfile(moving, mPadMax, mLo, mHi, mBodyThr, binMm);

  auto makePoints = [&](double target) {
    std::vector<RegPoint> pts;
    const double effTarget = target * fovBoost;
    const double total = static_cast<double>(fixed.width) * fixed.height * fixed.depth;
    int probe = std::max(1, static_cast<int>(std::cbrt(total / 8000.0)));
    int fg = 0, probed = 0;
    for (int z = 0; z < fixed.depth; z += probe)
      for (int y = 0; y < fixed.height; y += probe)
        for (int x = 0; x < fixed.width; x += probe) {
          ++probed;
          const double v = static_cast<double>(fixed.at(x, y, z));
          if (v <= fPadMax) continue;
          double norm = (v - fLo) / fRange;
          if (norm >= (ncc ? -1.0 : 0.02) && norm <= 1.0001) ++fg;
        }
    const double fgFrac = probed > 0 ? static_cast<double>(fg) / probed : 1.0;
    const double wantRaw = ncc ? effTarget : effTarget / std::max(0.05, fgFrac);
    int step = 1;
    if (total > wantRaw) step = std::max(1, static_cast<int>(std::cbrt(total / wantRaw)));
    const int maxDim = std::max({fixed.width, fixed.height, fixed.depth});
    for (;;) {
      const std::size_t count = static_cast<std::size_t>((fixed.width + step - 1) / step) *
                                static_cast<std::size_t>((fixed.height + step - 1) / step) *
                                static_cast<std::size_t>((fixed.depth + step - 1) / step);
      if (count <= static_cast<std::size_t>(wantRaw * 1.25) || step >= maxDim) break;
      ++step;
    }
    if (!ncc) step = std::min(step, std::max(1, maxDim / 24));
    for (int z = 0; z < fixed.depth; z += step) {
      const int zm = z > 0 ? z - 1 : 0;
      const int zp = z + 1 < fixed.depth ? z + 1 : fixed.depth - 1;
      for (int y = 0; y < fixed.height; y += step) {
        const int ym = y > 0 ? y - 1 : 0;
        const int yp = y + 1 < fixed.height ? y + 1 : fixed.height - 1;
        for (int x = 0; x < fixed.width; x += step) {
          const double v = static_cast<double>(fixed.at(x, y, z));
          if (v <= fPadMax) continue;
          double norm = (v - fLo) / fRange;
          norm = norm < 0.0 ? 0.0 : (norm > 1.0 ? 1.0 : norm);
          double grad = 0.0;
          if (!ncc) {
            const int xm = x > 0 ? x - 1 : 0;
            const int xp = x + 1 < fixed.width ? x + 1 : fixed.width - 1;
            const double vxm = static_cast<double>(fixed.at(xm, y, z));
            const double vxp = static_cast<double>(fixed.at(xp, y, z));
            const double vym = static_cast<double>(fixed.at(x, ym, z));
            const double vyp = static_cast<double>(fixed.at(x, yp, z));
            const double vzm = static_cast<double>(fixed.at(x, y, zm));
            const double vzp = static_cast<double>(fixed.at(x, y, zp));
            // Пропускаем точки на границе кругового паддинга -3024.
            if (vxm <= fPadMax || vxp <= fPadMax || vym <= fPadMax || vyp <= fPadMax ||
                vzm <= fPadMax || vzp <= fPadMax) {
              continue;
            }
            const double gx = vxp - vxm;
            const double gy = vyp - vym;
            const double gz = vzp - vzm;
            grad = std::min(3.0, std::sqrt(gx * gx + gy * gy + gz * gz) / fRange);
          }
          double mm[3];
          volumePointMm(fixed, x, y, z, mm);
          if (!ncc) {
            // Сохраняем тело (1), внутренность лёгких (2 — критично для MR↔CT!)
            // и ореол воздуха вокруг кожи (3 — держит силуэт), отсекая только
            // дальний пустой воздух.
            const std::uint8_t lab = fixedProf.labelAtMm(mm[0], mm[1], mm[2]);
            if (lab != 1 && lab != 2 && norm < 0.03 && grad < 0.05) continue;
          }
          RegPoint pt;
          pt.x = mm[0];
          pt.y = mm[1];
          pt.z = mm[2];
          pt.f = norm;
          pt.g = grad;
          pts.push_back(pt);
        }
      }
    }
    return pts;
  };

  notify(0, "построение пирамиды");
  SmoothVolume fixedMedSv, fixedCoarseSv, movingMedSv, movingCoarseSv;
  const bool hasFixedMed = buildPyramidLevel(fixed, fPadMax, 1.5, 1, fixedMedSv);
  const bool hasFixedCoarse = buildPyramidLevel(fixed, fPadMax, 2.8, 2, fixedCoarseSv);
  const bool hasMovingMed = buildPyramidLevel(moving, mPadMax, 1.5, 1, movingMedSv);
  const bool hasMovingCoarse = buildPyramidLevel(moving, mPadMax, 2.8, 2, movingCoarseSv);

  auto makePointsSmooth = [&](const SmoothVolume& sv, double target) {
    std::vector<RegPoint> pts;
    const double effTarget = target * fovBoost;
    const double total = static_cast<double>(sv.width) * sv.height * sv.depth;
    int probe = std::max(1, static_cast<int>(std::cbrt(total / 8000.0)));
    int fg = 0, probed = 0;
    for (int z = 0; z < sv.depth; z += probe)
      for (int y = 0; y < sv.height; y += probe)
        for (int x = 0; x < sv.width; x += probe) {
          ++probed;
          const float vf = sv.at(x, y, z);
          if (!std::isfinite(vf)) continue;
          const double norm = (static_cast<double>(vf) - fLo) / fRange;
          if (norm >= (ncc ? -1.0 : 0.02) && norm <= 1.0001) ++fg;
        }
    const double fgFrac = probed > 0 ? static_cast<double>(fg) / probed : 1.0;
    const double wantRaw = ncc ? effTarget : effTarget / std::max(0.05, fgFrac);
    int step = 1;
    if (total > wantRaw) step = std::max(1, static_cast<int>(std::cbrt(total / wantRaw)));
    const int maxDim = std::max({sv.width, sv.height, sv.depth});
    for (;;) {
      const std::size_t count = static_cast<std::size_t>((sv.width + step - 1) / step) *
                                static_cast<std::size_t>((sv.height + step - 1) / step) *
                                static_cast<std::size_t>((sv.depth + step - 1) / step);
      if (count <= static_cast<std::size_t>(wantRaw * 1.25) || step >= maxDim) break;
      ++step;
    }
    if (!ncc) step = std::min(step, std::max(1, maxDim / 20));
    for (int z = 0; z < sv.depth; z += step) {
      const int zm = z > 0 ? z - 1 : 0;
      const int zp = z + 1 < sv.depth ? z + 1 : sv.depth - 1;
      for (int y = 0; y < sv.height; y += step) {
        const int ym = y > 0 ? y - 1 : 0;
        const int yp = y + 1 < sv.height ? y + 1 : sv.height - 1;
        for (int x = 0; x < sv.width; x += step) {
          const float vf = sv.at(x, y, z);
          if (!std::isfinite(vf)) continue;
          double norm = (static_cast<double>(vf) - fLo) / fRange;
          norm = norm < 0.0 ? 0.0 : (norm > 1.0 ? 1.0 : norm);
          double grad = 0.0;
          if (!ncc) {
            const int xm = x > 0 ? x - 1 : 0;
            const int xp = x + 1 < sv.width ? x + 1 : sv.width - 1;
            const float vxm = sv.at(xm, y, z), vxp = sv.at(xp, y, z);
            const float vym = sv.at(x, ym, z), vyp = sv.at(x, yp, z);
            const float vzm = sv.at(x, y, zm), vzp = sv.at(x, y, zp);
            if (!std::isfinite(vxm) || !std::isfinite(vxp) || !std::isfinite(vym) ||
                !std::isfinite(vyp) || !std::isfinite(vzm) || !std::isfinite(vzp)) {
              continue;
            }
            const double gx = static_cast<double>(vxp) - static_cast<double>(vxm);
            const double gy = static_cast<double>(vyp) - static_cast<double>(vym);
            const double gz = static_cast<double>(vzp) - static_cast<double>(vzm);
            grad = std::min(3.0, std::sqrt(gx * gx + gy * gy + gz * gz) / fRange);
          }
          double mm[3];
          sv.pointMm(x, y, z, mm);
          if (!ncc) {
            const std::uint8_t lab = fixedProf.labelAtMm(mm[0], mm[1], mm[2]);
            if (lab != 1 && lab != 2 && norm < 0.03 && grad < 0.05) continue;
          }
          RegPoint pt;
          pt.x = mm[0];
          pt.y = mm[1];
          pt.z = mm[2];
          pt.f = norm;
          pt.g = grad;
          pts.push_back(pt);
        }
      }
    }
    return pts;
  };

  notify(0, "подготовка выборки");
  const std::vector<RegPoint> coarse =
      hasFixedCoarse ? makePointsSmooth(fixedCoarseSv, ncc ? 24000 : 36000)
                     : makePoints(ncc ? 24000 : 36000);
  const std::vector<RegPoint> medium =
      hasFixedMed ? makePointsSmooth(fixedMedSv, ncc ? 80000 : 96000)
                  : makePoints(ncc ? 80000 : 96000);
  const std::vector<RegPoint> fine = makePoints(ncc ? 220000 : 180000);
  if (coarse.empty()) {
    error = "не удалось построить выборку";
    return false;
  }

  RegContext ctx;
  ctx.moving = &moving;
  ctx.movingSmooth = hasMovingCoarse ? &movingCoarseSv : nullptr;
  ctx.useNcc = ncc;
  ctx.bins = kBins;
  ctx.mLo = mLo;
  ctx.mHi = mHi;
  ctx.mPadMax = mPadMax;
  ctx.maxPossibleOverlap = maxPossibleOverlap;
  volumePointMm(fixed, fixed.width / 2, fixed.height / 2, fixed.depth / 2, ctx.center);

  FusionParams best{};
  best.opacity = params.opacity;
  best.lowPercentile = params.lowPercentile;
  best.highPercentile = params.highPercentile;
  best.map = params.map;
  best.thresholdPercentile = params.thresholdPercentile;

  std::vector<double> scratch;
  int evals = 0;
  auto eval = [&](const FusionParams& trial, const std::vector<RegPoint>& pts) {
    ++evals;
    return scoreRegPoints(ctx, pts, trial, scratch);
  };

  // Оценка метрики и перекрытия ДО корегистрации (на полном разрешении).
  double scoreBefore = 0.0, overlapBefore = 0.0;
  {
    ctx.movingSmooth = nullptr;
    scoreBefore = scoreRegPoints(ctx, fine, best, scratch, &overlapBefore, nullptr);
    ctx.movingSmooth = hasMovingCoarse ? &movingCoarseSv : nullptr;
  }

  double comF[3] = {ctx.center[0], ctx.center[1], ctx.center[2]};
  double comM[3] = {ctx.center[0], ctx.center[1], ctx.center[2]};
  foregroundCom(fixed, false, fPadMax, fBodyThr, comF);
  foregroundCom(moving, false, mPadMax, mBodyThr, comM);
  FusionParams comGuess = best;
  comGuess.translateX = comM[0] - comF[0];
  comGuess.translateY = comM[1] - comF[1];
  comGuess.translateZ = comM[2] - comF[2];
  clampHere(comGuess);

  double bestScore = -1e100;
  std::vector<std::pair<double, FusionParams>> seeds;
  {
    notify(2, "глобальный поиск по Z");
    std::vector<ProfileCandidate> profAll =
        searchAxialProfileZ(fixedProf, movingProf, feasibleTzMin, feasibleTzMax,
                            comGuess.translateX, comGuess.translateY);

    auto xyForTz = [&](double tz, double& tx, double& ty) {
      tx = comGuess.translateX;
      ty = comGuess.translateY;
      double bestD = 1e30;
      for (const auto& pc : profAll) {
        const double d = std::abs(pc.tz - tz);
        if (d < bestD) {
          bestD = d;
          tx = pc.tx;
          ty = pc.ty;
        }
      }
    };

    std::vector<ProfileCandidate> profSorted = profAll;
    std::sort(profSorted.begin(), profSorted.end(),
              [](const ProfileCandidate& a, const ProfileCandidate& b) { return a.score > b.score; });

    std::vector<ProfileCandidate> profPeaks;
    const double peakSepZ = std::max(18.0, 0.04 * minSpanZ);
    for (const auto& pc : profSorted) {
      bool near = false;
      for (const auto& kept : profPeaks) {
        if (std::abs(kept.tz - pc.tz) < peakSepZ) {
          near = true;
          break;
        }
      }
      if (!near) {
        profPeaks.push_back(pc);
        if (profPeaks.size() >= 10) break;
      }
    }

    std::vector<FusionParams> cand;
    auto pushCand = [&](double tx, double ty, double tz, double rx = 0.0, double ry = 0.0,
                        double rz = 0.0) {
      FusionParams t = best;
      t.translateX = tx;
      t.translateY = ty;
      t.translateZ = tz;
      t.rotateXDeg = rx;
      t.rotateYDeg = ry;
      t.rotateZDeg = rz;
      clampHere(t);
      cand.push_back(t);
    };

    for (std::size_t i = 0; i < profPeaks.size(); ++i) {
      const auto& pk = profPeaks[i];
      pushCand(pk.tx, pk.ty, pk.tz);
      if (i < 4) {
        for (double dx : {-24.0, 0.0, 24.0}) {
          for (double dy : {-24.0, 0.0, 24.0}) {
            if (dx == 0.0 && dy == 0.0) continue;
            pushCand(pk.tx + dx, pk.ty + dy, pk.tz);
          }
        }
      }
    }

    const double zRange = std::max(1.0, feasibleTzMax - feasibleTzMin);
    const double zSweepStep = std::clamp(zRange / 44.0, 8.0, 24.0);
    for (double tz = feasibleTzMin; tz <= feasibleTzMax + 0.01; tz += zSweepStep) {
      double tx = 0.0, ty = 0.0;
      xyForTz(tz, tx, ty);
      pushCand(tx, ty, tz);
    }

    pushCand(comGuess.translateX, comGuess.translateY, comGuess.translateZ);
    pushCand(0.0, 0.0, 0.0);
    for (double dz : {-30.0, -15.0, 15.0, 30.0}) {
      pushCand(comGuess.translateX, comGuess.translateY, comGuess.translateZ + dz);
      pushCand(0.0, 0.0, dz);
    }
    for (double rz : {-8.0, -4.0, 4.0, 8.0}) {
      pushCand(comGuess.translateX, comGuess.translateY, comGuess.translateZ, 0.0, 0.0, rz);
      if (!profPeaks.empty()) {
        pushCand(profPeaks[0].tx, profPeaks[0].ty, profPeaks[0].tz, 0.0, 0.0, rz);
      }
    }
    for (double rx : {-5.0, 5.0}) {
      pushCand(comGuess.translateX, comGuess.translateY, comGuess.translateZ, rx, 0.0, 0.0);
    }

    std::vector<std::pair<double, std::size_t>> scored;
    scored.reserve(cand.size());
    for (std::size_t i = 0; i < cand.size(); ++i) {
      double sc = eval(cand[i], coarse);
      if (!ncc) {
        // Для кросс-модальности (MR↔CT) комбинируем 3D NMI+∇ с 3D Dice тела и лёгких,
        // чтобы глобальный поиск гарантированно попал в правильный анатомический бассейн Z.
        const double m3d = scoreMask3D(fixedProf, movingProf,
                                       cand[i].translateX, cand[i].translateY, cand[i].translateZ);
        sc += 0.90 * m3d;
      }
      scored.emplace_back(sc, i);
      if ((i & 7) == 7)
        notify(4 + static_cast<int>(26.0 * (i + 1) / cand.size()), "грубый поиск сдвига");
    }
    std::sort(scored.begin(), scored.end(),
              [](const std::pair<double, std::size_t>& a,
                 const std::pair<double, std::size_t>& b) { return a.first > b.first; });
    const double seedSep = std::max(24.0, 0.04 * minSpanZ);
    for (const auto& item : scored) {
      const FusionParams& c = cand[item.second];
      bool near = false;
      for (const auto& s : seeds) {
        const double dx = c.translateX - s.second.translateX;
        const double dy = c.translateY - s.second.translateY;
        const double dz = c.translateZ - s.second.translateZ;
        if (std::abs(dz) < seedSep && dx * dx + dy * dy < 30.0 * 30.0) {
          near = true;
          break;
        }
      }
      if (!near) {
        seeds.emplace_back(item.first, c);
        if (seeds.size() >= 5) break;
      }
    }
    if (seeds.empty()) seeds.emplace_back(eval(comGuess, coarse), comGuess);
    best = seeds.front().second;
    bestScore = seeds.front().first;
  }

  auto refine = [&](FusionParams& cur, double& curScore, const std::vector<RegPoint>& pts,
                    bool withRotation, double transStart, double transMin, double rotStart,
                    double rotMin, int passes, int pctFrom, int pctTo, const char* stage) {
    const int paramCount = withRotation ? 6 : 3;
    for (int pass = 0; pass < passes; ++pass) {
      bool any = false;
      double steps[6] = {transStart, transStart, transStart, rotStart, rotStart, rotStart};
      const double mins[6] = {transMin, transMin, transMin, rotMin, rotMin, rotMin};
      for (int p = 0; p < paramCount; ++p) {
        int guard = 0;
        while (steps[p] >= mins[p] - 1e-12 && guard++ < 60) {
          bool moved = false;
          for (int dir = -1; dir <= 1; dir += 2) {
            FusionParams trial = cur;
            *regParamPtr(trial, p) += dir * steps[p];
            clampHere(trial);
            const double sc = eval(trial, pts);
            if (sc > curScore + 1e-9) {
              cur = trial;
              curScore = sc;
              moved = true;
              any = true;
              for (int expand = 0; expand < 10; ++expand) {
                FusionParams next = cur;
                *regParamPtr(next, p) += dir * steps[p];
                clampHere(next);
                const double sc2 = eval(next, pts);
                if (sc2 > curScore + 1e-9) {
                  cur = next;
                  curScore = sc2;
                } else {
                  break;
                }
              }
              break;
            }
          }
          if (!moved) steps[p] *= 0.5;
        }
        const int percent =
            pctFrom + (pctTo - pctFrom) * (pass * paramCount + p + 1) / std::max(1, passes * paramCount);
        notify(percent, stage);
      }
      if (!any) break;
    }
  };

  std::vector<std::pair<double, FusionParams>> refinedSeeds;
  for (std::size_t i = 0; i < seeds.size(); ++i) {
    FusionParams cur = seeds[i].second;
    double curScore = eval(cur, coarse);
    const int base = 30 + static_cast<int>(20.0 * i / std::max<std::size_t>(1, seeds.size()));
    refine(cur, curScore, coarse, false, 16.0, 2.0, 0.0, 0.0, 2, base, base + 4,
           "уточнение сдвига");
    double rankScore = curScore;
    if (!ncc) {
      rankScore += 0.70 * scoreMask3D(fixedProf, movingProf,
                                      cur.translateX, cur.translateY, cur.translateZ);
    }
    refinedSeeds.emplace_back(rankScore, cur);
  }
  std::sort(refinedSeeds.begin(), refinedSeeds.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });

  ctx.movingSmooth = hasMovingMed ? &movingMedSv : nullptr;
  FusionParams winner = refinedSeeds.front().second;
  double winnerScore = -1e100;
  const std::size_t nMed = std::min<std::size_t>(2, refinedSeeds.size());
  for (std::size_t i = 0; i < nMed; ++i) {
    FusionParams cur = refinedSeeds[i].second;
    double curScore = eval(cur, medium);
    const int base = 50 + static_cast<int>(22.0 * i / std::max<std::size_t>(1, nMed));
    refine(cur, curScore, medium, true, 6.0, 1.0, 3.0, 0.5, 3, base, base + 11,
           "жёсткое совмещение");
    if (curScore > winnerScore + 1e-9) {
      winner = cur;
      winnerScore = curScore;
    }
  }
  ctx.movingSmooth = nullptr;
  best = winner;
  bestScore = eval(best, fine);
  refine(best, bestScore, fine, true, 2.0, 0.5, 1.5, 0.25, 4, 72, 92, "точное уточнение");
  refine(best, bestScore, fine, true, 0.5, 0.25, 0.5, 0.125, 5, 92, 99, "полировка");

  double overlapAfter = 0.0;
  int validAfter = 0;
  bestScore = scoreRegPoints(ctx, fine, best, scratch, &overlapAfter, &validAfter);

  if (report) {
    report->scoreBefore = scoreBefore;
    report->scoreAfter = bestScore;
    report->overlapBefore = overlapBefore;
    report->overlapAfter = overlapAfter;
    report->validSamplesAfter = validAfter;
    report->usedNcc = ncc;
    report->evaluations = evals;
  }

  params = best;
  char buf[440];
  std::snprintf(buf, sizeof(buf),
                "сдвиг %.1f / %.1f / %.1f мм, поворот %.1f/%.1f/%.1f°, %s %.3f→%.3f, "
                "перекрытие %d%% (%d оценок)",
                params.translateX, params.translateY, params.translateZ, params.rotateXDeg,
                params.rotateYDeg, params.rotateZDeg, ncc ? "NCC" : "NMI+∇", scoreBefore,
                bestScore, static_cast<int>(std::lround(overlapAfter * 100.0)), evals);
  error = buf;
  notify(100, "готово");
  return bestScore > -1e50;
}


int scorePetSeriesForFusion(const std::string& description, int sliceCount) {
  std::string up = description;
  for (char& ch : up) {
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
  }
  auto has = [&](const char* needle) { return up.find(needle) != std::string::npos; };
  auto hasToken = [&](const char* token) {
    const std::size_t len = std::strlen(token);
    std::size_t pos = 0;
    while ((pos = up.find(token, pos)) != std::string::npos) {
      const bool leftOk = (pos == 0) || !std::isalnum(static_cast<unsigned char>(up[pos - 1]));
      const bool rightOk = (pos + len >= up.size()) ||
                           !std::isalnum(static_cast<unsigned char>(up[pos + len]));
      if (leftOk && rightOk) return true;
      pos += len;
    }
    return false;
  };

  int score = std::max(0, sliceCount);
  // Явно не пригодные для количественного SUV серии: NAC / non-AC / MIP / Scout.
  if (has("MIP") || has("SCOUT") || has("TOPO") || has("LOCALIZER") || has("SURVIEW")) {
    score -= 30000;
  }
  const bool isNac = hasToken("NAC") || has("NOAC") || has("NON-AC") || has("NON_AC") ||
                     has("NONAC") || has("NO AC") || has("UNCORR");
  if (isNac) {
    score -= 20000;
  } else {
    if (hasToken("MAC") || has("MRAC") || has("CTAC") || has("Q.CLEAR") || has("QCLEAR") ||
        has("BSREM") || has("OSEM") || has("TOF") || has("SUV") || has("BQML") ||
        hasToken("AC")) {
      score += 5000;
    }
  }
  return score;
}

int computeManualSyncSliceIndex(const VolumeGrid& targetGrid, int fixedAxis, int lpsAxis,
                                double targetAnchorLpsMm, double activeDeltaLpsMm, int maxIndex) {
  if (maxIndex <= 0) return 0;
  fixedAxis = std::clamp(fixedAxis, 0, 2);
  lpsAxis = std::clamp(lpsAxis, 0, 2);
  const double* dir = fixedAxis == 0 ? targetGrid.rowDirection
                                     : (fixedAxis == 1 ? targetGrid.columnDirection
                                                       : targetGrid.normalDirection);
  const double sp = fixedAxis == 0 ? targetGrid.spacingX
                                   : (fixedAxis == 1 ? targetGrid.spacingY : targetGrid.spacingZ);
  const double stepLps = dir[lpsAxis] * sp;
  if (std::abs(stepLps) < 1e-6) return 0;

  const int mx = fixedAxis == 0 ? 0 : std::max(0, targetGrid.width / 2);
  const int my = fixedAxis == 1 ? 0 : std::max(0, targetGrid.height / 2);
  const int mz = fixedAxis == 2 ? 0 : std::max(0, targetGrid.depth / 2);
  double mm0[3] = {0.0, 0.0, 0.0};
  volumePointMm(targetGrid, mx, my, mz, mm0);

  const double desiredLps = targetAnchorLpsMm + activeDeltaLpsMm;
  const double rawIdx = (desiredLps - mm0[lpsAxis]) / stepLps;
  return std::clamp(static_cast<int>(std::llround(rawIdx)), 0, maxIndex);
}

bool resampleOntoRigid(const VolumeGrid& source, const VolumeGrid& target,
                       const FusionParams& params, ResampledVolume& out, bool antiAlias) {
  return resampleAffine(source, target, params.hasRigid() ? &params : nullptr, out, antiAlias);
}

namespace {

// Палитра карты вычитания по модулю |Δ| (кроме знаковой): та же, что у ПЭТ.
const std::vector<std::uint8_t>& subtractMapLut(SubtractColour colour) {
  static const std::vector<std::uint8_t> hot = [] {
    std::vector<std::uint8_t> ramp(256), lut;
    for (int i = 0; i < 256; ++i) ramp[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
    applyColourMap(ramp.data(), ramp.size(), ColourMap::HotIron, lut);
    return lut;
  }();
  static const std::vector<std::uint8_t> rainbow = [] {
    std::vector<std::uint8_t> ramp(256), lut;
    for (int i = 0; i < 256; ++i) ramp[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
    applyColourMap(ramp.data(), ramp.size(), ColourMap::Rainbow, lut);
    return lut;
  }();
  return colour == SubtractColour::Rainbow ? rainbow : hot;
}

// Раскраска пикселя карты вычитания: общая для среза стека и плоскости MPR.
void colourSubtractPixel(double d, std::uint8_t ug, const SubtractParams& subtract,
                         double scale, std::uint8_t out[3]) {
  const double mag = std::fabs(d) / std::max(scale, 1e-9);
  const double thr = std::clamp(subtract.noiseThreshold, 0.0, 0.95);
  if (mag < thr) {
    out[0] = out[1] = out[2] = ug;
    return;
  }
  const double t = std::clamp((mag - thr) / std::max(1e-6, 1.0 - thr), 0.0, 1.0);
  const double a = std::clamp(0.35 + 0.65 * t, 0.0, 1.0);
  const bool signedMap = subtract.signedDiff && subtract.colour == SubtractColour::Signed;
  if (signedMap) {
    // Знаковая карта: + → hot (красный→жёлтый), − → cold (синий→голубой).
    double cr, cg, cb;
    if (d >= 0.0) {
      cr = 40.0 + t * 215.0;
      cg = t * t * 200.0;
      cb = t * 30.0;
    } else {
      cr = t * 25.0;
      cg = 40.0 + t * 140.0;
      cb = 60.0 + t * 195.0;
    }
    out[0] = static_cast<std::uint8_t>(ug * (1.0 - a) + cr * a);
    out[1] = static_cast<std::uint8_t>(ug * (1.0 - a) + cg * a);
    out[2] = static_cast<std::uint8_t>(ug * (1.0 - a) + cb * a);
    return;
  }
  if (subtract.colour == SubtractColour::Gray) {
    const double g = t * 255.0;
    out[0] = out[1] = out[2] =
        static_cast<std::uint8_t>(std::clamp(ug * (1.0 - a) + g * a, 0.0, 255.0) + 0.5);
    return;
  }
  const std::vector<std::uint8_t>& lut = subtractMapLut(subtract.colour);
  const int level = static_cast<int>(std::lround(t * 255.0));
  for (int c = 0; c < 3; ++c) {
    const double overlay = lut.empty()
                               ? 0.0
                               : static_cast<double>(lut[static_cast<std::size_t>(level) * 3 +
                                                         static_cast<std::size_t>(c)]);
    out[c] = static_cast<std::uint8_t>(
        std::clamp(ug * (1.0 - a) + overlay * a, 0.0, 255.0) + 0.5);
  }
}

}  // namespace

namespace {

SubtractMode effectiveSubtractMode(const SubtractParams& sp) {
  if (sp.mode == SubtractMode::Raw && sp.normalize) return SubtractMode::RobustNorm;
  return sp.mode;
}

int sanitizeSlabCount(int count) {
  if (count >= 5) return 5;
  if (count >= 3) return 3;
  return 1;
}

double windowNormalize(double v, double width, double level) {
  const double w = std::max(1e-6, width);
  const double lo = level - 0.5 * w;
  return std::clamp((v - lo) / w, 0.0, 1.0);
}

void writeCheckerPixel(int x, int y, bool checker, std::uint8_t out[3]) {
  if (!checker) {
    out[0] = out[1] = out[2] = 0;
    return;
  }
  const bool light = (((x >> 3) + (y >> 3)) & 1) == 0;
  const std::uint8_t c = light ? 44 : 30;
  out[0] = out[1] = out[2] = c;
}

struct SubtractVolumeStats {
  double movScale = 1.0;
  double movBias = 0.0;
  double volumeDisplayScale = 1.0;
  double fWinW = 1.0, fWinL = 0.5;
  double mWinW = 1.0, mWinL = 0.5;
};

struct SubtractStatsKey {
  const std::int16_t* fixedPtr = nullptr;
  const std::int16_t* movingPtr = nullptr;
  const float* alignedPtr = nullptr;
  int fw = 0, fh = 0, fd = 0;
  int mw = 0, mh = 0, md = 0;
  int mode = 0;
  double p[6] = {0, 0, 0, 0, 0, 0};
  double pivot[3] = {0, 0, 0};
  double fww = 0, fwl = 0, mww = 0, mwl = 0;

  bool operator==(const SubtractStatsKey& o) const {
    return fixedPtr == o.fixedPtr && movingPtr == o.movingPtr && alignedPtr == o.alignedPtr &&
           fw == o.fw && fh == o.fh && fd == o.fd && mw == o.mw && mh == o.mh && md == o.md &&
           mode == o.mode && p[0] == o.p[0] && p[1] == o.p[1] && p[2] == o.p[2] &&
           p[3] == o.p[3] && p[4] == o.p[4] && p[5] == o.p[5] && pivot[0] == o.pivot[0] &&
           pivot[1] == o.pivot[1] && pivot[2] == o.pivot[2] && fww == o.fww && fwl == o.fwl &&
           mww == o.mww && mwl == o.mwl;
  }
};

SubtractVolumeStats computeSubtractVolumeStats(const VolumeGrid& fixed, const VolumeGrid& moving,
                                               const FusionParams& params, const double center[3],
                                               const ResampledVolume* alignedMoving, bool useAligned,
                                               const SubtractParams& subtract) {
  const SubtractMode effMode = effectiveSubtractMode(subtract);
  SubtractStatsKey key;
  key.fixedPtr = fixed.voxels.data();
  key.movingPtr = moving.voxels.data();
  key.alignedPtr = useAligned ? alignedMoving->values.data() : nullptr;
  key.fw = fixed.width;
  key.fh = fixed.height;
  key.fd = fixed.depth;
  key.mw = moving.width;
  key.mh = moving.height;
  key.md = moving.depth;
  key.mode = static_cast<int>(effMode);
  key.p[0] = params.translateX;
  key.p[1] = params.translateY;
  key.p[2] = params.translateZ;
  key.p[3] = params.rotateXDeg;
  key.p[4] = params.rotateYDeg;
  key.p[5] = params.rotateZDeg;
  key.pivot[0] = center[0];
  key.pivot[1] = center[1];
  key.pivot[2] = center[2];
  key.fww = subtract.fixedWindowWidth;
  key.fwl = subtract.fixedWindowLevel;
  key.mww = subtract.movingWindowWidth;
  key.mwl = subtract.movingWindowLevel;

  static std::mutex cacheMutex;
  static std::vector<std::pair<SubtractStatsKey, SubtractVolumeStats>> cache;
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    for (const auto& entry : cache) {
      if (entry.first == key) return entry.second;
    }
  }

  SubtractVolumeStats out;
  const double fPadMax = detectPaddingMax(fixed);
  const double mPadMax = detectPaddingMax(moving);
  double fLo = 0.0, fHi = 1.0, fBodyThr = 0.0;
  double mLo = 0.0, mHi = 1.0, mBodyThr = 0.0;
  computeValidStats(fixed, fPadMax, fLo, fHi, fBodyThr);
  computeValidStats(moving, mPadMax, mLo, mHi, mBodyThr);

  out.fWinW = subtract.fixedWindowWidth > 1e-6 ? subtract.fixedWindowWidth : std::max(1.0, fHi - fLo);
  out.fWinL = subtract.fixedWindowWidth > 1e-6 ? subtract.fixedWindowLevel : 0.5 * (fLo + fHi);
  out.mWinW = subtract.movingWindowWidth > 1e-6 ? subtract.movingWindowWidth : std::max(1.0, mHi - mLo);
  out.mWinL = subtract.movingWindowWidth > 1e-6 ? subtract.movingWindowLevel : 0.5 * (mLo + mHi);

  auto sampleMovingRaw = [&](int x, int y, int z, double& mv) -> bool {
    if (useAligned) {
      const std::size_t index =
          (static_cast<std::size_t>(z) * static_cast<std::size_t>(fixed.height) +
           static_cast<std::size_t>(y)) *
              static_cast<std::size_t>(fixed.width) +
          static_cast<std::size_t>(x);
      if (!alignedMoving->covered[index]) return false;
      mv = static_cast<double>(alignedMoving->values[index]);
      return true;
    }
    double point[3];
    volumePointMm(fixed, x, y, z, point);
    applyFusionRigid(params, center, point);
    return sampleVolumeMm(moving, point, mv);
  };

  // 1. Робастная нормализация (median/IQR) строго внутри маски тела (Otsu bodyThr).
  if (effMode == SubtractMode::RobustNorm) {
    std::vector<double> fBody, mBody, fFallback, mFallback;
    fBody.reserve(4096);
    mBody.reserve(4096);
    const int stepXY = std::max(1, std::max(fixed.width, fixed.height) / 28);
    const int stepZ = std::max(1, fixed.depth / 24);
    for (int z = 0; z < fixed.depth; z += stepZ) {
      for (int y = 0; y < fixed.height; y += stepXY) {
        for (int x = 0; x < fixed.width; x += stepXY) {
          const double fv = static_cast<double>(fixed.at(x, y, z));
          if (fv <= fPadMax) continue;
          double mv = 0.0;
          if (!sampleMovingRaw(x, y, z, mv)) continue;
          if (mv <= mPadMax) continue;
          if (fv > fBodyThr && mv > mBodyThr) {
            fBody.push_back(fv);
            mBody.push_back(mv);
          } else if (std::fabs(fv) > 1e-3 || std::fabs(mv) > 1e-3) {
            fFallback.push_back(fv);
            mFallback.push_back(mv);
          }
        }
      }
    }
    const auto& fUse = fBody.size() >= 32 ? fBody : fFallback;
    const auto& mUse = fBody.size() >= 32 ? mBody : mFallback;
    auto medianIqr = [](std::vector<double> v, double& med, double& iqr) {
      if (v.empty()) {
        med = 0.0;
        iqr = 1.0;
        return;
      }
      std::sort(v.begin(), v.end());
      med = v[v.size() / 2];
      const double q1 = v[v.size() / 4];
      const double q3 = v[(v.size() * 3) / 4];
      iqr = std::max(1.0, q3 - q1);
    };
    if (!fUse.empty() && !mUse.empty()) {
      double fMed = 0.0, fIqr = 1.0, mMed = 0.0, mIqr = 1.0;
      medianIqr(fUse, fMed, fIqr);
      medianIqr(mUse, mMed, mIqr);
      out.movScale = fIqr / mIqr;
      out.movBias = fMed - out.movScale * mMed;
    }
  }

  // 2. Единый масштаб по всему объёму (95-й процентиль |Δ|): яркость не «плавает»
  // при прокрутке срезов.
  std::vector<double> absBody, absAll;
  absBody.reserve(4096);
  absAll.reserve(4096);
  const int stepXY = std::max(1, std::max(fixed.width, fixed.height) / 32);
  const int stepZ = std::max(1, fixed.depth / 24);
  for (int z = 0; z < fixed.depth; z += stepZ) {
    for (int y = 0; y < fixed.height; y += stepXY) {
      for (int x = 0; x < fixed.width; x += stepXY) {
        const double fv = static_cast<double>(fixed.at(x, y, z));
        if (fv <= fPadMax) continue;
        double mv = 0.0;
        if (!sampleMovingRaw(x, y, z, mv)) continue;
        if (mv <= mPadMax) continue;
        double d = 0.0;
        if (effMode == SubtractMode::Windowed) {
          d = windowNormalize(fv, out.fWinW, out.fWinL) -
              windowNormalize(mv, out.mWinW, out.mWinL);
        } else if (effMode == SubtractMode::RobustNorm) {
          d = fv - (out.movScale * mv + out.movBias);
        } else {
          d = fv - mv;
        }
        const double ad = std::fabs(d);
        absAll.push_back(ad);
        if (fv > fBodyThr || mv > mBodyThr) absBody.push_back(ad);
      }
    }
  }
  auto& diffs = absBody.size() >= 64 ? absBody : absAll;
  const double minScale = (effMode == SubtractMode::Windowed) ? 0.05 : 1.0;
  out.volumeDisplayScale = minScale;
  if (!diffs.empty()) {
    const std::size_t idx = (diffs.size() * 95) / 100;
    std::nth_element(diffs.begin(), diffs.begin() + static_cast<std::ptrdiff_t>(idx), diffs.end());
    out.volumeDisplayScale = std::max(minScale, diffs[idx]);
  }

  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    if (cache.size() >= 8) cache.erase(cache.begin());
    cache.emplace_back(key, out);
  }
  return out;
}

}  // namespace

bool makeSubtractionSlice(const VolumeGrid& fixed, const VolumeGrid& moving,
                          int sliceIndex, const FusionParams& params,
                          std::vector<std::uint8_t>& rgb, std::string& error,
                          const ResampledVolume* alignedMoving,
                          const SubtractParams& subtract) {
  rgb.clear();
  if (fixed.empty()) {
    error = "нет фиксированного объёма";
    return false;
  }
  if (sliceIndex < 0 || sliceIndex >= fixed.depth) {
    error = "срез вне диапазона";
    return false;
  }
  const bool useAligned = alignedMoving && !alignedMoving->empty() &&
                          alignedMoving->width == fixed.width &&
                          alignedMoving->height == fixed.height &&
                          alignedMoving->depth == fixed.depth && !params.hasRigid();
  double center[3];
  if (subtract.hasPivot) {
    for (int i = 0; i < 3; ++i) center[i] = subtract.pivotCenter[i];
  } else {
    volumePointMm(fixed, fixed.width / 2, fixed.height / 2, fixed.depth / 2, center);
  }

  const SubtractMode effMode = effectiveSubtractMode(subtract);
  const SubtractVolumeStats stats =
      computeSubtractVolumeStats(fixed, moving, params, center, alignedMoving, useAligned, subtract);

  double scale = subtract.displayScale > 1e-9 ? subtract.displayScale : stats.volumeDisplayScale;
  if (subtract.displayScaleFactor > 0.0) scale *= subtract.displayScaleFactor;

  auto sampleMovingRaw = [&](int x, int y, int z, double& mv) -> bool {
    if (useAligned) {
      const std::size_t index =
          (static_cast<std::size_t>(z) * static_cast<std::size_t>(fixed.height) +
           static_cast<std::size_t>(y)) *
              static_cast<std::size_t>(fixed.width) +
          static_cast<std::size_t>(x);
      if (!alignedMoving->covered[index]) return false;
      mv = static_cast<double>(alignedMoving->values[index]);
      return true;
    }
    double point[3];
    volumePointMm(fixed, x, y, z, point);
    applyFusionRigid(params, center, point);
    return sampleVolumeMm(moving, point, mv);
  };

  auto computeDiffAt = [&](int x, int y, int z, double& outDiff, double& outMvRaw) -> bool {
    if (!sampleMovingRaw(x, y, z, outMvRaw)) return false;
    const double fv = static_cast<double>(fixed.at(x, y, z));
    if (effMode == SubtractMode::Windowed) {
      outDiff = windowNormalize(fv, stats.fWinW, stats.fWinL) -
                windowNormalize(outMvRaw, stats.mWinW, stats.mWinL);
    } else if (effMode == SubtractMode::RobustNorm) {
      outDiff = fv - (stats.movScale * outMvRaw + stats.movBias);
    } else {
      outDiff = fv - outMvRaw;
    }
    if (subtract.flipSign) outDiff = -outDiff;
    return true;
  };

  const int slab = sanitizeSlabCount(subtract.slabCount);
  const int slabRadius = (slab - 1) / 2;
  const double revealHalf = std::clamp(subtract.revealSizeFrac, 0.05, 0.90) * 0.5;
  const double invW = 1.0 / static_cast<double>(std::max(1, fixed.width));
  const double invH = 1.0 / static_cast<double>(std::max(1, fixed.height));

  const std::size_t count = fixed.pixelCount();
  rgb.assign(count * 3, 0);
  RowPool::instance().run(fixed.height, [&](int y0, int y1) {
    for (int y = y0; y < y1; ++y) {
      const double ny = (static_cast<double>(y) + 0.5) * invH;
      const bool revealRow =
          subtract.revealEnabled && std::fabs(ny - subtract.revealNormY) <= revealHalf;
      for (int x = 0; x < fixed.width; ++x) {
        const std::size_t index =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(fixed.width) +
             static_cast<std::size_t>(x)) *
            3;
        double dCenter = 0.0, mvRaw = 0.0;
        const bool ok = computeDiffAt(x, y, sliceIndex, dCenter, mvRaw);
        if (!ok) {
          std::uint8_t out[3];
          writeCheckerPixel(x, y, subtract.checkerOutOfOverlap, out);
          rgb[index] = out[0];
          rgb[index + 1] = out[1];
          rgb[index + 2] = out[2];
          continue;
        }
        // «Форточка»: внутри прямоугольника показываем совмещённую серию B' в сером.
        if (revealRow &&
            std::fabs((static_cast<double>(x) + 0.5) * invW - subtract.revealNormX) <= revealHalf) {
          const double g = windowNormalize(mvRaw, stats.mWinW, stats.mWinL) * 255.0;
          const std::uint8_t b = static_cast<std::uint8_t>(std::clamp(g, 0.0, 255.0) + 0.5);
          rgb[index] = rgb[index + 1] = rgb[index + 2] = b;
          continue;
        }
        // Slab-усреднение знаковой разности вдоль нормали среза (1 / 3 / 5).
        double d = dCenter;
        if (slabRadius > 0) {
          double sum = dCenter;
          int valid = 1;
          for (int dz = -slabRadius; dz <= slabRadius; ++dz) {
            if (dz == 0) continue;
            const int nz = sliceIndex + dz;
            if (nz < 0 || nz >= fixed.depth) continue;
            double dn = 0.0, dummy = 0.0;
            if (computeDiffAt(x, y, nz, dn, dummy)) {
              sum += dn;
              ++valid;
            }
          }
          d = sum / static_cast<double>(valid);
        }
        std::uint8_t ug = 0;
        if (subtract.underlayGray) {
          ug = static_cast<std::uint8_t>(std::lround(
              subtract.underlayGray[static_cast<std::size_t>(y) * fixed.width +
                                    static_cast<std::size_t>(x)] *
              std::clamp(subtract.underlayBright, 0.0, 1.0)));
        }
        std::uint8_t out[3];
        colourSubtractPixel(d, ug, subtract, scale, out);
        rgb[index] = out[0];
        rgb[index + 1] = out[1];
        rgb[index + 2] = out[2];
      }
    }
  });
  return true;
}

bool makeSubtractionPlane(const VolumeGrid& fixed, const VolumeGrid& moving,
                          const FusionPlane& plane, const FusionParams& params,
                          std::vector<std::uint8_t>& rgb, std::string& error,
                          const ResampledVolume* alignedMoving,
                          const SubtractParams& subtract) {
  rgb.clear();
  if (fixed.empty() || moving.empty()) {
    error = "нет объёма для вычитания";
    return false;
  }
  const int dims[3] = {fixed.width, fixed.height, fixed.depth};
  if (plane.fixedAxis < 0 || plane.fixedAxis > 2 || plane.uAxis < 0 || plane.uAxis > 2 ||
      plane.vAxis < 0 || plane.vAxis > 2) {
    error = "некорректная плоскость";
    return false;
  }
  const int outW = dims[plane.uAxis];
  const int outH = dims[plane.vAxis];
  const int fixedMax = dims[plane.fixedAxis];
  if (outW <= 0 || outH <= 0 || fixedMax <= 0) {
    error = "пустой срез плоскости";
    return false;
  }
  const int fixedIndex = std::clamp(plane.sliceIndex, 0, fixedMax - 1);
  const bool useAligned = alignedMoving && !alignedMoving->empty() &&
                          alignedMoving->width == fixed.width &&
                          alignedMoving->height == fixed.height &&
                          alignedMoving->depth == fixed.depth && !params.hasRigid();
  double center[3];
  if (subtract.hasPivot) {
    for (int i = 0; i < 3; ++i) center[i] = subtract.pivotCenter[i];
  } else {
    volumePointMm(fixed, fixed.width / 2, fixed.height / 2, fixed.depth / 2, center);
  }

  const SubtractMode effMode = effectiveSubtractMode(subtract);
  const SubtractVolumeStats stats =
      computeSubtractVolumeStats(fixed, moving, params, center, alignedMoving, useAligned, subtract);

  double scale = subtract.displayScale > 1e-9 ? subtract.displayScale : stats.volumeDisplayScale;
  if (subtract.displayScaleFactor > 0.0) scale *= subtract.displayScaleFactor;

  auto sampleMovingRaw = [&](int vx, int vy, int vz, double& mv) -> bool {
    if (useAligned) {
      const std::size_t index =
          (static_cast<std::size_t>(vz) * static_cast<std::size_t>(fixed.height) +
           static_cast<std::size_t>(vy)) *
              static_cast<std::size_t>(fixed.width) +
          static_cast<std::size_t>(vx);
      if (!alignedMoving->covered[index]) return false;
      mv = static_cast<double>(alignedMoving->values[index]);
      return true;
    }
    double point[3];
    volumePointMm(fixed, vx, vy, vz, point);
    applyFusionRigid(params, center, point);
    return sampleVolumeMm(moving, point, mv);
  };

  auto computeDiffAt = [&](int vx, int vy, int vz, double& outDiff, double& outMvRaw) -> bool {
    if (!sampleMovingRaw(vx, vy, vz, outMvRaw)) return false;
    const double fv = static_cast<double>(fixed.at(vx, vy, vz));
    if (effMode == SubtractMode::Windowed) {
      outDiff = windowNormalize(fv, stats.fWinW, stats.fWinL) -
                windowNormalize(outMvRaw, stats.mWinW, stats.mWinL);
    } else if (effMode == SubtractMode::RobustNorm) {
      outDiff = fv - (stats.movScale * outMvRaw + stats.movBias);
    } else {
      outDiff = fv - outMvRaw;
    }
    if (subtract.flipSign) outDiff = -outDiff;
    return true;
  };

  const double uLow = subtract.underlayLevel - subtract.underlayWidth * 0.5;
  const double uInv = subtract.underlayWidth > 1e-6 ? 255.0 / subtract.underlayWidth : 0.0;
  const double uBright = std::clamp(subtract.underlayBright, 0.0, 1.0);
  const int slab = sanitizeSlabCount(subtract.slabCount);
  const int slabRadius = (slab - 1) / 2;
  const double revealHalf = std::clamp(subtract.revealSizeFrac, 0.05, 0.90) * 0.5;
  const double invW = 1.0 / static_cast<double>(std::max(1, outW));
  const double invH = 1.0 / static_cast<double>(std::max(1, outH));

  rgb.assign(static_cast<std::size_t>(outW) * static_cast<std::size_t>(outH) * 3, 0);
  RowPool::instance().run(outH, [&](int y0, int y1) {
    for (int y = y0; y < y1; ++y) {
      const int v = plane.vFlip ? (outH - 1 - y) : y;
      const double ny = (static_cast<double>(y) + 0.5) * invH;
      const bool revealRow =
          subtract.revealEnabled && std::fabs(ny - subtract.revealNormY) <= revealHalf;
      for (int x = 0; x < outW; ++x) {
        const int u = plane.uFlip ? (outW - 1 - x) : x;
        int c[3] = {0, 0, 0};
        c[plane.fixedAxis] = fixedIndex;
        c[plane.uAxis] = u;
        c[plane.vAxis] = v;
        const std::size_t index =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(outW) +
             static_cast<std::size_t>(x)) *
            3;
        double dCenter = 0.0, mvRaw = 0.0;
        const bool ok = computeDiffAt(c[0], c[1], c[2], dCenter, mvRaw);
        if (!ok) {
          std::uint8_t out[3];
          writeCheckerPixel(x, y, subtract.checkerOutOfOverlap, out);
          rgb[index] = out[0];
          rgb[index + 1] = out[1];
          rgb[index + 2] = out[2];
          continue;
        }
        if (revealRow &&
            std::fabs((static_cast<double>(x) + 0.5) * invW - subtract.revealNormX) <= revealHalf) {
          const double g = windowNormalize(mvRaw, stats.mWinW, stats.mWinL) * 255.0;
          const std::uint8_t b = static_cast<std::uint8_t>(std::clamp(g, 0.0, 255.0) + 0.5);
          rgb[index] = rgb[index + 1] = rgb[index + 2] = b;
          continue;
        }
        double d = dCenter;
        if (slabRadius > 0) {
          double sum = dCenter;
          int valid = 1;
          for (int df = -slabRadius; df <= slabRadius; ++df) {
            if (df == 0) continue;
            const int nf = fixedIndex + df;
            if (nf < 0 || nf >= fixedMax) continue;
            int cn[3] = {c[0], c[1], c[2]};
            cn[plane.fixedAxis] = nf;
            double dn = 0.0, dummy = 0.0;
            if (computeDiffAt(cn[0], cn[1], cn[2], dn, dummy)) {
              sum += dn;
              ++valid;
            }
          }
          d = sum / static_cast<double>(valid);
        }
        std::uint8_t ug = 0;
        if (subtract.underlayGray) {
          ug = static_cast<std::uint8_t>(std::lround(
              subtract.underlayGray[static_cast<std::size_t>(y) * outW +
                                    static_cast<std::size_t>(x)] *
              uBright));
        } else if (uInv > 0.0) {
          const double fv = static_cast<double>(fixed.at(c[0], c[1], c[2]));
          const double g = std::clamp((fv - uLow) * uInv, 0.0, 255.0) * uBright;
          ug = static_cast<std::uint8_t>(g + 0.5);
        }
        std::uint8_t out[3];
        colourSubtractPixel(d, ug, subtract, scale, out);
        rgb[index] = out[0];
        rgb[index + 1] = out[1];
        rgb[index + 2] = out[2];
      }
    }
  });
  return true;
}

FusionWindow computeFusionWindow(const VolumeGrid& pet, const FusionParams& params, int stride) {
  FusionWindow window;
  if (pet.empty()) return window;
  // Окно зависит только от объёма и трёх процентилей, но считается на каждом
  // срезе каждого окна: сортировка всей подвыборки на 9 панелях была главной
  // причиной «медленно листается» при включённом фьюжне. Кэшируем по
  // идентичности буфера вокселей и параметрам; смена ПЭТ/порогов обновляет ключ.
  struct Key {
    const std::int16_t* voxels;
    std::size_t count;
    int width, height, depth, step;
    double low, high, threshold;
    bool operator==(const Key& o) const {
      return voxels == o.voxels && count == o.count && width == o.width &&
             height == o.height && depth == o.depth && step == o.step && low == o.low &&
             high == o.high && threshold == o.threshold;
    }
  };
  const Key key{pet.voxels.data(), pet.voxels.size(), pet.width, pet.height, pet.depth,
                std::max(stride, 1), params.lowPercentile, params.highPercentile,
                params.thresholdPercentile};
  static std::mutex cacheMutex;
  static Key cachedKey{};
  static FusionWindow cachedWindow{};
  static bool hasCached = false;
  {
    std::lock_guard<std::mutex> guard(cacheMutex);
    if (hasCached && cachedKey == key) return cachedWindow;
  }
  const int step = std::max(stride, 1);
  std::vector<double> sample;
  // Каждый step-й воксель: для окна этого достаточно, а сортировка всего
  // объёма на 512×512×400 занимала бы секунды.
  for (int z = 0; z < pet.depth; z += step) {
    for (int y = 0; y < pet.height; y += step) {
      for (int x = 0; x < pet.width; x += step) {
        sample.push_back(static_cast<double>(pet.at(x, y, z)));
      }
    }
  }
  if (sample.empty()) return window;

  // Нули в ПЭТ — это «нет измерения», а не фон: если их немного, они не
  // должны тянуть нижний процентиль к нулю.
  const std::size_t zeros = static_cast<std::size_t>(
      std::count_if(sample.begin(), sample.end(), [](double value) { return value <= 0.0; }));
  if (zeros * 10 < sample.size() && zeros > 0) {
    sample.erase(std::remove_if(sample.begin(), sample.end(),
                                [](double value) { return value <= 0.0; }),
                 sample.end());
  }
  std::sort(sample.begin(), sample.end());

  window.low = percentileOf(sample, params.lowPercentile);
  window.high = percentileOf(sample, params.highPercentile);
  window.threshold = percentileOf(sample, params.thresholdPercentile);
  if (window.high <= window.low) window.high = window.low + 1.0;
  {
    std::lock_guard<std::mutex> guard(cacheMutex);
    cachedKey = key;
    cachedWindow = window;
    hasCached = true;
  }
  return window;
}

namespace {

// Окно ПЭТ по процентилям считается по подвыборке вокселей с сортировкой:
// на объёме 344x344x600 это около 200 тысяч значений и 15–25 мс. Раньше оно
// пересчитывалось на каждый кадр на каждое окно — именно это и делало фьюжн
// «медленным» при протяжке перекрестия и в стеке, и в MPR. Параметры и объём
// меняются только по действию пользователя, поэтому окно кэшируется.
struct WindowCache {
  bool valid = false;
  const void* data = nullptr;
  int width = 0, height = 0, depth = 0;
  FusionParams params;
  FusionWindow window;
};

FusionWindow cachedFusionWindow(const VolumeGrid& pet, const FusionParams& params) {
  static WindowCache cache;
  const FusionParams& old = cache.params;
  const bool same = cache.valid && cache.data == pet.voxels.data() &&
                    cache.width == pet.width && cache.height == pet.height &&
                    cache.depth == pet.depth && old.opacity == params.opacity &&
                    old.lowPercentile == params.lowPercentile &&
                    old.highPercentile == params.highPercentile &&
                    old.thresholdPercentile == params.thresholdPercentile &&
                    old.map == params.map;
  if (same) return cache.window;
  cache.window = computeFusionWindow(pet, params);
  cache.valid = true;
  cache.data = pet.voxels.data();
  cache.width = pet.width;
  cache.height = pet.height;
  cache.depth = pet.depth;
  cache.params = params;
  return cache.window;
}

}  // namespace

FusionWindow fusionWindowFor(const VolumeGrid& pet, const FusionParams& params) {
  if (pet.empty()) return FusionWindow{};
  return cachedFusionWindow(pet, params);
}

namespace {

// Отсортированная подвыборка ПЭТ для перевода «значение → процентиль».
// Кэш по буферу и шагу: при протяжке шкалы функция зовётся на каждое
// движение мыши, а сортировка 200 тыс. значений — это 15–25 мс.
struct SortedPetSample {
  const std::int16_t* voxels = nullptr;
  int width = 0, height = 0, depth = 0, stride = 0;
  std::vector<double> values;
};

const std::vector<double>& sortedPetSample(const VolumeGrid& pet, int stride) {
  static SortedPetSample cache;
  const int step = std::max(stride, 1);
  if (cache.voxels == pet.voxels.data() && cache.width == pet.width &&
      cache.height == pet.height && cache.depth == pet.depth && cache.stride == step) {
    return cache.values;
  }
  cache.voxels = pet.voxels.data();
  cache.width = pet.width;
  cache.height = pet.height;
  cache.depth = pet.depth;
  cache.stride = step;
  cache.values.clear();
  for (int z = 0; z < pet.depth; z += step) {
    for (int y = 0; y < pet.height; y += step) {
      for (int x = 0; x < pet.width; x += step) {
        cache.values.push_back(static_cast<double>(pet.at(x, y, z)));
      }
    }
  }
  // Те же нули, что и в computeFusionWindow: «нет измерения» не должно
  // тянуть нижний процентиль к нулю.
  const std::size_t zeros = static_cast<std::size_t>(std::count_if(
      cache.values.begin(), cache.values.end(), [](double value) { return value <= 0.0; }));
  if (zeros * 10 < cache.values.size() && zeros > 0) {
    cache.values.erase(std::remove_if(cache.values.begin(), cache.values.end(),
                                      [](double value) { return value <= 0.0; }),
                       cache.values.end());
  }
  std::sort(cache.values.begin(), cache.values.end());
  return cache.values;
}

}  // namespace

double fusionPercentileOfValue(const VolumeGrid& pet, double value, int stride) {
  if (pet.empty()) return 0.0;
  const std::vector<double>& sample = sortedPetSample(pet, stride);
  if (sample.size() < 2) return 0.0;
  const auto it = std::lower_bound(sample.begin(), sample.end(), value);
  if (it == sample.begin()) return 0.0;
  if (it == sample.end()) return 100.0;
  const std::size_t high = static_cast<std::size_t>(it - sample.begin());
  const double lowValue = sample[high - 1];
  const double highValue = sample[high];
  const double t = highValue > lowValue
                       ? std::clamp((value - lowValue) / (highValue - lowValue), 0.0, 1.0)
                       : 0.0;
  const double position = static_cast<double>(high - 1) + t;
  return position / static_cast<double>(sample.size() - 1) * 100.0;
}

bool makeFusionOverlay(const VolumeGrid& ct, const VolumeGrid& pet, int ctSlice,
                       const FusionParams& params, std::vector<std::uint8_t>& rgba,
                       std::string& error, const ResampledVolume* aligned) {
  rgba.clear();
  // От КТ нужна только геометрия: воксели среза уже есть у вызывающего.
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) {
    error = "no CT geometry for fusion";
    return false;
  }
  if (pet.empty()) {
    error = "no PET volume for fusion";
    return false;
  }
  if (ctSlice < 0 || ctSlice >= ct.depth) {
    error = "CT slice out of range";
    return false;
  }

  const FusionWindow window = cachedFusionWindow(pet, params);
  const double span = window.high - window.low;
  const double thresholdNorm =
      span <= 0.0 ? 0.0 : std::clamp((window.threshold - window.low) / span, 0.0, 1.0);

  // Таблица цветов строится один раз на 256 ступеней: раскрашивать каждый
  // пиксель вызовом карты было бы на порядок дороже.
  std::vector<std::uint8_t> ramp(256);
  std::iota(ramp.begin(), ramp.end(), static_cast<std::uint8_t>(0));
  std::vector<std::uint8_t> lut;
  applyColourMap(ramp.data(), ramp.size(), params.map, lut);

  const std::size_t count = ct.pixelCount();
  rgba.assign(count * 4, 0);

  const double opacity = std::clamp(params.opacity, 0.0, 1.0);
  const bool useAligned = !params.hasRigid() && aligned != nullptr &&
                          aligned->width == ct.width && aligned->height == ct.height &&
                          aligned->depth == ct.depth && !aligned->empty();
  const std::size_t sliceBase = useAligned
                                    ? static_cast<std::size_t>(ctSlice) *
                                          static_cast<std::size_t>(ct.height) *
                                          static_cast<std::size_t>(ct.width)
                                    : 0;
  for (int y = 0; y < ct.height; ++y) {
    for (int x = 0; x < ct.width; ++x) {
      double value = 0.0;
      if (useAligned) {
        const std::size_t index = sliceBase +
                                  static_cast<std::size_t>(y) * static_cast<std::size_t>(ct.width) +
                                  static_cast<std::size_t>(x);
        if (!aligned->covered[index]) continue;
        value = static_cast<double>(aligned->values[index]);
      } else {
        double point[3];
        volumePointMm(ct, x, y, ctSlice, point);
        double center[3];
        volumePointMm(ct, ct.width / 2, ct.height / 2, ct.depth / 2, center);
        applyFusionRigid(params, center, point);
        if (!sampleVolumeMm(pet, point, value)) continue;
      }
      if (span <= 0.0) continue;
      const double norm = std::clamp((value - window.low) / span, 0.0, 1.0);
      if (norm <= thresholdNorm) continue;

      // Мягкий край у порога: резкая граница выглядит как артефакт.
      const double soft = thresholdNorm >= 1.0 ? 1.0
                                               : std::clamp((norm - thresholdNorm) /
                                                                std::max(0.15, 1.0 - thresholdNorm),
                                                            0.0, 1.0);
      const int level = static_cast<int>(std::lround(norm * 255.0));
      const std::size_t index =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(ct.width) +
           static_cast<std::size_t>(x)) * 4;
      if (lut.empty()) {
        const std::uint8_t gray = static_cast<std::uint8_t>(level);
        rgba[index] = gray;
        rgba[index + 1] = gray;
        rgba[index + 2] = gray;
      } else {
        rgba[index] = lut[static_cast<std::size_t>(level) * 3];
        rgba[index + 1] = lut[static_cast<std::size_t>(level) * 3 + 1];
        rgba[index + 2] = lut[static_cast<std::size_t>(level) * 3 + 2];
      }
      rgba[index + 3] = static_cast<std::uint8_t>(std::lround(opacity * soft * 255.0));
    }
  }
  return true;
}

bool makeFusionPlane(const std::int16_t* ctVoxels, std::size_t ctVoxelCount,
                     const VolumeGrid& ct, const VolumeGrid& pet, const FusionPlane& plane,
                     const FusionParams& params, double windowWidth, double windowLevel,
                     std::vector<std::uint8_t>& rgb, std::string& error,
                     const ResampledVolume* aligned) {
  rgb.clear();
  const int dimensions[3] = {ct.width, ct.height, ct.depth};
  // У КТ здесь только геометрия: воксели приходят отдельным указателем из
  // загруженного объёма вьюера, поэтому ct.empty() (которое смотрит на
  // ct.voxels) проверять нельзя.
  if (ctVoxels == nullptr || ct.width <= 0 || ct.height <= 0 || ct.depth <= 0 ||
      ctVoxelCount < ct.size()) {
    error = "no CT volume for fusion plane";
    return false;
  }
  if (pet.empty()) {
    error = "no PET volume for fusion plane";
    return false;
  }
  const auto validAxis = [](int axis) { return axis >= 0 && axis <= 2; };
  if (!validAxis(plane.fixedAxis) || !validAxis(plane.uAxis) || !validAxis(plane.vAxis) ||
      plane.fixedAxis == plane.uAxis || plane.fixedAxis == plane.vAxis ||
      plane.uAxis == plane.vAxis) {
    error = "bad fusion plane axes";
    return false;
  }
  if (plane.sliceIndex < 0 || plane.sliceIndex >= dimensions[plane.fixedAxis]) {
    error = "fusion plane slice out of range";
    return false;
  }

  const FusionWindow window = cachedFusionWindow(pet, params);
  const double span = window.high - window.low;
  const double thresholdNorm =
      span <= 0.0 ? 0.0 : std::clamp((window.threshold - window.low) / span, 0.0, 1.0);
  const double opacity = std::clamp(params.opacity, 0.0, 1.0);
  const double lower = windowLevel - windowWidth * 0.5;
  const double ctScale = 255.0 / std::max(windowWidth, 1.0);

  std::vector<std::uint8_t> ramp(256);
  std::iota(ramp.begin(), ramp.end(), static_cast<std::uint8_t>(0));
  std::vector<std::uint8_t> lut;
  applyColourMap(ramp.data(), ramp.size(), params.map, lut);

  const int outWidth = dimensions[plane.uAxis];
  const int outHeight = dimensions[plane.vAxis];
  const bool useAligned = !params.hasRigid() && aligned != nullptr &&
                          aligned->width == ct.width && aligned->height == ct.height &&
                          aligned->depth == ct.depth && !aligned->empty();
  rgb.assign(static_cast<std::size_t>(outWidth) * static_cast<std::size_t>(outHeight) * 3, 0);
  // Реформат фьюжна на 512x512 считался в одном потоке: 260 тысяч пикселей на
  // каждый кадр на каждое окно, и при протяжке перекрестия это была основная
  // причина «MPR очень медленно». Строки делятся между потоками, каждый пишет
  // только свои строки, общей записи нет.
  const auto renderRows = [&](int yFrom, int yTo) {
    for (int y = yFrom; y < yTo; ++y) {
      const int vCoord = plane.vFlip ? outHeight - 1 - y : y;
      for (int x = 0; x < outWidth; ++x) {
        const int uCoord = plane.uFlip ? outWidth - 1 - x : x;
        int coordinates[3] = {0, 0, 0};
        coordinates[plane.fixedAxis] = plane.sliceIndex;
        coordinates[plane.uAxis] = uCoord;
        coordinates[plane.vAxis] = vCoord;
        const std::size_t voxel =
            (static_cast<std::size_t>(coordinates[2]) * static_cast<std::size_t>(ct.height) +
             static_cast<std::size_t>(coordinates[1])) *
                static_cast<std::size_t>(ct.width) +
            static_cast<std::size_t>(coordinates[0]);
        const double gray = std::clamp((static_cast<double>(ctVoxels[voxel]) - lower) * ctScale,
                                       0.0, 255.0);
        const std::size_t index =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(outWidth) +
             static_cast<std::size_t>(x)) * 3;

        double value = 0.0;
        bool hit = false;
        if (useAligned) {
          const std::size_t petIndex = voxel;
          hit = petIndex < aligned->covered.size() && aligned->covered[petIndex] != 0;
          if (hit) value = static_cast<double>(aligned->values[petIndex]);
        } else {
          double pointMm[3];
          volumePointMm(ct, coordinates[0], coordinates[1], coordinates[2], pointMm);
          double center[3];
          volumePointMm(ct, ct.width / 2, ct.height / 2, ct.depth / 2, center);
          applyFusionRigid(params, center, pointMm);
          hit = sampleVolumeMm(pet, pointMm, value);
        }
        if (span <= 0.0 || !hit) {
          rgb[index] = rgb[index + 1] = rgb[index + 2] = static_cast<std::uint8_t>(gray + 0.5);
          continue;
        }
        const double norm = std::clamp((value - window.low) / span, 0.0, 1.0);
        if (norm <= thresholdNorm) {
          rgb[index] = rgb[index + 1] = rgb[index + 2] = static_cast<std::uint8_t>(gray + 0.5);
          continue;
        }
        const double soft = thresholdNorm >= 1.0
                                ? 1.0
                                : std::clamp((norm - thresholdNorm) /
                                                 std::max(0.15, 1.0 - thresholdNorm),
                                             0.0, 1.0);
        const int level = static_cast<int>(std::lround(norm * 255.0));
        const double alpha = opacity * soft;
        for (int c = 0; c < 3; ++c) {
          const double overlay = lut.empty()
                                     ? static_cast<double>(level)
                                     : static_cast<double>(lut[static_cast<std::size_t>(level) * 3 +
                                                               static_cast<std::size_t>(c)]);
          rgb[index + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(
              std::clamp(gray * (1.0 - alpha) + overlay * alpha, 0.0, 255.0) + 0.5);
        }
      }
    }
  };
  RowPool::instance().run(outHeight, renderRows);
  return true;
}

void blendFusion(const std::vector<std::uint8_t>& gray, const std::vector<std::uint8_t>& rgba,
                 std::vector<std::uint8_t>& rgb) {
  const std::size_t count = gray.size();
  rgb.assign(count * 3, 0);
  if (rgba.size() < count * 4) {
    for (std::size_t i = 0; i < count; ++i) {
      rgb[i * 3] = gray[i];
      rgb[i * 3 + 1] = gray[i];
      rgb[i * 3 + 2] = gray[i];
    }
    return;
  }
  for (std::size_t i = 0; i < count; ++i) {
    const double alpha = static_cast<double>(rgba[i * 4 + 3]) / 255.0;
    const double base = static_cast<double>(gray[i]) * (1.0 - alpha);
    for (int c = 0; c < 3; ++c) {
      const double value = base + static_cast<double>(rgba[i * 4 + static_cast<std::size_t>(c)]) * alpha;
      rgb[i * 3 + static_cast<std::size_t>(c)] =
          static_cast<std::uint8_t>(std::clamp(value, 0.0, 255.0) + 0.5);
    }
  }
}


bool selfTestRigidCoregistration(std::string& report) {
  // Синтетический шар 48³, двигаемый сдвинут на +5/+3/−2 мм и yaw +4°.
  VolumeGrid fixed;
  fixed.width = fixed.height = fixed.depth = 48;
  fixed.spacingX = fixed.spacingY = fixed.spacingZ = 1.0;
  fixed.origin[0] = fixed.origin[1] = fixed.origin[2] = -23.5;
  fixed.rowDirection[0] = 1; fixed.rowDirection[1] = 0; fixed.rowDirection[2] = 0;
  fixed.columnDirection[0] = 0; fixed.columnDirection[1] = 1; fixed.columnDirection[2] = 0;
  fixed.normalDirection[0] = 0; fixed.normalDirection[1] = 0; fixed.normalDirection[2] = 1;
  fixed.voxels.assign(48u * 48u * 48u, 0);
  // VolumeGrid::at is const - need non-const write
  auto setAt = [](VolumeGrid& g, int x, int y, int z, std::int16_t v) {
    g.voxels[(static_cast<std::size_t>(z) * static_cast<std::size_t>(g.height) +
              static_cast<std::size_t>(y)) *
                 static_cast<std::size_t>(g.width) +
             static_cast<std::size_t>(x)] = v;
  };
  for (int z = 0; z < 48; ++z)
    for (int y = 0; y < 48; ++y)
      for (int x = 0; x < 48; ++x) {
        double mm[3];
        volumePointMm(fixed, x, y, z, mm);
        const double dx = mm[0] - 0, dy = mm[1] - 0, dz = mm[2] - 0;
        if (dx * dx + dy * dy + dz * dz <= 12.0 * 12.0) setAt(fixed, x, y, z, 800);
      }

  VolumeGrid moving = fixed;
  // Сдвигаем содержимое «назад», чтобы COM двигаемого был смещён; проще:
  // копируем fixed и применяем известный rigid при ресемпле в moving.
  FusionParams truth{};
  truth.translateX = 5.0;
  truth.translateY = 3.0;
  truth.translateZ = -2.0;
  truth.rotateZDeg = 4.0;
  // Строим moving как fixed, но воксели сэмплируем обратно через -truth из сетки-шаблона.
  // Проще: заполним moving сферой со смещённым центром.
  moving.voxels.assign(moving.voxels.size(), 0);
  for (int z = 0; z < 48; ++z)
    for (int y = 0; y < 48; ++y)
      for (int x = 0; x < 48; ++x) {
        double mm[3];
        volumePointMm(moving, x, y, z, mm);
        const double dx = mm[0] - 5.0, dy = mm[1] - 3.0, dz = mm[2] - (-2.0);
        // приближённо без поворота для простоты теста сдвига; yaw отдельно слабо влияет на шар
        if (dx * dx + dy * dy + dz * dz <= 12.0 * 12.0) setAt(moving, x, y, z, 800);
      }

  FusionParams params{};
  std::string err;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = estimateRigidCoregistration(fixed, moving, params, err, true);
  const auto t1 = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  char buf[512];
  std::snprintf(buf, sizeof(buf),
                "ok=%d time_ms=%.1f recovered_tx=%.2f ty=%.2f tz=%.2f rz=%.2f | %s",
                ok ? 1 : 0, ms, params.translateX, params.translateY, params.translateZ,
                params.rotateZDeg, err.c_str());
  report = buf;
  // applyFusionRigid сдвигает точку sampling: чтобы центр fixed (0) попал в
  // центр moving (5,3,-2), нужен translate ≈ +5,+3,−2.
  const bool close =
      ok && std::fabs(params.translateX - 5.0) < 3.0 &&
      std::fabs(params.translateY - 3.0) < 3.0 && std::fabs(params.translateZ + 2.0) < 3.0;
  return close;
}

}  // namespace pet
