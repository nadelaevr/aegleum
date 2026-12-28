#include "volume_projection.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>

namespace pet {
namespace {

struct Vec3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(const Vec3& v, double k) { return {v.x * k, v.y * k, v.z * k}; }

double length(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

Vec3 normalize(const Vec3& v) {
  const double len = length(v);
  if (len < 1e-9) return {0.0, 0.0, 0.0};
  return {v.x / len, v.y / len, v.z / len};
}

double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 cross(const Vec3& a, const Vec3& b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}


// Камера для объёмных проекций: одна и та же для MIP и VR. Направление
// взгляда задаётся в координатах пациента (x — влево, y — назад, z — в
// голову), а затем переводится в оси массива через ориентацию среза. Так
// поворот остаётся анатомическим на любой серии, а не зависит от того, как
// легли строки и столбцы.
struct Camera {
  Vec3 center;
  Vec3 forward;
  Vec3 right;
  Vec3 up;
  double radius = 0.0;
  double pixelSize = 1.0;
  double step = 1.0;
  int maxSteps = 0;
};

bool buildCamera(const VolumeGeometry& geometry, const double rowDirection[3],
                 const double columnDirection[3], const double normalDirection[3],
                 double yawDegrees, double pitchDegrees, int width, int height,
                 double stepMm, double zoom, Camera& camera, std::string& error) {
  const double spacingX = geometry.spacingX > 0.0 ? geometry.spacingX : 1.0;
  const double spacingY = geometry.spacingY > 0.0 ? geometry.spacingY : 1.0;
  const double spacingZ = geometry.spacingZ > 0.0 ? geometry.spacingZ : 1.0;

  const Vec3 sizeMm{geometry.width * spacingX, geometry.height * spacingY,
                    geometry.depth * spacingZ};
  camera.center = {sizeMm.x * 0.5, sizeMm.y * 0.5, sizeMm.z * 0.5};
  camera.radius = 0.5 * std::sqrt(sizeMm.x * sizeMm.x + sizeMm.y * sizeMm.y +
                                  sizeMm.z * sizeMm.z);
  if (camera.radius <= 0.0) {
    error = "volume has zero size";
    return false;
  }

  const double yaw = yawDegrees * 3.14159265358979323846 / 180.0;
  const double pitch = pitchDegrees * 3.14159265358979323846 / 180.0;
  // yaw = 0, pitch = 0 — вид спереди: луч идёт от передней поверхности
  // пациента (LPS -Y) назад (+Y), камера стоит спереди. Тогда право пациента
  // (-X, печень) оказывается слева на экране, как на аксиальных срезах.
  // Раньше здесь стоял минус: yaw = 0 смотрел со спины, и MIP/VR/инверсия
  // ПЭТ выглядели зеркально слева направо.
  const Vec3 forwardPatient = normalize({std::cos(pitch) * std::sin(yaw),
                                         std::cos(pitch) * std::cos(yaw), std::sin(pitch)});
  if (length(forwardPatient) < 0.5) {
    error = "bad view direction";
    return false;
  }
  Vec3 rightPatient = normalize(cross(forwardPatient, {0.0, 0.0, 1.0}));
  if (length(rightPatient) < 0.5) {
    // Смотрим строго вдоль вертикали: вертикаль вырождена, берём ось x.
    rightPatient = normalize(cross(forwardPatient, {1.0, 0.0, 0.0}));
  }
  const Vec3 upPatient = normalize(cross(rightPatient, forwardPatient));

  const Vec3 rowDir{rowDirection[0], rowDirection[1], rowDirection[2]};
  const Vec3 columnDir{columnDirection[0], columnDirection[1], columnDirection[2]};
  const Vec3 normalDir{normalDirection[0], normalDirection[1], normalDirection[2]};
  auto toVolumeAxes = [&](const Vec3& v) {
    return Vec3{v.x * rowDir.x + v.y * rowDir.y + v.z * rowDir.z,
                v.x * columnDir.x + v.y * columnDir.y + v.z * columnDir.z,
                v.x * normalDir.x + v.y * normalDir.y + v.z * normalDir.z};
  };
  camera.forward = toVolumeAxes(forwardPatient);
  camera.right = toVolumeAxes(rightPatient);
  camera.up = toVolumeAxes(upPatient);

  // Масштаб картинки: объём целиком попадает в кадр по большей стороне.
  const double zoomFactor = zoom > 0.05 ? zoom : 1.0;
  camera.pixelSize = 2.0 * camera.radius /
                      (static_cast<double>(std::max(width, height)) * zoomFactor);
  camera.step = stepMm > 0.0 ? stepMm
                             : std::max(0.25, std::min({spacingX, spacingY, spacingZ}));
  camera.maxSteps = static_cast<int>(
      std::min(4096.0, (2.0 * camera.radius) / camera.step + 2.0));
  return true;
}

}  // namespace

// Трилинейная выборка в физических координатах (мм). За границами объёма
// возвращает false: луч идёт в пустоту, и это не ошибка.
bool sampleVolumeMm(const std::int16_t* voxels, const VolumeGeometry& geometry, const Vec3& point,
                    double& value) {
  const double fx = point.x / geometry.spacingX;
  const double fy = point.y / geometry.spacingY;
  const double fz = point.z / geometry.spacingZ;
  if (fx < -0.5 || fy < -0.5 || fz < -0.5) return false;
  if (fx > geometry.width - 0.5 || fy > geometry.height - 0.5 || fz > geometry.depth - 0.5) {
    return false;
  }
  const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, geometry.width - 1);
  const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, geometry.height - 1);
  const int z0 = std::clamp(static_cast<int>(std::floor(fz)), 0, geometry.depth - 1);
  const int x1 = std::min(x0 + 1, geometry.width - 1);
  const int y1 = std::min(y0 + 1, geometry.height - 1);
  const int z1 = std::min(z0 + 1, geometry.depth - 1);
  const double tx = std::clamp(fx - x0, 0.0, 1.0);
  const double ty = std::clamp(fy - y0, 0.0, 1.0);
  const double tz = std::clamp(fz - z0, 0.0, 1.0);

