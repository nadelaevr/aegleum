#pragma once

#include <algorithm>
#include <cmath>

#include "trace_shader.hpp"

namespace pet_shader {

// Объём в том виде, в каком его знает трассировка: размеры, шаг в мм и
// ориентация среза. Отдельно от D3D — чтобы ту же математику можно было
// проверить на WARP в тесте.
struct TraceVolume {
  int width = 0;
  int height = 0;
  int depth = 0;
  double spacingX = 1.0;
  double spacingY = 1.0;
  double spacingZ = 1.0;
  double rowDirection[3] = {1.0, 0.0, 0.0};
  double columnDirection[3] = {0.0, 1.0, 0.0};
  double normalDirection[3] = {0.0, 0.0, 1.0};
};

struct TraceView {
  double yawDegrees = 0.0;
  double pitchDegrees = 0.0;
  double zoom = 1.0;        // 1 — объём целиком, больше — ближе
  int width = 256;
  int height = 256;
  double windowWidth = 400.0;
  double windowLevel = 40.0;
  double stepMm = 0.0;      // 0 — адаптивно по размеру вокселя и зуму
  double opacity = 0.85;
  double gamma = 1.4;
  double ambient = 0.22;
  double diffuse = 0.78;
  double specular = 0.38;
  int mode = 0;             // 0 — MIP, 1 — VR, 2 — PET inverted MIP, 3 — Cinematic
  bool hotIron = false;     // совместимость с тестами: включает hot iron
  int colourMap = 0;        // 0 серая, 1 hot iron, 2 радужная (для MIP)
  int vrPreset = 0;         // 0 кости, 1 ангио, 2 мягкие, 3 лёгкие, 4 кожа, 5 мозг
  double slabMm = 0.0;      // толщина слоя MIP, 0 — весь объём
  double slabOffsetMm = 0.0;// сдвиг центра слоя вдоль луча
  bool clipEnabled = false;
  bool cutMaskEnabled = false;
  float clipMin[3] = {0.f, 0.f, 0.f};  // норм. [0..1]
  float clipMax[3] = {1.f, 1.f, 1.f};
  float quality = 1.f;      // 1 = полный шаг, <1 = крупнее шаг (интерактив)
  float jitterSeed = 0.f;
};

struct Vec3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

inline Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 scale(const Vec3& v, double k) { return {v.x * k, v.y * k, v.z * k}; }
inline double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double length(const Vec3& v) { return std::sqrt(dot(v, v)); }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline Vec3 normalise(const Vec3& v) {
  const double len = length(v);
  return len < 1e-9 ? Vec3{0.0, 0.0, 0.0} : scale(v, 1.0 / len);
}

// Камера та же, что у процессорного renderMip: те же углы, тот же масштаб.
// Отличие одно — шаги переведены в индексы вокселей, чтобы шейдеру не
// приходилось делить их на шаг на каждом пикселе.
inline bool buildTraceParams(const TraceVolume& volume, const TraceView& view,
                             TraceParams& params) {
  if (volume.width <= 0 || volume.height <= 0 || volume.depth <= 0) return false;
  if (view.width <= 0 || view.height <= 0) return false;
  const double spacingX = volume.spacingX > 0.0 ? volume.spacingX : 1.0;
  const double spacingY = volume.spacingY > 0.0 ? volume.spacingY : 1.0;
  const double spacingZ = volume.spacingZ > 0.0 ? volume.spacingZ : 1.0;

  const Vec3 sizeMm{volume.width * spacingX, volume.height * spacingY,
                    volume.depth * spacingZ};
  const Vec3 center{sizeMm.x * 0.5, sizeMm.y * 0.5, sizeMm.z * 0.5};
  const double radius =
      0.5 * std::sqrt(sizeMm.x * sizeMm.x + sizeMm.y * sizeMm.y + sizeMm.z * sizeMm.z);
  if (radius <= 0.0) return false;

  constexpr double kPi = 3.14159265358979323846;
  const double yaw = view.yawDegrees * kPi / 180.0;
  const double pitch = view.pitchDegrees * kPi / 180.0;
  const Vec3 forwardPatient = normalise({std::cos(pitch) * std::sin(yaw),
                                         std::cos(pitch) * std::cos(yaw), std::sin(pitch)});
  Vec3 rightPatient = normalise(cross(forwardPatient, {0.0, 0.0, 1.0}));
  if (length(rightPatient) < 0.5) {
    rightPatient = normalise(cross(forwardPatient, {1.0, 0.0, 0.0}));
  }
  const Vec3 upPatient = normalise(cross(rightPatient, forwardPatient));

  const Vec3 rowDir{volume.rowDirection[0], volume.rowDirection[1], volume.rowDirection[2]};
  const Vec3 columnDir{volume.columnDirection[0], volume.columnDirection[1],
                       volume.columnDirection[2]};
  const Vec3 normalDir{volume.normalDirection[0], volume.normalDirection[1],
                       volume.normalDirection[2]};
  auto toVolumeAxes = [&](const Vec3& v) {
    return Vec3{v.x * rowDir.x + v.y * rowDir.y + v.z * rowDir.z,
                v.x * columnDir.x + v.y * columnDir.y + v.z * columnDir.z,
                v.x * normalDir.x + v.y * normalDir.y + v.z * normalDir.z};
  };
  const Vec3 forward = toVolumeAxes(forwardPatient);
  const Vec3 right = toVolumeAxes(rightPatient);
  const Vec3 up = toVolumeAxes(upPatient);

  const double zoom = view.zoom > 0.05 ? view.zoom : 1.0;
  // Use min(width, height) so widescreen viewports fit the full volume without cropping.
  const double pixelSize =
      2.0 * radius / (static_cast<double>(std::min(view.width, view.height)) * zoom);

  const double minSpacing = std::min({spacingX, spacingY, spacingZ});
  double stepMm = view.stepMm;
  if (stepMm <= 0.0) {
    if (view.mode == 1 || view.mode == 3) {
      // Tighten ray step slightly on zoom-in for razor-sharp vessel/bone surfaces,
      // while keeping a fast default step when zoomed out.
      const double zoomTighten = std::clamp(1.0 / std::sqrt(std::max(zoom, 1.0)), 0.60, 1.0);
      stepMm = std::max(0.32, 0.85 * minSpacing * zoomTighten);
    } else {
      stepMm = std::max(0.30, minSpacing);
    }
  }
  const int maxStepCap = (view.mode == 1 || view.mode == 3) ? 1800 : 2560;
  int steps = static_cast<int>(std::min(static_cast<double>(maxStepCap), (2.0 * radius) / stepMm + 2.0));
  if (steps >= maxStepCap) {
    stepMm = (2.0 * radius) / static_cast<double>(maxStepCap - 2);
  }

  const Vec3 startMm = add(add(center, scale(right, -pixelSize * view.width * 0.5 + pixelSize * 0.5)),
                           add(scale(up, pixelSize * view.height * 0.5 - pixelSize * 0.5),
                               scale(forward, -radius)));

  // мм -> индексы: объём построен по осям массива, поэтому деление покомпонентное.
  auto toIndex = [&](const Vec3& v) {
    return Vec3{v.x / spacingX, v.y / spacingY, v.z / spacingZ};
  };
  const Vec3 start = toIndex(startMm);
  const Vec3 rightStep = toIndex(scale(right, pixelSize));
  const Vec3 upStep = toIndex(scale(up, -pixelSize));
  const Vec3 forwardStep = toIndex(scale(forward, stepMm));

  // Keep light direction in physical mm space (volume axes) so anisotropic spacing
  // does not distort Blinn-Phong shading.
  const Vec3 lightMm =
      normalise(add(add(scale(right, -0.35), scale(up, 0.45)), scale(forward, -0.82)));

  params.dims[0] = static_cast<float>(volume.width);
  params.dims[1] = static_cast<float>(volume.height);
  params.dims[2] = static_cast<float>(volume.depth);
  params.dims[3] = static_cast<float>(steps);

  params.origin[0] = static_cast<float>(start.x);
  params.origin[1] = static_cast<float>(start.y);
  params.origin[2] = static_cast<float>(start.z);
  params.origin[3] = static_cast<float>(stepMm);

  // Store 1/spacing in the unused .w slots (rightStep.w, upStep.w, clipMax.w)
  // for physical-space gradient estimation without changing sizeof(TraceParams).
  params.rightStep[0] = static_cast<float>(rightStep.x);
  params.rightStep[1] = static_cast<float>(rightStep.y);
  params.rightStep[2] = static_cast<float>(rightStep.z);
  params.rightStep[3] = static_cast<float>(1.0 / spacingX);

  params.upStep[0] = static_cast<float>(upStep.x);
  params.upStep[1] = static_cast<float>(upStep.y);
  params.upStep[2] = static_cast<float>(upStep.z);
  params.upStep[3] = static_cast<float>(1.0 / spacingY);

  params.forwardStep[0] = static_cast<float>(forwardStep.x);
  params.forwardStep[1] = static_cast<float>(forwardStep.y);
  params.forwardStep[2] = static_cast<float>(forwardStep.z);
  params.forwardStep[3] = static_cast<float>(view.windowLevel - view.windowWidth * 0.5);

  params.window[0] = static_cast<float>(1.0 / std::max(view.windowWidth, 1.0));
  params.window[1] = static_cast<float>(view.opacity);
  params.window[2] = static_cast<float>(view.gamma);
  params.window[3] = static_cast<float>(view.ambient);

  params.light[0] = static_cast<float>(lightMm.x);
  params.light[1] = static_cast<float>(lightMm.y);
  params.light[2] = static_cast<float>(lightMm.z);
  params.light[3] = static_cast<float>(view.diffuse);

  params.output[0] = static_cast<float>(view.width);
  params.output[1] = static_cast<float>(view.height);
  params.output[2] = static_cast<float>(view.specular);
  // 0 MIP, 1 VR, 2 PET inverted MIP
  params.output[3] = static_cast<float>(view.mode);

  // MIP: colour map in extra.x; VR/Cinematic: transfer-function preset in extra.x
  if (view.mode == 1 || view.mode == 3) {
    params.extra[0] = static_cast<float>(std::clamp(view.vrPreset, 0, 5));
  } else {
    const int colourMap = view.colourMap > 0 ? view.colourMap : (view.hotIron ? 1 : 0);
    params.extra[0] = static_cast<float>(colourMap);
  }
  params.extra[1] = view.mode == 0 ? static_cast<float>(view.slabMm) : 0.0f;
  params.extra[2] = view.mode == 0 ? static_cast<float>(view.slabOffsetMm) : 0.0f;
  params.extra[3] = view.jitterSeed;

  const int flags = (view.clipEnabled ? 1 : 0) | (view.cutMaskEnabled ? 2 : 0);
  params.clipMin[0] = view.clipMin[0];
  params.clipMin[1] = view.clipMin[1];
  params.clipMin[2] = view.clipMin[2];
  params.clipMin[3] = static_cast<float>(flags);
  params.clipMax[0] = view.clipMax[0];
  params.clipMax[1] = view.clipMax[1];
  params.clipMax[2] = view.clipMax[2];
  params.clipMax[3] = static_cast<float>(1.0 / spacingZ);

  // Adaptive quality: enlarge ray step (fewer samples) while dragging,
  // and update origin.w (stepMm) so opacity correction stays consistent.
  if (view.quality > 0.0f && view.quality < 0.999f) {
    const float q = std::clamp(view.quality, 0.25f, 1.0f);
    params.dims[3] = std::max(8.0f, params.dims[3] * q);
    params.forwardStep[0] /= q;
    params.forwardStep[1] /= q;
    params.forwardStep[2] /= q;
    params.origin[3] /= q;
  }
  return true;
}

}  // namespace pet_shader