  auto at = [&](int x, int y, int z) {
    const std::size_t index =
        (static_cast<std::size_t>(z) * static_cast<std::size_t>(geometry.height) +
         static_cast<std::size_t>(y)) *
            static_cast<std::size_t>(geometry.width) +
        static_cast<std::size_t>(x);
    return static_cast<double>(voxels[index]);
  };

  const double c00 = at(x0, y0, z0) * (1.0 - tx) + at(x1, y0, z0) * tx;
  const double c10 = at(x0, y1, z0) * (1.0 - tx) + at(x1, y1, z0) * tx;
  const double c01 = at(x0, y0, z1) * (1.0 - tx) + at(x1, y0, z1) * tx;
  const double c11 = at(x0, y1, z1) * (1.0 - tx) + at(x1, y1, z1) * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  value = c0 * (1.0 - tz) + c1 * tz;
  return true;
}

bool renderMip(const std::int16_t* voxels, const VolumeGeometry& geometry, const MipParams& params,
               std::vector<std::uint8_t>& out, std::string& error) {
  if (voxels == nullptr) {
    error = "no volume data";
    return false;
  }
  if (geometry.width <= 0 || geometry.height <= 0 || geometry.depth <= 0) {
    error = "empty volume";
    return false;
  }
  if (params.width <= 0 || params.height <= 0) {
    error = "bad output size";
    return false;
  }
  Camera camera;
  if (!buildCamera(geometry, params.rowDirection, params.columnDirection,
                   params.normalDirection, params.yawDegrees, params.pitchDegrees,
                   params.width, params.height, 0.0, params.zoom, camera, error)) {
    return false;
  }
  const Vec3& center = camera.center;
  const Vec3& forward = camera.forward;
  const Vec3& right = camera.right;
  const Vec3& up = camera.up;
  const double radius = camera.radius;
  const double pixelSize = camera.pixelSize;
  const double step = camera.step;
  const int maxSteps = camera.maxSteps;

  out.assign(static_cast<std::size_t>(params.width) * static_cast<std::size_t>(params.height), 0);

  const double lower = params.windowLevel - params.windowWidth * 0.5;
  const double valueScale = 255.0 / std::max(params.windowWidth, 1.0);

  // Строки делятся между потоками: каждый пиксель независим, а работа
  // тяжёлая — на 512x512 CPU-проекция без потоков занимает секунды.
  int workers = params.threads;
  if (workers <= 0) {
    const unsigned int hardware = std::thread::hardware_concurrency();
    workers = hardware == 0 ? 4 : static_cast<int>(hardware);
  }
  workers = std::clamp(workers, 1, std::min(params.height, 32));

  auto renderRows = [&](int from, int to) {
  for (int y = from; y < to; ++y) {
    // Первая строка картинки — верх: смещение по up идёт вверх, поэтому
    // берём половину высоты минус y.
    const double upOffset =
        (static_cast<double>(params.height) * 0.5 - static_cast<double>(y) - 0.5) * pixelSize;
    for (int x = 0; x < params.width; ++x) {
      const double rightOffset = (static_cast<double>(x) - static_cast<double>(params.width) * 0.5 +
                                  0.5) * pixelSize;
      // Начало луча — на передней границе описанной сферы.
      Vec3 origin = add(center, add(scale(right, rightOffset), scale(up, upOffset)));
      origin = sub(origin, scale(forward, radius));

      double maximum = 0.0;
      bool sawVoxel = false;
      for (int stepIndex = 0; stepIndex < maxSteps; ++stepIndex) {
        const Vec3 point = add(origin, scale(forward, stepIndex * step));
        double value = 0.0;
        if (sampleVolumeMm(voxels, geometry, point, value)) {
          sawVoxel = true;
          if (value > maximum) maximum = value;
        }
      }
      double mapped = sawVoxel ? (maximum - lower) * valueScale : 0.0;
      mapped = mapped < 0.0 ? 0.0 : (mapped > 255.0 ? 255.0 : mapped);
      out[static_cast<std::size_t>(y) * static_cast<std::size_t>(params.width) +
          static_cast<std::size_t>(x)] = static_cast<std::uint8_t>(mapped);
    }
  }
  };

  if (workers <= 1) {
    renderRows(0, params.height);
  } else {
    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(workers));
    const int chunk = (params.height + workers - 1) / workers;
    for (int w = 0; w < workers; ++w) {
      const int from = w * chunk;
      const int to = std::min(params.height, from + chunk);
      if (from >= to) break;
      pool.emplace_back(renderRows, from, to);
    }
    for (std::thread& thread : pool) thread.join();
  }
  return true;
}

namespace {

double kPi = 3.14159265358979323846;

// Цвет по нормированному значению: серый или «hot iron», как на ПЭТ.
void rampColour(double t, bool hotIron, double& r, double& g, double& b) {
  t = std::clamp(t, 0.0, 1.0);
  if (!hotIron) {
    r = g = b = t;
    return;
  }
  // Чёрный -> тёмно-красный -> оранжевый -> жёлтый -> белый.
  struct Stop {
    double at, r, g, b;
  };
  static const Stop stops[5] = {{0.00, 0.0, 0.0, 0.0},
                                {0.25, 0.43, 0.0, 0.0},
                                {0.50, 0.78, 0.24, 0.0},
                                {0.75, 1.0, 0.71, 0.12},
                                {1.00, 1.0, 1.0, 1.0}};
  int index = 0;
  while (index + 2 < 5 && t > stops[index + 1].at) ++index;
  const Stop& from = stops[index];
  const Stop& to = stops[index + 1];
  const double span = to.at - from.at;
  const double k = span <= 0.0 ? 0.0 : std::clamp((t - from.at) / span, 0.0, 1.0);
  r = from.r + (to.r - from.r) * k;
  g = from.g + (to.g - from.g) * k;
  b = from.b + (to.b - from.b) * k;
}

}  // namespace

bool renderVr(const std::int16_t* voxels, const VolumeGeometry& geometry, const VrParams& params,
              std::vector<std::uint8_t>& rgb, std::string& error) {
  if (voxels == nullptr) {
    error = "no volume data";
    return false;
  }
  if (geometry.width <= 0 || geometry.height <= 0 || geometry.depth <= 0) {
    error = "empty volume";
    return false;
  }
  if (params.width <= 0 || params.height <= 0) {
    error = "bad output size";
    return false;
  }
  Camera camera;
  if (!buildCamera(geometry, params.rowDirection, params.columnDirection, params.normalDirection,
                   params.yawDegrees, params.pitchDegrees, params.width, params.height,
                   params.stepMm, params.zoom, camera, error)) {
    return false;
  }

  const double spacingX = geometry.spacingX > 0.0 ? geometry.spacingX : 1.0;
  const double spacingY = geometry.spacingY > 0.0 ? geometry.spacingY : 1.0;
  const double spacingZ = geometry.spacingZ > 0.0 ? geometry.spacingZ : 1.0;
  const Vec3 rowDir{params.rowDirection[0], params.rowDirection[1], params.rowDirection[2]};
  const Vec3 columnDir{params.columnDirection[0], params.columnDirection[1],
                       params.columnDirection[2]};
  const Vec3 normalDir{params.normalDirection[0], params.normalDirection[1],
                       params.normalDirection[2]};

  const double lower = params.windowLevel - params.windowWidth * 0.5;
  const double window = std::max(params.windowWidth, 1.0);
  // Источник света во вспомогательных координатах камеры: сверху-слева-спереди.
  const Vec3 light = normalize(add(add(scale(camera.right, -0.45), scale(camera.up, 0.55)),
                                  scale(camera.forward, -0.70)));
  const Vec3 view = scale(camera.forward, -1.0);
  const Vec3 halfVector = normalize(add(light, view));
  // Плотность на миллиметр: непрозрачность не должна зависеть от шага луча.
  const double extinction = std::max(params.opacity, 0.02) * 0.25;
  const double gamma = std::max(params.gamma, 0.05);

  rgb.assign(static_cast<std::size_t>(params.width) * static_cast<std::size_t>(params.height) * 3,
             0);

  int workers = params.threads;
  if (workers <= 0) {
    const unsigned int hardware = std::thread::hardware_concurrency();
    workers = hardware == 0 ? 4 : static_cast<int>(hardware);
  }
  workers = std::clamp(workers, 1, std::min(params.height, 32));

  auto renderRows = [&](int from, int to) {
    for (int y = from; y < to; ++y) {
      const double upOffset =
          (static_cast<double>(params.height) * 0.5 - static_cast<double>(y) - 0.5) *
          camera.pixelSize;
      for (int x = 0; x < params.width; ++x) {
        const double rightOffset =
            (static_cast<double>(x) - static_cast<double>(params.width) * 0.5 + 0.5) *
            camera.pixelSize;
        Vec3 origin = add(camera.center,
                          add(scale(camera.right, rightOffset), scale(camera.up, upOffset)));
        origin = sub(origin, scale(camera.forward, camera.radius));

        double accumR = 0.0;
        double accumG = 0.0;
        double accumB = 0.0;
        double accumA = 0.0;
        for (int stepIndex = 0; stepIndex < camera.maxSteps; ++stepIndex) {
          const Vec3 point = add(origin, scale(camera.forward, stepIndex * camera.step));
          double value = 0.0;
          if (!sampleVolumeMm(voxels, geometry, point, value)) continue;
          const double density = std::clamp((value - lower) / window, 0.0, 1.0);
          if (density <= 0.001) continue;
          const double alpha =
              1.0 - std::exp(-std::pow(density, gamma) * extinction * camera.step);
          if (alpha <= 0.001) continue;

          // Нормаль по градиенту плотности: шесть выборок, поэтому считаем её
          // только там, где воксель вообще что-то даёт в кадр.
          Vec3 normal{0.0, 0.0, 0.0};
          double plus = 0.0;
          double minus = 0.0;
          auto sampleAt = [&](const Vec3& offset, double& out) {
            return sampleVolumeMm(voxels, geometry, add(point, offset), out);
          };
          double gx = 0.0;
          double gy = 0.0;
          double gz = 0.0;
          if (sampleAt(scale(rowDir, spacingX * 0.5), plus) &&
              sampleAt(scale(rowDir, -spacingX * 0.5), minus)) {
            gx = plus - minus;
          }
          if (sampleAt(scale(columnDir, spacingY * 0.5), plus) &&
              sampleAt(scale(columnDir, -spacingY * 0.5), minus)) {
            gy = plus - minus;
          }
          if (sampleAt(scale(normalDir, spacingZ * 0.5), plus) &&
              sampleAt(scale(normalDir, -spacingZ * 0.5), minus)) {
            gz = plus - minus;
          }
          const Vec3 gradient = scale(normalize({gx, gy, gz}), -1.0);
          if (length(gradient) > 0.5) normal = gradient;

          const double lambert = std::max(0.0, dot(normal, light));
          const double specular =
              params.specular * std::pow(std::max(0.0, dot(normal, halfVector)), 24.0);
          const double shade = std::clamp(params.ambient + params.diffuse * lambert + specular,
                                          0.0, 1.5);

          double cr = 0.0;
          double cg = 0.0;
          double cb = 0.0;
          rampColour(density, params.hotIron, cr, cg, cb);
          const double weight = (1.0 - accumA) * alpha;
          accumR += weight * cr * shade;
          accumG += weight * cg * shade;
          accumB += weight * cb * shade;
          accumA += weight;
          if (accumA > 0.985) break;
        }

        const std::size_t index =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(params.width) +
             static_cast<std::size_t>(x)) *
            3;
        rgb[index] = static_cast<std::uint8_t>(std::clamp(accumR, 0.0, 1.0) * 255.0 + 0.5);
        rgb[index + 1] = static_cast<std::uint8_t>(std::clamp(accumG, 0.0, 1.0) * 255.0 + 0.5);
        rgb[index + 2] = static_cast<std::uint8_t>(std::clamp(accumB, 0.0, 1.0) * 255.0 + 0.5);
      }
    }
  };

  if (workers <= 1) {
    renderRows(0, params.height);
  } else {
    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(workers));
    const int chunk = (params.height + workers - 1) / workers;
    for (int w = 0; w < workers; ++w) {
      const int from = w * chunk;
      const int to = std::min(params.height, from + chunk);
      if (from >= to) break;
      pool.emplace_back(renderRows, from, to);
    }
    for (std::thread& thread : pool) thread.join();
  }
  return true;
}


}  // namespace pet
