#pragma once
// Отдельное окно 3D MPR: три плоскости, которые можно наклонять.
// Объём копируется при открытии, чтобы смена серии в основном окне
// не выдернула данные из-под реконструкции.

#ifdef _WIN32
#include <windows.h>
#include <gdiplus.h>
#include <windowsx.h>
#include <commdlg.h>
#else
#include "oblique_compute.hpp"
#endif
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <thread>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <atomic>

#include "pet/cpr_math.hpp"
#include "pet/vessel_track.hpp"
#include "pet/vessel_stenosis.hpp"

namespace mpr3d {

struct V3 {
  double x = 0, y = 0, z = 0;
};

inline V3 add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 mul(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) {
  const double l = len(a);
  return l > 1e-9 ? mul(a, 1.0 / l) : V3{1, 0, 0};
}
inline V3 rotateAround(V3 v, V3 axis, double angle) {
  axis = norm(axis);
  const double c = std::cos(angle);
  const double s = std::sin(angle);
  return add(add(mul(v, c), mul(cross(axis, v), s)), mul(axis, dot(axis, v) * (1.0 - c)));
}

struct Measure {
  int kind = 0;  // 1 length, 2 ellipse, 3 angle, 4 штрих, 5 пороговый VOI, 6 сфера VOI
  int plane = 0;
  V3 a{}, b{}, c{};
  // Карандаш: точки штриха в мм. У CPR-кривой своя точка входа (g.cprPts).
  std::vector<V3> pts;
  // Базис плоскости на момент постановки: пороговый VOI считается по нему,
  // даже если плоскость потом наклонили.
  V3 u{}, v{}, n{};
  // Итоги VOI: считаются один раз при отпускании кнопки, в подписи идут как есть.
  bool voiValid = false;
  long long voiVoxels = 0;
  double voiVolumeCm3 = 0.0;
  double voiMean = 0.0;
  double voiMax = 0.0;
  double voiThreshold = 0.0;
  double voiRadiusMm = 0.0;
  double voiSd = 0.0;
  int voiPercent = 40;
  // Эллипс ROI: статистика как в обычном режиме (ср · макс · SD · мм²).
  bool roiValid = false;
  double roiAreaMm2 = 0.0;
  double roiMean = 0.0, roiMax = 0.0, roiSd = 0.0;
  // Пороговый VOI как в обычном режиме: коробка в индексах вокселей и маска
  // связной компоненты с затравкой в точке постановки.
  int boxX0 = 0, boxY0 = 0, boxZ0 = 0, boxX1 = -1, boxY1 = -1, boxZ1 = -1;
  // Коробка, которую задал пользователь (индексы вокселей): её тянут за
  // углы-ручки. boxX0.. — уже обрезка под связную компоненту маски.
  int ubX0 = 0, ubY0 = 0, ubZ0 = 0, ubX1 = -1, ubY1 = -1, ubZ1 = -1;
  int seedI = 0, seedJ = 0, seedK = 0;
  std::vector<std::uint8_t> mask;
};

struct CprMeasure {
  int kind = 1;       // 1 = линейка (мм), 2 = эллипс ROI (мм² + HU)
  int target = -1;    // -1 = основная панель CPR, 0..3 = панель анатомии cprRef[0..3]
  int cprMode = 0;    // для target == -1: 0 = выпрямленный (t, s), 1 = изогнутый (u, v)
  double ax = 0.0, ay = 0.0;
  double bx = 0.0, by = 0.0;
  V3 a3{}, b3{};
  V3 u{}, v{}, n{};
  double crossS = 0.0;
  bool roiValid = false;
  double roiAreaMm2 = 0.0;
  double roiMean = 0.0, roiMax = 0.0, roiSd = 0.0;
};

struct Plane {
  V3 u{1, 0, 0};
  V3 v{0, 1, 0};
  V3 n{0, 0, 1};
  double zoom = 1.0;
  double panX = 0.0;
  double panY = 0.0;
  // Точка поля зрения в мм объёма. Перекрестье её не двигает: иначе
  // квадрат реконструкции едет вместе с центром и срезает картинку.
  V3 anchor{};
  bool rendered = false;
  bool renderedFast = false;
  V3 renderedBase{};
  V3 renderedU{};
  V3 renderedV{};
  V3 renderedN{};
  double renderedMm = 0;
  double renderedPanX = 0;
  double renderedPanY = 0;
  double renderedZoom = 0;
  float renderedWw = 0;
  float renderedWl = 0;
  double renderedThickness = -1;
  int renderedSlab = -1;
  bool renderedInvert = false;
  int renderedQuality = -1;
  bool renderedFusion = false;
  int renderedMeasures = -1;
  std::vector<std::uint8_t> rgb;
  std::vector<std::uint8_t> packed;  // DIB stride-aligned, без alloc на каждый blit
  HBITMAP dib = nullptr;
  HDC dibDc = nullptr;
  std::uint32_t* dibBits = nullptr;
  int dibW = 0;
  int dibH = 0;
  bool dibStale = true;
  int w = 0;
  int h = 0;
  RECT area{};
};

struct State {
  HWND window = nullptr;
  HWND parent = nullptr;
  std::vector<std::int16_t> voxels;
  int nx = 0, ny = 0, nz = 0;
  double sx = 1, sy = 1, sz = 1;
  double slope = 1, intercept = 0;
  double origin[3] = {0, 0, 0};
  double rowDir[3] = {1, 0, 0};
  double colDir[3] = {0, 1, 0};
  double nrmDir[3] = {0, 0, 1};
  bool hasOrigin = false;
  std::wstring title;
  Plane plane[3];
  V3 center{};
  V3 startCenter{};
  Plane startPlane[3];
  bool axes = true;
  int centerMode = 2;  // 0 always, 1 only hidden, 2 never. Клик двигает перекрестье, а не картинку.
  int slabMode = 0;    // 0 MIP, 1 MinIP, 2 Avg
  double thickness = 0.0;
  float ww = 400, wl = 40;
  float defaultWw = 400, defaultWl = 40;
  bool syncWindow = true;
  float planeWw[3] = {400, 400, 400};
  float planeWl[3] = {40, 40, 40};
  bool invert = false;
  bool overlays = true;
  // Фьюжн ПЭТ поверх анатомии в 3D MPR: PET заранее пересчитан в сетку CT/MRI.
  bool fusion = false;
  pet::ResampledVolume petAligned;
  double fusionLow = 0.0;
  double fusionHigh = 1.0;
  double fusionThreshNorm = 0.0;
  double fusionOpacity = 0.55;
  std::vector<std::uint8_t> fusionLut;  // RGB 256*3
  int layout = 2;
  int active = 0;
  int maximized = -1;
  double splitA = 1.0 / 3.0;
  double splitB = 2.0 / 3.0;
  int tool = 0;  // 0 browse, 1 rotate, 2 roll, 3 zoom, 4 pan, 5 length, 6 ellipse, 7 angle
  bool rightClick = false;
  POINT rightAt{};
  int drag = 0;  // 0 none, 1 browse, 2 center, 3 rotate-axis, 4 rotate3d, 5 roll, 6 zoom, 7 pan, 8 window, 9 measure, 10 split
  int dragPlane = 0;
  int dragAxis = 0;
  POINT last{};
  POINT press{};
  bool moved = false;
  double dragAngle = 0;
  Measure draft{};
  bool drafting = false;
  std::vector<Measure> measures;
  // Перетаскивание маркера существующего измерения (drag == 12): ручка —
  // меняем размер, тело (editHandle == -1) — переносим фигуру целиком.
  int editMeasure = -1;
  int editHandle = 0;
  V3 editLastMm{};   // позиция мыши в мм на прошлом шаге переноса
  V3 editStartMm{};  // позиция мыши в мм в момент нажатия
  int editBoxStart[6] = {0, 0, 0, -1, -1, -1};  // ubX0..ubZ1 порогового VOI на нажатии
  int editSeedStart[3] = {0, 0, 0};
  // Счётчик правок измерений: он входит в «свежесть» плоскости, чтобы
  // заливка маски порогового VOI попадала в уже готовый кадр.
  int measuresEpoch = 0;
  bool syncCursor = true;
  bool progressive = false;
  int quality = 1;  // 0 performance, 1 balanced, 2 resolution
  bool dirty = true;
  bool cursorPublishPending = false;
  // Размер клиентской области, запомненный layoutRects: по нему считает
  // рендер CPR (он не привязан к одной из трёх плоскостей).
  int clientW = 0;
  int clientH = 0;
  // Порог порогового VOI в процентах от максимума в рамке; [ и ] меняют.
  int thresholdPercent = 40;
  // Угол по трём кликам: 0 — нет, 1 — поставлена вершина, 2 — первая сторона.
  int angleStage = 0;
  V3 angleVertex{}, angleFirst{};
  // CPR: узлы кривой набираются кликами, Enter/двойной клик — построить.
  std::vector<V3> cprPts;
  V3 cprN{};  // нормаль панели, в которой поставлена первая точка кривой
  V3 cprU{}, cprV{};  // оси той же панели (базис плоскости проекции)
  bool cprPlaneSet = false;
  // Автотрекинг артерии (КТ-АГ, произвольное число опорных точек; Backspace/Ctrl+Z — отмена).
  std::vector<V3> autoTrackWaypoints;
  std::vector<std::size_t> autoTrackSegCounts;
  POINT hover{};  // последняя позиция мыши без кнопки: резиновая нить и визир
  bool hoverValid = false;
  RECT dockBounds{};
  RECT dockBtn[15]{};
  int dockHover = -1;
  // Криволинейная реконструкция вдоль кривой. Два классических режима:
  // 0 — выпрямленный (Straightened): кривая вертикально по центру кадра;
  // 1 — изогнутый (Projected): кривая проецируется на плоскость Π.
  bool cprVisible = false;
  int cprMode = 0;
  int cprPlane = 0;
  std::vector<V3> cprCurve;
  std::vector<double> cprCum;
  // Кадр параллельного переноса (Bishop) вдоль кривой: T — касательная,
  // N — направление «столбцов» (поперёк кривой), B = T × N — ось толщины.
  std::vector<V3> cprFrameT;
  std::vector<V3> cprFrameN;
  std::vector<V3> cprFrameB;
  double cprLengthMm = 0.0;
  // Поворот вокруг центральной линии, радианы: в выпрямленном режиме
  // поворачивает scanDir = N cosθ + B sinθ, в изогнутом — плоскость
  // проекции вокруг главной оси кривой.
  double cprAngle = 0.0;
  // Свой угол поворота у каждого режима: в выпрямленном он крутит scanDir
  // вокруг центральной линии, в изогнутом — нормаль плоскости Π вокруг
  // главной оси кривой. При переключении (Tab) угол возвращается к
  // сохранённому для этого режима (по умолчанию 0), а не переносится из
  // другого — иначе выпрямленный открывается косым (45°/73°) и нечитаем.
  double cprAngleStraight = 0.0;
  double cprAngleProj = 0.0;
  // Сдвиг изогнутого CPR вдоль нормали Π (мм): колесо «листает» по глубине,
  // карта Вороного при этом не пересобирается.
  double cprDepthOff = 0.0;
  double cprPixel = 1.0;    // мм на пиксель (изотропно: и вдоль, и поперёк)
  double cprFovMm = 40.0;   // поле обзора поперёк кривой в выпрямленном CPR (подбирается от длины)
  double cprPanX = 0.0;     // сдвиг поперёк (изогнутый), пиксели
  double cprPanY = 0.0;     // сдвиг вдоль кривой, пиксели
  bool cprGuide = true;     // пунктир кривой поверх изогнутого CPR (клавиша K)
  bool cprFlipped = false;  // ручной переворот выпрямленного CPR (клавиша V; по умолчанию голова сверху)
  bool cprAnatomy = false;  // Q / F3: синхронная панель анатомии справа от CPR
  bool cprStenosisVisible = false;
  unsigned cprStenosisEpoch = 0;
  pet::VesselStenosisResult cprStenosis;
  RECT cprStenosisRect{};
  RECT cprStenosisPlotRect{};
  bool cprCursorLocked = false;  // фиксация 3D-курсора кликом при открытой панели анатомии
  bool cprCursorValid = false;
  V3 cprCursorMm{};
  double cprCursorS = 0.0;
  double cprCursorT = 0.0;
  bool cprProjHeavyOverlap = false;
  Plane cpr;                // буфер отображения CPR (w, h, rgb, DIB)
  Plane cprRef[4];          // 0: Аксиальный, 1: Корональный, 2: Сагиттальный, 3: Сечение ⊥ T(s)
  double cprRefZoom[4] = {1.0, 1.0, 1.0, 1.0};
  double cprRefPanX[4] = {0.0, 0.0, 0.0, 0.0};  // мм вдоль u
  double cprRefPanY[4] = {0.0, 0.0, 0.0, 0.0};  // мм вдоль v
  int cprDragRef = -1;      // -1: основная панель CPR, 0..3: панель анатомии
  int cprActiveRef = -1;    // последняя активная панель анатомии (-1: CPR)
  std::vector<CprMeasure> cprMeasures;
  CprMeasure cprDraft{};
  bool cprDrafting = false;
  unsigned cprEpoch = 1;
  unsigned cprRenderedEpoch = 0;
  int cprRenderedMode = -1;
  double cprRenderedPanX = -1e30;
  double cprRenderedPanY = -1e30;
  double cprRenderedPixel = 0.0;
  double cprRenderedFov = 0.0;
  double cprRenderedLength = 0.0;
  double cprRenderedThickness = -1.0;
  int cprRenderedSlab = -1;
  float cprRenderedWw = 0.0f;
  float cprRenderedWl = 0.0f;
  bool cprRenderedInvert = false;
  bool cprRenderedFusion = false;
  int cprRenderedQuality = -1;
  int cprRenderedMeasures = -1;
  double cprRenderedAngle = -1e30;
  double cprRenderedDepth = 1e30;
  bool cprRenderedGuide = false;
  // Карта ближайших точек проекции кривой (изогнутый CPR, карта Вороного):
  // пересчитывается только при смене кривой, угла, масштаба, пана или окна.
  std::vector<int> cprMapNearest;
  std::vector<float> cprMapPx, cprMapPy;
  // Непрерывные поля на пиксель: s — путь вдоль кривой (мм, сглаженный),
  // cprMapDepth — глубина вдоль нормали Π (проекция точки кривой на N).
  // Без них соседние ячейки Вороного получали разную глубину и давали
  // радиальные швы (ступеньки) на мозге.
  std::vector<float> cprMapS, cprMapDepth;
  double cprMapUc = 0.0, cprMapVc = 0.0;  // центр кадра в мм в плоскости Π
  int cprMapW = 0, cprMapH = 0;
  double cprMapPixel = -1.0, cprMapAngle = 1e30;
  double cprMapPanX = 1e30, cprMapPanY = 1e30;
  unsigned cprMapEpoch = 0;
  unsigned long long cprMapBuilds = 0;  // счётчик пересборок карты (кэш)
};

inline State g;

inline double spacingOf(int axis) {
  if (axis == 0) return g.sx;
  if (axis == 1) return g.sy;
  return g.sz;
}

inline V3 voxelAxis(int axis, int sign) {
  V3 v;
  if (axis == 0) v.x = sign;
  else if (axis == 1) v.y = sign;
  else v.z = sign;
  return v;
}

inline float sampleVoxel(double x, double y, double z, bool fast) {
  if (g.voxels.empty()) return 0;
  // За пределами объёма не тянем крайний воксель: иначе сбоку от среза
  // появляется серая полоса, повторённая с границы.
  if (x < -0.5 || y < -0.5 || z < -0.5 || x > g.nx - 0.5 || y > g.ny - 0.5 || z > g.nz - 0.5) {
    return 0;
  }
  if (fast) {
    const int ix = std::clamp(static_cast<int>(std::lround(x)), 0, g.nx - 1);
    const int iy = std::clamp(static_cast<int>(std::lround(y)), 0, g.ny - 1);
    const int iz = std::clamp(static_cast<int>(std::lround(z)), 0, g.nz - 1);
    return static_cast<float>(g.voxels[(static_cast<std::size_t>(iz) * g.ny + iy) * g.nx + ix]);
  }
  x = std::clamp(x, 0.0, static_cast<double>(g.nx - 1));
  y = std::clamp(y, 0.0, static_cast<double>(g.ny - 1));
  z = std::clamp(z, 0.0, static_cast<double>(g.nz - 1));
  const int x0 = static_cast<int>(x);
  const int y0 = static_cast<int>(y);
  const int z0 = static_cast<int>(z);
  const int x1 = std::min(x0 + 1, g.nx - 1);
  const int y1 = std::min(y0 + 1, g.ny - 1);
  const int z1 = std::min(z0 + 1, g.nz - 1);
  const double fx = x - x0, fy = y - y0, fz = z - z0;
  auto at = [&](int ix, int iy, int iz) {
    return static_cast<float>(g.voxels[(static_cast<std::size_t>(iz) * g.ny + iy) * g.nx + ix]);
  };
  const float c00 = at(x0, y0, z0) * (1 - fx) + at(x1, y0, z0) * fx;
  const float c10 = at(x0, y1, z0) * (1 - fx) + at(x1, y1, z0) * fx;
  const float c01 = at(x0, y0, z1) * (1 - fx) + at(x1, y0, z1) * fx;
  const float c11 = at(x0, y1, z1) * (1 - fx) + at(x1, y1, z1) * fx;
  const float c0 = c00 * (1 - fy) + c10 * fy;
  const float c1 = c01 * (1 - fy) + c11 * fy;
  return static_cast<float>(c0 * (1 - fz) + c1 * fz);
}

inline float sampleMm(V3 p, bool fast = false) {
  return sampleVoxel(p.x / g.sx, p.y / g.sy, p.z / g.sz, fast);
}

inline std::uint8_t windowByte(float raw, float ww, float wl) {
  const float hu = static_cast<float>(raw * g.slope + g.intercept);
  const float lower = wl - ww * 0.5f;
  float t = (hu - lower) / std::max(ww, 1.0f);
  t = std::clamp(t, 0.0f, 1.0f);
  if (g.invert) t = 1.0f - t;
  return static_cast<std::uint8_t>(t * 255.0f + 0.5f);
}

inline std::vector<std::uint8_t>& windowLut() {
  static std::vector<std::uint8_t> lut(65536, 0);
  return lut;
}
inline float g_lutWw = -1, g_lutWl = 1e30f;
inline bool g_lutInvert = false;

inline void rebuildWindowLut(float ww, float wl) {
  if (g_lutWw == ww && g_lutWl == wl && g_lutInvert == g.invert) return;
  g_lutWw = ww; g_lutWl = wl; g_lutInvert = g.invert;
  auto& lut = windowLut();
  const float lower = wl - ww * 0.5f;
  const float inv = 1.0f / std::max(ww, 1.0f);
  for (int i = 0; i < 65536; ++i) {
    const float raw = static_cast<float>(static_cast<std::int16_t>(i));
    const float hu = raw * static_cast<float>(g.slope) + static_cast<float>(g.intercept);
    float t = (hu - lower) * inv;
    t = std::clamp(t, 0.0f, 1.0f);
    if (g.invert) t = 1.0f - t;
    lut[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(t * 255.0f + 0.5f);
  }
}

// Постоянный пул: раньше на каждую плоскость и каждый кадр создавались
// потоки заново, и листание в 3D MPR шло рывками.
struct RenderPool {
  std::mutex mu;
  std::condition_variable cv;
  std::condition_variable doneCv;
  std::vector<std::thread> workers;
  std::function<void(int, int)> job;
  int generation = 0;
  int pending = 0;
  int parts = 1;
  bool stop = false;

  ~RenderPool() {
    {
      std::lock_guard<std::mutex> lock(mu);
      stop = true;
    }
    cv.notify_all();
    for (auto& worker : workers) worker.join();
  }

  void ensure() {
    if (!workers.empty()) return;
    const unsigned n = std::max(1u, std::thread::hardware_concurrency());
    for (unsigned i = 0; i < n; ++i) {
      workers.emplace_back([this, i]() {
        int seen = 0;
        for (;;) {
          std::function<void(int, int)> local;
          int partsLocal = 1;
          {
            std::unique_lock<std::mutex> lock(mu);
            cv.wait(lock, [&] { return stop || generation != seen; });
            if (stop) return;
            seen = generation;
            local = job;
            partsLocal = parts;
          }
          if (local) local(static_cast<int>(i), partsLocal);
          {
            std::lock_guard<std::mutex> lock(mu);
            if (--pending == 0) doneCv.notify_one();
          }
        }
      });
    }
  }

  void run(int partsWanted, const std::function<void(int, int)>& fn) {
    ensure();
    const int n = static_cast<int>(workers.size());
    {
      std::lock_guard<std::mutex> lock(mu);
      job = fn;
      parts = std::max(1, std::min(partsWanted, n));
      pending = n;
      ++generation;
    }
    cv.notify_all();
    std::unique_lock<std::mutex> lock(mu);
    doneCv.wait(lock, [&] { return pending == 0; });
  }
};

inline RenderPool& renderPool() {
  static RenderPool pool;
  return pool;
}

inline double extentMm() {
  return std::sqrt(std::pow(g.nx * g.sx, 2) + std::pow(g.ny * g.sy, 2) +
                   std::pow(g.nz * g.sz, 2));
}

inline double mmPerScreen(int index) {
  const RECT& a = g.plane[index].area;
  const int aw = std::max(1L, a.right - a.left);
  const int ah = std::max(1L, a.bottom - a.top);
  return extentMm() / (std::min(aw, ah) * std::max(g.plane[index].zoom, 0.2));
}

inline V3 planeBase(int index) {
  const Plane& p = g.plane[index];
  const double au = dot(sub(p.anchor, g.center), p.u);
  const double av = dot(sub(p.anchor, g.center), p.v);
  return add(g.center, add(mul(p.u, au), mul(p.v, av)));
}

inline int axisOf(V3 v) {
  const double ax = std::fabs(v.x), ay = std::fabs(v.y), az = std::fabs(v.z);
  if (ax > 0.999 && ay < 0.02 && az < 0.02) return 0;
  if (ay > 0.999 && ax < 0.02 && az < 0.02) return 1;
  if (az > 0.999 && ax < 0.02 && ay < 0.02) return 2;
  return -1;
}

inline double comp(V3 v, int axis) {
  return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
}

inline bool sameV(V3 a, V3 b) {
  return std::fabs(a.x - b.x) < 1e-4 && std::fabs(a.y - b.y) < 1e-4 && std::fabs(a.z - b.z) < 1e-4;
}

inline bool planeFresh(int index, bool fast) {
  const Plane& p = g.plane[index];
  if (!p.rendered || p.w <= 0 || p.rgb.empty()) return false;
  const int aw = std::max(1L, p.area.right - p.area.left);
  const int ah = std::max(1L, p.area.bottom - p.area.top);
  if (p.w != aw || p.h != ah) return false;
  if (p.renderedFast != fast) return false;
  if (!sameV(p.renderedBase, planeBase(index))) return false;
  if (!sameV(p.renderedU, p.u) || !sameV(p.renderedV, p.v) || !sameV(p.renderedN, p.n)) return false;
  if (std::fabs(p.renderedMm - mmPerScreen(index)) > 1e-6) return false;
  if (std::fabs(p.renderedPanX - p.panX) > 1e-3 || std::fabs(p.renderedPanY - p.panY) > 1e-3) return false;
  if (std::fabs(p.renderedZoom - p.zoom) > 1e-6) return false;
  const float ww = g.syncWindow ? g.ww : g.planeWw[index];
  const float wl = g.syncWindow ? g.wl : g.planeWl[index];
  if (p.renderedWw != ww || p.renderedWl != wl || p.renderedInvert != g.invert) return false;
  if (std::fabs(p.renderedThickness - g.thickness) > 1e-4 || p.renderedSlab != g.slabMode) return false;
  if (p.renderedQuality != g.quality) return false;
  if (p.renderedFusion != g.fusion) return false;
  if (p.renderedMeasures != g.measuresEpoch) return false;
  return true;
}

inline void rememberPlane(int index, bool fast) {
  Plane& p = g.plane[index];
  p.rendered = true;
  p.renderedFast = fast;
  p.renderedBase = planeBase(index);
  p.renderedU = p.u;
  p.renderedV = p.v;
  p.renderedN = p.n;
  p.renderedMm = mmPerScreen(index);
  p.renderedPanX = p.panX;
  p.renderedPanY = p.panY;
  p.renderedZoom = p.zoom;
  p.renderedWw = g.syncWindow ? g.ww : g.planeWw[index];
  p.renderedWl = g.syncWindow ? g.wl : g.planeWl[index];
  p.renderedInvert = g.invert;
  p.renderedThickness = g.thickness;
  p.renderedSlab = g.slabMode;
  p.renderedQuality = g.quality;
  p.renderedFusion = g.fusion;
  p.renderedMeasures = g.measuresEpoch;
}

inline bool samplePetAligned(double x, double y, double z, double& value) {
  if (!g.fusion || g.petAligned.empty()) return false;
  if (x < -0.5 || y < -0.5 || z < -0.5 ||
      x > g.petAligned.width - 0.5 || y > g.petAligned.height - 0.5 ||
      z > g.petAligned.depth - 0.5) {
    return false;
  }
  const int w = g.petAligned.width;
  const int h = g.petAligned.height;
  const int x0 = std::clamp(static_cast<int>(std::floor(x)), 0, w - 1);
  const int y0 = std::clamp(static_cast<int>(std::floor(y)), 0, h - 1);
  const int z0 = std::clamp(static_cast<int>(std::floor(z)), 0, g.petAligned.depth - 1);
  const int x1 = std::min(x0 + 1, w - 1);
  const int y1 = std::min(y0 + 1, h - 1);
  const int z1 = std::min(z0 + 1, g.petAligned.depth - 1);
  auto covered = [&](int ix, int iy, int iz) -> bool {
    const std::size_t idx =
        (static_cast<std::size_t>(iz) * static_cast<std::size_t>(h) +
         static_cast<std::size_t>(iy)) *
            static_cast<std::size_t>(w) +
        static_cast<std::size_t>(ix);
    return idx < g.petAligned.covered.size() && g.petAligned.covered[idx] != 0;
  };
  // Центр в покрытой зоне — достаточно, чтобы не тянуть фон за границей ПЭТ.
  if (!covered(std::clamp(static_cast<int>(std::lround(x)), 0, w - 1),
               std::clamp(static_cast<int>(std::lround(y)), 0, h - 1),
               std::clamp(static_cast<int>(std::lround(z)), 0, g.petAligned.depth - 1))) {
    return false;
  }
  auto at = [&](int ix, int iy, int iz) -> double {
    const std::size_t idx =
        (static_cast<std::size_t>(iz) * static_cast<std::size_t>(h) +
         static_cast<std::size_t>(iy)) *
            static_cast<std::size_t>(w) +
        static_cast<std::size_t>(ix);
    return static_cast<double>(g.petAligned.values[idx]);
  };
  const double tx = std::clamp(x - x0, 0.0, 1.0);
  const double ty = std::clamp(y - y0, 0.0, 1.0);
  const double tz = std::clamp(z - z0, 0.0, 1.0);
  const double c00 = at(x0, y0, z0) * (1.0 - tx) + at(x1, y0, z0) * tx;
  const double c10 = at(x0, y1, z0) * (1.0 - tx) + at(x1, y1, z0) * tx;
  const double c01 = at(x0, y0, z1) * (1.0 - tx) + at(x1, y0, z1) * tx;
  const double c11 = at(x0, y1, z1) * (1.0 - tx) + at(x1, y1, z1) * tx;
  const double c0 = c00 * (1.0 - ty) + c10 * ty;
  const double c1 = c01 * (1.0 - ty) + c11 * ty;
  value = c0 * (1.0 - tz) + c1 * tz;
  return true;
}

inline void writeFusedPixel(std::uint8_t* row, std::uint8_t gray, double vx, double vy,
                            double vz) {
  if (!g.fusion) {
    row[0] = row[1] = row[2] = gray;
    return;
  }
  double pet = 0.0;
  if (!samplePetAligned(vx, vy, vz, pet)) {
    row[0] = row[1] = row[2] = gray;
    return;
  }
  const double span = g.fusionHigh - g.fusionLow;
  if (span <= 0.0) {
    row[0] = row[1] = row[2] = gray;
    return;
  }
  const double norm = std::clamp((pet - g.fusionLow) / span, 0.0, 1.0);
  if (norm <= g.fusionThreshNorm) {
    row[0] = row[1] = row[2] = gray;
    return;
  }
  const double soft =
      g.fusionThreshNorm >= 1.0
          ? 1.0
          : std::clamp((norm - g.fusionThreshNorm) /
                           std::max(0.15, 1.0 - g.fusionThreshNorm),
                       0.0, 1.0);
  const int level = static_cast<int>(std::lround(norm * 255.0));
  const double alpha = std::clamp(g.fusionOpacity * soft, 0.0, 1.0);
  const double g0 = static_cast<double>(gray);
  for (int c = 0; c < 3; ++c) {
    const double overlay =
        g.fusionLut.size() >= 768
            ? static_cast<double>(g.fusionLut[static_cast<std::size_t>(level) * 3 +
                                              static_cast<std::size_t>(c)])
            : static_cast<double>(level);
    row[c] = static_cast<std::uint8_t>(
        std::clamp(g0 * (1.0 - alpha) + overlay * alpha, 0.0, 255.0) + 0.5);
  }
}

// Заливка порогового VOI: воксель внутри маски — оранжевый, как в обычном
// режиме. Вызывается из циклов рендера: там уже есть дробные индексы вокселя.
inline void thresholdMaskColour(double vx, double vy, double vz, std::uint8_t* row) {
  if (g.measures.empty()) return;
  const int ix = static_cast<int>(std::lround(vx));
  const int iy = static_cast<int>(std::lround(vy));
  const int iz = static_cast<int>(std::lround(vz));
  for (const Measure& m : g.measures) {
    if (m.kind != 5 || m.mask.empty() || m.boxX1 < m.boxX0) continue;
    if (ix < m.boxX0 || ix > m.boxX1 || iy < m.boxY0 || iy > m.boxY1 || iz < m.boxZ0 ||
        iz > m.boxZ1) {
      continue;
    }
    const int dx = m.boxX1 - m.boxX0 + 1;
    const int dy = m.boxY1 - m.boxY0 + 1;
    const std::size_t at = (static_cast<std::size_t>(iz - m.boxZ0) * dy +
                            static_cast<std::size_t>(iy - m.boxY0)) *
                               static_cast<std::size_t>(dx) +
                           static_cast<std::size_t>(ix - m.boxX0);
    if (at < m.mask.size() && m.mask[at]) {
      row[0] = 255;
      row[1] = 168;
      row[2] = 72;
      return;
    }
  }
}

inline void renderPlane(int index, int step, bool fast) {
  Plane& plane = g.plane[index];
  if (plane.area.right <= plane.area.left || plane.area.bottom <= plane.area.top) {
    plane.w = plane.h = 0;
    plane.rendered = false;
    return;
  }
  if (planeFresh(index, fast)) return;
  plane.dibStale = true;
  const double minSp = std::max(0.2, std::min({g.sx, g.sy, g.sz}));
  const int aw = std::max(1L, plane.area.right - plane.area.left);
  const int ah = std::max(1L, plane.area.bottom - plane.area.top);
  (void)step;
  // «Чёткость» (качество 2): 2×2 подпикселя на пиксель, среднее четырёх
  // отсчётов. При протяжке (fast) и в остальных режимах — один отсчёт.
  const int ss = (g.quality == 2 && !fast) ? 2 : 1;
  // Буфер = прямоугольник панели, а не квадрат вокруг перекрестья.
  plane.w = aw;
  plane.h = ah;
  const std::size_t need = static_cast<std::size_t>(aw) * ah * 3;
  if (plane.rgb.size() != need) plane.rgb.assign(need, 0);
  const float ww = g.syncWindow ? g.ww : g.planeWw[index];
  const float wl = g.syncWindow ? g.wl : g.planeWl[index];
  rebuildWindowLut(ww, wl);
  const double pixel = mmPerScreen(index);
  int samples = 1;
  if (g.thickness > minSp * 1.2) {
    samples = std::clamp(static_cast<int>(g.thickness / minSp) + 1, 2, 48);
    if (fast) samples = std::max(2, std::min(samples, 6));
  }
  const V3 base = planeBase(index);
  const float inv0 = 1.0f / static_cast<float>(g.sx);
  const float inv1 = 1.0f / static_cast<float>(g.sy);
  const float inv2 = 1.0f / static_cast<float>(g.sz);
  const float c0 = static_cast<float>(base.x) * inv0;
  const float c1 = static_cast<float>(base.y) * inv1;
  const float c2 = static_cast<float>(base.z) * inv2;
  const float dux = static_cast<float>(plane.u.x * pixel) * inv0;
  const float duy = static_cast<float>(plane.u.y * pixel) * inv1;
  const float duz = static_cast<float>(plane.u.z * pixel) * inv2;
  const float dvx = static_cast<float>(plane.v.x * pixel) * inv0;
  const float dvy = static_cast<float>(plane.v.y * pixel) * inv1;
  const float dvz = static_cast<float>(plane.v.z * pixel) * inv2;
  const float dnx = static_cast<float>(plane.n.x) * inv0;
  const float dny = static_cast<float>(plane.n.y) * inv1;
  const float dnz = static_cast<float>(plane.n.z) * inv2;
  const float sx0 = static_cast<float>(0.5 - aw * 0.5 - plane.panX);
  const float sy0 = static_cast<float>(0.5 - ah * 0.5 - plane.panY);
  const float ox0 = c0 + sx0 * dux + sy0 * dvx;
  const float oy0 = c1 + sx0 * duy + sy0 * dvy;
  const float oz0 = c2 + sx0 * duz + sy0 * dvz;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  const auto& lut = windowLut();
  const std::int16_t* voxels = g.voxels.data();
  const int nx = g.nx, ny = g.ny, nz = g.nz;
  const int au = axisOf(plane.u);
  const int av = axisOf(plane.v);
  const int an = axisOf(plane.n);
  const bool aligned = au >= 0 && av >= 0 && an >= 0 && au != av && au != an && av != an;
#ifndef _WIN32
  const bool gpu = ss == 1 && (!aligned || samples > 1) &&
      oblique.sample(g.window, g.voxels, nx, ny, nz, aw, ah,
                     {ox0, oy0, oz0}, {dux, duy, duz}, {dvx, dvy, dvz}, {dnx, dny, dnz},
                     samples, g.slabMode, static_cast<float>(g.thickness), fast);
#endif
  renderPool().run(static_cast<int>(threads), [&, index, aw, ah, samples, fast, aligned, au, av, an](int t, int parts) {
      const int rowsPer = (ah + parts - 1) / parts;
      const int y0 = t * rowsPer;
      const int y1 = std::min(ah, y0 + rowsPer);
      if (t >= parts || y0 >= y1) return;
      Plane& pl = g.plane[index];
      auto put = [&](std::uint8_t* row, std::uint8_t out, double vx, double vy, double vz) {
        writeFusedPixel(row, out, vx, vy, vz);
        thresholdMaskColour(vx, vy, vz, row);
      };
      if (aligned && samples <= 1 && ss == 1) {
        const double spacing[3] = {g.sx, g.sy, g.sz};
        const double baseV[3] = {base.x / g.sx, base.y / g.sy, base.z / g.sz};
        const double uSign = comp(pl.u, au) >= 0 ? 1.0 : -1.0;
        const double vSign = comp(pl.v, av) >= 0 ? 1.0 : -1.0;
        const double uStep = uSign * pixel / spacing[au];
        const double vStep = vSign * pixel / spacing[av];
        const int dim[3] = {nx, ny, nz};
        const std::size_t stride[3] = {
            1,
            static_cast<std::size_t>(nx),
            static_cast<std::size_t>(nx) * ny};
        for (int y = y0; y < y1; ++y) {
          double coord[3] = {baseV[0], baseV[1], baseV[2]};
          const double sy = sy0 + y;
          coord[av] = baseV[av] + sy * vStep;
          coord[au] = baseV[au] + sx0 * uStep;
          std::uint8_t* row = &pl.rgb[(static_cast<std::size_t>(y) * aw) * 3];
          const bool vOut = coord[av] < -0.5 || coord[av] > dim[av] - 0.5;
          const bool nOut = coord[an] < -0.5 || coord[an] > dim[an] - 0.5;
          const int iv = std::clamp(static_cast<int>(std::lround(coord[av])), 0, dim[av] - 1);
          const int in = std::clamp(static_cast<int>(std::lround(coord[an])), 0, dim[an] - 1);
          for (int col = 0; col < aw; ++col) {
            std::uint8_t out = 0;
            const double cu = coord[au];
            if (!vOut && !nOut && cu >= -0.5 && cu <= dim[au] - 0.5) {
              const int iu = std::clamp(static_cast<int>(std::lround(cu)), 0, dim[au] - 1);
              int idx[3] = {0, 0, 0};
              idx[au] = iu;
              idx[av] = iv;
              idx[an] = in;
              if (!fast) {
                // На оси трилинейная совпадает с ближайшим, если координата целая,
                // но между вокселями нужна интерполяция вдоль u и v.
                const double fu = cu;
                const double fv = coord[av];
                const int u0 = std::clamp(static_cast<int>(std::floor(fu)), 0, dim[au] - 1);
                const int v0 = std::clamp(static_cast<int>(std::floor(fv)), 0, dim[av] - 1);
                const int u1 = std::min(u0 + 1, dim[au] - 1);
                const int v1 = std::min(v0 + 1, dim[av] - 1);
                const double tu = std::clamp(fu - std::floor(fu), 0.0, 1.0);
                const double tv = std::clamp(fv - std::floor(fv), 0.0, 1.0);
                auto at = [&](int uu, int vv) {
                  int q[3] = {0, 0, 0};
                  q[au] = uu; q[av] = vv; q[an] = in;
                  return static_cast<float>(voxels[q[0] * stride[0] + q[1] * stride[1] + q[2] * stride[2]]);
                };
                const float a0 = static_cast<float>(at(u0, v0) * (1 - tu) + at(u1, v0) * tu);
                const float a1 = static_cast<float>(at(u0, v1) * (1 - tu) + at(u1, v1) * tu);
                const float value = static_cast<float>(a0 * (1 - tv) + a1 * tv);
                out = lut[static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(value)))];
              } else {
                out = lut[static_cast<std::uint16_t>(
                    voxels[idx[0] * stride[0] + idx[1] * stride[1] + idx[2] * stride[2]])];
              }
            }
            {
              double vx = 0, vy = 0, vz = 0;
              double q[3] = {0, 0, 0};
              q[au] = cu;
              q[av] = coord[av];
              q[an] = static_cast<double>(in);
              vx = q[0]; vy = q[1]; vz = q[2];
              put(row, out, vx, vy, vz);
            }
            row += 3;
            coord[au] += uStep;
          }
        }
        return;
      }
      // Один отсчёт «сырого» значения в точке (vх, vy, vz) — ближайший,
      // трилинейный или slab (MIP/Avg/MinIP); false — точка вне объёма.
      auto rawAt = [&](float px, float py, float pz, float& value) -> bool {
        if (px < -0.5f || py < -0.5f || pz < -0.5f ||
            px > nx - 0.5f || py > ny - 0.5f || pz > nz - 0.5f) {
          return false;
        }
        if (samples <= 1 && fast) {
          const int ix = std::clamp(static_cast<int>(std::lround(px)), 0, nx - 1);
          const int iy = std::clamp(static_cast<int>(std::lround(py)), 0, ny - 1);
          const int iz = std::clamp(static_cast<int>(std::lround(pz)), 0, nz - 1);
          value = voxels[(static_cast<std::size_t>(iz) * ny + iy) * nx + ix];
          return true;
        }
        if (samples <= 1) {
          value = sampleVoxel(px, py, pz, false);
          return true;
        }
        float acc = 0;
        float best = g.slabMode == 1 ? 1e30f : -1e30f;
        for (int s = 0; s < samples; ++s) {
          const float tmm = static_cast<float>(
              -g.thickness * 0.5 + g.thickness * s / (samples - 1));
          const float v = sampleVoxel(px + dnx * tmm, py + dny * tmm, pz + dnz * tmm, fast);
          acc += v;
          if (g.slabMode == 1) best = std::min(best, v);
          else best = std::max(best, v);
        }
        value = g.slabMode == 2 ? acc / samples : best;
        return true;
      };
      for (int y = y0; y < y1; ++y) {
        float x = ox0 + y * dvx;
        float yy = oy0 + y * dvy;
        float z = oz0 + y * dvz;
        std::uint8_t* row = &pl.rgb[(static_cast<std::size_t>(y) * aw) * 3];
#ifndef _WIN32
        if (gpu) {
          const float* raw = oblique.values.data() + static_cast<std::size_t>(y) * aw;
          for (int col = 0; col < aw; ++col, row += 3) {
            const auto gray = raw[col] == -65536.0f ? 0 :
                lut[static_cast<std::uint16_t>(std::lround(raw[col]))];
            put(row, gray, x + col * dux, yy + col * duy, z + col * duz);
          }
          continue;
        }
#endif
        for (int col = 0; col < aw; ++col) {
          std::uint8_t out = 0;
          if (ss > 1) {
            float acc = 0.0f;
            int got = 0;
            float v = 0.0f;
            for (int j = -1; j <= 1; j += 2) {
              for (int i = -1; i <= 1; i += 2) {
                if (rawAt(x + 0.25f * (i * dux + j * dvx), yy + 0.25f * (i * duy + j * dvy),
                          z + 0.25f * (i * duz + j * dvz), v)) {
                  acc += v;
                  ++got;
                }
              }
            }
            if (got > 0) {
              out = lut[static_cast<std::uint16_t>(
                  static_cast<std::int16_t>(std::lround(acc / static_cast<float>(got))))];
            }
          } else {
            float v = 0.0f;
            if (rawAt(x, yy, z, v)) {
              out = lut[static_cast<std::uint16_t>(
                  static_cast<std::int16_t>(std::lround(v)))];
            }
          }
          put(row, out, x, yy, z);
          row += 3;
          x += dux; yy += duy; z += duz;
        }
      }
  });
  rememberPlane(index, fast);
}

inline void renderCpr(bool fast);  // определён ниже, рядом с blitCprImage
inline void renderCprRefPanes(bool fast);

inline void renderAll(bool fast) {
  // Пересчитываем только плоскости, у которых изменился срез, окно или поле
  // зрения. Движение перекрестья внутри плоскости не трогает саму плоскость.
  const int step = 1;
  if (g.cprVisible) {
    renderCpr(fast);
    if (g.cprAnatomy) renderCprRefPanes(fast);
    g.dirty = false;
    g.progressive = fast;
    return;
  }
  for (int i = 0; i < 3; ++i) renderPlane(i, step, fast);
  g.dirty = false;
  g.progressive = fast;
}

inline void layoutRects(int width, int height) {
  g.clientW = width;
  g.clientH = height;
  const int top = 0;
  const int bottom = height;
  const int left = 0;
  const int right = width;
  RECT full{left, top, right, bottom};
  if (g.maximized >= 0) {
    for (int i = 0; i < 3; ++i) g.plane[i].area = RECT{0, 0, 0, 0};
    g.plane[g.maximized].area = full;
    return;
  }
  const int W = right - left;
  const int H = bottom - top;
  auto set = [&](int i, int l, int t, int r, int b) { g.plane[i].area = RECT{l, t, r, b}; };
  const int xa = left + static_cast<int>(W * g.splitA);
  const int xb = left + static_cast<int>(W * g.splitB);
  const int ya = top + static_cast<int>(H * g.splitA);
  const int yb = top + static_cast<int>(H * g.splitB);
  switch (g.layout) {
    case 0:  // [2|1]
      set(0, left, top, xa, ya);
      set(1, left, ya, xa, bottom);
      set(2, xa, top, right, bottom);
      break;
    case 1:  // [1|2]
      set(0, left, top, xa, bottom);
      set(1, xa, top, right, ya);
      set(2, xa, ya, right, bottom);
      break;
    case 2:  // 3 columns
      set(0, left, top, xa, bottom);
      set(1, xa, top, xb, bottom);
      set(2, xb, top, right, bottom);
      break;
    case 3:
      set(0, left, top, xa, ya);
      set(1, xa, top, right, ya);
      set(2, left, ya, right, bottom);
      break;
    case 4:
      set(0, left, top, right, ya);
      set(1, left, ya, xa, bottom);
      set(2, xa, ya, right, bottom);
      break;
    default:
      set(0, left, top, right, ya);
      set(1, left, ya, right, yb);
      set(2, left, yb, right, bottom);
      break;
  }
}

struct Map {
  double fit = 1;
  double cx = 0, cy = 0;
};

inline Map mapOf(int index) {
  const Plane& p = g.plane[index];
  Map m;
  m.fit = 1.0;
  m.cx = (p.area.left + p.area.right) * 0.5 + p.panX;
  m.cy = (p.area.top + p.area.bottom) * 0.5 + p.panY;
  return m;
}

inline POINT imageToScreen(int index, double ix, double iy) {
  const Plane& p = g.plane[index];
  POINT pt;
  pt.x = static_cast<LONG>(std::lround(p.area.left + ix));
  pt.y = static_cast<LONG>(std::lround(p.area.top + iy));
  return pt;
}

inline void screenToImage(int index, int x, int y, double& ix, double& iy) {
  const Plane& p = g.plane[index];
  ix = x - p.area.left;
  iy = y - p.area.top;
}

inline double pixelMm(int index) {
  return mmPerScreen(index);
}

inline V3 imageToMm(int index, double ix, double iy) {
  const Plane& p = g.plane[index];
  const int aw = std::max(1L, p.area.right - p.area.left);
  const int ah = std::max(1L, p.area.bottom - p.area.top);
  const double pixel = mmPerScreen(index);
  const double sx = ix - aw * 0.5 - p.panX;
  const double sy = iy - ah * 0.5 - p.panY;
  const V3 base = planeBase(index);
  return add(base, add(mul(p.u, sx * pixel), mul(p.v, sy * pixel)));
}

inline POINT mmToScreen(int index, V3 p) {
  const Plane& pl = g.plane[index];
  const V3 base = planeBase(index);
  const V3 d = sub(p, base);
  const double pixel = mmPerScreen(index);
  const int aw = std::max(1L, pl.area.right - pl.area.left);
  const int ah = std::max(1L, pl.area.bottom - pl.area.top);
  POINT pt;
  pt.x = static_cast<LONG>(std::lround(pl.area.left + aw * 0.5 + pl.panX + dot(d, pl.u) / pixel));
  pt.y = static_cast<LONG>(std::lround(pl.area.top + ah * 0.5 + pl.panY + dot(d, pl.v) / pixel));
  return pt;
}

inline int kindForTool(int tool) {
  // Номер фигуры-измерения по инструменту окна: 5 линейка, 6 эллипс, 7 угол
  // (три клика), 8 карандаш, 9 пороговый VOI, 10 сфера VOI, 11 — кривая CPR
  // (не измерение, а вход реконструкции).
  switch (tool) {
    case 5: return 1;
    case 6: return 2;
    case 7: return 3;
    case 8: return 4;
    case 9: return 5;
    case 10: return 6;
    default: return 0;
  }
}

// Пороговый VOI как в обычном режиме: рамка, протянутая в плоскости, задаёт
// коробку в индексах вокселей (в плоскости — по рамке, вдоль нормали — ±10 мм),
// порог — доля максимума в коробке, маска — связная компонента с затравкой в
// точке, где начали протяжку. Клик без протяжки — куб ±10 мм вокруг точки.
inline void computeThresholdVoi(Measure& m) {
  m.voiValid = false;
  m.voiVoxels = 0;
  m.voiVolumeCm3 = 0.0;
  m.voiMean = 0.0;
  m.voiMax = 0.0;
  m.voiSd = 0.0;
  m.voiThreshold = 0.0;
  m.mask.clear();
  if (g.voxels.empty() || g.nx <= 0 || g.ny <= 0 || g.nz <= 0) return;
  const double sx = g.sx, sy = g.sy, sz = g.sz;
  if (m.ubX1 < m.ubX0) {
    // Коробка строится один раз; потом её можно тянуть за углы, а [ и ]
    // меняют только порог.
    double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
    const double ua0 = dot(m.a, m.u), ub0 = dot(m.b, m.u);
    const double va0 = dot(m.a, m.v), vb0 = dot(m.b, m.v);
    if (std::fabs(ub0 - ua0) < 1.5 && std::fabs(vb0 - va0) < 1.5) {
      for (int k = 0; k < 3; ++k) {
        const double c = comp(m.a, k);
        lo[k] = c - 10.0;
        hi[k] = c + 10.0;
      }
    } else {
      const double ua = std::min(ua0, ub0), ub = std::max(ua0, ub0);
      const double va = std::min(va0, vb0), vb = std::max(va0, vb0);
      const double wn = dot(m.a, m.n);
      for (int cu = 0; cu < 2; ++cu) {
        for (int cv = 0; cv < 2; ++cv) {
          const V3 c = add(mul(m.u, cu ? ub : ua),
                           add(mul(m.v, cv ? vb : va), mul(m.n, wn)));
          for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], comp(c, k));
            hi[k] = std::max(hi[k], comp(c, k));
          }
        }
      }
      // Глубина: ±10 мм вдоль преимущественной оси нормали плоскости.
      int axis = 0;
      double best = std::fabs(m.n.x);
      if (std::fabs(m.n.y) > best) {
        axis = 1;
        best = std::fabs(m.n.y);
      }
      if (std::fabs(m.n.z) > best) axis = 2;
      lo[axis] -= 10.0;
      hi[axis] += 10.0;
    }
    auto toIndex = [](double mm, double sp, int n) {
      return std::clamp(static_cast<int>(std::lround(mm / sp)), 0, n - 1);
    };
    m.ubX0 = toIndex(lo[0], sx, g.nx);
    m.ubX1 = toIndex(hi[0], sx, g.nx);
    m.ubY0 = toIndex(lo[1], sy, g.ny);
    m.ubY1 = toIndex(hi[1], sy, g.ny);
    m.ubZ0 = toIndex(lo[2], sz, g.nz);
    m.ubZ1 = toIndex(hi[2], sz, g.nz);
    m.seedI = std::clamp(static_cast<int>(std::lround(m.a.x / sx)), 0, g.nx - 1);
    m.seedJ = std::clamp(static_cast<int>(std::lround(m.a.y / sy)), 0, g.ny - 1);
    m.seedK = std::clamp(static_cast<int>(std::lround(m.a.z / sz)), 0, g.nz - 1);
  }
  if (m.ubX1 < m.ubX0 || m.ubY1 < m.ubY0 || m.ubZ1 < m.ubZ0) return;
  double maxv = -1e30;
  for (int k = m.ubZ0; k <= m.ubZ1; ++k) {
    for (int j = m.ubY0; j <= m.ubY1; ++j) {
      const std::size_t row = (static_cast<std::size_t>(k) * g.ny + j) * g.nx;
      for (int i = m.ubX0; i <= m.ubX1; ++i) {
        const double value = static_cast<double>(g.voxels[row + i]);
        if (value > maxv) maxv = value;
      }
    }
  }
  if (maxv <= 0.0) return;
  const int percent = std::clamp(m.voiPercent > 0 ? m.voiPercent : g.thresholdPercent, 1, 99);
  const double threshold = maxv * percent / 100.0;
  m.voiPercent = percent;
  m.voiMax = maxv;
  m.voiThreshold = threshold;
  const pet::VoiBox box{m.ubX0, m.ubY0, m.ubZ0, m.ubX1, m.ubY1, m.ubZ1};
  const double spacing[3] = {sx, sy, sz};
  const int seed[3] = {m.seedI, m.seedJ, m.seedK};
  pet::VoiMaskResult res = pet::thresholdVoi(g.voxels.data(), g.voxels.size(), g.nx, g.ny, g.nz,
                                             spacing, box, threshold, pet::VoiConnectivity::Six,
                                             pet::VoiComponent::Seed, seed);
  if (!res.valid) {
    // Затравка ниже порога (попали мимо очага) — берём крупнейшую компоненту.
    res = pet::thresholdVoi(g.voxels.data(), g.voxels.size(), g.nx, g.ny, g.nz, spacing, box,
                            threshold, pet::VoiConnectivity::Six, pet::VoiComponent::Largest);
  }
  if (!res.valid) return;
  m.boxX0 = res.box.x0;
  m.boxX1 = res.box.x1;
  m.boxY0 = res.box.y0;
  m.boxY1 = res.box.y1;
  m.boxZ0 = res.box.z0;
  m.boxZ1 = res.box.z1;
  m.mask = std::move(res.mask);
  m.voiValid = true;
  m.voiVoxels = static_cast<long long>(res.voxels);
  m.voiVolumeCm3 = res.volumeMm3 / 1000.0;
  m.voiMean = res.mean;
  m.voiMax = res.max;
  m.voiSd = res.sd;
  m.voiThreshold = threshold;
}

// Сферический VOI: центр в точке нажатия, радиус — до точки отпускания.
inline void computeSphereVoi(Measure& m) {
  m.voiValid = false;
  m.voiVoxels = 0;
  m.voiVolumeCm3 = 0.0;
  m.voiMean = 0.0;
  m.voiMax = 0.0;
  m.voiSd = 0.0;
  const double r = len(sub(m.b, m.a));
  m.voiRadiusMm = r;
  if (g.voxels.empty() || r <= 1e-3 || g.nx <= 0 || g.ny <= 0 || g.nz <= 0) return;
  const double sx = g.sx, sy = g.sy, sz = g.sz;
  const double cx = m.a.x, cy = m.a.y, cz = m.a.z;
  const int i0 = std::clamp(static_cast<int>(std::floor((cx - r) / sx)), 0, g.nx - 1);
  const int i1 = std::clamp(static_cast<int>(std::ceil((cx + r) / sx)), 0, g.nx - 1);
  const int j0 = std::clamp(static_cast<int>(std::floor((cy - r) / sy)), 0, g.ny - 1);
  const int j1 = std::clamp(static_cast<int>(std::ceil((cy + r) / sy)), 0, g.ny - 1);
  const int k0 = std::clamp(static_cast<int>(std::floor((cz - r) / sz)), 0, g.nz - 1);
  const int k1 = std::clamp(static_cast<int>(std::ceil((cz + r) / sz)), 0, g.nz - 1);
  const double r2 = r * r;
  double sum = 0.0, sumsq = 0.0, maxv = -1e30;
  long long count = 0;
  for (int k = k0; k <= k1; ++k) {
    const double dz = k * sz - cz;
    for (int j = j0; j <= j1; ++j) {
      const double dy = j * sy - cy;
      for (int i = i0; i <= i1; ++i) {
        const double dx = i * sx - cx;
        if (dx * dx + dy * dy + dz * dz > r2) continue;
        const double value =
            static_cast<double>(g.voxels[(static_cast<std::size_t>(k) * g.ny + j) * g.nx + i]);
        ++count;
        sum += value;
        sumsq += value * value;
        if (value > maxv) maxv = value;
      }
    }
  }
  if (count == 0) return;
  const double mean = sum / static_cast<double>(count);
  m.voiValid = true;
  m.voiVoxels = count;
  m.voiVolumeCm3 = static_cast<double>(count) * sx * sy * sz / 1000.0;
  m.voiMean = mean;
  m.voiMax = maxv;
  m.voiSd = std::sqrt(std::max(0.0, sumsq / static_cast<double>(count) - mean * mean));
}

// Эллипс ROI в плоскости постановки: площадь и статистика, как ROI в обычном
// режиме (ср · макс · SD). Точки эллипса берём с шагом полвокселя.
inline void computeEllipseRoi(Measure& m) {
  m.roiValid = false;
  m.roiMean = m.roiMax = m.roiSd = 0.0;
  const double rx = std::fabs(dot(sub(m.b, m.a), m.u)) * 0.5;
  const double ry = std::fabs(dot(sub(m.b, m.a), m.v)) * 0.5;
  m.roiAreaMm2 = 3.141592653589793 * rx * ry;
  if (g.voxels.empty() || rx < 1e-3 || ry < 1e-3) return;
  const V3 centre = mul(add(m.a, m.b), 0.5);
  const double step = std::max(0.2, std::min({g.sx, g.sy, g.sz}) * 0.5);
  double sum = 0.0, sumsq = 0.0, maxv = -1e30;
  long long count = 0;
  auto take = [&](double du, double dv) {
    const V3 c = add(centre, add(mul(m.u, du), mul(m.v, dv)));
    const double vx = c.x / g.sx, vy = c.y / g.sy, vz = c.z / g.sz;
    if (vx < -0.5 || vy < -0.5 || vz < -0.5 || vx > g.nx - 0.5 || vy > g.ny - 0.5 ||
        vz > g.nz - 0.5) {
      return;
    }
    const double value = static_cast<double>(sampleVoxel(vx, vy, vz, false));
    ++count;
    sum += value;
    sumsq += value * value;
    if (value > maxv) maxv = value;
  };
  for (double du = -rx + step * 0.5; du < rx; du += step) {
    for (double dv = -ry + step * 0.5; dv < ry; dv += step) {
      if ((du * du) / (rx * rx) + (dv * dv) / (ry * ry) > 1.0) continue;
      take(du, dv);
    }
  }
  if (count == 0) take(0.0, 0.0);  // совсем маленький эллипс — центр
  if (count == 0) return;
  const double mean = sum / static_cast<double>(count);
  m.roiValid = true;
  m.roiMean = mean;
  m.roiMax = maxv;
  m.roiSd = std::sqrt(std::max(0.0, sumsq / static_cast<double>(count) - mean * mean));
}

// F2: тонкий срез → MIP → Avg → MinIP → снова тонкий срез.
inline void cycleSlabMode() {
  if (g.thickness < 0.2) {
    g.slabMode = 0;  // MIP
    g.thickness = 5.0;
  } else if (g.slabMode == 0) {
    g.slabMode = 2;  // Average
  } else if (g.slabMode == 2) {
    g.slabMode = 1;  // MinIP
  } else {
    g.slabMode = 0;
    g.thickness = 0.0;  // обычный тонкий срез
  }
  g.dirty = true;
}

inline void adjustThresholdPercent(int delta) {
  g.thresholdPercent = std::clamp(g.thresholdPercent + delta, 5, 95);
  for (Measure& m : g.measures) {
    if (m.kind != 5) continue;
    m.voiPercent = g.thresholdPercent;
    computeThresholdVoi(m);
  }
  ++g.measuresEpoch;
  g.dirty = true;
}

inline void resetDraftState() {
  g.drafting = false;
  g.angleStage = 0;
  g.cprPts.clear();
  g.cprPlaneSet = false;
  g.autoTrackWaypoints.clear();
  g.autoTrackSegCounts.clear();
  g.cprDrafting = false;
}

inline int hitPlane(int x, int y) {
  for (int i = 0; i < 3; ++i) {
    const RECT& a = g.plane[i].area;
    if (x >= a.left && x < a.right && y >= a.top && y < a.bottom) return i;
  }
  return -1;
}

inline COLORREF planeColor(int i) {
  if (i == 0) return RGB(255, 80, 80);
  if (i == 1) return RGB(80, 220, 90);
  return RGB(80, 150, 255);
}

inline void drawLineThrough(HDC dc, int view, V3 dir, COLORREF color) {
  const POINT c = mmToScreen(view, g.center);
  dir = norm(dir);
  const Plane& pl = g.plane[view];
  const double dx = dot(dir, pl.u);
  const double dy = dot(dir, pl.v);
  const double scale = 4000.0;
  HPEN pen = CreatePen(PS_SOLID, 1, color);
  HGDIOBJ old = SelectObject(dc, pen);
  MoveToEx(dc, static_cast<int>(c.x - dx * scale), static_cast<int>(c.y - dy * scale), nullptr);
  LineTo(dc, static_cast<int>(c.x + dx * scale), static_cast<int>(c.y + dy * scale));
  SelectObject(dc, old);
  DeleteObject(pen);
}

// Углы коробки порогового VOI в мм (порядок: бит 0 — x, бит 1 — y, бит 2 — z).
inline void voiBoxCornersMm(const Measure& m, V3 out[8]) {
  const double x0 = (m.ubX0 - 0.5) * g.sx, x1 = (m.ubX1 + 0.5) * g.sx;
  const double y0 = (m.ubY0 - 0.5) * g.sy, y1 = (m.ubY1 + 0.5) * g.sy;
  const double z0 = (m.ubZ0 - 0.5) * g.sz, z1 = (m.ubZ1 + 0.5) * g.sz;
  for (int k = 0; k < 8; ++k) {
    out[k] = V3{(k & 1) ? x1 : x0, (k & 2) ? y1 : y0, (k & 4) ? z1 : z0};
  }
}

// 2D-измерение принадлежит своему срезу: видно, только когда плоскость панели
// совпадает с плоскостью постановки и стоит на той же глубине. В обычном
// режиме фигура тоже привязана к номеру среза и при листании не висит на
// чужих кадрах.
inline bool measureOnItsSlice(const Measure& m, int view) {
  const Plane& pl = g.plane[view];
  if (std::fabs(dot(m.n, pl.n)) < 0.999) return false;
  const double step = std::max(0.2, std::fabs(pl.n.x) * g.sx + std::fabs(pl.n.y) * g.sy +
                                        std::fabs(pl.n.z) * g.sz);
  return std::fabs(dot(sub(m.a, planeBase(view)), pl.n)) <= step * 0.5 + 1e-6;
}

// Видно ли измерение в этой панели (те же правила, что в drawMeasures).
inline bool measureVisibleIn(const Measure& m, int view) {
  if (m.kind == 0) return false;
  if (m.kind == 6) {
    const double r = len(sub(m.b, m.a));
    return std::fabs(dot(sub(m.a, planeBase(view)), g.plane[view].n)) <= r + 1e-6;
  }
  if (m.kind == 5) return true;
  return m.plane == view && measureOnItsSlice(m, view);
}

// Ручки измерения в экранных координатах панели view.
// 1 длина: [a, b]; 2 эллипс: [a, b, c1, c2] — четыре угла описанного
// прямоугольника (a и b противоположны); 3 угол: [a, b (вершина), c];
// 4 карандаш: [первая точка, последняя]; 5 пороговый VOI: 8 углов коробки
// (бит 0 — x, бит 1 — y, бит 2 — z); 6 сфера: [центр, точка на радиусе в
// плоскости панели].
inline int measureHandles(const Measure& m, int view, POINT out[8]) {
  switch (m.kind) {
    case 1:
      out[0] = mmToScreen(view, m.a);
      out[1] = mmToScreen(view, m.b);
      return 2;
    case 2: {
      const V3 centre = mul(add(m.a, m.b), 0.5);
      const double rx = std::fabs(dot(sub(m.b, m.a), m.u)) * 0.5;
      const double ry = std::fabs(dot(sub(m.b, m.a), m.v)) * 0.5;
      out[0] = mmToScreen(view, m.a);
      out[1] = mmToScreen(view, m.b);
      out[2] = mmToScreen(view, add(centre, add(mul(m.u, rx), mul(m.v, -ry))));
      out[3] = mmToScreen(view, add(centre, add(mul(m.u, -rx), mul(m.v, ry))));
      return 4;
    }
    case 3:
      out[0] = mmToScreen(view, m.a);
      out[1] = mmToScreen(view, m.b);
      out[2] = mmToScreen(view, m.c);
      return 3;
    case 4:
      if (m.pts.size() < 2) return 0;
      out[0] = mmToScreen(view, m.pts.front());
      out[1] = mmToScreen(view, m.pts.back());
      return 2;
    case 5: {
      if (m.ubX1 < m.ubX0) return 0;
      V3 c[8];
      voiBoxCornersMm(m, c);
      for (int k = 0; k < 8; ++k) out[k] = mmToScreen(view, c[k]);
      return 8;
    }
    case 6: {
      const double r = len(sub(m.b, m.a));
      const V3 nn = g.plane[view].n;
      const V3 d = sub(m.b, m.a);
      V3 q = sub(d, mul(nn, dot(d, nn)));
      if (len(q) < 1e-3) q = g.plane[view].u;
      q = norm(q);
      out[0] = mmToScreen(view, m.a);
      out[1] = mmToScreen(view, add(m.a, mul(q, r)));
      return 2;
    }
    default:
      return 0;
  }
}

// Тянем ручку измерения: меняем геометрию, статистику пересчитываем сразу.
inline void dragMeasureHandle(Measure& m, int handle, V3 p, int view) {
  switch (m.kind) {
    case 1:
      if (handle == 0) m.a = p;
      else m.b = p;
      break;
    case 2: {
      const V3 centre = mul(add(m.a, m.b), 0.5);
      const double rx = std::fabs(dot(sub(m.b, m.a), m.u)) * 0.5;
      const double ry = std::fabs(dot(sub(m.b, m.a), m.v)) * 0.5;
      V3 corner[4] = {m.a, m.b,
                      add(centre, add(mul(m.u, rx), mul(m.v, -ry))),
                      add(centre, add(mul(m.u, -rx), mul(m.v, ry)))};
      static const int opp[4] = {1, 0, 3, 2};
      const V3 keep = corner[opp[std::clamp(handle, 0, 3)]];
      m.a = p;
      m.b = keep;
      computeEllipseRoi(m);
      break;
    }
    case 3:
      if (handle == 0) m.a = p;
      else if (handle == 1) m.b = p;
      else m.c = p;
      break;
    case 4:
      if (m.pts.size() >= 2) {
        if (handle == 0) m.pts.front() = p;
        else m.pts.back() = p;
      }
      break;
    case 5: {
      const V3 nn = g.plane[view].n;
      const int idx[3] = {
          std::clamp(static_cast<int>(std::lround(p.x / std::max(g.sx, 1e-6))), 0, g.nx - 1),
          std::clamp(static_cast<int>(std::lround(p.y / std::max(g.sy, 1e-6))), 0, g.ny - 1),
          std::clamp(static_cast<int>(std::lround(p.z / std::max(g.sz, 1e-6))), 0, g.nz - 1)};
      if (std::fabs(nn.x) < 0.7) {
        if (handle & 1) m.ubX1 = std::max(idx[0], m.ubX0);
        else m.ubX0 = std::min(idx[0], m.ubX1);
      }
      if (std::fabs(nn.y) < 0.7) {
        if (handle & 2) m.ubY1 = std::max(idx[1], m.ubY0);
        else m.ubY0 = std::min(idx[1], m.ubY1);
      }
      if (std::fabs(nn.z) < 0.7) {
        if (handle & 4) m.ubZ1 = std::max(idx[2], m.ubZ0);
        else m.ubZ0 = std::min(idx[2], m.ubZ1);
      }
      computeThresholdVoi(m);
      ++g.measuresEpoch;
      g.dirty = true;
      break;
    }
    case 6:
      if (handle == 0) {
        const V3 d = sub(p, m.a);
        m.a = p;
        m.b = add(m.b, d);
      } else {
        m.b = p;
      }
      computeSphereVoi(m);
      break;
    default:
      break;
  }
}

// Попадание в тело готовой фигуры (не в ручку-маркер): за тело фигуру
// переносят целиком, не меняя размеров. handle == -1 — «перенос».
inline bool measureBodyHit(const Measure& m, int view, int x, int y) {
  if (m.kind <= 0) return false;
  double ix = 0, iy = 0;
  screenToImage(view, x, y, ix, iy);
  const V3 p = imageToMm(view, ix, iy);
  auto segDistPx = [&](V3 a, V3 b) -> double {
    const POINT pa = mmToScreen(view, a);
    const POINT pb = mmToScreen(view, b);
    const double dx = static_cast<double>(pb.x - pa.x), dy = static_cast<double>(pb.y - pa.y);
    const double l2 = dx * dx + dy * dy;
    double t = l2 > 1e-9 ? ((x - pa.x) * dx + (y - pa.y) * dy) / l2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    return std::hypot(x - (pa.x + dx * t), y - (pa.y + dy * t));
  };
  switch (m.kind) {
    case 1:
      return segDistPx(m.a, m.b) <= 8.0;
    case 2: {
      const double rx = std::fabs(dot(sub(m.b, m.a), m.u)) * 0.5;
      const double ry = std::fabs(dot(sub(m.b, m.a), m.v)) * 0.5;
      if (rx < 0.3 || ry < 0.3) return false;
      const V3 centre = mul(add(m.a, m.b), 0.5);
      const double du = dot(sub(p, centre), m.u) / rx;
      const double dv = dot(sub(p, centre), m.v) / ry;
      return du * du + dv * dv <= 1.0;
    }
    case 3:
      return segDistPx(m.b, m.a) <= 8.0 || segDistPx(m.b, m.c) <= 8.0;
    case 4:
      for (std::size_t i = 0; i + 1 < m.pts.size(); ++i) {
        if (segDistPx(m.pts[i], m.pts[i + 1]) <= 8.0) return true;
      }
      return false;
    case 5: {
      if (m.ubX1 < m.ubX0) return false;
      const double x0 = (m.ubX0 - 0.5) * g.sx, x1 = (m.ubX1 + 0.5) * g.sx;
      const double y0 = (m.ubY0 - 0.5) * g.sy, y1 = (m.ubY1 + 0.5) * g.sy;
      const double z0 = (m.ubZ0 - 0.5) * g.sz, z1 = (m.ubZ1 + 0.5) * g.sz;
      return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1 && p.z >= z0 && p.z <= z1;
    }
    case 6:
      return len(sub(p, m.a)) <= len(sub(m.b, m.a));
    default:
      return false;
  }
}

// Перенос готового измерения на дельту d (мм, в плоскости панели).
// Размеры не меняются; статистика эллипса/шара пересчитывается сразу.
inline void translateMeasure(Measure& m, V3 d) {
  switch (m.kind) {
    case 1:
      m.a = add(m.a, d);
      m.b = add(m.b, d);
      break;
    case 2:
      m.a = add(m.a, d);
      m.b = add(m.b, d);
      computeEllipseRoi(m);
      break;
    case 3:
      m.a = add(m.a, d);
      m.b = add(m.b, d);
      m.c = add(m.c, d);
      break;
    case 4:
      for (V3& q : m.pts) q = add(q, d);
      break;
    case 6:
      m.a = add(m.a, d);
      m.b = add(m.b, d);
      computeSphereVoi(m);
      break;
    default:
      break;
  }
}

// Перенос порогового VOI: коробка задана индексами вокселей, поэтому
// сдвигаем её (и затравку) на целое число вокселей от исходного положения.
inline void translateThresholdVoi(Measure& m, V3 d) {
  if (m.ubX1 < m.ubX0) return;
  const int di = static_cast<int>(std::lround(d.x / std::max(g.sx, 1e-6)));
  const int dj = static_cast<int>(std::lround(d.y / std::max(g.sy, 1e-6)));
  const int dk = static_cast<int>(std::lround(d.z / std::max(g.sz, 1e-6)));
  const int bx = m.ubX1 - m.ubX0, by = m.ubY1 - m.ubY0, bz = m.ubZ1 - m.ubZ0;
  const int x0 = std::clamp(g.editBoxStart[0] + di, 0, std::max(0, g.nx - 1 - bx));
  const int y0 = std::clamp(g.editBoxStart[1] + dj, 0, std::max(0, g.ny - 1 - by));
  const int z0 = std::clamp(g.editBoxStart[2] + dk, 0, std::max(0, g.nz - 1 - bz));
  const int sdx = x0 - m.ubX0, sdy = y0 - m.ubY0, sdz = z0 - m.ubZ0;
  if (!sdx && !sdy && !sdz) return;
  m.ubX0 = x0;
  m.ubX1 = x0 + bx;
  m.ubY0 = y0;
  m.ubY1 = y0 + by;
  m.ubZ0 = z0;
  m.ubZ1 = z0 + bz;
  m.seedI = std::clamp(m.seedI + sdx, 0, g.nx - 1);
  m.seedJ = std::clamp(m.seedJ + sdy, 0, g.ny - 1);
  m.seedK = std::clamp(m.seedK + sdz, 0, g.nz - 1);
  computeThresholdVoi(m);
  ++g.measuresEpoch;
  g.dirty = true;
}

inline bool hitMeasureHandle(int view, int x, int y, int& measureIndex, int& handle) {
  for (int mi = static_cast<int>(g.measures.size()) - 1; mi >= 0; --mi) {
    const Measure& m = g.measures[static_cast<std::size_t>(mi)];
    if (!measureVisibleIn(m, view)) continue;
    POINT pts[8];
    const int n = measureHandles(m, view, pts);
    for (int h = 0; h < n; ++h) {
      if (std::abs(static_cast<int>(pts[h].x) - x) <= 7 &&
          std::abs(static_cast<int>(pts[h].y) - y) <= 7) {
        measureIndex = mi;
        handle = h;
        return true;
      }
    }
    if (measureBodyHit(m, view, x, y)) {
      measureIndex = mi;
      handle = -1;  // тело фигуры — перенос целиком
      return true;
    }
  }
  return false;
}

inline void drawMeasures(HDC dc, int view) {
  const Plane& vp = g.plane[view];
  const double viewPixel = std::max(mmPerScreen(view), 1e-6);
  auto drawOne = [&](const Measure& m, bool withHandles) {
    if (m.kind == 0) return;
    const bool volumetric = m.kind == 5 || m.kind == 6;
    double crossDist = 0.0;  // расстояние центра шара до плоскости среза
    if (volumetric) {
      if (m.kind == 6) {
        const double r = len(sub(m.b, m.a));
        crossDist = dot(sub(m.a, planeBase(view)), vp.n);
        if (std::fabs(crossDist) > r + 1e-6) return;  // срез шар не режет
      }
      // Пороговый VOI — объёмная коробка: видна во всех трёх плоскостях.
    } else if (m.plane != view || !measureOnItsSlice(m, view)) {
      return;
    }
    const bool labelHere = m.plane == view;  // цифры — на панели постановки
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 220, 80));
    HGDIOBJ old = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const POINT a = mmToScreen(view, m.a);
    const POINT b = mmToScreen(view, m.b);
    wchar_t text[192];
    wchar_t text2[96];
    text[0] = 0;
    text2[0] = 0;
    if (m.kind == 1 || m.kind == 3) {
      MoveToEx(dc, a.x, a.y, nullptr);
      LineTo(dc, b.x, b.y);
    }
    if (m.kind == 3) {
      const POINT c = mmToScreen(view, m.c);
      LineTo(dc, c.x, c.y);
    }
    if (m.kind == 2) {
      // Эллипс — по точкам в базисе постановки: плоскость могли потом
      // повернуть (крен), а фигура должна остаться на месте.
      const double rx = std::fabs(dot(sub(m.b, m.a), m.u)) * 0.5;
      const double ry = std::fabs(dot(sub(m.b, m.a), m.v)) * 0.5;
      const V3 centre = mul(add(m.a, m.b), 0.5);
      POINT poly[49];
      for (int k = 0; k < 48; ++k) {
        const double t = 2.0 * 3.141592653589793 * k / 48.0;
        poly[k] = mmToScreen(view, add(centre, add(mul(m.u, std::cos(t) * rx),
                                                      mul(m.v, std::sin(t) * ry))));
      }
      poly[48] = poly[0];
      Polyline(dc, poly, 49);
    }
    if (m.kind == 4) {
      // Карандаш: ломаная по точкам штриха и его длина.
      std::vector<POINT> poly;
      poly.reserve(m.pts.size());
      double total = 0.0;
      for (std::size_t i = 0; i < m.pts.size(); ++i) {
        poly.push_back(mmToScreen(view, m.pts[i]));
        if (i > 0) total += len(sub(m.pts[i], m.pts[i - 1]));
      }
      if (poly.size() >= 2) Polyline(dc, poly.data(), static_cast<int>(poly.size()));
      swprintf(text, 192, L"%.1f мм", total);
    }
    if (m.kind == 5) {
      if (m.ubX1 >= m.ubX0) {
        // Готовая коробка: её рёбра в индексах вокселей.
        V3 c[8];
        voiBoxCornersMm(m, c);
        static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                         {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (int e = 0; e < 12; ++e) {
          const POINT p0 = mmToScreen(view, c[edges[e][0]]);
          const POINT p1 = mmToScreen(view, c[edges[e][1]]);
          MoveToEx(dc, p0.x, p0.y, nullptr);
          LineTo(dc, p1.x, p1.y);
        }
      } else {
        // Черновик: тянутый прямоугольник в плоскости постановки.
        const double ua = dot(m.a, m.u), ub = dot(m.b, m.u);
        const double va = dot(m.a, m.v), vb = dot(m.b, m.v);
        const double wn = dot(m.a, m.n);
        POINT quad[5];
        const double us[5] = {ua, ub, ub, ua, ua};
        const double vs[5] = {va, va, vb, vb, va};
        for (int k = 0; k < 5; ++k) {
          quad[k] = mmToScreen(view,
                               add(mul(m.u, us[k]), add(mul(m.v, vs[k]), mul(m.n, wn))));
        }
        Polyline(dc, quad, 5);
      }
      if (m.voiValid) {
        swprintf(text, 192, L"порог %d%% (%.0f) · %.2f см³", m.voiPercent, m.voiThreshold,
                 m.voiVolumeCm3);
        swprintf(text2, 96, L"ср %.0f · макс %.0f · SD %.1f", m.voiMean, m.voiMax, m.voiSd);
      } else {
        swprintf(text, 192, L"пороговый VOI: пусто");
      }
    }
    if (m.kind == 6) {
      // Шар: в срезе на расстоянии crossDist от центра — круг радиуса
      // sqrt(r² − crossDist²), пока срез его режет.
      const double r = len(sub(m.b, m.a));
      const double rr = std::sqrt(std::max(0.0, r * r - crossDist * crossDist));
      const int rp = std::max(1, static_cast<int>(std::lround(rr / viewPixel)));
      Ellipse(dc, a.x - rp, a.y - rp, a.x + rp, a.y + rp);
      if (m.voiValid) {
        swprintf(text, 192, L"VOI Ø %.1f мм · %.2f см³", r * 2.0, m.voiVolumeCm3);
        swprintf(text2, 96, L"ср %.0f · макс %.0f · SD %.1f", m.voiMean, m.voiMax, m.voiSd);
      } else {
        swprintf(text, 192, L"VOI Ø %.1f мм: пусто", r * 2.0);
      }
    }
    if (m.kind == 1) {
      swprintf(text, 192, L"%.1f мм", len(sub(m.b, m.a)));
    } else if (m.kind == 2) {
      const double rx = std::fabs(dot(sub(m.b, m.a), m.u)) * 0.5;
      const double ry = std::fabs(dot(sub(m.b, m.a), m.v)) * 0.5;
      const double area = 3.141592653589793 * rx * ry;
      if (m.roiValid) {
        swprintf(text, 192, L"ср %.0f · макс %.0f · SD %.1f · %.0f мм²", m.roiMean, m.roiMax,
                 m.roiSd, area);
      } else {
        swprintf(text, 192, L"%.0f мм²", area);
      }
    } else if (m.kind == 3) {
      const V3 u = sub(m.a, m.b);
      const V3 v = sub(m.c, m.b);
      const double den = len(u) * len(v);
      double ang = den > 1e-6 ? std::acos(std::clamp(dot(u, v) / den, -1.0, 1.0)) : 0;
      swprintf(text, 192, L"%.1f°", ang * 180.0 / 3.141592653589793);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 220, 80));
    if (labelHere && text[0]) {
      // Подпись — справа-снизу от конца фигуры, но всегда внутри панели:
      // длинные строки VOI иначе уезжали за край и обрезались.
      const RECT area = g.plane[view].area;
      SIZE s1{}, s2{};
      GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &s1);
      if (text2[0]) GetTextExtentPoint32W(dc, text2, static_cast<int>(wcslen(text2)), &s2);
      const int lineStep = std::max<int>(s1.cy, 14) + 2;
      const int blockW = std::max<int>(s1.cx, s2.cx);
      const int blockH = text2[0] ? lineStep * 2 : s1.cy;
      int tx = b.x + 6;
      int ty = b.y + 6;
      if (tx + blockW > area.right - 4) tx = static_cast<int>(area.right) - 4 - blockW;
      if (tx < area.left + 4) tx = area.left + 4;
      if (ty + blockH > area.bottom - 4) ty = static_cast<int>(area.bottom) - 4 - blockH;
      if (ty < area.top + 4) ty = area.top + 4;
      TextOutW(dc, tx, ty, text, static_cast<int>(wcslen(text)));
      if (text2[0]) TextOutW(dc, tx, ty + lineStep, text2, static_cast<int>(wcslen(text2)));
    }
    // Маркеры-ручки: за них измерение тянут мышью (только готовые фигуры).
    if (withHandles) {
      POINT hs[8];
      const int hn = measureHandles(m, view, hs);
      if (hn > 0) {
        HBRUSH edgeBrush = CreateSolidBrush(RGB(20, 20, 20));
        HBRUSH faceBrush = CreateSolidBrush(RGB(255, 255, 255));
        for (int h = 0; h < hn; ++h) {
          RECT hr{hs[h].x - 3, hs[h].y - 3, hs[h].x + 4, hs[h].y + 4};
          FillRect(dc, &hr, edgeBrush);
          RECT inner{hr.left + 1, hr.top + 1, hr.right - 1, hr.bottom - 1};
          FillRect(dc, &inner, faceBrush);
        }
        DeleteObject(faceBrush);
        DeleteObject(edgeBrush);
      }
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, old);
    DeleteObject(pen);
  };
  for (const Measure& m : g.measures) drawOne(m, true);
  if (g.drafting) drawOne(g.draft, false);

  // Угол по трём кликам: резиновая нить от вершины к курсору и живой угол.
  if (g.tool == 7 && g.angleStage >= 1 && g.hoverValid && hitPlane(g.hover.x, g.hover.y) == view) {
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 190, 90));
    HGDIOBJ old = SelectObject(dc, pen);
    const POINT vtx = mmToScreen(view, g.angleVertex);
    MoveToEx(dc, vtx.x, vtx.y, nullptr);
    if (g.angleStage == 2) {
      const POINT first = mmToScreen(view, g.angleFirst);
      LineTo(dc, first.x, first.y);
      MoveToEx(dc, vtx.x, vtx.y, nullptr);
    }
    LineTo(dc, g.hover.x, g.hover.y);
    SelectObject(dc, old);
    DeleteObject(pen);
    if (g.angleStage == 2) {
      double ix = 0, iy = 0;
      screenToImage(view, g.hover.x, g.hover.y, ix, iy);
      const V3 cursor = imageToMm(view, ix, iy);
      const V3 u = sub(g.angleFirst, g.angleVertex);
      const V3 v = sub(cursor, g.angleVertex);
      const double den = len(u) * len(v);
      if (den > 1e-6) {
        const double ang =
            std::acos(std::clamp(dot(u, v) / den, -1.0, 1.0)) * 180.0 / 3.141592653589793;
        wchar_t text[64];
        swprintf(text, 64, L"%.1f°", ang);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 190, 90));
        TextOutW(dc, vtx.x + 8, vtx.y + 8, text, static_cast<int>(wcslen(text)));
      }
    }
  }

  // CPR: узлы кривой и резиновая нить до курсора. Кривая трёхмерная, поэтому
  // узлы и готовая линия показываются во всех панелях как проекция.
  const bool cprHoverHere = g.hoverValid && hitPlane(g.hover.x, g.hover.y) == view;
  if (g.tool == 11 && !g.cprPts.empty()) {
    HPEN pen = CreatePen(PS_SOLID, 2, RGB(120, 220, 255));
    HGDIOBJ old = SelectObject(dc, pen);
    std::vector<POINT> poly;
    poly.reserve(g.cprPts.size() + 1);
    for (const V3& q : g.cprPts) poly.push_back(mmToScreen(view, q));
    if (cprHoverHere) {
      poly.push_back(POINT{g.hover.x, g.hover.y});
    }
    if (poly.size() >= 2) Polyline(dc, poly.data(), static_cast<int>(poly.size()));
    SelectObject(dc, old);
    DeleteObject(pen);
    for (const V3& q : g.cprPts) {
      const POINT pt = mmToScreen(view, q);
      RECT dot{pt.x - 2, pt.y - 2, pt.x + 3, pt.y + 3};
      HBRUSH br = CreateSolidBrush(RGB(120, 220, 255));
      FillRect(dc, &dot, br);
      DeleteObject(br);
    }
    if (cprHoverHere) {
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, RGB(120, 220, 255));
      const wchar_t* hint = L"CPR: ЛКМ — точки (в любой панели), Enter — построить";
      const RECT area = g.plane[view].area;
      SIZE hs{};
      GetTextExtentPoint32W(dc, hint, static_cast<int>(wcslen(hint)), &hs);
      int hx = g.hover.x + 10;
      int hy = g.hover.y + 10;
      if (hx + hs.cx > area.right - 4) hx = std::max<int>(area.left + 4, area.right - 4 - hs.cx);
      if (hy + hs.cy > area.bottom - 4) hy = std::max<int>(area.top + 4, area.bottom - 4 - hs.cy);
      TextOutW(dc, hx, hy, hint, static_cast<int>(wcslen(hint)));
    }
  }

  // Автотрекинг артерии (КТ-АГ): живая кривая и нумерованные опорные точки 1, 2, 3...
  if (g.tool == 12 && !g.autoTrackWaypoints.empty()) {
    if (g.cprPts.size() >= 2) {
      HPEN glowPen = CreatePen(PS_SOLID, 2, ui_tokens::kAccent);
      HGDIOBJ old = SelectObject(dc, glowPen);
      std::vector<POINT> poly;
      poly.reserve(g.cprPts.size());
      for (const V3& q : g.cprPts) poly.push_back(mmToScreen(view, q));
      Polyline(dc, poly.data(), static_cast<int>(poly.size()));
      SelectObject(dc, old);
      DeleteObject(glowPen);
    }
    if (cprHoverHere) {
      const POINT lastWp = mmToScreen(view, g.autoTrackWaypoints.back());
      HPEN guidePen = CreatePen(PS_DOT, 1, ui_tokens::kAccent);
      HGDIOBJ old = SelectObject(dc, guidePen);
      MoveToEx(dc, lastWp.x, lastWp.y, nullptr);
      LineTo(dc, g.hover.x, g.hover.y);
      SelectObject(dc, old);
      DeleteObject(guidePen);
    }
    SetBkMode(dc, TRANSPARENT);
    for (std::size_t wi = 0; wi < g.autoTrackWaypoints.size(); ++wi) {
      const POINT wp = mmToScreen(view, g.autoTrackWaypoints[wi]);
      HBRUSH fillB = CreateSolidBrush(ui_tokens::kSurfaceHudPill);
      HPEN ringP = CreatePen(PS_SOLID, 2, ui_tokens::kAccent);
      HGDIOBJ ob = SelectObject(dc, fillB);
      HGDIOBJ op = SelectObject(dc, ringP);
      Ellipse(dc, wp.x - 8, wp.y - 8, wp.x + 9, wp.y + 9);
      SelectObject(dc, op);
      SelectObject(dc, ob);
      DeleteObject(ringP);
      DeleteObject(fillB);
      wchar_t num[16];
      swprintf(num, 16, L"%zu", wi + 1);
      RECT nr{wp.x - 8, wp.y - 8, wp.x + 9, wp.y + 9};
      SetTextColor(dc, ui_tokens::kTextPrimary);
      DrawTextW(dc, num, -1, &nr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    if (cprHoverHere) {
      SetTextColor(dc, ui_tokens::kAccent);
      const wchar_t* hint =
          g.autoTrackWaypoints.size() < 2
              ? L"Автотрекинг: кликайте далее вдоль сосуда, Enter / 2×клик → CPR"
              : L"Автотрекинг: ЛКМ — следующая точка · Enter / 2×клик → CPR · Backspace — отмена";
      const RECT area = g.plane[view].area;
      SIZE hs{};
      GetTextExtentPoint32W(dc, hint, static_cast<int>(wcslen(hint)), &hs);
      int hx = g.hover.x + 10;
      int hy = g.hover.y + 10;
      if (hx + hs.cx > area.right - 4) hx = std::max<int>(area.left + 4, area.right - 4 - hs.cx);
      if (hy + hs.cy > area.bottom - 4) hy = std::max<int>(area.top + 4, area.bottom - 4 - hs.cy);
      TextOutW(dc, hx, hy, hint, static_cast<int>(wcslen(hint)));
    }
  }

  // Принятая кривая CPR остаётся видна во всех панелях как ориентир.
  if (!g.cprVisible && g.tool != 11 && !g.cprCurve.empty()) {
    HPEN pen = CreatePen(PS_SOLID, 2, RGB(90, 170, 210));
    HGDIOBJ old = SelectObject(dc, pen);
    std::vector<POINT> poly;
    poly.reserve(g.cprCurve.size());
    for (std::size_t i = 0; i < g.cprCurve.size(); i += 4) {
      poly.push_back(mmToScreen(view, g.cprCurve[i]));
    }
    if (poly.size() >= 2) Polyline(dc, poly.data(), static_cast<int>(poly.size()));
    SelectObject(dc, old);
    DeleteObject(pen);
  }
}

inline void releasePlaneDib(Plane& p) {
  if (p.dibDc) {
    if (p.dib) SelectObject(p.dibDc, GetStockObject(BLACK_BRUSH));
    DeleteDC(p.dibDc);
    p.dibDc = nullptr;
  }
  if (p.dib) {
    DeleteObject(p.dib);
    p.dib = nullptr;
  }
  p.dibBits = nullptr;
  p.dibW = p.dibH = 0;
  p.dibStale = true;
}

inline bool ensurePlaneDib(Plane& p) {
  if (p.dib && p.dibDc && p.dibBits && p.dibW == p.w && p.dibH == p.h) return true;
  releasePlaneDib(p);
  if (p.w <= 0 || p.h <= 0) return false;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = p.w;
  info.bmiHeader.biHeight = -p.h;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  p.dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!p.dib || !bits) {
    releasePlaneDib(p);
    return false;
  }
  p.dibDc = CreateCompatibleDC(nullptr);
  if (!p.dibDc) {
    releasePlaneDib(p);
    return false;
  }
  SelectObject(p.dibDc, p.dib);
  p.dibBits = static_cast<std::uint32_t*>(bits);
  p.dibW = p.w;
  p.dibH = p.h;
  p.dibStale = true;
  return true;
}

inline void blitPlane(HDC dc, int index) {
  Plane& p = g.plane[index];
  if (p.w <= 0 || p.rgb.empty()) return;
  const RECT& a = p.area;
  if (a.right <= a.left || a.bottom <= a.top) return;
  SaveDC(dc);
  IntersectClipRect(dc, a.left, a.top, a.right, a.bottom);
  const int dx = static_cast<int>(a.left);
  const int dy = static_cast<int>(a.top);
  // Картинка лежит в DIB-секции. Перекладываем её только когда плоскость
  // реально пересчитали: движение перекрестия часто меняет лишь линии поверх.
  if (ensurePlaneDib(p)) {
    if (p.dibStale) {
      // t77u: раньше копировали только R во все каналы → цветной ПЭТ-оверлей
      // (Hot Iron / Rainbow) превращался в серый. Win32 BI_RGB DIB = B,G,R,A.
      for (int y = 0; y < p.h; ++y) {
        const std::uint8_t* src = p.rgb.data() + static_cast<std::size_t>(y) * p.w * 3;
        std::uint32_t* dst = p.dibBits + static_cast<std::size_t>(y) * p.w;
        for (int x = 0; x < p.w; ++x) {
          const std::uint8_t r = src[x * 3 + 0];
          const std::uint8_t g = src[x * 3 + 1];
          const std::uint8_t b = src[x * 3 + 2];
          dst[x] = static_cast<std::uint32_t>(b) |
                   (static_cast<std::uint32_t>(g) << 8) |
                   (static_cast<std::uint32_t>(r) << 16);
        }
      }
      p.dibStale = false;
    }
    BitBlt(dc, dx, dy, p.w, p.h, p.dibDc, 0, 0, SRCCOPY);
  } else {
    const int stride = ((p.w * 3 + 3) / 4) * 4;
    const std::size_t packedNeed = static_cast<std::size_t>(stride) * p.h;
    if (p.packed.size() != packedNeed) p.packed.assign(packedNeed, 0);
    for (int y = 0; y < p.h; ++y) {
      // 24-bit BI_RGB expects B,G,R per pixel (not R,G,B).
      std::uint8_t* dst = p.packed.data() + static_cast<std::size_t>(y) * stride;
      const std::uint8_t* src = p.rgb.data() + static_cast<std::size_t>(y) * p.w * 3;
      for (int x = 0; x < p.w; ++x) {
        dst[x * 3 + 0] = src[x * 3 + 2];
        dst[x * 3 + 1] = src[x * 3 + 1];
        dst[x * 3 + 2] = src[x * 3 + 0];
      }
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = p.w;
    info.bmiHeader.biHeight = -p.h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 24;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, dx, dy, p.w, p.h, 0, 0, p.w, p.h, p.packed.data(), &info, DIB_RGB_COLORS, SRCCOPY);
  }

  if (g.axes) {
    for (int other = 0; other < 3; ++other) {
      if (other == index) continue;
      drawLineThrough(dc, index, cross(p.n, g.plane[other].n), planeColor(other));
    }
    const POINT c = mmToScreen(index, g.center);
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ old = SelectObject(dc, pen);
    HGDIOBJ brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, c.x - 5, c.y - 5, c.x + 6, c.y + 6);
    SelectObject(dc, brush);
    SelectObject(dc, old);
    DeleteObject(pen);
  }
  drawMeasures(dc, index);
  if (g.overlays) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(230, 230, 230));
    const wchar_t* names[3] = {L"Axial", L"Coronal", L"Sagittal"};
    wchar_t line[160];
    const wchar_t* mode =
        g.thickness > 0.2 ? (g.slabMode == 0 ? L"MIP" : g.slabMode == 1 ? L"MinIP" : L"Avg")
                          : L"срез";
    if (g.thickness > 0.2) swprintf(line, 160, L"%ls  %ls  %.1f мм", names[index], mode, g.thickness);
    else swprintf(line, 160, L"%ls  %ls", names[index], mode);
    TextOutW(dc, a.left + 6, a.top + 4, line, static_cast<int>(wcslen(line)));
    swprintf(line, 160, L"WW %.0f  WL %.0f", g.syncWindow ? g.ww : g.planeWw[index],
             g.syncWindow ? g.wl : g.planeWl[index]);
    TextOutW(dc, a.left + 6, a.bottom - 18, line, static_cast<int>(wcslen(line)));
  }
  HPEN border = CreatePen(PS_SOLID, index == g.active ? 2 : 1,
                          index == g.active ? RGB(255, 170, 40) : RGB(70, 70, 70));
  HGDIOBJ old = SelectObject(dc, border);
  HGDIOBJ brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Rectangle(dc, a.left, a.top, a.right, a.bottom);
  SelectObject(dc, brush);
  SelectObject(dc, old);
  DeleteObject(border);
  RestoreDC(dc, -1);
}

// --- CPR: криволинейная реконструкция вдоль кривой ---------------------------
// Кривая — гладкая (Catmull–Rom, шаг 0.25 мм) по узлам-кликам. Кадр (T, N, B)
// вдоль неё — параллельный перенос (Bishop): N0 — проекция нормали панели
// первой точки, дальше N поворачивается минимальным вращением вслед за
// касательной, поэтому развёртка не переворачивается и не рвётся. Два режима:
//   Straightened (cprMode == 0): кривая идёт сверху вниз по центру кадра
//     (col = outW/2), строки — шаг по дуге s = row·pixel, столбцы — поперёк
//     по scanDir = N·cosθ + B·sinθ; толщина — по slabDir = −N·sinθ + B·cosθ.
//     Ширина поля обзора — cprFovMm (по умолчанию 30–80 мм от длины, [ ] меняют), шаг вдоль = шаг поперёк.
//   Projected (cprMode == 1): 3D-кривая проецируется на плоскость Π с
//     нормалью V_proj (поворот вокруг главной оси кривой на угол θ); для
//     каждого пикселя берётся ближайшая точка проекции (карта Вороного
//     через distance transform за O(W·H)), глубина вдоль V_proj — от точки
//     кривой: P = C[k] + U·du + V·dv.

inline void cprSampleAt(double s, V3& point, V3& tangent, V3& nrm, V3& bin) {
  const std::vector<V3>& curve = g.cprCurve;
  const std::vector<double>& cum = g.cprCum;
  nrm = V3{0, 1, 0};
  bin = V3{0, 0, 1};
  tangent = V3{1, 0, 0};
  if (curve.size() < 2 || cum.size() != curve.size()) {
    point = curve.empty() ? V3{} : curve.front();
    return;
  }
  const std::size_t last = curve.size() - 1;
  std::size_t i = 0;
  double blend = 0.0;
  if (s <= 0.0) {
    i = 0;
    blend = 0.0;
  } else if (s >= cum.back()) {
    i = last - 1;
    blend = 1.0;
  } else {
    i = static_cast<std::size_t>(std::upper_bound(cum.begin(), cum.end(), s) - cum.begin()) - 1;
    const double segLen = cum[i + 1] - cum[i];
    blend = segLen > 1e-9 ? std::clamp((s - cum[i]) / segLen, 0.0, 1.0) : 0.0;
  }
  const V3 seg = sub(curve[i + 1], curve[i]);
  point = add(curve[i], mul(seg, blend));
  const bool framed = g.cprFrameT.size() == curve.size() && g.cprFrameN.size() == curve.size() &&
                      g.cprFrameB.size() == curve.size();
  if (framed) {
    V3 tn = add(mul(g.cprFrameT[i], 1.0 - blend), mul(g.cprFrameT[i + 1], blend));
    if (len(tn) < 0.5) tn = seg;
    tn = norm(tn);
    V3 fn = add(mul(g.cprFrameN[i], 1.0 - blend), mul(g.cprFrameN[i + 1], blend));
    fn = sub(fn, mul(tn, dot(fn, tn)));
    if (len(fn) < 1e-6) fn = g.cprFrameN[i];
    tangent = tn;
    nrm = norm(fn);
    bin = norm(cross(tn, nrm));
  } else {
    const double segLen = len(seg);
    tangent = segLen > 1e-9 ? norm(seg) : V3{1, 0, 0};
    V3 n = sub(g.cprN, mul(tangent, dot(g.cprN, tangent)));
    if (len(n) < 0.2) n = sub(g.cprU, mul(tangent, dot(g.cprU, tangent)));
    if (len(n) < 1e-6) n = cross(tangent, std::fabs(tangent.x) < 0.9 ? V3{1, 0, 0} : V3{0, 1, 0});
    nrm = norm(n);
    bin = norm(cross(tangent, nrm));
  }
}

inline RECT cprArea() {
  RECT area{0, 0, std::max(1, g.clientW), std::max(1, g.clientH)};
  return area;
}

inline RECT cprMainArea() {
  const RECT full = cprArea();
  if (!g.cprAnatomy) return full;
  const int fw = std::max(1L, full.right - full.left);
  const double frac = g.cprMode == 0 ? 0.44 : 0.52;
  const int splitX = full.left + std::max(120, static_cast<int>(fw * frac));
  RECT r{full.left, full.top, std::max<LONG>(full.left + 1, splitX - 2), full.bottom};
  return r;
}

inline RECT cprRefPanelRect(int idx) {
  const RECT full = cprArea();
  const RECT mainR = cprMainArea();
  const int rx0 = std::min<LONG>(full.right - 2, mainR.right + 4);
  const int ry0 = full.top;
  const int rw = std::max(2L, full.right - rx0);
  const int rh = std::max(2L, full.bottom - ry0);
  const int mx = rx0 + rw / 2;
  const int my = ry0 + rh / 2;
  if (idx == 0) return RECT{rx0, ry0, std::max<LONG>(rx0 + 1, mx - 1), std::max<LONG>(ry0 + 1, my - 1)};
  if (idx == 1) return RECT{std::min<LONG>(full.right - 1, mx + 1), ry0, full.right, std::max<LONG>(ry0 + 1, my - 1)};
  if (idx == 2) return RECT{rx0, std::min<LONG>(full.bottom - 1, my + 1), std::max<LONG>(rx0 + 1, mx - 1), full.bottom};
  return RECT{std::min<LONG>(full.right - 1, mx + 1), std::min<LONG>(full.bottom - 1, my + 1), full.right, full.bottom};
}

inline V3 cprSuperiorDir() {
  const pet::cpr::Vec3 s = pet::cpr::superiorDirection(g.rowDir, g.colDir, g.nrmDir);
  return V3{s.x, s.y, s.z};
}

// Полуширина выпрямленной полосы в пикселях: клинический FOV поперёк кривой.
inline int cprHalfWidthPx(double pixel) {
  return static_cast<int>(std::lround(g.cprFovMm * 0.5 / std::max(pixel, 1e-4)));
}

// Если кривая короче окна — центрируем полосу по вертикали.
inline int cprOffsetY(int ah, double pixel) {
  const double need = g.cprLengthMm / std::max(pixel, 1e-4);
  return need < ah ? static_cast<int>((ah - need) * 0.5) : 0;
}

// Масштаб CPR по умолчанию — 1:1 с вокселями.
inline double cprDefaultPixel() {
  return std::max(0.05, std::min({g.sx, g.sy, g.sz}));
}

// Ортонормированный базис плоскости проекции Π (изогнутый CPR): нормаль N
// выбирается перпендикулярно главной оси кривой (PCA), чтобы длинные
// вертикальные сосуды не схлопывались в «месиво» при клике из аксиального окна.
struct CprProj {
  V3 U{}, V{}, N{};
  bool ok = false;
};

inline CprProj cprProjection() {
  CprProj p;
  if (g.cprCurve.size() < 2) return p;
  std::vector<pet::cpr::Vec3> pts;
  pts.reserve(g.cprCurve.size());
  for (const V3& q : g.cprCurve) pts.push_back({q.x, q.y, q.z});
  const V3 sup = cprSuperiorDir();
  const V3 ap = g.startPlane[1].n;
  const V3 lr = g.startPlane[2].n;
  const pet::cpr::ProjectionBasis b = pet::cpr::computeProjectionBasis(
      pts, {g.cprU.x, g.cprU.y, g.cprU.z}, {g.cprN.x, g.cprN.y, g.cprN.z},
      {sup.x, sup.y, sup.z}, {ap.x, ap.y, ap.z}, {lr.x, lr.y, lr.z}, g.cprAngle);
  if (!b.ok) return p;
  p.U = {b.U.x, b.U.y, b.U.z};
  p.V = {b.V.x, b.V.y, b.V.z};
  p.N = {b.N.x, b.N.y, b.N.z};
  p.ok = true;
  return p;
}

// Вписать CPR в окно (клавиша F; также при появлении кривой и смене режима).
// Выпрямленный — длина кривой на всю высоту вида (1:1 по мм/px); изогнутый —
// проекция кривой по меньшей стороне кадра.
inline void cprFitView() {
  const RECT area = cprMainArea();
  const int aw = std::max(1L, area.right - area.left);
  const int ah = std::max(1L, area.bottom - area.top);
  if (g.cprMode == 1 && g.cprCurve.size() >= 2) {
    const CprProj pr = cprProjection();
    double umin = 1e30, umax = -1e30, vmin = 1e30, vmax = -1e30;
    for (const V3& q : g.cprCurve) {
      const double u = dot(q, pr.U), v = dot(q, pr.V);
      umin = std::min(umin, u);
      umax = std::max(umax, u);
      vmin = std::min(vmin, v);
      vmax = std::max(vmax, v);
    }
    const double wmm = std::max(1.0, umax - umin), hmm = std::max(1.0, vmax - vmin);
    g.cprPixel = std::clamp(std::max(wmm / std::max(1, aw - 16), hmm / std::max(1, ah - 16)),
                            0.01, 5.0);
  } else {
    g.cprPixel = pet::cpr::fitStraightenedPixel(g.cprLengthMm, g.cprFovMm, aw, ah);
  }
  g.cprPanX = 0.0;
  g.cprPanY = 0.0;
}

// Начальный вид для режима: выпрямленный — вписываем длину и поперечный FOV
// (~88% высоты, честный 1:1 по мм/px), изогнутый — вписываем проекцию сосуда.
inline void cprResetRefViews() {
  for (int i = 0; i < 4; ++i) {
    g.cprRefZoom[i] = 1.0;
    g.cprRefPanX[i] = 0.0;
    g.cprRefPanY[i] = 0.0;
  }
}

inline void cprResetView() {
  if (g.cprMode == 1) {
    cprFitView();
  } else {
    const RECT area = cprMainArea();
    const int aw = std::max(1L, area.right - area.left);
    const int ah = std::max(1L, area.bottom - area.top);
    g.cprPixel = pet::cpr::fitStraightenedPixel(g.cprLengthMm, g.cprFovMm, aw, ah);
    g.cprPanX = 0.0;
    g.cprPanY = 0.0;
  }
  cprResetRefViews();
}

// Поле карты Вороного с запасом вокруг окна (px): панорамирование в
// изогнутом режиме не пересобирает карту — окно просто сдвигается внутри
// поля. Карта строится для pan, запомненного в cprMapPanX/Y (центр поля —
// окно при этом pan), и годна, пока pan не ушёл дальше запаса.
inline constexpr int kCprMapPad = 192;
inline int cprMapShiftX() { return static_cast<int>(std::lround(g.cprPanX - g.cprMapPanX)); }
inline int cprMapShiftY() { return static_cast<int>(std::lround(g.cprPanY - g.cprMapPanY)); }
inline bool cprMapUsable(int aw, int ah) {
  return g.cprMapW == aw + 2 * kCprMapPad && g.cprMapH == ah + 2 * kCprMapPad &&
         g.cprMapNearest.size() ==
             static_cast<std::size_t>(g.cprMapW) * static_cast<std::size_t>(g.cprMapH);
}
inline bool cprMapFresh(int aw, int ah) {
  return cprMapUsable(aw, ah) && g.cprMapPixel == g.cprPixel && g.cprMapAngle == g.cprAngle &&
         g.cprMapEpoch == g.cprEpoch && std::abs(g.cprPanX - g.cprMapPanX) <= kCprMapPad &&
         std::abs(g.cprPanY - g.cprMapPanY) <= kCprMapPad;
}

// 1D distance transform (Felzenszwalb & Huttenlocher): нижняя огибающая
// парабол. f — квадраты расстояний (BIG — нет затравочной точки), d —
// результат, arg — индекс ближайшей затравочной позиции.
inline void cprEdt1d(const double* f, int n, double* d, int* arg, int* v, double* z) {
  int k = 0;
  v[0] = 0;
  z[0] = -1e30;
  z[1] = 1e30;
  for (int q = 1; q < n; ++q) {
    double s = ((f[q] + static_cast<double>(q) * q) - (f[v[k]] + static_cast<double>(v[k]) * v[k])) /
               (2.0 * (q - v[k]));
    while (s <= z[k]) {
      --k;
      s = ((f[q] + static_cast<double>(q) * q) - (f[v[k]] + static_cast<double>(v[k]) * v[k])) /
          (2.0 * (q - v[k]));
    }
    ++k;
    v[k] = q;
    z[k] = s;
    z[k + 1] = 1e30;
  }
  k = 0;
  for (int q = 0; q < n; ++q) {
    while (z[k + 1] < q) ++k;
    d[q] = static_cast<double>(q - v[k]) * (q - v[k]) + f[v[k]];
    arg[q] = v[k];
  }
}

// Карта ближайших точек 2D-проекции кривой: растеризуем проекцию, потом два
// линейных прохода distance transform — каждый пиксель получает индекс k
// ближайшей точки проекции (Voronoi map). O(W·H).
inline void buildCprMap(int aw, int ah) {
  const int pad = kCprMapPad;
  const int mw = aw + 2 * pad;
  const int mh = ah + 2 * pad;
  const std::size_t total = static_cast<std::size_t>(mw) * static_cast<std::size_t>(mh);
  g.cprMapNearest.assign(total, -1);
  g.cprMapW = mw;
  g.cprMapH = mh;
  g.cprMapPixel = g.cprPixel;
  g.cprMapAngle = g.cprAngle;
  g.cprMapPanX = g.cprPanX;
  g.cprMapPanY = g.cprPanY;
  g.cprMapEpoch = g.cprEpoch;
  ++g.cprMapBuilds;
  const CprProj pr = cprProjection();
  const std::size_t n = g.cprCurve.size();
  g.cprMapPx.assign(n, 0.0f);
  g.cprMapPy.assign(n, 0.0f);
  if (!pr.ok || n < 2) return;
  std::vector<double> cu(n), cv(n);
  double umin = 1e30, umax = -1e30, vmin = 1e30, vmax = -1e30;
  for (std::size_t k = 0; k < n; ++k) {
    cu[k] = dot(g.cprCurve[k], pr.U);
    cv[k] = dot(g.cprCurve[k], pr.V);
    umin = std::min(umin, cu[k]);
    umax = std::max(umax, cu[k]);
    vmin = std::min(vmin, cv[k]);
    vmax = std::max(vmax, cv[k]);
  }
  const double pixel = std::max(g.cprPixel, 1e-4);
  // Координаты карты = координаты окна при pan = cprMapPanX/Y, сдвинутые на pad.
  const double cx = aw * 0.5 + pad;
  const double cy = ah * 0.5 + pad;
  const double uc = (umin + umax) * 0.5, vc = (vmin + vmax) * 0.5;
  for (std::size_t k = 0; k < n; ++k) {
    g.cprMapPx[k] = static_cast<float>(cx + (cu[k] - uc) / pixel);
    g.cprMapPy[k] = static_cast<float>(cy + (cv[k] - vc) / pixel);
  }
  // Растеризация полилинии с шагом < 0.5 px: пиксель получает индекс k.
  auto put = [&](double fx, double fy, int k) {
    const int x = static_cast<int>(std::lround(fx));
    const int y = static_cast<int>(std::lround(fy));
    if (x < 0 || x >= mw || y < 0 || y >= mh) return;
    g.cprMapNearest[static_cast<std::size_t>(y) * mw + x] = k;
  };
  for (std::size_t k = 0; k + 1 < n; ++k) {
    const double x0 = g.cprMapPx[k], y0 = g.cprMapPy[k];
    const double x1 = g.cprMapPx[k + 1], y1 = g.cprMapPy[k + 1];
    const double dx = x1 - x0, dy = y1 - y0;
    const int steps = std::max(1, static_cast<int>(std::ceil(std::hypot(dx, dy) * 2.0)));
    for (int i = 0; i < steps; ++i) {
      const double t = static_cast<double>(i) / steps;
      put(x0 + dx * t, y0 + dy * t, static_cast<int>(k));
    }
  }
  put(g.cprMapPx[n - 1], g.cprMapPy[n - 1], static_cast<int>(n - 1));
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  // Два прохода separable distance transform: по столбцам (Y), затем по
  // строкам (X). Каждый пиксель получает индекс ближайшей точки кривой.
  // Проходы независимы по столбцам/строкам — считаем их в renderPool.
  const double BIG = 1e9;
  std::vector<double> colDist(total, BIG);
  std::vector<int> colSrc(total, -1);
  renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
    const int per = (mw + parts - 1) / parts;
    const int xa = t * per;
    const int xb = std::min(mw, xa + per);
    std::vector<double> f(mh), d(mh), z(mh + 1);
    std::vector<int> arg(mh), v(mh);
    for (int x = xa; x < xb; ++x) {
      for (int y = 0; y < mh; ++y) {
        f[y] = g.cprMapNearest[static_cast<std::size_t>(y) * mw + x] >= 0 ? 0.0 : BIG;
      }
      cprEdt1d(f.data(), mh, d.data(), arg.data(), v.data(), z.data());
      for (int y = 0; y < mh; ++y) {
        colDist[static_cast<std::size_t>(y) * mw + x] = d[y] < BIG ? d[y] : BIG;
        colSrc[static_cast<std::size_t>(y) * mw + x] = d[y] < BIG ? arg[y] : -1;
      }
    }
  });
  std::vector<int> out(total, -1);
  renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
    const int per = (mh + parts - 1) / parts;
    const int ya = t * per;
    const int yb = std::min(mh, ya + per);
    std::vector<double> f(mw), d(mw), z(mw + 1);
    std::vector<int> arg(mw), v(mw);
    for (int y = ya; y < yb; ++y) {
      for (int x = 0; x < mw; ++x) f[x] = colDist[static_cast<std::size_t>(y) * mw + x];
      cprEdt1d(f.data(), mw, d.data(), arg.data(), v.data(), z.data());
      for (int x = 0; x < mw; ++x) {
        const int x0 = arg[x];
        const int ys = colSrc[static_cast<std::size_t>(y) * mw + x0];
        if (ys >= 0) {
          out[static_cast<std::size_t>(y) * mw + x] =
              g.cprMapNearest[static_cast<std::size_t>(ys) * mw + x0];
        }
      }
    }
  });
  g.cprMapNearest.swap(out);

  // --- Непрерывная глубина вдоль нормали Π по каждому пикселю --------------
  // Для пикселя с ближайшей точкой k уточняем дугу проекции:
  //   s = cum[k] + <p − C2[k], t2[k]>,   глубина = <C(s), N>.
  // Глубину берём линейной интерполяцией по таблице <C[k], N> (без поиска
  // по кривой на каждый пиксель). На границах ячеек Вороного глубина
  // прыгает — поэтому карта глубины сглаживается (3 box-прохода ≈ Гаусс,
  // радиус 10 px); на самой кривой (расстояние ≤ 1 px) — точное значение,
  // плавный переход к сглаженному за ~8 px. Поле s остаётся точным.
  std::vector<double> t2u(n), t2v(n);
  for (std::size_t k = 0; k < n; ++k) {
    const std::size_t a = k > 0 ? k - 1 : k;
    const std::size_t b = k + 1 < n ? k + 1 : k;
    double du = cu[b] - cu[a], dv = cv[b] - cv[a];
    const double l = std::hypot(du, dv);
    if (l > 1e-9) {
      du /= l;
      dv /= l;
    } else {
      du = 1.0;
      dv = 0.0;
    }
    t2u[k] = du;
    t2v[k] = dv;
  }
  std::vector<float> depthTab(n);
  for (std::size_t k = 0; k < n; ++k) depthTab[k] = static_cast<float>(dot(g.cprCurve[k], pr.N));
  const double L = g.cprLengthMm;
  std::vector<float> sRaw(total, 0.0f), distPx(total, 0.0f), depthRaw(total, 0.0f);
  renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
    const int per = (mh + parts - 1) / parts;
    const int ya = t * per;
    const int yb = std::min(mh, ya + per);
    for (int y = ya; y < yb; ++y) {
      const double pv = vc + (y - cy) * pixel;
      const std::size_t rowBase = static_cast<std::size_t>(y) * mw;
      for (int x = 0; x < mw; ++x) {
        const std::size_t i = rowBase + static_cast<std::size_t>(x);
        const int k = g.cprMapNearest[i];
        if (k < 0) continue;
        const double pu = uc + (x - cx) * pixel;
        const double sv =
            std::clamp(g.cprCum[k] + (pu - cu[k]) * t2u[k] + (pv - cv[k]) * t2v[k], 0.0, L);
        sRaw[i] = static_cast<float>(sv);
        distPx[i] = static_cast<float>(std::hypot(x - g.cprMapPx[k], y - g.cprMapPy[k]));
        const std::size_t k2 = static_cast<std::size_t>(k) + 1 < n ? static_cast<std::size_t>(k) + 1
                                                                   : static_cast<std::size_t>(k);
        const double d0 = g.cprCum[k];
        const double d1 = g.cprCum[k2];
        const double bt = d1 > d0 ? std::clamp((sv - d0) / (d1 - d0), 0.0, 1.0) : 0.0;
        depthRaw[i] = static_cast<float>(depthTab[k] * (1.0 - bt) + depthTab[k2] * bt);
      }
    }
  });
  std::vector<float> depthBlur = depthRaw, tmpD(total);
  {
    const int r = 10;  // радиус box-ядра, px
    const double norm = 1.0 / (2 * r + 1);
    for (int pass = 0; pass < 3; ++pass) {
      renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
        const int per = (mh + parts - 1) / parts;
        const int ya = t * per;
        const int yb = std::min(mh, ya + per);
        for (int y = ya; y < yb; ++y) {
          const float* src = depthBlur.data() + static_cast<std::size_t>(y) * mw;
          float* dst = tmpD.data() + static_cast<std::size_t>(y) * mw;
          double acc = 0.0;
          for (int x = -r; x <= r; ++x) acc += src[std::clamp(x, 0, mw - 1)];
          for (int x = 0; x < mw; ++x) {
            dst[x] = static_cast<float>(acc * norm);
            acc += src[std::min(mw - 1, x + r + 1)] - src[std::max(0, x - r)];
          }
        }
      });
      depthBlur.swap(tmpD);
      renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
        const int per = (mw + parts - 1) / parts;
        const int xa = t * per;
        const int xb = std::min(mw, xa + per);
        for (int x = xa; x < xb; ++x) {
          double acc = 0.0;
          for (int y = -r; y <= r; ++y) {
            acc += depthBlur[static_cast<std::size_t>(std::clamp(y, 0, mh - 1)) * mw + x];
          }
          for (int y = 0; y < mh; ++y) {
            tmpD[static_cast<std::size_t>(y) * mw + x] = static_cast<float>(acc * norm);
            acc += depthBlur[static_cast<std::size_t>(std::min(mh - 1, y + r + 1)) * mw + x] -
                   depthBlur[static_cast<std::size_t>(std::max(0, y - r)) * mw + x];
          }
        }
      });
      depthBlur.swap(tmpD);
    }
  }
  g.cprMapS.assign(total, 0.0f);
  g.cprMapDepth.assign(total, 0.0f);
  for (std::size_t i = 0; i < total; ++i) {
    if (g.cprMapNearest[i] < 0) continue;
    g.cprMapS[i] = sRaw[i];
    const float w = std::clamp((distPx[i] - 1.0f) / 8.0f, 0.0f, 1.0f);
    const float ws = w * w * (3.0f - 2.0f * w);
    g.cprMapDepth[i] = depthRaw[i] * (1.0f - ws) + depthBlur[i] * ws;
  }
  g.cprMapUc = uc;
  g.cprMapVc = vc;
}

inline bool cprFresh(bool fast) {
  const Plane& p = g.cpr;
  const RECT area = cprMainArea();
  return p.rendered && p.w == area.right - area.left && p.h == area.bottom - area.top &&
         p.renderedFast == fast && g.cprRenderedEpoch == g.cprEpoch &&
         g.cprRenderedMode == g.cprMode && g.cprRenderedPanX == g.cprPanX &&
         g.cprRenderedPanY == g.cprPanY && g.cprRenderedPixel == g.cprPixel &&
         g.cprRenderedFov == g.cprFovMm && g.cprRenderedLength == g.cprLengthMm &&
         g.cprRenderedThickness == g.thickness && g.cprRenderedSlab == g.slabMode &&
         g.cprRenderedWw == g.ww && g.cprRenderedWl == g.wl && g.cprRenderedInvert == g.invert &&
         g.cprRenderedFusion == g.fusion && g.cprRenderedQuality == g.quality &&
         g.cprRenderedMeasures == g.measuresEpoch && g.cprRenderedAngle == g.cprAngle &&
         g.cprRenderedDepth == g.cprDepthOff && g.cprRenderedGuide == g.cprGuide;
}

inline void renderCpr(bool fast) {
  if (cprFresh(fast)) return;
  Plane& p = g.cpr;
  const RECT area = cprMainArea();
  const int aw = std::max(1L, area.right - area.left);
  const int ah = std::max(1L, area.bottom - area.top);
  p.w = aw;
  p.h = ah;
  const std::size_t need = static_cast<std::size_t>(aw) * static_cast<std::size_t>(ah) * 3;
  if (p.rgb.size() != need) p.rgb.assign(need, 0);
  else std::fill(p.rgb.begin(), p.rgb.end(), 0);
  p.dibStale = true;
  rebuildWindowLut(g.ww, g.wl);
  const auto& lut = windowLut();
  const double pixel = std::max(g.cprPixel, 1e-4);
  const double invx = 1.0 / g.sx, invy = 1.0 / g.sy, invz = 1.0 / g.sz;
  const double minSp = std::max(0.2, std::min({g.sx, g.sy, g.sz}));
  int samples = 1;
  if (g.thickness > minSp * 1.2) {
    samples = std::clamp(static_cast<int>(g.thickness / minSp) + 1, 2, 48);
    if (fast) samples = std::max(2, std::min(samples, 6));
  }
  const int ss = (g.quality == 2 && !fast) ? 2 : 1;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());

  auto sampleSlab = [&](const V3& q, const V3& slabAxis) -> float {
    if (samples <= 1) return sampleVoxel(q.x * invx, q.y * invy, q.z * invz, fast);
    float acc = 0.0f;
    float best = g.slabMode == 1 ? 1e30f : -1e30f;
    for (int i = 0; i < samples; ++i) {
      const double off = -g.thickness * 0.5 + g.thickness * i / (samples - 1);
      const float v = sampleVoxel((q.x + slabAxis.x * off) * invx, (q.y + slabAxis.y * off) * invy,
                                  (q.z + slabAxis.z * off) * invz, fast);
      acc += v;
      if (g.slabMode == 1) best = std::min(best, v);
      else best = std::max(best, v);
    }
    return g.slabMode == 2 ? acc / static_cast<float>(samples) : best;
  };
  auto put = [&](int x, int y, float value, const V3& q) {
    const std::uint8_t out =
        lut[static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(value)))];
    std::uint8_t* row = p.rgb.data() + (static_cast<std::size_t>(y) * aw + x) * 3;
    const double vx = q.x * invx, vy = q.y * invy, vz = q.z * invz;
    writeFusedPixel(row, out, vx, vy, vz);
    thresholdMaskColour(vx, vy, vz, row);
  };

  if (g.cprMode == 1 && g.cprCurve.size() >= 2) {
    // ----------------------------------------- Projected / Stretched (изогнутый)
    if (!cprMapFresh(aw, ah)) buildCprMap(aw, ah);
    const CprProj pr = cprProjection();
    if (pr.ok) {
      std::vector<pet::cpr::Vec3> pts;
      pts.reserve(g.cprCurve.size());
      for (const V3& q : g.cprCurve) pts.push_back({q.x, q.y, q.z});
      const auto pq = pet::cpr::evaluateProjectionQuality(
          pts, g.cprLengthMm, {pr.U.x, pr.U.y, pr.U.z}, {pr.V.x, pr.V.y, pr.V.z});
      g.cprProjHeavyOverlap = pq.heavyOverlap;
    } else {
      g.cprProjHeavyOverlap = false;
    }
    const int pad = kCprMapPad;
    const int mw = g.cprMapW;
    if (pr.ok && cprMapUsable(aw, ah) && g.cprMapDepth.size() == g.cprMapNearest.size() &&
        g.cprMapS.size() == g.cprMapNearest.size()) {
      const std::vector<int>& map = g.cprMapNearest;
      const std::vector<float>& depthMap = g.cprMapDepth;
      const double cxMap = aw * 0.5 + g.cprPanX, cyMap = ah * 0.5 + g.cprPanY;
      const int shiftX = cprMapShiftX(), shiftY = cprMapShiftY();
      const double depthOff = g.cprDepthOff;
      const bool simple = !g.fusion && g.measures.empty();
      // Всё в индексах вокселя: P = U·u + V·v + N·(глубина + сдвиг).
      const double nxV = pr.N.x * invx, nyV = pr.N.y * invy, nzV = pr.N.z * invz;
      const double suX = pr.U.x * invx * pixel, suY = pr.U.y * invy * pixel, suZ = pr.U.z * invz * pixel;
      const double svX = pr.V.x * invx * pixel, svY = pr.V.y * invy * pixel, svZ = pr.V.z * invz * pixel;
      const double bx0 = pr.U.x * invx * (g.cprMapUc - cxMap * pixel) +
                         pr.V.x * invx * (g.cprMapVc - cyMap * pixel);
      const double by0 = pr.U.y * invy * (g.cprMapUc - cxMap * pixel) +
                         pr.V.y * invy * (g.cprMapVc - cyMap * pixel);
      const double bz0 = pr.U.z * invz * (g.cprMapUc - cxMap * pixel) +
                         pr.V.z * invz * (g.cprMapVc - cyMap * pixel);
      // 2×2 подпикселя «чёткости»: ±0.25 px вдоль U и V (в вокселях).
      const double qux = suX * 0.25, quy = suY * 0.25, quz = suZ * 0.25;
      const double qvx = svX * 0.25, qvy = svY * 0.25, qvz = svZ * 0.25;
      auto slabAt = [&](double vx, double vy, double vz) -> float {
        if (samples <= 1) return sampleVoxel(vx, vy, vz, fast);
        float acc = 0.0f;
        float best = g.slabMode == 1 ? 1e30f : -1e30f;
        const double half = g.thickness * 0.5;
        for (int i = 0; i < samples; ++i) {
          const double off = -half + g.thickness * i / (samples - 1);
          const float v = sampleVoxel(vx + nxV * off, vy + nyV * off, vz + nzV * off, fast);
          acc += v;
          if (g.slabMode == 1) best = std::min(best, v);
          else best = std::max(best, v);
        }
        return g.slabMode == 2 ? acc / static_cast<float>(samples) : best;
      };
      renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
        const int per = (ah + parts - 1) / parts;
        const int ya = t * per;
        const int yb = std::min(ah, ya + per);
        for (int y = ya; y < yb; ++y) {
          const std::size_t mrow = static_cast<std::size_t>(y + pad - shiftY) * mw;
          std::uint8_t* row = p.rgb.data() + static_cast<std::size_t>(y) * aw * 3;
          const double rx = bx0 + svX * y, ry = by0 + svY * y, rz = bz0 + svZ * y;
          for (int x = 0; x < aw; ++x, row += 3) {
            const std::size_t mi = mrow + static_cast<std::size_t>(x + pad - shiftX);
            const int idx = map[mi];
            if (idx < 0) continue;
            const double d = static_cast<double>(depthMap[mi]) + depthOff;
            const double vx = rx + suX * x + nxV * d;
            const double vy = ry + suY * x + nyV * d;
            const double vz = rz + suZ * x + nzV * d;
            float value;
            if (ss > 1) {
              value = 0.25f * (slabAt(vx - qux - qvx, vy - quy - qvy, vz - quz - qvz) +
                               slabAt(vx + qux - qvx, vy + quy - qvy, vz + quz - qvz) +
                               slabAt(vx - qux + qvx, vy - quy + qvy, vz - quz + qvz) +
                               slabAt(vx + qux + qvx, vy + quy + qvy, vz + quz + qvz));
            } else {
              value = slabAt(vx, vy, vz);
            }
            const std::uint8_t out8 =
                lut[static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(value)))];
            if (simple) {
              row[0] = row[1] = row[2] = out8;
            } else {
              writeFusedPixel(row, out8, vx, vy, vz);
              thresholdMaskColour(vx, vy, vz, row);
            }
          }
        }
      });
    }
  } else {
    // ----------------------------------- Straightened (выпрямленный CPR)
    // Строки — вдоль кривой (сверху вниз), столбцы — поперёк неё.
    const int cx = aw / 2;
    const int halfW = cprHalfWidthPx(pixel);
    const int xa = std::max(0, cx - halfW);
    const int xb = std::min(aw, cx + halfW + 1);
    const int offY = cprOffsetY(ah, pixel);
    const double ca = std::cos(g.cprAngle);
    const double sa = std::sin(g.cprAngle);
    std::vector<V3> rpos(ah), rdir(ah), rslab(ah), rtan(ah);
    std::vector<char> valid(ah, 0);
    for (int y = 0; y < ah; ++y) {
      const double s = (y - offY + g.cprPanY) * pixel;
      if (s < 0.0 || s > g.cprLengthMm) continue;
      V3 point, tangent, fn, fb;
      cprSampleAt(s, point, tangent, fn, fb);
      rpos[y] = point;
      rtan[y] = tangent;
      rdir[y] = add(mul(fn, ca), mul(fb, sa));   // scanDir = N cosθ + B sinθ
      rslab[y] = sub(mul(fb, ca), mul(fn, sa));  // slabDir = B cosθ − N sinθ
      valid[y] = 1;
    }
    renderPool().run(static_cast<int>(threads), [&, xa, xb, cx, ah, pixel, ss](int t, int parts) {
      const int per = (ah + parts - 1) / parts;
      const int ys = t * per;
      const int ye = std::min(ah, ys + per);
      for (int y = ys; y < ye; ++y) {
        if (!valid[y]) continue;
        const V3 posY = rpos[y];
        const V3 dirY = rdir[y];
        const V3 slabY = rslab[y];
        const V3 tanY = rtan[y];
        for (int x = xa; x < xb; ++x) {
          const double tmm = (x - cx) * pixel;
          const V3 cpoint = add(posY, mul(dirY, tmm));
          float value;
          if (ss > 1) {
            const double q = 0.25 * pixel;
            value = 0.25f * (sampleSlab(add(cpoint, add(mul(tanY, -q), mul(dirY, -q))), slabY) +
                             sampleSlab(add(cpoint, add(mul(tanY, q), mul(dirY, -q))), slabY) +
                             sampleSlab(add(cpoint, add(mul(tanY, -q), mul(dirY, q))), slabY) +
                             sampleSlab(add(cpoint, add(mul(tanY, q), mul(dirY, q))), slabY));
          } else {
            value = sampleSlab(cpoint, slabY);
          }
          put(x, y, value, cpoint);
        }
      }
    });
    // Пунктир центральной линии (t = 0) поверх выпрямленного CPR (клавиша O / K).
    if (g.cprGuide && cx >= 0 && cx < aw) {
      for (int y = 0; y < ah; ++y) {
        if (!valid[y]) continue;
        if ((y % 12) >= 7) continue;
        std::uint8_t* q = p.rgb.data() + (static_cast<std::size_t>(y) * aw + cx) * 3;
        q[0] = static_cast<std::uint8_t>((q[0] + 120) / 2);
        q[1] = static_cast<std::uint8_t>((q[1] + 220) / 2);
        q[2] = static_cast<std::uint8_t>((q[2] + 255) / 2);
      }
    }
  }
  // Пунктир центральной линии поверх изогнутого CPR: полупрозрачный (50 %),
  // запекается в буфер кадра; клавиша O (и K) — скрыть/показать.
  if (g.cprMode == 1 && g.cprGuide && cprMapUsable(aw, ah) && g.cprMapPx.size() >= 2 &&
      g.cprMapPx.size() == g.cprMapPy.size()) {
    const double period = 12.0, dashOn = 7.0;
    const double gOffX = cprMapShiftX() - kCprMapPad, gOffY = cprMapShiftY() - kCprMapPad;
    double phase = 0.0;
    int lastX = -1, lastY = -1;  // узлы кривой через ~0.25 мм: один пиксель
                                 // мог попасться в нескольких сегментах
    const std::size_t gn = g.cprMapPx.size();
    for (std::size_t k = 0; k + 1 < gn; ++k) {
      const double x0 = g.cprMapPx[k] + gOffX, y0 = g.cprMapPy[k] + gOffY;
      const double x1 = g.cprMapPx[k + 1] + gOffX, y1 = g.cprMapPy[k + 1] + gOffY;
      const double dx = x1 - x0, dy = y1 - y0;
      const double segLen = std::hypot(dx, dy);
      const int steps = std::max(1, static_cast<int>(std::ceil(segLen)));
      for (int i = 0; i < steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        if (std::fmod(phase + t * segLen, period) >= dashOn) continue;
        const int x = static_cast<int>(std::lround(x0 + dx * t));
        const int y = static_cast<int>(std::lround(y0 + dy * t));
        if (x < 0 || x >= aw || y < 0 || y >= ah) continue;
        if (x == lastX && y == lastY) continue;
        lastX = x;
        lastY = y;
        std::uint8_t* q = p.rgb.data() + (static_cast<std::size_t>(y) * aw + x) * 3;
        q[0] = static_cast<std::uint8_t>((q[0] + 120) / 2);
        q[1] = static_cast<std::uint8_t>((q[1] + 220) / 2);
        q[2] = static_cast<std::uint8_t>((q[2] + 255) / 2);
      }
      phase = std::fmod(phase + segLen, period);
    }
  }
  p.rendered = true;
  p.renderedFast = fast;
  g.cprRenderedEpoch = g.cprEpoch;
  g.cprRenderedMode = g.cprMode;
  g.cprRenderedPanX = g.cprPanX;
  g.cprRenderedPanY = g.cprPanY;
  g.cprRenderedPixel = g.cprPixel;
  g.cprRenderedFov = g.cprFovMm;
  g.cprRenderedLength = g.cprLengthMm;
  g.cprRenderedThickness = g.thickness;
  g.cprRenderedSlab = g.slabMode;
  g.cprRenderedWw = g.ww;
  g.cprRenderedWl = g.wl;
  g.cprRenderedInvert = g.invert;
  g.cprRenderedFusion = g.fusion;
  g.cprRenderedQuality = g.quality;
  g.cprRenderedMeasures = g.measuresEpoch;
  g.cprRenderedAngle = g.cprAngle;
  g.cprRenderedDepth = g.cprDepthOff;
  g.cprRenderedGuide = g.cprGuide;
}

inline void blitCprImage(HDC dc, const RECT& area) {
  Plane& p = g.cpr;
  if (p.w <= 0 || p.h <= 0 || p.rgb.empty()) return;
  SaveDC(dc);
  IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
  if (ensurePlaneDib(p)) {
    if (p.dibStale) {
      for (int y = 0; y < p.h; ++y) {
        const std::uint8_t* src = p.rgb.data() + static_cast<std::size_t>(y) * p.w * 3;
        std::uint32_t* dst = p.dibBits + static_cast<std::size_t>(y) * p.w;
        for (int x = 0; x < p.w; ++x) {
          const std::uint8_t r = src[x * 3 + 0];
          const std::uint8_t g = src[x * 3 + 1];
          const std::uint8_t b = src[x * 3 + 2];
          dst[x] = static_cast<std::uint32_t>(b) | (static_cast<std::uint32_t>(g) << 8) |
                   (static_cast<std::uint32_t>(r) << 16);
        }
      }
      p.dibStale = false;
    }
    BitBlt(dc, area.left, area.top, p.w, p.h, p.dibDc, 0, 0, SRCCOPY);
  }
  RestoreDC(dc, -1);
}

// Точный пересчёт экранного пикселя CPR (px, py) -> 3D-точка в мм объёма.
inline bool cprScreenToMm(int sx, int sy, V3& outMm, double* outS = nullptr, double* outT = nullptr) {
  if (!g.cprVisible || g.cprCurve.size() < 2 || g.cprLengthMm <= 0.0) return false;
  const RECT area = cprMainArea();
  const int aw = std::max(1L, area.right - area.left);
  const int ah = std::max(1L, area.bottom - area.top);
  if (sx < area.left || sx >= area.right || sy < area.top || sy >= area.bottom) return false;
  const double pixel = std::max(g.cprPixel, 1e-4);
  if (g.cprMode == 1) {
    const int hx = sx - area.left;
    const int hy = sy - area.top;
    const int pad = kCprMapPad;
    const CprProj pr = cprProjection();
    if (!pr.ok || !cprMapUsable(aw, ah) || g.cprMapDepth.size() != g.cprMapNearest.size() ||
        g.cprMapS.size() != g.cprMapNearest.size()) return false;
    const int mx = hx + pad - cprMapShiftX();
    const int my = hy + pad - cprMapShiftY();
    if (mx < 0 || mx >= g.cprMapW || my < 0 || my >= g.cprMapH) return false;
    const std::size_t mi = static_cast<std::size_t>(my) * g.cprMapW + static_cast<std::size_t>(mx);
    const int idx = g.cprMapNearest[mi];
    if (idx < 0 || idx >= static_cast<int>(g.cprMapPx.size())) return false;
    const double cxMap = aw * 0.5 + g.cprPanX;
    const double cyMap = ah * 0.5 + g.cprPanY;
    const double u = g.cprMapUc + (hx - cxMap) * pixel;
    const double v = g.cprMapVc + (hy - cyMap) * pixel;
    const double d = static_cast<double>(g.cprMapDepth[mi]) + g.cprDepthOff;
    outMm = add(add(mul(pr.U, u), mul(pr.V, v)), mul(pr.N, d));
    if (outS) *outS = g.cprMapS[mi];
    if (outT) {
      *outT = std::hypot((hx + pad) - g.cprMapPx[static_cast<std::size_t>(idx)],
                         (hy + pad) - g.cprMapPy[static_cast<std::size_t>(idx)]) * pixel;
    }
    return true;
  } else {
    const int offY = cprOffsetY(ah, pixel);
    const double s = (sy - area.top - offY + g.cprPanY) * pixel;
    const double t = (sx - area.left - aw * 0.5) * pixel;
    if (s < 0.0 || s > g.cprLengthMm || std::fabs(t) > g.cprFovMm * 0.5) return false;
    V3 pt, tan, fn, fb;
    cprSampleAt(s, pt, tan, fn, fb);
    const V3 scanDir = add(mul(fn, std::cos(g.cprAngle)), mul(fb, std::sin(g.cprAngle)));
    outMm = add(pt, mul(scanDir, t));
    if (outS) *outS = s;
    if (outT) *outT = t;
    return true;
  }
}

inline void clampCenter(V3& c);
inline void publishCursor();

inline void cprSetCursorFromPoint(V3 mm, double s, double t, bool syncMain) {
  clampCenter(mm);
  g.cprCursorMm = mm;
  g.cprCursorS = std::clamp(s, 0.0, g.cprLengthMm);
  g.cprCursorT = t;
  g.cprCursorValid = true;
  g.center = mm;
  if (syncMain) publishCursor();
}

inline void cprInitCursorDefault(bool syncMain) {
  if (g.cprCurve.size() < 2 || g.cprLengthMm <= 0.0) return;
  const double sMid = g.cprLengthMm * 0.5;
  V3 pt, tan, fn, fb;
  cprSampleAt(sMid, pt, tan, fn, fb);
  cprSetCursorFromPoint(pt, sMid, 0.0, syncMain);
}

inline int hitCprRefPanel(int x, int y) {
  if (!g.cprVisible || !g.cprAnatomy) return -1;
  for (int idx = 0; idx < 4; ++idx) {
    const RECT r = cprRefPanelRect(idx);
    if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return idx;
  }
  return -1;
}

inline bool cprRefScreenToMm(int idx, int sx, int sy, V3& outMm) {
  if (idx < 0 || idx >= 4 || !g.cprVisible || !g.cprAnatomy) return false;
  const Plane& p = g.cprRef[idx];
  const RECT r = cprRefPanelRect(idx);
  if (p.w <= 0 || p.h <= 0 || p.renderedMm <= 0.0) return false;
  const double dx = (sx - (r.left + p.w * 0.5)) * p.renderedMm;
  const double dy = (sy - (r.top + p.h * 0.5)) * p.renderedMm;
  outMm = add(p.renderedBase, add(mul(p.renderedU, dx), mul(p.renderedV, dy)));
  clampCenter(outMm);
  return true;
}

// Рендер 4 синхронных панелей анатомии справа от CPR (Q / F3):
//   0 — Аксиальный, 1 — Корональный, 2 — Сагиттальный, 3 — Поперечное сечение ⊥ T(s).
inline void renderCprRefPanes(bool fast) {
  if (!g.cprAnatomy || !g.cprVisible) return;
  if (!g.cprCursorValid) cprInitCursorDefault(false);
  if (!g.cprCursorValid) return;

  rebuildWindowLut(g.ww, g.wl);
  const auto& lut = windowLut();
  const double invx = 1.0 / std::max(g.sx, 1e-6);
  const double invy = 1.0 / std::max(g.sy, 1e-6);
  const double invz = 1.0 / std::max(g.sz, 1e-6);
  const V3 volCenter{(g.nx - 1) * g.sx * 0.5, (g.ny - 1) * g.sy * 0.5, (g.nz - 1) * g.sz * 0.5};
  const double fullExtent = extentMm();

  V3 cPt, cTan, cN, cB;
  cprSampleAt(g.cprCursorS, cPt, cTan, cN, cB);
  const V3 crossU = add(mul(cN, std::cos(g.cprAngle)), mul(cB, std::sin(g.cprAngle)));
  const V3 crossV = sub(mul(cB, std::cos(g.cprAngle)), mul(cN, std::sin(g.cprAngle)));

  const unsigned threads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));

  for (int idx = 0; idx < 4; ++idx) {
    Plane& p = g.cprRef[idx];
    const RECT r = cprRefPanelRect(idx);
    const int pw = std::max(1L, r.right - r.left);
    const int ph = std::max(1L, r.bottom - r.top);
    p.area = r;

    V3 u, v, n, base;
    double baseFovMm;
    if (idx < 3) {
      u = g.startPlane[idx].u;
      v = g.startPlane[idx].v;
      n = g.startPlane[idx].n;
      const V3 diff = sub(g.cprCursorMm, volCenter);
      base = add(volCenter, mul(n, dot(diff, n)));
      baseFovMm = fullExtent;
    } else {
      u = crossU;
      v = crossV;
      n = cTan;
      base = cPt;
      baseFovMm = 36.0;
    }
    const double zoom = std::clamp(g.cprRefZoom[idx], 0.5, 16.0);
    const double fovMm = baseFovMm / zoom;
    base = add(base, add(mul(u, g.cprRefPanX[idx]), mul(v, g.cprRefPanY[idx])));
    const double mmPx = fovMm / static_cast<double>(std::max(1, std::min(pw, ph)));

    const bool fresh = p.rendered && p.w == pw && p.h == ph && p.renderedFast == fast &&
                       sameV(p.renderedBase, base) && sameV(p.renderedU, u) &&
                       sameV(p.renderedV, v) && p.renderedMm == mmPx &&
                       p.renderedWw == g.ww && p.renderedWl == g.wl &&
                       p.renderedInvert == g.invert && p.renderedFusion == g.fusion;
    if (fresh) continue;

    p.w = pw;
    p.h = ph;
    p.u = u;
    p.v = v;
    p.n = n;
    p.anchor = base;
    const std::size_t need = static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph) * 3;
    if (p.rgb.size() != need) p.rgb.resize(need);
    p.dibStale = true;

    const double cx = pw * 0.5;
    const double cy = ph * 0.5;
    const double ux = u.x * invx * mmPx, uy = u.y * invy * mmPx, uz = u.z * invz * mmPx;
    const double vx = v.x * invx * mmPx, vy = v.y * invy * mmPx, vz = v.z * invz * mmPx;
    const double bx0 = base.x * invx - ux * cx - vx * cy;
    const double by0 = base.y * invy - uy * cx - vy * cy;
    const double bz0 = base.z * invz - uz * cx - vz * cy;

    renderPool().run(static_cast<int>(threads), [&](int t, int parts) {
      const int per = (ph + parts - 1) / parts;
      const int ya = t * per;
      const int yb = std::min(ph, ya + per);
      for (int y = ya; y < yb; ++y) {
        std::uint8_t* row = p.rgb.data() + static_cast<std::size_t>(y) * pw * 3;
        double qx = bx0 + vx * y;
        double qy = by0 + vy * y;
        double qz = bz0 + vz * y;
        for (int x = 0; x < pw; ++x, row += 3, qx += ux, qy += uy, qz += uz) {
          if (qx < -0.5 || qx > g.nx - 0.5 || qy < -0.5 || qy > g.ny - 0.5 || qz < -0.5 ||
              qz > g.nz - 0.5) {
            row[0] = row[1] = row[2] = 0;
            continue;
          }
          const float val = sampleVoxel(qx, qy, qz, fast);
          const std::uint8_t out8 =
              lut[static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(val)))];
          if (!g.fusion) {
            row[0] = row[1] = row[2] = out8;
          } else {
            writeFusedPixel(row, out8, qx, qy, qz);
          }
        }
      }
    });

    p.rendered = true;
    p.renderedFast = fast;
    p.renderedBase = base;
    p.renderedU = u;
    p.renderedV = v;
    p.renderedN = n;
    p.renderedMm = mmPx;
    p.renderedWw = g.ww;
    p.renderedWl = g.wl;
    p.renderedInvert = g.invert;
    p.renderedFusion = g.fusion;
  }
}

inline bool cprMainScreenToPhys(int sx, int sy, double& outX, double& outY) {
  if (!g.cprVisible || g.cprCurve.size() < 2 || g.cprLengthMm <= 0.0) return false;
  const RECT area = cprMainArea();
  const int aw = std::max(1L, area.right - area.left);
  const int ah = std::max(1L, area.bottom - area.top);
  const double pixel = std::max(g.cprPixel, 1e-4);
  if (g.cprMode == 1) {
    outX = g.cprMapUc + (sx - area.left - (aw * 0.5 + g.cprPanX)) * pixel;
    outY = g.cprMapVc + (sy - area.top - (ah * 0.5 + g.cprPanY)) * pixel;
  } else {
    const int offY = cprOffsetY(ah, pixel);
    outX = (sx - (area.left + aw * 0.5)) * pixel;
    outY = (sy - area.top - offY + g.cprPanY) * pixel;
  }
  return true;
}

inline POINT cprMainPhysToScreen(double px, double py) {
  const RECT area = cprMainArea();
  const int aw = std::max(1L, area.right - area.left);
  const int ah = std::max(1L, area.bottom - area.top);
  const double pixel = std::max(g.cprPixel, 1e-4);
  if (g.cprMode == 1) {
    const double sx = area.left + aw * 0.5 + g.cprPanX + (px - g.cprMapUc) / pixel;
    const double sy = area.top + ah * 0.5 + g.cprPanY + (py - g.cprMapVc) / pixel;
    return POINT{static_cast<LONG>(std::lround(sx)), static_cast<LONG>(std::lround(sy))};
  }
  const int offY = cprOffsetY(ah, pixel);
  const double sx = area.left + aw * 0.5 + px / pixel;
  const double sy = area.top + offY - g.cprPanY + py / pixel;
  return POINT{static_cast<LONG>(std::lround(sx)), static_cast<LONG>(std::lround(sy))};
}

inline void computeCprMeasureRoi(CprMeasure& m) {
  m.roiValid = false;
  m.roiMean = m.roiMax = m.roiSd = 0.0;
  m.roiAreaMm2 = 0.0;
  if (m.kind != 2 || g.voxels.empty()) return;

  if (m.target >= 0) {
    const double rx = std::fabs(dot(sub(m.b3, m.a3), m.u)) * 0.5;
    const double ry = std::fabs(dot(sub(m.b3, m.a3), m.v)) * 0.5;
    m.roiAreaMm2 = 3.141592653589793 * rx * ry;
    if (rx < 1e-3 || ry < 1e-3) return;
    const V3 centre = mul(add(m.a3, m.b3), 0.5);
    const double step = std::max(0.2, std::min({g.sx, g.sy, g.sz}) * 0.5);
    double sum = 0.0, sumsq = 0.0, maxv = -1e30;
    long long count = 0;
    auto take = [&](double du, double dv) {
      const V3 c = add(centre, add(mul(m.u, du), mul(m.v, dv)));
      const double vx = c.x / g.sx, vy = c.y / g.sy, vz = c.z / g.sz;
      if (vx < -0.5 || vy < -0.5 || vz < -0.5 || vx > g.nx - 0.5 || vy > g.ny - 0.5 ||
          vz > g.nz - 0.5) return;
      const double val = static_cast<double>(sampleVoxel(vx, vy, vz, false));
      ++count;
      sum += val;
      sumsq += val * val;
      if (val > maxv) maxv = val;
    };
    for (double du = -rx + step * 0.5; du < rx; du += step) {
      for (double dv = -ry + step * 0.5; dv < ry; dv += step) {
        if ((du * du) / (rx * rx) + (dv * dv) / (ry * ry) > 1.0) continue;
        take(du, dv);
      }
    }
    if (count == 0) take(0.0, 0.0);
    if (count == 0) return;
    const double mean = sum / static_cast<double>(count);
    m.roiValid = true;
    m.roiMean = mean;
    m.roiMax = maxv;
    m.roiSd = std::sqrt(std::max(0.0, sumsq / static_cast<double>(count) - mean * mean));
    return;
  }

  // Main CPR pane ellipse ROI
  const double rx = std::fabs(m.bx - m.ax) * 0.5;
  const double ry = std::fabs(m.by - m.ay) * 0.5;
  m.roiAreaMm2 = 3.141592653589793 * rx * ry;
  if (rx < 1e-3 || ry < 1e-3) return;
  const double cx = 0.5 * (m.ax + m.bx);
  const double cy = 0.5 * (m.ay + m.by);
  const double step = std::max(0.3, std::min({g.sx, g.sy, g.sz}) * 0.6);
  double sum = 0.0, sumsq = 0.0, maxv = -1e30;
  long long count = 0;
  for (double dx = -rx + step * 0.5; dx < rx; dx += step) {
    for (double dy = -ry + step * 0.5; dy < ry; dy += step) {
      if ((dx * dx) / (rx * rx) + (dy * dy) / (ry * ry) > 1.0) continue;
      V3 mm{};
      bool okPt = false;
      if (m.cprMode == 0) {
        const double t = cx + dx;
        const double s = cy + dy;
        if (s >= 0.0 && s <= g.cprLengthMm) {
          V3 pt, tan, fn, fb;
          cprSampleAt(s, pt, tan, fn, fb);
          const V3 scanDir = add(mul(fn, std::cos(g.cprAngle)), mul(fb, std::sin(g.cprAngle)));
          mm = add(pt, mul(scanDir, t));
          okPt = true;
        }
      } else {
        const POINT sp = cprMainPhysToScreen(cx + dx, cy + dy);
        okPt = cprScreenToMm(sp.x, sp.y, mm);
      }
      if (!okPt) continue;
      const double vx = mm.x / g.sx, vy = mm.y / g.sy, vz = mm.z / g.sz;
      if (vx < -0.5 || vy < -0.5 || vz < -0.5 || vx > g.nx - 0.5 || vy > g.ny - 0.5 ||
          vz > g.nz - 0.5) continue;
      const double val = static_cast<double>(sampleVoxel(vx, vy, vz, false));
      ++count;
      sum += val;
      sumsq += val * val;
      if (val > maxv) maxv = val;
    }
  }
  if (count == 0) return;
  const double mean = sum / static_cast<double>(count);
  m.roiValid = true;
  m.roiMean = mean;
  m.roiMax = maxv;
  m.roiSd = std::sqrt(std::max(0.0, sumsq / static_cast<double>(count) - mean * mean));
}

inline void drawSingleCprMeasure(HDC dc, const CprMeasure& m, const RECT& clipR,
                                 std::function<POINT(const CprMeasure&, bool)> getEndpoints,
                                 std::function<POINT(double, double)> projEllipsePt) {
  const POINT a = getEndpoints(m, false);
  const POINT b = getEndpoints(m, true);
  HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 215, 75));
  HGDIOBJ oldPen = SelectObject(dc, pen);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  wchar_t text[160] = {};
  if (m.kind == 1) {
    MoveToEx(dc, a.x, a.y, nullptr);
    LineTo(dc, b.x, b.y);
    // Crisp perpendicular endpoint ticks
    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);
    const double dl = std::hypot(dx, dy);
    if (dl > 2.0) {
      const double nx = -dy / dl * 4.0;
      const double ny = dx / dl * 4.0;
      MoveToEx(dc, static_cast<int>(std::lround(a.x - nx)), static_cast<int>(std::lround(a.y - ny)), nullptr);
      LineTo(dc, static_cast<int>(std::lround(a.x + nx)), static_cast<int>(std::lround(a.y + ny)));
      MoveToEx(dc, static_cast<int>(std::lround(b.x - nx)), static_cast<int>(std::lround(b.y - ny)), nullptr);
      LineTo(dc, static_cast<int>(std::lround(b.x + nx)), static_cast<int>(std::lround(b.y + ny)));
    }
    const double distMm = m.target < 0 ? std::hypot(m.bx - m.ax, m.by - m.ay) : len(sub(m.b3, m.a3));
    swprintf(text, 160, L"%.1f мм", distMm);
  } else if (m.kind == 2) {
    constexpr int kSeg = 48;
    std::array<POINT, kSeg + 1> pts{};
    for (int i = 0; i <= kSeg; ++i) {
      const double ang = 2.0 * 3.141592653589793 * i / kSeg;
      pts[static_cast<std::size_t>(i)] = projEllipsePt(std::cos(ang), std::sin(ang));
    }
    Polyline(dc, pts.data(), kSeg + 1);
    const double area = m.roiAreaMm2 > 0.0
                            ? m.roiAreaMm2
                            : (m.target < 0
                                   ? 3.141592653589793 * std::fabs(m.bx - m.ax) * 0.5 * std::fabs(m.by - m.ay) * 0.5
                                   : 3.141592653589793 * std::fabs(dot(sub(m.b3, m.a3), m.u)) * 0.5 *
                                         std::fabs(dot(sub(m.b3, m.a3), m.v)) * 0.5);
    if (m.roiValid) {
      swprintf(text, 160, L"ср %.0f · макс %.0f · SD %.1f · %.1f мм²",
               m.roiMean, m.roiMax, m.roiSd, area);
    } else {
      swprintf(text, 160, L"%.1f мм²", area);
    }
  }
  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(pen);

  if (text[0]) {
    SIZE sz{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(wcslen(text)), &sz);
    int tx = std::max(a.x, b.x) + 6;
    int ty = std::min(a.y, b.y) - 4;
    if (tx + sz.cx + 8 > clipR.right) tx = std::max<int>(clipR.left + 4, std::min(a.x, b.x) - sz.cx - 10);
    if (ty < clipR.top + 4) ty = clipR.top + 4;
    if (ty + sz.cy + 4 > clipR.bottom) ty = std::max<int>(clipR.top + 4, clipR.bottom - sz.cy - 6);
    RECT bg{tx - 4, ty - 2, tx + sz.cx + 4, ty + sz.cy + 2};
    ui_tokens::drawRoundedBox(dc, bg, 4, ui_tokens::kSurfaceHudPill, ui_tokens::kBorderSubtle, 1);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 225, 110));
    TextOutW(dc, tx, ty, text, static_cast<int>(wcslen(text)));
  }
}

inline void drawCprMainMeasures(HDC dc, const RECT& area) {
  SaveDC(dc);
  IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
  auto renderOne = [&](const CprMeasure& m) {
    if (m.target != -1 || m.cprMode != g.cprMode) return;
    const double cx = 0.5 * (m.ax + m.bx);
    const double cy = 0.5 * (m.ay + m.by);
    const double rx = std::fabs(m.bx - m.ax) * 0.5;
    const double ry = std::fabs(m.by - m.ay) * 0.5;
    drawSingleCprMeasure(
        dc, m, area,
        [](const CprMeasure& cm, bool isB) {
          return cprMainPhysToScreen(isB ? cm.bx : cm.ax, isB ? cm.by : cm.ay);
        },
        [&](double ca, double sa) { return cprMainPhysToScreen(cx + rx * ca, cy + ry * sa); });
  };
  for (const CprMeasure& m : g.cprMeasures) renderOne(m);
  if (g.cprDrafting && g.cprDraft.target == -1) renderOne(g.cprDraft);
  RestoreDC(dc, -1);
}

inline void drawCprRefPanes(HDC dc) {
  if (!g.cprAnatomy || !g.cprVisible) return;
  static const wchar_t* kNames[4] = {
      L"Аксиальный", L"Корональный", L"Сагиттальный", L"Сечение ⊥ (36 мм)"};

  for (int idx = 0; idx < 4; ++idx) {
    Plane& p = g.cprRef[idx];
    const RECT r = cprRefPanelRect(idx);
    if (p.w <= 0 || p.h <= 0 || p.rgb.empty()) continue;

    SaveDC(dc);
    IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
    if (ensurePlaneDib(p)) {
      if (p.dibStale) {
        for (int y = 0; y < p.h; ++y) {
          const std::uint8_t* src = p.rgb.data() + static_cast<std::size_t>(y) * p.w * 3;
          std::uint32_t* dst = p.dibBits + static_cast<std::size_t>(y) * p.w;
          for (int x = 0; x < p.w; ++x) {
            dst[x] = static_cast<std::uint32_t>(src[x * 3 + 2]) |
                     (static_cast<std::uint32_t>(src[x * 3 + 1]) << 8) |
                     (static_cast<std::uint32_t>(src[x * 3 + 0]) << 16);
          }
        }
        p.dibStale = false;
      }
      BitBlt(dc, r.left, r.top, p.w, p.h, p.dibDc, 0, 0, SRCCOPY);
    }

    const double invMm = 1.0 / std::max(p.renderedMm, 1e-6);
    const double cx = r.left + p.w * 0.5;
    const double cy = r.top + p.h * 0.5;
    auto projPt = [&](V3 pt) -> POINT {
      const V3 d = sub(pt, p.renderedBase);
      return POINT{static_cast<LONG>(std::lround(cx + dot(d, p.renderedU) * invMm)),
                   static_cast<LONG>(std::lround(cy + dot(d, p.renderedV) * invMm))};
    };

    if (idx < 3 && g.cprCurve.size() >= 2) {
      HPEN curvePen = CreatePen(PS_SOLID, 1, RGB(70, 185, 235));
      HGDIOBJ oldPen = SelectObject(dc, curvePen);
      const std::size_t step = std::max<std::size_t>(1, g.cprCurve.size() / 160);
      POINT prev = projPt(g.cprCurve.front());
      MoveToEx(dc, prev.x, prev.y, nullptr);
      for (std::size_t i = step; i < g.cprCurve.size(); i += step) {
        const POINT cur = projPt(g.cprCurve[i]);
        LineTo(dc, cur.x, cur.y);
      }
      const POINT lastPt = projPt(g.cprCurve.back());
      LineTo(dc, lastPt.x, lastPt.y);
      SelectObject(dc, oldPen);
      DeleteObject(curvePen);
    } else if (idx == 3) {
      V3 cPt, cTan, cN, cB;
      cprSampleAt(g.cprCursorS, cPt, cTan, cN, cB);
      const POINT cp0 = projPt(cPt);
      HPEN cPen = CreatePen(PS_SOLID, 1, RGB(70, 185, 235));
      HGDIOBJ oldPen = SelectObject(dc, cPen);
      HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
      Ellipse(dc, cp0.x - 4, cp0.y - 4, cp0.x + 5, cp0.y + 5);
      SelectObject(dc, oldBrush);
      SelectObject(dc, oldPen);
      DeleteObject(cPen);
    }

    if (g.cprCursorValid) {
      const POINT cp = projPt(g.cprCursorMm);
      HPEN crossPen = CreatePen(PS_SOLID, 1, RGB(255, 220, 60));
      HGDIOBJ oldPen = SelectObject(dc, crossPen);
      const int gap = 7;
      MoveToEx(dc, r.left, cp.y, nullptr);
      LineTo(dc, cp.x - gap, cp.y);
      MoveToEx(dc, cp.x + gap, cp.y, nullptr);
      LineTo(dc, r.right, cp.y);
      MoveToEx(dc, cp.x, r.top, nullptr);
      LineTo(dc, cp.x, cp.y - gap);
      MoveToEx(dc, cp.x, cp.y + gap, nullptr);
      LineTo(dc, cp.x, r.bottom);
      SelectObject(dc, oldPen);
      DeleteObject(crossPen);
    }

    auto renderRefMeasure = [&](const CprMeasure& m, bool isDraft) {
      if (m.target != idx) return;
      if (!isDraft) {
        if (idx < 3) {
          const double sliceDist = std::fabs(dot(sub(p.renderedBase, m.a3), p.renderedN));
          const double tol = std::max(2.0, std::max({g.sx, g.sy, g.sz}) * 1.5);
          if (sliceDist > tol) return;
        } else {
          if (std::fabs(g.cprCursorS - m.crossS) > 2.0) return;
        }
      }
      const V3 centre = mul(add(m.a3, m.b3), 0.5);
      const double rx = std::fabs(dot(sub(m.b3, m.a3), m.u)) * 0.5;
      const double ry = std::fabs(dot(sub(m.b3, m.a3), m.v)) * 0.5;
      drawSingleCprMeasure(
          dc, m, r,
          [&](const CprMeasure& cm, bool isB) { return projPt(isB ? cm.b3 : cm.a3); },
          [&](double ca, double sa) {
            return projPt(add(centre, add(mul(m.u, rx * ca), mul(m.v, ry * sa))));
          });
    };
    for (const CprMeasure& m : g.cprMeasures) renderRefMeasure(m, false);
    if (g.cprDrafting && g.cprDraft.target == idx) renderRefMeasure(g.cprDraft, true);

    const COLORREF brdCol = (g.cprActiveRef == idx) ? ui_tokens::kAccent : ui_tokens::kBorderPaneGrid;
    HPEN borderPen = CreatePen(PS_SOLID, 1, brdCol);
    HGDIOBJ oldPen = SelectObject(dc, borderPen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(borderPen);

    wchar_t lbl[64];
    const double z = std::clamp(g.cprRefZoom[idx], 0.5, 16.0);
    if (idx == 3) {
      swprintf(lbl, 64, L"Сечение ⊥ (%.0f мм)", 36.0 / z);
    } else if (std::abs(z - 1.0) > 0.04) {
      swprintf(lbl, 64, L"%ls · %.1f×", kNames[idx], z);
    } else {
      swprintf(lbl, 64, L"%ls", kNames[idx]);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(230, 230, 230));
    TextOutW(dc, r.left + 6, r.top + 5, lbl, static_cast<int>(wcslen(lbl)));

    RestoreDC(dc, -1);
  }
}

// Гладкая кривая по длине дуги (Catmull–Rom, равномерный шаг 0.25 мм) и
// Rotation-Minimizing кадр двойного отражения (Wang et al. 2008) со
// сглаженными касательными — без флипов и бокового дрожания нормалей.
inline void buildCprCurve() {
  g.cprCurve.clear();
  g.cprCum.clear();
  g.cprFrameT.clear();
  g.cprFrameN.clear();
  g.cprFrameB.clear();
  g.cprLengthMm = 0.0;

  std::vector<pet::cpr::Vec3> pts;
  pts.reserve(g.cprPts.size());
  for (const V3& q : g.cprPts) pts.push_back({q.x, q.y, q.z});
  const V3 sup = cprSuperiorDir();
  pet::cpr::orientControlPointsSuperiorFirst(pts, {sup.x, sup.y, sup.z}, g.cprFlipped);

  const pet::cpr::CurveFrame cf = pet::cpr::buildCurveAndFrames(
      pts, {g.cprU.x, g.cprU.y, g.cprU.z}, {g.cprV.x, g.cprV.y, g.cprV.z},
      {g.cprN.x, g.cprN.y, g.cprN.z}, 0.25);

  const std::size_t n = cf.curve.size();
  g.cprCurve.reserve(n);
  g.cprFrameT.reserve(n);
  g.cprFrameN.reserve(n);
  g.cprFrameB.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    g.cprCurve.push_back({cf.curve[i].x, cf.curve[i].y, cf.curve[i].z});
    g.cprFrameT.push_back({cf.frameT[i].x, cf.frameT[i].y, cf.frameT[i].z});
    g.cprFrameN.push_back({cf.frameN[i].x, cf.frameN[i].y, cf.frameN[i].z});
    g.cprFrameB.push_back({cf.frameB[i].x, cf.frameB[i].y, cf.frameB[i].z});
  }
  g.cprCum = cf.cum;
  g.cprLengthMm = cf.lengthMm;
}

inline void finishCprCurve(bool keepAutoTrack = false) {
  if (g.cprPts.size() < 2) {
    if (!keepAutoTrack) {
      resetDraftState();
      g.tool = 0;
    }
    g.dirty = true;
    return;
  }
  buildCprCurve();
  if (g.cprCurve.size() < 2 || g.cprLengthMm <= 0.0) {
    if (!keepAutoTrack) {
      resetDraftState();
      g.tool = 0;
    }
    g.dirty = true;
    return;
  }
  g.cprFlipped = false;
  g.cprCursorLocked = false;
  g.cprCursorValid = false;
  g.cprProjHeavyOverlap = false;
  g.cprAngle = 0.0;
  g.cprAngleStraight = 0.0;
  g.cprAngleProj = 0.0;
  g.cprFovMm = pet::cpr::defaultStraightenedFovMm(g.cprLengthMm);
  g.cprDepthOff = 0.0;
  g.cprPanX = 0.0;
  g.cprPanY = 0.0;
  g.cprVisible = true;
  if (keepAutoTrack) g.cprStenosisVisible = true;
  cprResetView();
  cprInitCursorDefault(false);
  ++g.cprEpoch;
  if (!keepAutoTrack) {
    resetDraftState();
    g.tool = 0;
  }
  g.dirty = true;
}

inline void runVesselAutoTrack(int planeIdx, V3 clickedMm, bool inCprView = false) {
  if (g.voxels.empty() || g.nx < 2 || g.ny < 2 || g.nz < 2) return;
  const pet::vessel::VolumeView vol{
      g.voxels.data(), g.nx, g.ny, g.nz, g.sx, g.sy, g.sz, g.slope, g.intercept};
  if (g.autoTrackWaypoints.empty()) {
    const auto snapped = pet::vessel::detail::snapSeedToLumen(
        vol, {clickedMm.x, clickedMm.y, clickedMm.z}, 3.5);
    const V3 wp0{snapped[0] * g.sx, snapped[1] * g.sy, snapped[2] * g.sz};
    g.autoTrackWaypoints.push_back(wp0);
    g.autoTrackSegCounts.clear();
    const int pIdx = std::clamp(planeIdx, 0, 2);
    g.cprPlane = pIdx;
    g.cprPlaneSet = true;
    g.cprN = g.plane[pIdx].n;
    g.cprU = g.plane[pIdx].u;
    g.cprV = g.plane[pIdx].v;
    g.cprPts.clear();
    g.cprPts.push_back(wp0);
    g.dirty = true;
    return;
  }
  const V3 segStart = g.autoTrackWaypoints.back();
  const pet::vessel::TrackResult tr = pet::vessel::trackVesselCenterline(
      vol, {segStart.x, segStart.y, segStart.z}, {clickedMm.x, clickedMm.y, clickedMm.z});
  if (!tr.ok || tr.controlPointsMm.size() < 2) return;
  if (g.autoTrackSegCounts.empty()) {
    g.cprPts.clear();
    g.cprPts.reserve(tr.controlPointsMm.size());
    for (const auto& q : tr.controlPointsMm) g.cprPts.push_back({q.x, q.y, q.z});
    g.autoTrackSegCounts.push_back(tr.controlPointsMm.size());
  } else {
    g.cprPts.reserve(g.cprPts.size() + tr.controlPointsMm.size() - 1);
    for (std::size_t i = 1; i < tr.controlPointsMm.size(); ++i) {
      const auto& q = tr.controlPointsMm[i];
      g.cprPts.push_back({q.x, q.y, q.z});
    }
    g.autoTrackSegCounts.push_back(tr.controlPointsMm.size() - 1);
  }
  g.autoTrackWaypoints.push_back(g.cprPts.back());
  if (!g.cprPlaneSet) {
    const int pIdx = std::clamp(planeIdx, 0, 2);
    g.cprPlane = pIdx;
    g.cprPlaneSet = true;
    g.cprN = g.plane[pIdx].n;
    g.cprU = g.plane[pIdx].u;
    g.cprV = g.plane[pIdx].v;
  }
  if (inCprView && g.cprVisible) {
    buildCprCurve();
    if (g.cprCursorValid) {
      g.cprCursorS = std::clamp(g.cprCursorS, 0.0, g.cprLengthMm);
    }
    ++g.cprEpoch;
  }
  g.dirty = true;
}

inline void undoVesselAutoTrack() {
  if (g.autoTrackWaypoints.empty()) return;
  g.autoTrackWaypoints.pop_back();
  if (!g.autoTrackSegCounts.empty()) {
    const std::size_t popN = g.autoTrackSegCounts.back();
    g.autoTrackSegCounts.pop_back();
    if (g.autoTrackSegCounts.empty()) {
      g.cprPts.clear();
      if (!g.autoTrackWaypoints.empty()) g.cprPts.push_back(g.autoTrackWaypoints.front());
    } else if (popN < g.cprPts.size()) {
      g.cprPts.resize(g.cprPts.size() - popN);
    }
  } else {
    g.cprPts.clear();
    g.cprPlaneSet = false;
  }
  if (g.cprVisible) {
    if (g.cprPts.size() >= 2) {
      buildCprCurve();
      if (g.cprCursorValid) g.cprCursorS = std::clamp(g.cprCursorS, 0.0, g.cprLengthMm);
      ++g.cprEpoch;
    } else {
      g.cprVisible = false;
    }
  }
  g.dirty = true;
}

// Переключить режим CPR: выпрямленный ↔ изогнутый (Tab, клик по верхней
// строке состояния, пункт меню).
inline void toggleCprMode() {
  if (g.cprMode == 1) {
    g.cprAngleProj = g.cprAngle;
    g.cprMode = 0;
    g.cprAngle = g.cprAngleStraight;
  } else {
    g.cprAngleStraight = g.cprAngle;
    g.cprMode = 1;
    g.cprAngle = g.cprAngleProj;
  }
  g.cprDepthOff = 0.0;
  cprResetView();
  g.dirty = true;
}

inline double cprMaxPan() {
  const RECT area = cprMainArea();
  const int ah = std::max(1L, area.bottom - area.top);
  const double need = std::ceil(g.cprLengthMm / std::max(g.cprPixel, 1e-6));
  return std::max(0.0, need - static_cast<double>(ah));
}

inline bool mprDockHit(int x, int y) {
  return g.dockBounds.right > g.dockBounds.left &&
         x >= g.dockBounds.left && x < g.dockBounds.right &&
         y >= g.dockBounds.top && y < g.dockBounds.bottom;
}

inline int mprDockHitId(int x, int y) {
  if (!mprDockHit(x, y)) return -1;
  for (int i = 0; i < 15; ++i) {
    const RECT& r = g.dockBtn[i];
    if (r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
  }
  return -1;
}

inline void ensureCprStenosis() {
  if (!g.cprVisible || g.cprCurve.size() < 2 || g.cprLengthMm < 1.0 || g.voxels.empty()) {
    g.cprStenosis = pet::VesselStenosisResult{};
    g.cprStenosisEpoch = 0;
    return;
  }
  if (g.cprStenosisEpoch == g.cprEpoch && g.cprStenosis.ok) return;
  std::vector<std::array<double, 3>> pts;
  pts.reserve(g.cprCurve.size());
  for (const V3& p : g.cprCurve) pts.push_back({p.x, p.y, p.z});
  g.cprStenosis = pet::analyzeVesselStenosisVoxelMm(
      g.voxels.data(), g.nx, g.ny, g.nz, g.sx, g.sy, g.sz, g.slope, g.intercept, pts);
  g.cprStenosisEpoch = g.cprEpoch;
}

inline void cprJumpToStenosisX(int x) {
  if (!g.cprVisible || g.cprLengthMm <= 0.0) return;
  const RECT& pr = g.cprStenosisPlotRect;
  const int pw = static_cast<int>(pr.right - pr.left);
  if (pw <= 1) return;
  const double frac = std::clamp(static_cast<double>(x - pr.left) / static_cast<double>(pw), 0.0, 1.0);
  const double sMm = frac * g.cprLengthMm;
  V3 pt, tan, fn, fb;
  cprSampleAt(sMm, pt, tan, fn, fb);
  if (!g.cprAnatomy) {
    g.cprAnatomy = true;
    cprFitView();
  }
  g.cprCursorLocked = true;
  cprSetCursorFromPoint(pt, sMm, 0.0, true);
  g.dirty = true;
}

inline void drawCprStenosisCard(HDC mem, const RECT& client) {
  g.cprStenosisRect = RECT{};
  g.cprStenosisPlotRect = RECT{};
  if (!g.cprVisible || !g.cprStenosisVisible || g.cprLengthMm <= 0.0) return;
  ensureCprStenosis();

  const int width = static_cast<int>(client.right - client.left);
  const int height = static_cast<int>(client.bottom - client.top);
  if (width < 300 || height < 200) return;

  const int cardW = std::min(450, std::max(260, width - 28));
  const int cardH = 122;
  const int dockTop = (g.dockBounds.top > 0) ? static_cast<int>(g.dockBounds.top) : (height - 56);
  const int cardBottom = std::max(cardH + 12, dockTop - 10);
  const int cardTop = cardBottom - cardH;
  const int cardLeft = 14;
  const int cardRight = cardLeft + cardW;
  g.cprStenosisRect = RECT{cardLeft, cardTop, cardRight, cardBottom};

  ui_tokens::drawRoundedBox(mem, g.cprStenosisRect, 10, ui_tokens::kSurfaceDock,
                            ui_tokens::kBorderHairline, 1);

  static HFONT hdrFont = CreateFontW(-11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  static HFONT axisFont = CreateFontW(-10, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  HGDIOBJ oldFont = SelectObject(mem, hdrFont);
  SetBkMode(mem, TRANSPARENT);

  RECT hdrRect{cardLeft + 10, cardTop + 5, cardRight - 10, cardTop + 23};
  if (!g.cprStenosis.ok || g.cprStenosis.stations.size() < 2) {
    SetTextColor(mem, ui_tokens::kTextSecondary);
    const wchar_t* msg = L"Профиль просвета: контрастный сосуд не найден";
    DrawTextW(mem, msg, -1, &hdrRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(mem, oldFont);
    return;
  }

  wchar_t readout[192];
  swprintf(readout, 192, L"NASCET %d%% · Площадь %d%% · MLD %.1f мм (ref %.1f мм) · MLA %.1f мм²",
           static_cast<int>(std::lround(g.cprStenosis.nascetDiameterPct)),
           static_cast<int>(std::lround(g.cprStenosis.areaStenosisPct)),
           g.cprStenosis.minDiameterMm, g.cprStenosis.refDiameterMm, g.cprStenosis.minAreaMm2);
  SetTextColor(mem, ui_tokens::kTextPrimary);
  DrawTextW(mem, readout, -1, &hdrRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  RECT plot{cardLeft + 34, cardTop + 26, cardRight - 12, cardBottom - 18};
  g.cprStenosisPlotRect = plot;
  const int pw = static_cast<int>(plot.right - plot.left);
  const int ph = static_cast<int>(plot.bottom - plot.top);
  if (pw < 40 || ph < 24) {
    SelectObject(mem, oldFont);
    return;
  }

  ui_tokens::drawRoundedBox(mem, plot, 6, RGB(14, 18, 26), RGB(40, 48, 62), 1);

  double maxD = std::max(4.0, g.cprStenosis.refDiameterMm * 1.25);
  for (const auto& st : g.cprStenosis.stations) {
    if (st.valid && st.equivDiameterMm > maxD) maxD = st.equivDiameterMm * 1.15;
  }
  maxD = std::ceil(maxD);

  auto xForS = [&](double sMm) -> int {
    const double t = g.cprLengthMm > 1e-6 ? std::clamp(sMm / g.cprLengthMm, 0.0, 1.0) : 0.0;
    return plot.left + 2 + static_cast<int>(std::lround(t * (pw - 4)));
  };
  auto yForD = [&](double dMm) -> int {
    const double t = std::clamp(dMm / maxD, 0.0, 1.0);
    return plot.bottom - 2 - static_cast<int>(std::lround(t * (ph - 4)));
  };

  // Horizontal subtle grid line at 50% maxD
  {
    HPEN gp = CreatePen(PS_SOLID, 1, RGB(30, 38, 50));
    HGDIOBJ op = SelectObject(mem, gp);
    const int ym = yForD(maxD * 0.5);
    MoveToEx(mem, plot.left + 1, ym, nullptr);
    LineTo(mem, plot.right - 1, ym);
    SelectObject(mem, op);
    DeleteObject(gp);
  }

  // Reference diameter dashed line (D_ref)
  if (g.cprStenosis.refDiameterMm > 0.1) {
    const int yRef = yForD(g.cprStenosis.refDiameterMm);
    HPEN rp = CreatePen(PS_DOT, 1, RGB(74, 222, 128));
    HGDIOBJ op = SelectObject(mem, rp);
    MoveToEx(mem, plot.left + 2, yRef, nullptr);
    LineTo(mem, plot.right - 2, yRef);
    SelectObject(mem, op);
    DeleteObject(rp);
  }

  // Diameter curve D(s) in cyan #48B6EE
  {
    HPEN cp = CreatePen(PS_SOLID, 2, RGB(72, 182, 238));
    HGDIOBJ op = SelectObject(mem, cp);
    bool started = false;
    for (const auto& st : g.cprStenosis.stations) {
      if (!st.valid) { started = false; continue; }
      const int px = xForS(st.sMm);
      const int py = yForD(st.equivDiameterMm);
      if (!started) {
        MoveToEx(mem, px, py, nullptr);
        started = true;
      } else {
        LineTo(mem, px, py);
      }
    }
    SelectObject(mem, op);
    DeleteObject(cp);
  }

  // Highlighted MLD marker ("min")
  if (g.cprStenosis.minStationIdx >= 0 &&
      g.cprStenosis.minStationIdx < static_cast<int>(g.cprStenosis.stations.size())) {
    const auto& mst = g.cprStenosis.stations[static_cast<std::size_t>(g.cprStenosis.minStationIdx)];
    const int mx = xForS(mst.sMm);
    const int my = yForD(mst.equivDiameterMm);
    HPEN mp = CreatePen(PS_SOLID, 1, RGB(251, 146, 60));
    HGDIOBJ op = SelectObject(mem, mp);
    MoveToEx(mem, mx, plot.top + 2, nullptr);
    LineTo(mem, mx, plot.bottom - 2);
    SelectObject(mem, op);
    DeleteObject(mp);

    HBRUSH mb = CreateSolidBrush(RGB(251, 146, 60));
    HGDIOBJ ob = SelectObject(mem, mb);
    HGDIOBJ onp = SelectObject(mem, GetStockObject(NULL_PEN));
    Ellipse(mem, mx - 3, my - 3, mx + 4, my + 4);
    SelectObject(mem, onp);
    SelectObject(mem, ob);
    DeleteObject(mb);

    SelectObject(mem, axisFont);
    SetTextColor(mem, RGB(251, 146, 60));
    RECT ml{std::min<int>(mx + 3, plot.right - 26), plot.top + 2, plot.right - 2, plot.top + 14};
    DrawTextW(mem, L"min", -1, &ml, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
  }

  // Current cross-section position s marker (cyan #48B6EE)
  if (g.cprCursorValid) {
    const int cx = xForS(g.cprCursorS);
    HPEN sp = CreatePen(PS_SOLID, 2, RGB(72, 182, 238));
    HGDIOBJ op = SelectObject(mem, sp);
    MoveToEx(mem, cx, plot.top + 1, nullptr);
    LineTo(mem, cx, plot.bottom - 1);
    SelectObject(mem, op);
    DeleteObject(sp);
  }

  // Axis labels
  SelectObject(mem, axisFont);
  SetTextColor(mem, ui_tokens::kTextSecondary);
  wchar_t yTopLbl[16];
  swprintf(yTopLbl, 16, L"%.0f", maxD);
  RECT yTopR{cardLeft + 4, plot.top - 2, plot.left - 4, plot.top + 12};
  DrawTextW(mem, yTopLbl, -1, &yTopR, DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
  RECT yBotR{cardLeft + 4, plot.bottom - 12, plot.left - 4, plot.bottom + 2};
  DrawTextW(mem, L"0", -1, &yBotR, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

  RECT xLeftR{plot.left, plot.bottom + 1, plot.left + 44, cardBottom - 2};
  DrawTextW(mem, L"0 мм", -1, &xLeftR, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
  wchar_t xRightLbl[24];
  swprintf(xRightLbl, 24, L"%.0f мм", g.cprLengthMm);
  RECT xRightR{plot.right - 60, plot.bottom + 1, plot.right, cardBottom - 2};
  DrawTextW(mem, xRightLbl, -1, &xRightR, DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

  SelectObject(mem, oldFont);
}

inline void drawMprDock(HDC mem, const RECT& client) {
  const int width = static_cast<int>(client.right - client.left);
  const int height = static_cast<int>(client.bottom - client.top);
  if (width < 200 || height < 80) {
    g.dockBounds = RECT{};
    return;
  }
  static HFONT dockFont = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  HGDIOBJ oldFont = SelectObject(mem, dockFont);
  SetBkMode(mem, TRANSPARENT);

  // Minimal floating top-right status pill matching 3D viewport HUD
  {
    wchar_t hud[192];
    if (g.tool == 12 && g.autoTrackWaypoints.empty()) {
      swprintf(hud, 192, L"Автотрекинг: кликните начало сосуда");
    } else if (g.tool == 12 && !g.cprVisible) {
      swprintf(hud, 192, L"Автотрекинг: точек %d · Enter / 2×клик → CPR · Backspace — отмена",
               static_cast<int>(g.autoTrackWaypoints.size()));
    } else if (g.tool == 12 && g.cprVisible) {
      swprintf(hud, 192, L"Автотрекинг (%d т.) · %.1f мм · W/L %.0f/%.0f · Esc — выход",
               static_cast<int>(g.autoTrackWaypoints.size()), g.cprLengthMm, g.ww, g.wl);
    } else if (g.cprVisible) {
      swprintf(hud, 192, L"CPR %ls · W/L %.0f/%.0f · %.1f мм",
               g.cprMode == 1 ? L"изогнутый" : L"выпрямленный", g.ww, g.wl, g.cprLengthMm);
    } else if (g.thickness > 0.2) {
      swprintf(hud, 192, L"3D MPR · %ls %.1f мм · W/L %.0f/%.0f",
               g.slabMode == 0 ? L"MIP" : g.slabMode == 1 ? L"MinIP" : L"Avg",
               g.thickness, g.ww, g.wl);
    } else {
      swprintf(hud, 192, L"3D MPR%ls · W/L %.0f/%.0f", g.fusion ? L" · ПЭТ" : L"", g.ww, g.wl);
    }
    SIZE sz{};
    GetTextExtentPoint32W(mem, hud, static_cast<int>(wcslen(hud)), &sz);
    const int pw = std::min(width - 24, static_cast<int>(sz.cx) + 28);
    const int ph = 24;
    const int pr = width - 14;
    const int pl = pr - pw;
    const int pt = 10;
    RECT pill{pl, pt, pr, pt + ph};
    ui_tokens::drawRoundedBox(mem, pill, 12, ui_tokens::kSurfaceHudPill,
                              ui_tokens::kBorderSubtle, 1);
    HBRUSH dotB = CreateSolidBrush(ui_tokens::kAccent);
    HGDIOBJ ob = SelectObject(mem, dotB);
    HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
    Ellipse(mem, pl + 9, pt + ph / 2 - 3, pl + 15, pt + ph / 2 + 3);
    SelectObject(mem, op);
    SelectObject(mem, ob);
    DeleteObject(dotB);
    RECT tr{pl + 20, pt, pr - 8, pt + ph};
    SetTextColor(mem, ui_tokens::kTextHud);
    DrawTextW(mem, hud, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }

  // Centered floating bottom pill dock matching 3D mode
  constexpr int kBtnW = 30;
  constexpr int kBtnH = 28;
  constexpr int kSlabW = 54;
  constexpr int kDockH = 40;
  constexpr int kPadX = 12;
  const bool hasStenosisBtn = g.cprVisible && g.cprLengthMm > 0.0;
  // 5 nav + div + slab + 2 view + div + 4 (or 5 in CPR) tools + div + 2 utility
  const int contentW =
      (5 * kBtnW + 4 * 3) + 9 +
      (kSlabW + 3 + 2 * kBtnW + 3) + 9 +
      (4 * kBtnW + 3 * 3) + (hasStenosisBtn ? (3 + kBtnW) : 0) + 9 +
      (2 * kBtnW + 3);
  const int dockW = std::min(width - 24, contentW + kPadX * 2);
  const int dockBottom = std::max(kDockH + 8, height - 16);
  const int dockTop = dockBottom - kDockH;
  const int dockLeft = std::max(12, (width - dockW) / 2);
  const int dockRight = dockLeft + dockW;
  g.dockBounds = RECT{dockLeft, dockTop, dockRight, dockBottom};

  ui_tokens::drawRoundedBox(mem, g.dockBounds, 12, ui_tokens::kSurfaceDock,
                            ui_tokens::kBorderHairline, 1);

  const int by = dockTop + (kDockH - kBtnH) / 2;
  auto strokePen = [](COLORREF c, int w) {
    LOGBRUSH lb{BS_SOLID, c, 0};
    return ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                        static_cast<DWORD>(w), &lb, 0, nullptr);
  };
  auto line = [&](int x0, int y0, int x1, int y1, COLORREF c, int w = 2) {
    HPEN pn = strokePen(c, w);
    HGDIOBJ op = SelectObject(mem, pn);
    MoveToEx(mem, x0, y0, nullptr);
    LineTo(mem, x1, y1);
    SelectObject(mem, op);
    DeleteObject(pn);
  };
  auto ring = [&](int l, int t, int r, int b, COLORREF c, int w = 2) {
    HPEN pn = strokePen(c, w);
    HGDIOBJ op = SelectObject(mem, pn);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    Ellipse(mem, l, t, r, b);
    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(pn);
  };
  auto divider = [&](int dx) {
    RECT d{dx - 5, by + 5, dx - 4, by + kBtnH - 5};
    HBRUSH b = CreateSolidBrush(ui_tokens::kBorderHairline);
    FillRect(mem, &d, b);
    DeleteObject(b);
  };
  auto frame = [&](int idx, int x, int w, bool on) -> COLORREF {
    RECT out{x, by, x + w, by + kBtnH};
    g.dockBtn[idx] = out;
    const bool hov = (g.dockHover == idx);
    const COLORREF fill = on ? ui_tokens::kAccentActiveFill
                             : (hov ? ui_tokens::kSurfaceHover : ui_tokens::kSurfacePill);
    const COLORREF brd = on ? ui_tokens::kAccent
                            : (hov ? ui_tokens::kBorderHover : ui_tokens::kBorderSubtle);
    ui_tokens::drawRoundedBox(mem, out, 7, fill, brd, 1);
    return on ? ui_tokens::kIconActive : (hov ? ui_tokens::kIconHover : ui_tokens::kIconResting);
  };

  int x = dockLeft + kPadX;
  // 0. Browse / Crosshair
  {
    const COLORREF ic = frame(0, x, kBtnW, g.tool == 0 && !g.cprVisible);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    line(cx - 8, cy, cx - 3, cy, ic, 2);
    line(cx + 3, cy, cx + 8, cy, ic, 2);
    line(cx, cy - 8, cx, cy - 3, ic, 2);
    line(cx, cy + 3, cx, cy + 8, ic, 2);
    ring(cx - 3, cy - 3, cx + 4, cy + 4, ic, 1);
    x += kBtnW + 3;
  }
  // 1. Rotate axes (R)
  {
    const COLORREF ic = frame(1, x, kBtnW, g.tool == 1);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    HPEN pn = strokePen(ic, 2);
    HGDIOBJ op = SelectObject(mem, pn);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    // ~270° clockwise arc: start at the left, sweep through the bottom and right, end at the top.
    Arc(mem, cx - 7, cy - 7, cx + 8, cy + 8, cx, cy - 7, cx + 6, cy - 4);
    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(pn);
    POINT head[3] = {{cx - 4, cy - 11}, {cx + 4, cy - 7}, {cx - 4, cy - 3}};
    {
      HBRUSH b = CreateSolidBrush(ic);
      HPEN hp = strokePen(ic, 1);
      HGDIOBJ ob2 = SelectObject(mem, b);
      HGDIOBJ op2 = SelectObject(mem, hp);
      Polygon(mem, head, 3);
      SelectObject(mem, op2);
      SelectObject(mem, ob2);
      DeleteObject(b);
      DeleteObject(hp);
    }
    x += kBtnW + 3;
  }
  // 2. Roll (T)
  {
    const COLORREF ic = frame(2, x, kBtnW, g.tool == 2);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    // Roll: flattened ellipse (rotation about the viewing axis) with an arrowhead on the upper rim.
    {
      HPEN pn = strokePen(ic, 2);
      HGDIOBJ op = SelectObject(mem, pn);
      HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
      Ellipse(mem, cx - 8, cy - 4, cx + 9, cy + 7);
      SelectObject(mem, ob);
      SelectObject(mem, op);
      DeleteObject(pn);
    }
    POINT head[3] = {{cx + 2, cy - 7}, {cx + 8, cy - 3}, {cx + 1, cy - 1}};
    {
      HBRUSH b = CreateSolidBrush(ic);
      HPEN pn = strokePen(ic, 1);
      HGDIOBJ ob = SelectObject(mem, b);
      HGDIOBJ op = SelectObject(mem, pn);
      Polygon(mem, head, 3);
      SelectObject(mem, op);
      SelectObject(mem, ob);
      DeleteObject(b);
      DeleteObject(pn);
    }
    x += kBtnW + 3;
  }
  // 3. Pan
  {
    const COLORREF ic = frame(3, x, kBtnW, g.tool == 4);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    line(cx - 7, cy, cx + 7, cy, ic, 2);
    line(cx, cy - 7, cx, cy + 7, ic, 2);
    line(cx - 4, cy - 3, cx - 7, cy, ic, 2);
    line(cx - 4, cy + 3, cx - 7, cy, ic, 2);
    line(cx + 4, cy - 3, cx + 7, cy, ic, 2);
    line(cx + 4, cy + 3, cx + 7, cy, ic, 2);
    line(cx - 3, cy - 4, cx, cy - 7, ic, 2);
    line(cx + 3, cy - 4, cx, cy - 7, ic, 2);
    line(cx - 3, cy + 4, cx, cy + 7, ic, 2);
    line(cx + 3, cy + 4, cx, cy + 7, ic, 2);
    x += kBtnW + 3;
  }
  // 4. Zoom
  {
    const COLORREF ic = frame(4, x, kBtnW, g.tool == 3);
    const int cx = x + kBtnW / 2 - 1, cy = by + kBtnH / 2 - 1;
    ring(cx - 6, cy - 6, cx + 5, cy + 5, ic, 2);
    line(cx + 4, cy + 4, cx + 8, cy + 8, ic, 2);
    x += kBtnW + 9;
  }
  divider(x);

  // 5. Slab mode pill (Срез / MIP / Avg / MinIP)
  {
    const bool thick = g.thickness > 0.2;
    const COLORREF ic = frame(5, x, kSlabW, thick);
    const wchar_t* lbl = !thick ? L"Срез" : (g.slabMode == 0 ? L"MIP" : g.slabMode == 1 ? L"MinIP" : L"Avg");
    RECT tr{x, by, x + kSlabW, by + kBtnH};
    SetTextColor(mem, ic);
    DrawTextW(mem, lbl, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    x += kSlabW + 3;
  }
  // 6. Layout grid (F4)
  {
    const COLORREF ic = frame(6, x, kBtnW, false);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    HPEN pn = strokePen(ic, 1);
    HGDIOBJ op = SelectObject(mem, pn);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    Rectangle(mem, cx - 7, cy - 6, cx + 8, cy + 7);
    MoveToEx(mem, cx, cy - 6, nullptr); LineTo(mem, cx, cy + 7);
    MoveToEx(mem, cx - 7, cy, nullptr); LineTo(mem, cx + 8, cy);
    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(pn);
    x += kBtnW + 3;
  }
  // 7. Axes / Overlays (F3)
  {
    const COLORREF ic = frame(7, x, kBtnW, g.overlays);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    line(cx - 7, cy, cx + 7, cy, ic, 1);
    line(cx, cy - 7, cx, cy + 7, ic, 1);
    ring(cx - 5, cy - 5, cx + 6, cy + 6, ic, 1);
    x += kBtnW + 9;
  }
  divider(x);

  // 8. Ruler
  {
    const COLORREF ic = frame(8, x, kBtnW, g.tool == 5);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    // Ruler: diagonal rounded body with tick marks.
    {
      POINT body[4] = {{cx - 8, cy + 3}, {cx + 3, cy - 8}, {cx + 8, cy - 3}, {cx - 3, cy + 8}};
      HPEN pn = strokePen(ic, 1);
      HGDIOBJ op = SelectObject(mem, pn);
      HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
      Polygon(mem, body, 4);
      SelectObject(mem, ob);
      SelectObject(mem, op);
      DeleteObject(pn);
    }
    line(cx - 4, cy + 2, cx - 2, cy + 4, ic, 1);
    line(cx - 1, cy - 1, cx + 1, cy + 1, ic, 1);
    line(cx + 2, cy - 4, cx + 4, cy - 2, ic, 1);
    x += kBtnW + 3;
  }
  // 9. Ellipse ROI
  {
    const COLORREF ic = frame(9, x, kBtnW, g.tool == 6);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    ring(cx - 8, cy - 5, cx + 8, cy + 6, ic, 2);
    x += kBtnW + 3;
  }
  // 10. CPR curve
  {
    const COLORREF ic = frame(10, x, kBtnW, g.tool == 11 || (g.cprVisible && g.tool != 12));
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    line(cx - 7, cy + 5, cx - 2, cy - 4, ic, 2);
    line(cx - 2, cy - 4, cx + 3, cy + 3, ic, 2);
    line(cx + 3, cy + 3, cx + 7, cy - 5, ic, 2);
    x += kBtnW + 3;
  }
  // 11. CTA Artery Auto-Track (2-click vessel centerline)
  {
    const COLORREF ic = frame(11, x, kBtnW, g.tool == 12);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    // Smooth S-curved vessel path between two crisp endpoint seed nodes
    line(cx - 6, cy + 5, cx - 3, cy - 1, ic, 2);
    line(cx - 3, cy - 1, cx + 3, cy + 1, ic, 2);
    line(cx + 3, cy + 1, cx + 6, cy - 5, ic, 2);
    HBRUSH nb = CreateSolidBrush(ic);
    HGDIOBJ ob = SelectObject(mem, nb);
    HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
    Ellipse(mem, cx - 9, cy + 3, cx - 3, cy + 9);
    Ellipse(mem, cx + 3, cy - 9, cx + 9, cy - 3);
    SelectObject(mem, op);
    SelectObject(mem, ob);
    DeleteObject(nb);
    x += kBtnW + (hasStenosisBtn ? 3 : 9);
  }
  // 14. Профиль просвета и стеноз (NASCET) — в режиме CPR
  if (hasStenosisBtn) {
    const COLORREF ic = frame(14, x, kBtnW, g.cprStenosisVisible);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    line(cx - 8, cy + 5, cx + 8, cy + 5, ic, 1);
    line(cx - 7, cy - 3, cx - 2, cy - 3, ic, 2);
    line(cx - 2, cy - 3, cx, cy + 2, ic, 2);
    line(cx, cy + 2, cx + 3, cy - 4, ic, 2);
    line(cx + 3, cy - 4, cx + 7, cy - 4, ic, 2);
    x += kBtnW + 9;
  } else {
    g.dockBtn[14] = RECT{};
  }
  divider(x);

  // 12. Menu (⋯)
  {
    const COLORREF ic = frame(12, x, kBtnW, false);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    HBRUSH db = CreateSolidBrush(ic);
    HGDIOBJ ob = SelectObject(mem, db);
    HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
    Ellipse(mem, cx - 7, cy - 2, cx - 3, cy + 2);
    Ellipse(mem, cx - 2, cy - 2, cx + 2, cy + 2);
    Ellipse(mem, cx + 3, cy - 2, cx + 7, cy + 2);
    SelectObject(mem, op);
    SelectObject(mem, ob);
    DeleteObject(db);
    x += kBtnW + 3;
  }
  // 13. Reset view
  {
    const COLORREF ic = frame(13, x, kBtnW, false);
    const int cx = x + kBtnW / 2, cy = by + kBtnH / 2;
    HPEN pn = strokePen(ic, 2);
    HGDIOBJ op = SelectObject(mem, pn);
    HGDIOBJ ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
    // ~270° counter-clockwise arc (right->top was only 90° and looked like a hook).
    Arc(mem, cx - 7, cy - 7, cx + 8, cy + 8, cx, cy + 7, cx - 7, cy);
    SelectObject(mem, ob);
    SelectObject(mem, op);
    DeleteObject(pn);
    POINT head[3] = {{cx - 11, cy + 3}, {cx - 3, cy + 3}, {cx - 7, cy - 3}};
    {
      HBRUSH b = CreateSolidBrush(ic);
      HPEN hp = strokePen(ic, 1);
      HGDIOBJ ob2 = SelectObject(mem, b);
      HGDIOBJ op2 = SelectObject(mem, hp);
      Polygon(mem, head, 3);
      SelectObject(mem, op2);
      SelectObject(mem, ob2);
      DeleteObject(b);
      DeleteObject(hp);
    }
  }

  // Upward-opening tooltip above hovered button
  if (g.dockHover >= 0 && g.dockHover < 15) {
    static const wchar_t* kTips[15] = {
        L"Навигация и перекрестие",
        L"Вращение осей (R)",
        L"Крен (T)",
        L"Панорама",
        L"Масштаб",
        L"Режим проекции: срез / MIP / Avg / MinIP (F2)",
        L"Сетка окон MPR (F4)",
        L"Оси и подписи (F3)",
        L"Линейка",
        L"Эллипс ROI",
        L"CPR — криволинейная реконструкция",
        L"Автотрекинг артерии (КТ-АГ: клики по сосуду, Enter / 2×клик → CPR)",
        L"Меню 3D MPR (ПКМ)",
        L"Сбросить вид и оси",
        L"Профиль просвета и стеноз (NASCET)",
    };
    const wchar_t* tip = kTips[g.dockHover];
    const RECT& hr = g.dockBtn[g.dockHover];
    SIZE sz{};
    GetTextExtentPoint32W(mem, tip, static_cast<int>(wcslen(tip)), &sz);
    const int tw = sz.cx + 18, th = 24;
    int tl = (hr.left + hr.right) / 2 - tw / 2;
    tl = std::clamp(tl, 8, std::max(8, width - tw - 8));
    const int tt = std::max(8, static_cast<int>(g.dockBounds.top) - th - 8);
    RECT tipRect{tl, tt, tl + tw, tt + th};
    ui_tokens::drawRoundedBox(mem, tipRect, 6, ui_tokens::kSurfaceHudPill,
                              ui_tokens::kBorderHairline, 1);
    SetTextColor(mem, ui_tokens::kTextPrimary);
    DrawTextW(mem, tip, -1, &tipRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }

  SelectObject(mem, oldFont);
}

inline void drawWindow(HDC mem, const RECT& client) {
  HBRUSH bg = CreateSolidBrush(ui_tokens::kCanvasBg);
  FillRect(mem, &client, bg);
  DeleteObject(bg);
  layoutRects(client.right, client.bottom);
  if (g.dirty) {
    // «Скорость» (0) — всегда ближайший сэмплинг; «баланс» (1) — как было;
    // «чёткость» (2) — 4× субпикселей (см. renderPlane / renderCpr).
    const bool fast = g.progressive || g.drag == 1 || g.drag == 2 || g.drag == 3 || g.drag == 4 ||
                      g.quality == 0;
    renderAll(fast);
  }
  SetBkMode(mem, TRANSPARENT);
  SetTextColor(mem, RGB(210, 210, 210));
  if (g.cprVisible) {
    const RECT area = cprMainArea();
    blitCprImage(mem, area);
    drawCprMainMeasures(mem, area);
    if (g.cprAnatomy) drawCprRefPanes(mem);
    const int aw = std::max(1L, area.right - area.left);
    const int ah = std::max(1L, area.bottom - area.top);
    const double pixel = std::max(g.cprPixel, 1e-4);
    // Пунктир кривой рисуется в буфер кадра (renderCpr) полупрозрачным.
    wchar_t bar[512];
    wchar_t thick[48];
    if (g.thickness > 0.2) {
      swprintf(thick, 48, L"%ls %.1f мм",
               g.slabMode == 0 ? L"MIP" : g.slabMode == 1 ? L"MinIP" : L"Avg", g.thickness);
    } else {
      swprintf(thick, 48, L"тонкий срез");
    }
    if (g.cprMode == 1) {
      swprintf(bar, 512,
               L"3D MPR · CPR изогнутый · %ls · W/L %.0f/%.0f · %.1f мм · %.0f° · %.2f мм/px · глуб. %+.1f   "
               L"Tab режим  Q/F3 анатомия  СКМ окно  ПКМ поворот  F вписать  O пунктир  Esc — плоскости",
               thick, g.ww, g.wl, g.cprLengthMm, g.cprAngle * 180.0 / 3.141592653589793, g.cprPixel, g.cprDepthOff);
    } else {
      swprintf(bar, 512,
               L"3D MPR · CPR выпрямленный%ls · %ls · W/L %.0f/%.0f · %.1f мм · шир. %.0f мм · %.0f° · %.2f мм/px   "
               L"Tab режим  Q/F3 анатомия  V переворот  [ ] шир.  СКМ окно  ПКМ поворот  F вписать  Esc — плоскости",
               g.cprFlipped ? L" (перевёрнут)" : L"",
               thick, g.ww, g.wl, g.cprLengthMm, g.cprFovMm, g.cprAngle * 180.0 / 3.141592653589793, g.cprPixel);
    }
    (void)bar;
    // Аккуратная рамка валидной области выпрямленного CPR.
    if (g.cprMode == 0 && g.cprLengthMm > 0.0) {
      const int cx = area.left + aw / 2;
      const int halfW = cprHalfWidthPx(pixel);
      const int xa = std::max<int>(area.left, cx - halfW);
      const int xb = std::min<int>(area.right - 1, cx + halfW);
      const int offY = cprOffsetY(ah, pixel);
      const int ya = std::max<int>(area.top, area.top + offY - static_cast<int>(std::lround(g.cprPanY)));
      const int yb = std::min<int>(
          area.bottom - 1,
          area.top + offY + static_cast<int>(std::lround(g.cprLengthMm / pixel - g.cprPanY)));
      if (xb > xa && yb > ya) {
        HPEN framePen = CreatePen(PS_SOLID, 1, RGB(60, 60, 60));
        HGDIOBJ oldPen = SelectObject(mem, framePen);
        HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));
        Rectangle(mem, xa, ya, xb + 1, yb + 1);
        SelectObject(mem, oldBrush);
        SelectObject(mem, oldPen);
        DeleteObject(framePen);
      }
      if (g.cprAnatomy && g.cprCursorValid) {
        const int cyCur = area.top + offY + static_cast<int>(std::lround(g.cprCursorS / pixel - g.cprPanY));
        const int cxCur = cx + static_cast<int>(std::lround(g.cprCursorT / pixel));
        if (cyCur >= area.top && cyCur < area.bottom) {
          HPEN pen = CreatePen(PS_SOLID, 1, g.cprCursorLocked ? RGB(255, 220, 60) : RGB(210, 180, 60));
          HGDIOBJ old = SelectObject(mem, pen);
          MoveToEx(mem, xa, cyCur, nullptr);
          LineTo(mem, xb + 1, cyCur);
          if (cxCur >= xa && cxCur <= xb) {
            MoveToEx(mem, cxCur, std::max<int>(area.top, cyCur - 7), nullptr);
            LineTo(mem, cxCur, std::min<int>(area.bottom, cyCur + 8));
          }
          SelectObject(mem, old);
          DeleteObject(pen);
        }
      }
    }

    if (g.cprMode == 1 && g.cprProjHeavyOverlap) {
      const wchar_t* warn = L"⚠ проекция перекрывается — поверните ПКМ или Tab";
      SetTextColor(mem, RGB(255, 190, 70));
      TextOutW(mem, std::max<int>(260, area.left + 260), client.bottom - 20, warn,
               static_cast<int>(wcslen(warn)));
    }

    if (g.hoverValid && g.hover.x >= area.left && g.hover.x < area.right && g.hover.y >= area.top &&
        g.hover.y < area.bottom) {
      wchar_t line[192];
      if (g.cprMode == 1) {
        const int hx = static_cast<int>(g.hover.x - area.left);
        const int hy = static_cast<int>(g.hover.y - area.top);
        double sMm = 0.0, dMm = 0.0;
        const int pad = kCprMapPad;
        if (hx >= 0 && hx < aw && hy >= 0 && hy < ah && cprMapUsable(aw, ah) &&
            g.cprMapS.size() == g.cprMapNearest.size()) {
          const std::size_t mi = static_cast<std::size_t>(hy + pad - cprMapShiftY()) * g.cprMapW +
                                 static_cast<std::size_t>(hx + pad - cprMapShiftX());
          const int idx = g.cprMapNearest[mi];
          if (idx >= 0 && idx < static_cast<int>(g.cprMapPx.size())) {
            sMm = g.cprMapS[mi];
            dMm = std::hypot((hx + pad) - g.cprMapPx[static_cast<std::size_t>(idx)],
                             (hy + pad) - g.cprMapPy[static_cast<std::size_t>(idx)]) * pixel;
          }
        }
        swprintf(line, 192, L"s = %.1f мм   d = %.1f мм%ls", sMm, dMm,
                 (g.cprAnatomy && g.cprCursorLocked) ? L"   [курсор зафиксирован — ЛКМ снять]" : L"");
        SetTextColor(mem, RGB(255, 220, 80));
        TextOutW(mem, 8, client.bottom - 20, line, static_cast<int>(wcslen(line)));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 220, 80));
        HGDIOBJ old = SelectObject(mem, pen);
        MoveToEx(mem, g.hover.x, area.top, nullptr);
        LineTo(mem, g.hover.x, area.bottom);
        SelectObject(mem, old);
        DeleteObject(pen);
      } else {
        const int offY = cprOffsetY(ah, pixel);
        const double s = (g.hover.y - area.top - offY + g.cprPanY) * pixel;
        const double t = (g.hover.x - area.left - aw * 0.5) * pixel;
        if (s >= 0.0 && s <= g.cprLengthMm && std::fabs(t) <= g.cprFovMm * 0.5) {
          swprintf(line, 192, L"s = %.1f мм   t = %+.1f мм%ls", s, t,
                   (g.cprAnatomy && g.cprCursorLocked) ? L"   [курсор зафиксирован — ЛКМ снять]" : L"");
          SetTextColor(mem, RGB(255, 220, 80));
          TextOutW(mem, 8, client.bottom - 20, line, static_cast<int>(wcslen(line)));
          if (!g.cprAnatomy || g.cprCursorLocked) {
            const int cx = area.left + aw / 2;
            const int halfW = cprHalfWidthPx(pixel);
            const int xa = std::max<int>(area.left, cx - halfW);
            const int xb = std::min<int>(area.right, cx + halfW + 1);
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(220, 190, 70));
            HGDIOBJ old = SelectObject(mem, pen);
            MoveToEx(mem, xa, g.hover.y, nullptr);
            LineTo(mem, xb, g.hover.y);
            MoveToEx(mem, g.hover.x, std::max<int>(area.top, g.hover.y - 6), nullptr);
            LineTo(mem, g.hover.x, std::min<int>(area.bottom, g.hover.y + 7));
            SelectObject(mem, old);
            DeleteObject(pen);
          }
        }
      }
    } else if (g.cprAnatomy && g.cprCursorValid) {
      wchar_t line[192];
      swprintf(line, 192, L"3D-курсор: s = %.1f мм   t = %+.1f мм%ls", g.cprCursorS, g.cprCursorT,
               g.cprCursorLocked ? L"   [зафиксирован]" : L"");
      SetTextColor(mem, RGB(255, 220, 80));
      TextOutW(mem, 8, client.bottom - 20, line, static_cast<int>(wcslen(line)));
    }
    drawMprDock(mem, client);
    drawCprStenosisCard(mem, client);
    return;
  }
  for (int i = 0; i < 3; ++i) blitPlane(mem, i);
  drawMprDock(mem, client);
}

inline void paint(HWND window) {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(window, &ps);
  RECT client{};
  GetClientRect(window, &client);
#ifdef _WIN32
  static HDC mem = nullptr;
  static HBITMAP bmp = nullptr;
  static HGDIOBJ old = nullptr;
  static int backW = 0, backH = 0;
  if (!mem) mem = CreateCompatibleDC(dc);
  if (!bmp || backW != client.right || backH != client.bottom) {
    if (bmp) {
      SelectObject(mem, old);
      DeleteObject(bmp);
    }
    bmp = CreateCompatibleBitmap(dc, std::max(1L, client.right), std::max(1L, client.bottom));
    old = SelectObject(mem, bmp);
    backW = client.right;
    backH = client.bottom;
  }
  drawWindow(mem, client);
  BitBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
#else
  // GTK already double-buffers the drawing area.
  drawWindow(dc, client);
#endif
  EndPaint(window, &ps);
}

inline void recenterIfNeeded() {
  for (int i = 0; i < 3; ++i) {
    if (g.centerMode == 2) continue;
    if (g.centerMode == 0) {
      g.plane[i].anchor = g.center;
      g.plane[i].panX = 0;
      g.plane[i].panY = 0;
      continue;
    }
    const POINT c = mmToScreen(i, g.center);
    const RECT& a = g.plane[i].area;
    if (c.x < a.left || c.x > a.right || c.y < a.top || c.y > a.bottom) {
      g.plane[i].anchor = g.center;
      g.plane[i].panX = 0;
      g.plane[i].panY = 0;
    }
  }
}

inline void (*cursorSink)(const double mm[3]) = nullptr;

inline void voxelMmToPatient(V3 p, double out[3]) {
  const double ix = p.x / std::max(g.sx, 1e-6);
  const double iy = p.y / std::max(g.sy, 1e-6);
  const double iz = p.z / std::max(g.sz, 1e-6);
  for (int i = 0; i < 3; ++i) {
    out[i] = g.origin[i] + g.rowDir[i] * ix * g.sx + g.colDir[i] * iy * g.sy + g.nrmDir[i] * iz * g.sz;
  }
}

inline void publishCursor() {
  if (!g.syncCursor || !cursorSink) return;
  // Пока тянем в окне MPR, не перерисовываем основное окно на каждое
  // движение: его Present ждёт кадр и задерживает само перекрестие.
  // Позицию догоняем, когда кнопку отпускают.
  if (g.drag != 0) {
    g.cursorPublishPending = true;
    return;
  }
  g.cursorPublishPending = false;
  double mm[3];
  voxelMmToPatient(g.center, mm);
  cursorSink(mm);
}

inline void flushCursorPublish() {
  if (!g.cursorPublishPending) return;
  g.cursorPublishPending = false;
  if (!g.syncCursor || !cursorSink) return;
  double mm[3];
  voxelMmToPatient(g.center, mm);
  cursorSink(mm);
}

inline void clampCenter(V3& c) {
  c.x = std::clamp(c.x, 0.0, std::max(0.0, (g.nx - 1) * g.sx));
  c.y = std::clamp(c.y, 0.0, std::max(0.0, (g.ny - 1) * g.sy));
  c.z = std::clamp(c.z, 0.0, std::max(0.0, (g.nz - 1) * g.sz));
}

// Поле зрения хранится отдельно от перекрестья, поэтому при «центр: никогда»
// анатомия сама остаётся на месте, а двигаются только линии.
inline void keepAnatomyAfterCenterMove(V3 before) {
  (void)before;
}

inline void moveCenter(V3 next) {
  clampCenter(next);
  const V3 before = g.center;
  g.center = next;
  g.dirty = true;
  keepAnatomyAfterCenterMove(before);
  recenterIfNeeded();
  publishCursor();
}

inline void rotateOthers(int fixedPlane, double angle) {
  const V3 axis = g.plane[fixedPlane].n;
  for (int i = 0; i < 3; ++i) {
    if (i == fixedPlane) continue;
    g.plane[i].u = rotateAround(g.plane[i].u, axis, angle);
    g.plane[i].v = rotateAround(g.plane[i].v, axis, angle);
    g.plane[i].n = rotateAround(g.plane[i].n, axis, angle);
  }
  g.dirty = true;
}

inline void resetScene() {
  g.center = g.startCenter;
  for (int i = 0; i < 3; ++i) {
    const double zoom = 1;
    releasePlaneDib(g.plane[i]);
    g.plane[i] = g.startPlane[i];
    g.plane[i].zoom = zoom;
    g.plane[i].panX = 0;
    g.plane[i].panY = 0;
    g.plane[i].anchor = g.startCenter;
    g.plane[i].rendered = false;
    g.plane[i].rgb.clear();
    g.plane[i].dibStale = true;
  }
  g.maximized = -1;
  if (g.cprVisible) cprResetView();
  else cprResetRefViews();
  g.dirty = true;
}

// BMP and uncompressed AVI use the same little-endian DIB representation.
inline void copyBgrRow(std::uint8_t* dst, const std::uint8_t* rgb, int width) {
  for (int i = 0; i < width; ++i, dst += 3, rgb += 3) {
    dst[0] = rgb[2];
    dst[1] = rgb[1];
    dst[2] = rgb[0];
  }
}

struct DibWriter {
  std::FILE* file;
  bool ok;
  explicit DibWriter(const std::wstring& path) : file(_wfopen(path.c_str(), L"wb")), ok(file != nullptr) {}
  DibWriter(const DibWriter&) = delete;
  DibWriter& operator=(const DibWriter&) = delete;
  ~DibWriter() { if (file) std::fclose(file); }
  bool finish() {
    if (!file) return false;
    const int status = std::fclose(file);
    file = nullptr;
    return ok && status == 0;
  }
  void put(const void* bytes, std::size_t size) {
    if (ok) ok = std::fwrite(bytes, 1, size, file) == size;
  }
  void put16(std::uint16_t v) {
    const std::uint8_t b[] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8)};
    put(b, sizeof(b));
  }
  void put32(std::uint32_t v) {
    put16(static_cast<std::uint16_t>(v));
    put16(static_cast<std::uint16_t>(v >> 16));
  }
  void header(int width, int height, std::uint32_t frameBytes) {
    put32(40); put32(width); put32(height);
    put16(1); put16(24);
    put32(0); put32(frameBytes);
    put32(0); put32(0); put32(0); put32(0);
  }
  void frame(int width, int height, const std::vector<std::uint8_t>& rgb) {
    const std::size_t pitch = static_cast<std::size_t>(width) * 3;
    if (rgb.size() < pitch * height) {
      ok = false;
      return;
    }
    std::vector<std::uint8_t> row((pitch + 3) / 4 * 4, 0);
    for (int y = height - 1; y >= 0 && ok; --y) {
      copyBgrRow(row.data(), rgb.data() + y * pitch, width);
      put(row.data(), row.size());
    }
  }
};

inline std::uint64_t dibSize(int width, int height) {
  return ((static_cast<std::uint64_t>(width) * 3 + 3) / 4 * 4) * height;
}

inline bool saveBmp(const std::wstring& path, int width, int height, const std::vector<std::uint8_t>& rgb) {
  if (width <= 0 || height <= 0 || dibSize(width, height) > UINT32_MAX - 54) return false;
  const auto bytes = static_cast<std::uint32_t>(dibSize(width, height));
  DibWriter out(path);
  out.put("BM", 2);
  out.put32(54 + bytes);
  out.put32(0);
  out.put32(54);
  out.header(width, height, bytes);
  out.frame(width, height, rgb);
  return out.finish();
}

#ifndef _WIN32
// Render the same scene (including axes, measurements and labels) offscreen;
// reading the desktop would capture occluding windows and fail on Wayland.
inline GdkPixbuf* windowImage(HWND window) {
  RECT client{};
  GetClientRect(window, &client);
  Plane image;
  image.w = client.right;
  image.h = client.bottom;
  if (!ensurePlaneDib(image)) return nullptr;
  drawWindow(image.dibDc, client);
  GdkPixbuf* pixels = linuxBitmapPixbuf(image.dib);
  releasePlaneDib(image);
  return pixels;
}
#endif

inline void copyWindow(HWND window) {
#ifdef _WIN32
  RECT rc{};
  GetClientRect(window, &rc);
  HDC dc = GetDC(window);
  HDC mem = CreateCompatibleDC(dc);
  HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
  HGDIOBJ old = SelectObject(mem, bmp);
  BitBlt(mem, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
  SelectObject(mem, old);
  if (OpenClipboard(window)) {
    EmptyClipboard();
    SetClipboardData(CF_BITMAP, bmp);
    CloseClipboard();
  } else {
    DeleteObject(bmp);
  }
  DeleteDC(mem);
  ReleaseDC(window, dc);
#else
  GdkPixbuf* image = windowImage(window);
  if (!image) return;
  GtkClipboard* clipboard = gtk_widget_get_clipboard(window, GDK_SELECTION_CLIPBOARD);
  gtk_clipboard_set_image(clipboard, image);
  g_object_unref(image);
#endif
}

inline bool saveJpeg(const std::wstring& path, int width, int height, const std::vector<std::uint8_t>& rgb) {
  if (width <= 0 || height <= 0 || rgb.size() < static_cast<std::size_t>(width) * height * 3) return false;
#ifdef _WIN32
  Gdiplus::GdiplusStartupInput input;
  ULONG_PTR token = 0;
  if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return false;
  Gdiplus::Bitmap bitmap(width, height, PixelFormat24bppRGB);
  bool ok = false;
  if (bitmap.GetLastStatus() == Gdiplus::Ok) {
    Gdiplus::BitmapData data{};
    Gdiplus::Rect rect(0, 0, width, height);
    if (bitmap.LockBits(&rect, Gdiplus::ImageLockModeWrite, PixelFormat24bppRGB, &data) == Gdiplus::Ok) {
      for (int y = 0; y < height; ++y) {
        auto* dst = static_cast<std::uint8_t*>(data.Scan0) + static_cast<std::ptrdiff_t>(y) * data.Stride;
        copyBgrRow(dst, rgb.data() + static_cast<std::size_t>(y) * width * 3, width);
      }
      bitmap.UnlockBits(&data);
      UINT count = 0;
      UINT size = 0;
      Gdiplus::GetImageEncodersSize(&count, &size);
      std::vector<std::uint8_t> encoders(size);
      auto* info = reinterpret_cast<Gdiplus::ImageCodecInfo*>(encoders.data());
      Gdiplus::GetImageEncoders(count, size, info);
      CLSID clsid{};
      bool found = false;
      for (UINT i = 0; i < count; ++i) {
        if (info[i].MimeType && wcscmp(info[i].MimeType, L"image/jpeg") == 0) {
          clsid = info[i].Clsid;
          found = true;
          break;
        }
      }
      if (found) ok = bitmap.Save(path.c_str(), &clsid, nullptr) == Gdiplus::Ok;
    }
  }
  Gdiplus::GdiplusShutdown(token);
  return ok;
#else
  GdkPixbuf* image = gdk_pixbuf_new_from_data(rgb.data(), GDK_COLORSPACE_RGB, FALSE,
                                             8, width, height, width * 3, nullptr, nullptr);
  if (!image) return false;
  const bool ok = gdk_pixbuf_save(image, linuxUtf8(path).c_str(), "jpeg", nullptr, "quality", "95", nullptr);
  g_object_unref(image);
  return ok;
#endif
}

inline bool saveAvi(const std::wstring& path, int width, int height,
                    std::uint32_t count,
                    const std::function<const std::vector<std::uint8_t>&(int)>& renderFrame) {
  if (!count || width <= 0 || height <= 0 || width > 65535 || height > 65535) return false;
  // Classic RIFF has 32-bit size fields. Don't silently wrap large screen captures.
  if (dibSize(width, height) + 24 > (UINT32_MAX - 224) / count) return false;
  const DWORD frameBytes = static_cast<DWORD>(dibSize(width, height));
  const DWORD moviData = count * (8 + frameBytes);
  const DWORD moviSize = 4 + moviData;
  const DWORD hdrlSize = 4 + (8 + 56) + (8 + 4 + (8 + 56) + (8 + 40));
  const DWORD idxSize = count * 16;
  const DWORD riffSize = 4 + (8 + hdrlSize) + (8 + moviSize) + (8 + idxSize);
  DibWriter out(path);
  auto put = [&](const char* data, DWORD n) { out.put(data, n); };
  auto put32 = [&](DWORD v) { out.put32(v); };
  auto put16 = [&](WORD v) { out.put16(v); };
  put("RIFF", 4); put32(riffSize); put("AVI ", 4);
  put("LIST", 4); put32(hdrlSize); put("hdrl", 4);
  put("avih", 4); put32(56);
  put32(100000);            // 10 fps
  put32(frameBytes * 10);
  put32(0);
  put32(0x10);              // has index
  put32(count);
  put32(0);
  put32(1);
  put32(frameBytes);
  put32(static_cast<DWORD>(width));
  put32(static_cast<DWORD>(height));
  put32(0); put32(0); put32(0); put32(0);
  put("LIST", 4); put32(4 + (8 + 56) + (8 + 40)); put("strl", 4);
  put("strh", 4); put32(56);
  put("vids", 4); put("DIB ", 4);
  put32(0); put16(0); put16(0);
  put32(0);
  put32(1); put32(10);
  put32(0); put32(count);
  put32(frameBytes);
  put32(0xFFFFFFFF);
  put32(0);
  put16(0); put16(0); put16(static_cast<WORD>(width)); put16(static_cast<WORD>(height));
  put("strf", 4); put32(40);
  out.header(width, height, frameBytes);
  put("LIST", 4); put32(moviSize); put("movi", 4);
  for (DWORD i = 0; i < count && out.ok; ++i) {
    put("00db", 4); put32(frameBytes);
    out.frame(width, height, renderFrame(i));
  }
  put("idx1", 4); put32(idxSize);
  for (DWORD i = 0; i < count && out.ok; ++i) {
    put("00db", 4);
    put32(0x10);
    put32(4 + i * (8 + frameBytes));
    put32(frameBytes);
  }
  return out.finish();
}

inline void exportImage(HWND window) {
  wchar_t path[MAX_PATH] = L"mpr.jpg";
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = window;
  ofn.lpstrFilter = L"JPEG\0*.jpg;*.jpeg\0BMP\0*.bmp\0";
  ofn.lpstrFile = path;
  ofn.nMaxFile = MAX_PATH;
  ofn.Flags = OFN_OVERWRITEPROMPT;
  ofn.lpstrDefExt = L"jpg";
  if (!GetSaveFileNameW(&ofn)) return;
  renderPlane(g.active, 1, false);
  const Plane& p = g.plane[g.active];
  std::wstring lower = path;
  for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
  const bool bmp = lower.size() >= 4 && lower.compare(lower.size() - 4, 4, L".bmp") == 0;
  const bool ok = bmp ? saveBmp(path, p.w, p.h, p.rgb) : saveJpeg(path, p.w, p.h, p.rgb);
  if (!ok) MessageBoxW(window, L"Не удалось сохранить изображение.", L"3D MPR", MB_ICONERROR);
}

inline void exportCine(HWND window) {
  wchar_t path[MAX_PATH] = L"mpr-cine.avi";
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = window;
  ofn.lpstrFilter = L"AVI\0*.avi\0BMP sequence\0*.bmp\0";
  ofn.lpstrFile = path;
  ofn.nMaxFile = MAX_PATH;
  ofn.Flags = OFN_OVERWRITEPROMPT;
  ofn.lpstrDefExt = L"avi";
  if (!GetSaveFileNameW(&ofn)) return;
  std::wstring name = path;
  std::wstring lower = name;
  for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
  const bool bmpSeq = lower.size() >= 4 && lower.compare(lower.size() - 4, 4, L".bmp") == 0;
  std::wstring base = name;
  const auto dot = base.find_last_of(L'.');
  if (dot != std::wstring::npos) base.resize(dot);
  const V3 saved = g.center;
  const Plane& pl = g.plane[g.active];
  const double step = std::max(0.5, std::min({g.sx, g.sy, g.sz}));
  auto frame = [&](int i) -> const std::vector<std::uint8_t>& {
    g.center = add(saved, mul(pl.n, (i - 20) * step));
    renderPlane(g.active, 1, false);
    return pl.rgb;
  };
  bool ok = true;
  if (bmpSeq) {
    for (int i = 0; i < 41 && ok; ++i) {
      wchar_t suffix[16];
      swprintf(suffix, 16, L"-%02d.bmp", i + 1);
      const auto& rgb = frame(i);
      ok = saveBmp(base + suffix, pl.w, pl.h, rgb);
    }
  } else {
    ok = saveAvi(path, pl.area.right - pl.area.left, pl.area.bottom - pl.area.top, 41, frame);
  }
  g.center = saved;
  g.dirty = true;
  if (!ok) MessageBoxW(window, L"Не удалось сохранить видео или серию BMP.", L"3D MPR", MB_ICONERROR);
}

#ifndef _WIN32
inline void printPage(GtkPrintOperation*, GtkPrintContext* context, gint, gpointer data) {
  GdkPixbuf* image = GDK_PIXBUF(data);
  const double width = gtk_print_context_get_width(context);
  const double height = gtk_print_context_get_height(context);
  const int w = gdk_pixbuf_get_width(image), h = gdk_pixbuf_get_height(image);
  const double scale = std::min(width / w, height / h);
  cairo_t* cr = gtk_print_context_get_cairo_context(context);
  cairo_save(cr);
  cairo_translate(cr, (width - scale * w) / 2, (height - scale * h) / 2);
  cairo_scale(cr, scale, scale);
  gdk_cairo_set_source_pixbuf(cr, image, 0, 0);
  cairo_paint(cr);
  cairo_restore(cr);
}
#endif

inline void printWindow(HWND window) {
#ifdef _WIN32
  PRINTDLGW pd{};
  pd.lStructSize = sizeof(pd);
  pd.hwndOwner = window;
  pd.Flags = PD_RETURNDC | PD_NOPAGENUMS | PD_NOSELECTION;
  if (!PrintDlgW(&pd) || !pd.hDC) return;
  RECT rc{};
  GetClientRect(window, &rc);
  HDC src = GetDC(window);
  const int pw = GetDeviceCaps(pd.hDC, HORZRES);
  const int ph = GetDeviceCaps(pd.hDC, VERTRES);
  DOCINFOW di{};
  di.cbSize = sizeof(di);
  di.lpszDocName = L"3D MPR";
  StartDocW(pd.hDC, &di);
  StartPage(pd.hDC);
  SetStretchBltMode(pd.hDC, HALFTONE);
  StretchBlt(pd.hDC, 0, 0, pw, ph, src, 0, 0, rc.right, rc.bottom, SRCCOPY);
  EndPage(pd.hDC);
  EndDoc(pd.hDC);
  DeleteDC(pd.hDC);
  ReleaseDC(window, src);
#else
  GdkPixbuf* image = windowImage(window);
  if (!image) return;
  GtkPrintOperation* op = gtk_print_operation_new();
  gtk_print_operation_set_n_pages(op, 1);
  gtk_print_operation_set_job_name(op, "3D MPR");
  g_signal_connect(op, "draw-page", G_CALLBACK(printPage), image);
  GError* error = nullptr;
  gtk_print_operation_run(op, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG,
                          GTK_WINDOW(gtk_widget_get_toplevel(window)), &error);
  if (error) {
    MessageBoxW(window, linuxWide(error->message).c_str(), L"3D MPR", MB_ICONERROR);
    g_error_free(error);
  }
  g_object_unref(op);
  g_object_unref(image);
#endif
}

inline void showMenu(HWND window, int x, int y) {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, 1, L"Копировать в буфер");
  AppendMenuW(menu, MF_STRING, 2, L"Сохранить JPEG/BMP");
  AppendMenuW(menu, MF_STRING, 3, L"Видео AVI / серия BMP");
  AppendMenuW(menu, MF_STRING, 4, L"Печать");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, 5, L"Линейка (L)");
  AppendMenuW(menu, MF_STRING, 6, L"Эллипс (E)");
  AppendMenuW(menu, MF_STRING, 7, L"Угол: три клика (A)");
  AppendMenuW(menu, MF_STRING, 12, L"Карандаш (P)");
  AppendMenuW(menu, MF_STRING, 13, L"Пороговый VOI: коробка + порог (V)");
  AppendMenuW(menu, MF_STRING, 14, L"Сферический VOI (S)");
  AppendMenuW(menu, MF_STRING, 15, L"CPR: криволинейная реконструкция по кривой (C)");
  AppendMenuW(menu, MF_STRING, 24, L"CPR: автотрекинг артерии (КТ-АГ, по точкам)");
  if (g.cprLengthMm > 0.0) {
    AppendMenuW(menu, MF_STRING, 16,
                g.cprVisible ? L"CPR: вернуться к плоскостям (Esc)" : L"CPR: показать реконструкцию");
    AppendMenuW(menu, MF_STRING, 20,
                g.cprMode == 1 ? L"CPR: режим — изогнутый Projected → выпрямленный (Tab)"
                               : L"CPR: режим — выпрямленный Straightened → изогнутый (Tab)");
    AppendMenuW(menu, MF_STRING, 21, g.cprGuide ? L"CPR: пунктир кривой — скрыть (O / K)"
                                                 : L"CPR: пунктир кривой — показать (O / K)");
    AppendMenuW(menu, MF_STRING, 22,
                g.cprAnatomy ? L"CPR: панель анатомии — скрыть (Q / F3)"
                             : L"CPR: панель анатомии и 3D-курсор (Q / F3)");
    AppendMenuW(menu, MF_STRING, 23, L"CPR: перевернуть ориентацию (V)");
    AppendMenuW(menu, MF_STRING, 25, g.cprStenosisVisible ? L"CPR: профиль просвета и стеноз (NASCET) — скрыть" : L"CPR: профиль просвета и стеноз (NASCET)");
  }
  AppendMenuW(menu, MF_STRING, 17, L"Стереть измерения");
  AppendMenuW(menu, MF_STRING, 18, L"Порог VOI: −5 %   ( [ )");
  AppendMenuW(menu, MF_STRING, 19, L"Порог VOI: +5 %   ( ] )");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, 8, L"Синхронизация окна во всех плоскостях");
  AppendMenuW(menu, MF_STRING, 9, L"Синхронизация с 3D-курсором");
  AppendMenuW(menu, MF_STRING, 10, L"Центрирование: всегда / если скрыт / никогда");
  {
    static const wchar_t* qualityNames[3] = {L"скорость", L"баланс", L"чёткость"};
    wchar_t item[128];
    swprintf(item, 128, L"Качество: скорость / баланс / чёткость  (сейчас: %ls)",
             qualityNames[std::clamp(g.quality, 0, 2)]);
    AppendMenuW(menu, MF_STRING, 11, item);
  }
  POINT pt{x, y};
  ClientToScreen(window, &pt);
  const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, window, nullptr);
  DestroyMenu(menu);
  if (cmd == 1) copyWindow(window);
  if (cmd == 2) exportImage(window);
  if (cmd == 3) exportCine(window);
  if (cmd == 4) printWindow(window);
  if (cmd == 5) g.tool = 5;
  if (cmd == 6) g.tool = 6;
  if (cmd == 7) { resetDraftState(); g.tool = 7; }
  if (cmd == 8) g.syncWindow = !g.syncWindow;
  if (cmd == 9) g.syncCursor = !g.syncCursor;
  if (cmd == 10) g.centerMode = (g.centerMode + 1) % 3;
  if (cmd == 11) g.quality = (g.quality + 1) % 3;
  if (cmd == 12) g.tool = 8;
  if (cmd == 13) g.tool = 9;
  if (cmd == 14) g.tool = 10;
  if (cmd == 15) { resetDraftState(); g.cprVisible = false; g.tool = 11; }
  if (cmd == 24) { resetDraftState(); g.cprVisible = false; g.tool = 12; }
  if (cmd == 16 && g.cprLengthMm > 0.0) g.cprVisible = !g.cprVisible;
  if (cmd == 20) toggleCprMode();
  if (cmd == 21) g.cprGuide = !g.cprGuide;
  if (cmd == 22) {
    g.cprAnatomy = !g.cprAnatomy;
    g.cprCursorLocked = false;
    if (g.cprAnatomy && !g.cprCursorValid) cprInitCursorDefault(true);
    cprFitView();
  }
  if (cmd == 25 && g.cprVisible && g.cprLengthMm > 0.0) {
    g.cprStenosisVisible = !g.cprStenosisVisible;
    if (g.cprStenosisVisible) ensureCprStenosis();
  }
  if (cmd == 23) {
    g.cprFlipped = !g.cprFlipped;
    buildCprCurve();
    if (g.cprCursorValid) g.cprCursorS = std::clamp(g.cprLengthMm - g.cprCursorS, 0.0, g.cprLengthMm);
    ++g.cprEpoch;
  }
  if (cmd == 17) {
    g.measures.clear();
    g.cprMeasures.clear();
    g.cprDrafting = false;
    ++g.measuresEpoch;
  }
  if (cmd == 18) adjustThresholdPercent(-5);
  if (cmd == 19) adjustThresholdPercent(+5);
  g.dirty = true;
  InvalidateRect(window, nullptr, FALSE);
}

inline void applyPreset(int index) {
  struct Preset { float ww; float wl; };
  const Preset presets[] = {{1500, -600}, {2000, 300}, {80, 40}, {600, 150}, {400, 40}, {350, 40}};
  if (index < 0 || index >= 6) return;
  g.ww = presets[index].ww;
  g.wl = presets[index].wl;
  for (int i = 0; i < 3; ++i) {
    g.planeWw[i] = g.ww;
    g.planeWl[i] = g.wl;
  }
  g.dirty = true;
}

inline LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_PAINT:
      paint(window);
      return 0;
    case WM_SIZE:
      g.clientW = std::max(1, static_cast<int>(GET_X_LPARAM(lParam)));
      g.clientH = std::max(1, static_cast<int>(GET_Y_LPARAM(lParam)));
      g.dirty = true;
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_LBUTTONDBLCLK: {
      if (g.cprVisible) return 0;
      if (g.tool == 11) {
        // Двойной клик по кривой CPR — построить реконструкцию.
        finishCprCurve();
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.tool == 12 && g.cprPts.size() >= 2) {
        finishCprCurve(/*keepAutoTrack=*/true);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.tool == 7) return 0;  // угол: клики ставят точки, двойной клик лишний
      const int plane = hitPlane(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
      if (plane >= 0) {
        g.active = plane;
        g.maximized = g.maximized == plane ? -1 : plane;
        g.dirty = true;
      }
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    }
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_LBUTTONDOWN: {
      SetFocus(window);
      const int x = GET_X_LPARAM(lParam);
      const int y = GET_Y_LPARAM(lParam);
      if (mprDockHit(x, y)) {
        if (message == WM_LBUTTONDOWN) {
          const int bid = mprDockHitId(x, y);
          switch (bid) {
            case 0: g.tool = 0; g.cprVisible = false; g.dirty = true; break;
            case 1: g.tool = (g.tool == 1 ? 0 : 1); break;
            case 2: g.tool = (g.tool == 2 ? 0 : 2); break;
            case 3: g.tool = (g.tool == 4 ? 0 : 4); break;
            case 4: g.tool = (g.tool == 3 ? 0 : 3); break;
            case 5: cycleSlabMode(); g.dirty = true; break;
            case 6: g.layout = (g.layout + 1) % 6; g.maximized = -1; g.dirty = true; break;
            case 7: g.overlays = !g.overlays; break;
            case 8: g.tool = (g.tool == 5 ? 0 : 5); break;
            case 9: g.tool = (g.tool == 6 ? 0 : 6); break;
            case 10:
              if (g.cprVisible) {
                toggleCprMode();
              } else if (g.tool == 12 && g.cprPts.size() >= 2) {
                finishCprCurve(/*keepAutoTrack=*/true);
              } else {
                g.tool = (g.tool == 11 ? 0 : 11);
              }
              g.dirty = true;
              break;
            case 11:
              if (g.tool == 12) {
                g.tool = 0;
                g.autoTrackWaypoints.clear();
                g.autoTrackSegCounts.clear();
              } else {
                resetDraftState();
                g.cprVisible = false;
                g.tool = 12;
              }
              g.dirty = true;
              break;
            case 12: showMenu(window, x, std::max(10, static_cast<int>(g.dockBounds.top) - 10)); return 0;
            case 13: resetScene(); g.dirty = true; break;
            case 14:
              if (g.cprVisible && g.cprLengthMm > 0.0) {
                g.cprStenosisVisible = !g.cprStenosisVisible;
                if (g.cprStenosisVisible) ensureCprStenosis();
              }
              break;
            default: break;
          }
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      if (g.cprVisible) {
        if (message == WM_LBUTTONDOWN && g.cprStenosisVisible && g.cprStenosis.ok &&
            g.cprStenosisPlotRect.right > g.cprStenosisPlotRect.left &&
            x >= g.cprStenosisPlotRect.left && x <= g.cprStenosisPlotRect.right &&
            y >= g.cprStenosisPlotRect.top && y <= g.cprStenosisPlotRect.bottom) {
          cprJumpToStenosisX(x);
          g.drag = 19;
          SetCapture(window);
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        const int refIdx = hitCprRefPanel(x, y);
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        g.cprActiveRef = refIdx;
        g.cprDragRef = refIdx;
        g.last = POINT{x, y};
        g.press = POINT{x, y};
        g.moved = false;
        if (refIdx >= 0) {
          if (message == WM_LBUTTONDOWN && g.tool == 12) {
            V3 mm{};
            if (cprRefScreenToMm(refIdx, x, y, mm)) {
              runVesselAutoTrack(std::min(refIdx, 2), mm, /*inCprView=*/true);
              InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
          }
          if (message == WM_LBUTTONDOWN && (g.tool == 5 || g.tool == 6)) {
            V3 mm{};
            if (cprRefScreenToMm(refIdx, x, y, mm)) {
              const Plane& rp = g.cprRef[refIdx];
              g.cprDraft = CprMeasure{};
              g.cprDraft.kind = (g.tool == 5) ? 1 : 2;
              g.cprDraft.target = refIdx;
              g.cprDraft.a3 = mm;
              g.cprDraft.b3 = mm;
              g.cprDraft.u = rp.renderedU;
              g.cprDraft.v = rp.renderedV;
              g.cprDraft.n = rp.renderedN;
              g.cprDraft.crossS = g.cprCursorS;
              g.cprDrafting = true;
              g.drag = 18;
              SetCapture(window);
              InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
          }
          if (message == WM_RBUTTONDOWN) {
            g.rightClick = true;
            g.rightAt = POINT{x, y};
            g.drag = 14;  // ПКМ по панели анатомии: окно (W/L), короткий клик — меню
          } else if (message == WM_MBUTTONDOWN) {
            g.drag = 14;  // СКМ: окно (W/L)
          } else if (g.tool == 3 || ctrl) {
            g.drag = 16;  // зум панели анатомии
          } else {
            g.drag = 17;  // панорама панели анатомии (короткий клик — 3D-курсор)
          }
          SetCapture(window);
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        // Основная панель CPR
        if (message == WM_LBUTTONDOWN && (g.tool == 5 || g.tool == 6)) {
          double px = 0.0, py = 0.0;
          if (cprMainScreenToPhys(x, y, px, py)) {
            g.cprDraft = CprMeasure{};
            g.cprDraft.kind = (g.tool == 5) ? 1 : 2;
            g.cprDraft.target = -1;
            g.cprDraft.cprMode = g.cprMode;
            g.cprDraft.ax = px;
            g.cprDraft.ay = py;
            g.cprDraft.bx = px;
            g.cprDraft.by = py;
            g.cprDrafting = true;
            g.drag = 18;
            SetCapture(window);
            InvalidateRect(window, nullptr, FALSE);
          }
          return 0;
        }
        if (message == WM_MBUTTONDOWN) {
          g.drag = 14;
        } else if (message == WM_RBUTTONDOWN) {
          g.rightClick = true;
          g.rightAt = POINT{x, y};
          g.drag = shift ? 14 : 13;
        } else if (g.tool == 3 || ctrl) {
          g.drag = 15;  // зум основной панели CPR
        } else {
          g.drag = 11;  // панорама основной панели CPR
        }
        SetCapture(window);
        return 0;
      }
      const int plane = hitPlane(x, y);
      if (plane < 0) return 0;
      if (message == WM_LBUTTONDOWN && g.maximized < 0) {
        RECT client{};
        GetClientRect(window, &client);
        const int W = client.right;
        const int H = client.bottom;
        const int xa = static_cast<int>(W * g.splitA);
        const int xb = static_cast<int>(W * g.splitB);
        const int ya = static_cast<int>(H * g.splitA);
        const int yb = static_cast<int>(H * g.splitB);
        int split = 0;
        if ((g.layout <= 2 && (std::abs(x - xa) < 5 || (g.layout == 2 && std::abs(x - xb) < 5))) ||
            (g.layout >= 3 && (std::abs(y - ya) < 5 || (g.layout == 5 && std::abs(y - yb) < 5)))) {
          split = 1;
        }
        if (split) {
          g.drag = 10;
          g.last = POINT{x, y};
          SetCapture(window);
          return 0;
        }
      }
      g.active = plane;
      g.last = POINT{x, y};
      g.press = POINT{x, y};
      g.moved = false;
      SetCapture(window);
      const bool alt = GetKeyState(VK_MENU) < 0;
      const bool ctrl = GetKeyState(VK_CONTROL) < 0;
      const bool shift = GetKeyState(VK_SHIFT) < 0;
      if (message == WM_RBUTTONDOWN) {
        g.rightClick = true;
        g.rightAt = POINT{x, y};
        g.drag = 6;
      } else if (message == WM_LBUTTONDOWN && g.tool == 7) {
        // Угол по трём кликам: вершина → конец первой стороны → конец второй.
        double ix = 0, iy = 0;
        screenToImage(plane, x, y, ix, iy);
        const V3 pt = imageToMm(plane, ix, iy);
        if (g.angleStage == 0) {
          g.angleVertex = pt;
          g.angleStage = 1;
          g.dragPlane = plane;
        } else if (g.angleStage == 1 && plane == g.dragPlane) {
          g.angleFirst = pt;
          g.angleStage = 2;
        } else if (g.angleStage == 2 && plane == g.dragPlane) {
          Measure m;
          m.kind = 3;
          m.plane = plane;
          m.b = g.angleVertex;  // вершина угла
          m.a = g.angleFirst;
          m.c = pt;
          m.u = g.plane[plane].u;
          m.v = g.plane[plane].v;
          m.n = g.plane[plane].n;
          g.measures.push_back(m);
          ++g.measuresEpoch;
          g.angleStage = 0;
          g.tool = 0;
        }
        g.drag = 0;
        ReleaseCapture();
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      } else if (message == WM_LBUTTONDOWN && g.tool == 12) {
        double ix = 0, iy = 0;
        screenToImage(plane, x, y, ix, iy);
        runVesselAutoTrack(plane, imageToMm(plane, ix, iy));
        g.drag = 0;
        ReleaseCapture();
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      } else if (message == WM_LBUTTONDOWN && g.tool == 11) {
        // CPR: клики ставят узлы кривой, Enter или двойной клик — построить.
        double ix = 0, iy = 0;
        screenToImage(plane, x, y, ix, iy);
        if (!g.cprPlaneSet) {
          g.cprPlane = plane;
          g.cprPlaneSet = true;
          g.cprN = g.plane[plane].n;  // нормаль панели первой точки
          g.cprU = g.plane[plane].u;  // оси панели — базис плоскости проекции
          g.cprV = g.plane[plane].v;
        }
        // Узлы можно ставить в любой из трёх панелей: линия трёхмерная.
        g.cprPts.push_back(imageToMm(plane, ix, iy));
        g.drag = 0;
        ReleaseCapture();
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      } else if (g.tool == 3) g.drag = 6;
      else if (message == WM_MBUTTONDOWN) g.drag = 8;
      else if (alt && ctrl) g.drag = 5;
      else if (alt || g.tool == 1) g.drag = 4;
      else if (shift || g.tool == 4) g.drag = 7;
      else if (g.tool == 2) g.drag = 5;
      else if (g.tool >= 5) {
        const int kind = kindForTool(g.tool);
        if (kind > 0) {
          g.drag = 9;
          double ix = 0, iy = 0;
          screenToImage(plane, x, y, ix, iy);
          g.draft = Measure{};
          g.draft.kind = kind;
          g.draft.plane = plane;
          g.draft.a = imageToMm(plane, ix, iy);
          g.draft.b = g.draft.a;
          g.draft.c = g.draft.a;
          g.draft.u = g.plane[plane].u;
          g.draft.v = g.plane[plane].v;
          g.draft.n = g.plane[plane].n;
          g.draft.voiPercent = g.thresholdPercent;
          if (kind == 4) g.draft.pts.push_back(g.draft.a);
          g.drafting = true;
        } else {
          g.drag = 1;
        }
      } else {
        if (message == WM_LBUTTONDOWN) {
          int mi = -1, mh = 0;
          if (hitMeasureHandle(plane, x, y, mi, mh)) {
            g.editMeasure = mi;
            g.editHandle = mh;
            g.drag = 12;
            g.dragPlane = plane;
            g.last = POINT{x, y};
            double ex = 0, ey = 0;
            screenToImage(plane, x, y, ex, ey);
            g.editStartMm = imageToMm(plane, ex, ey);
            g.editLastMm = g.editStartMm;
            if (mh < 0 && mi >= 0 && mi < static_cast<int>(g.measures.size())) {
              const Measure& em = g.measures[static_cast<std::size_t>(mi)];
              g.editBoxStart[0] = em.ubX0;
              g.editBoxStart[1] = em.ubY0;
              g.editBoxStart[2] = em.ubZ0;
              g.editBoxStart[3] = em.ubX1;
              g.editBoxStart[4] = em.ubY1;
              g.editBoxStart[5] = em.ubZ1;
              g.editSeedStart[0] = em.seedI;
              g.editSeedStart[1] = em.seedJ;
              g.editSeedStart[2] = em.seedK;
            }
            return 0;
          }
        }
        const POINT c = mmToScreen(plane, g.center);
        const double dist = std::hypot(x - c.x, y - c.y);
        g.drag = 1;
        if (g.axes && dist < 12) {
          g.drag = 2;   // центр перекрестия — перенос точки реконструкции
        } else if (g.axes) {
          // Тянем саму линию перекрестия — крутим плоскость реконструкции.
          // Раньше это требовало Ctrl и почти не находили. Листание — клик
          // мимо линий.
          for (int other = 0; other < 3; ++other) {
            if (other == plane) continue;
            const V3 dir = norm(cross(g.plane[plane].n, g.plane[other].n));
            const double adx = dot(dir, g.plane[plane].u);
            const double ady = dot(dir, g.plane[plane].v);
            const double vx = x - c.x;
            const double vy = y - c.y;
            const double crossv = std::fabs(vx * ady - vy * adx);
            if (crossv < 8 && dist > 14) {
              g.drag = 3;
              g.dragAxis = other;
              g.dragAngle = std::atan2(vy, vx);
              break;
            }
          }
        }
        if (y < g.plane[plane].area.top + 20 && x < g.plane[plane].area.left + 140) {
          cycleSlabMode();
          g.drag = 0;
        }
        (void)ctrl;
      }
      g.dragPlane = plane;
      return 0;
    }
    case WM_MOUSEMOVE: {
      const int x = GET_X_LPARAM(lParam);
      const int y = GET_Y_LPARAM(lParam);
      if (g.drag == 0) {
        // Мышь без кнопки: подсветка нижней капсулы, резиновая нить и живой 3D-курсор.
        const int nextDockHover = mprDockHitId(x, y);
        const bool dockChanged = nextDockHover != g.dockHover;
        g.dockHover = nextDockHover;
        const bool moved = !g.hoverValid || g.hover.x != x || g.hover.y != y;
        g.hover = POINT{x, y};
        g.hoverValid = true;
        if (dockChanged) InvalidateRect(window, nullptr, FALSE);
        if (moved && g.cprVisible && g.cprAnatomy && !g.cprCursorLocked) {
          V3 mm{};
          double s = 0.0, t = 0.0;
          if (cprScreenToMm(x, y, mm, &s, &t)) {
            cprSetCursorFromPoint(mm, s, t, false);
            g.dirty = true;
          }
        }
        if (moved && (g.tool == 7 || g.tool == 11 || g.tool == 12 || g.cprVisible)) {
          if (g.tool == 7 || g.tool == 11 || g.tool == 12) g.dirty = true;
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      const int dx = x - g.last.x;
      const int dy = y - g.last.y;
      if (g.drag == 19) {
        cprJumpToStenosisX(x);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.drag == 11) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        // CPR: выпрямленный — сдвиг вдоль кривой, изогнутый — панорама кадра.
        if (g.cprMode == 1) {
          g.cprPanX += dx;
          g.cprPanY += dy;
        } else {
          g.cprPanY = std::clamp(g.cprPanY - dy, 0.0, cprMaxPan());
        }
        g.last = POINT{x, y};
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.drag == 13) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        // CPR: поворот — в выпрямленном вокруг центральной линии (scanDir),
        // в изогнутом — нормали плоскости проекции вокруг главной оси кривой.
        g.cprAngle -= dx * 0.01;
        g.last = POINT{x, y};
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (g.drag == 14) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        // CPR и панели анатомии: регулировка окна (W/L) ПКМ по анатомии или СКМ.
        const float sens = std::clamp(g.ww * 0.004f, 0.5f, 8.0f);
        g.ww = std::max(1.0f, g.ww + dx * sens);
        g.wl += dy * sens;
        if (g.syncWindow) {
          for (int i = 0; i < 3; ++i) {
            g.planeWw[i] = g.ww;
            g.planeWl[i] = g.wl;
          }
        }
        g.last = POINT{x, y};
        g.progressive = true;
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (g.drag == 15) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        g.cprPixel = std::clamp(g.cprPixel * (1.0 + dy * 0.01), 0.01, 5.0);
        if (g.cprMode == 0) g.cprPanY = std::clamp(g.cprPanY, 0.0, cprMaxPan());
        g.last = POINT{x, y};
        g.progressive = true;
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (g.drag == 16) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        const int idx = g.cprDragRef;
        if (idx >= 0 && idx < 4) {
          g.cprRefZoom[idx] = std::clamp(g.cprRefZoom[idx] * (1.0 - dy * 0.01), 0.5, 16.0);
        }
        g.last = POINT{x, y};
        g.progressive = true;
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (g.drag == 17) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        const int idx = g.cprDragRef;
        if (idx >= 0 && idx < 4 && g.moved) {
          const double mmPx = std::max(g.cprRef[idx].renderedMm, 1e-4);
          g.cprRefPanX[idx] -= dx * mmPx;
          g.cprRefPanY[idx] -= dy * mmPx;
        }
        g.last = POINT{x, y};
        g.progressive = true;
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (g.drag == 18 && g.cprDrafting) {
        if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
        if (g.cprDraft.target < 0) {
          double px = 0.0, py = 0.0;
          if (cprMainScreenToPhys(x, y, px, py)) {
            g.cprDraft.bx = px;
            g.cprDraft.by = py;
          }
        } else {
          V3 mm{};
          if (cprRefScreenToMm(g.cprDraft.target, x, y, mm)) {
            g.cprDraft.b3 = mm;
          }
        }
        g.last = POINT{x, y};
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (g.drag == 12) {
        // Ручка — меняем размер; тело фигуры — переносим её целиком.
        const int plane = g.dragPlane;
        if (g.editMeasure >= 0 && g.editMeasure < static_cast<int>(g.measures.size())) {
          Measure& em = g.measures[static_cast<std::size_t>(g.editMeasure)];
          double ix = 0, iy = 0;
          screenToImage(plane, x, y, ix, iy);
          const V3 p = imageToMm(plane, ix, iy);
          if (g.editHandle >= 0) {
            dragMeasureHandle(em, g.editHandle, p, plane);
          } else if (em.kind == 5) {
            translateThresholdVoi(em, sub(p, g.editStartMm));
          } else {
            translateMeasure(em, sub(p, g.editLastMm));
          }
          g.editLastMm = p;
        }
        g.last = POINT{x, y};
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
      }
      if (std::abs(x - g.press.x) > 3 || std::abs(y - g.press.y) > 3) g.moved = true;
      const int plane = g.dragPlane;
      if (g.drag == 10) {
        g.dirty = true;
        RECT client{};
        GetClientRect(window, &client);
        if (g.layout <= 2) {
          const double f = x / static_cast<double>(std::max(1L, client.right));
          if (g.layout == 2 && std::abs(x - static_cast<int>(client.right * g.splitB)) <
                                  std::abs(x - static_cast<int>(client.right * g.splitA))) {
            g.splitB = std::clamp(f, g.splitA + 0.08, 0.92);
          } else {
            g.splitA = std::clamp(f, 0.08, (g.layout == 2 ? g.splitB : 1.0) - 0.08);
          }
        } else {
          const double f = y / static_cast<double>(std::max(1L, client.bottom));
          if (g.layout == 5 && std::abs(y - static_cast<int>(client.bottom * g.splitB)) <
                                  std::abs(y - static_cast<int>(client.bottom * g.splitA))) {
            g.splitB = std::clamp(f, g.splitA + 0.08, 0.92);
          } else {
            g.splitA = std::clamp(f, 0.08, (g.layout == 5 ? g.splitB : 1.0) - 0.08);
          }
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.drag == 1) {
        // Шаг в миллиметрах на экранный пиксель, а не на пиксель буфера.
        // При протяжке буфер уменьшается, и шаг от его размера прыгал.
        const Map mapped = mapOf(plane);
        const double mmPerScreen = pixelMm(plane) / std::max(mapped.fit, 1e-6);
        moveCenter(add(g.center, mul(g.plane[plane].n, -dy * mmPerScreen)));
      } else if (g.drag == 2) {
        double ix = 0, iy = 0;
        screenToImage(plane, x, y, ix, iy);
        moveCenter(imageToMm(plane, ix, iy));
      } else if (g.drag == 3) {
        const POINT c = mmToScreen(plane, g.center);
        const double angle = std::atan2(y - c.y, x - c.x);
        double delta = angle - g.dragAngle;
        g.dragAngle = angle;
        rotateOthers(plane, delta);
      } else if (g.drag == 4) {
        const double ax = dy * 0.01;
        const double ay = dx * 0.01;
        Plane& p = g.plane[plane];
        p.n = norm(rotateAround(p.n, p.u, ax));
        p.v = norm(rotateAround(p.v, p.u, ax));
        p.n = norm(rotateAround(p.n, p.v, ay));
        p.u = norm(rotateAround(p.u, p.v, ay));
        // Keep the other two planes perpendicular to the rotated plane.
        g.plane[(plane + 1) % 3].n = p.u;
        g.plane[(plane + 1) % 3].u = p.v;
        g.plane[(plane + 1) % 3].v = norm(cross(p.u, p.v));
        g.plane[(plane + 2) % 3].n = p.v;
        g.plane[(plane + 2) % 3].u = p.u;
        g.plane[(plane + 2) % 3].v = norm(cross(p.v, p.u));
        g.dirty = true;
      } else if (g.drag == 5) {
        const double angle = dx * 0.01;
        Plane& p = g.plane[plane];
        p.u = rotateAround(p.u, p.n, angle);
        p.v = rotateAround(p.v, p.n, angle);
        g.dirty = true;
      } else if (g.drag == 6) {
        g.plane[plane].zoom = std::clamp(g.plane[plane].zoom * (1.0 - dy * 0.01), 0.2, 12.0);
      } else if (g.drag == 7) {
        g.plane[plane].panX += dx;
        g.plane[plane].panY += dy;
      } else if (g.drag == 8) {
        if (g.syncWindow) {
          g.ww = std::max(1.0f, g.ww + dx * 2.0f);
          g.wl += dy * 2.0f;
        } else {
          g.planeWw[plane] = std::max(1.0f, g.planeWw[plane] + dx * 2.0f);
          g.planeWl[plane] += dy * 2.0f;
        }
        g.dirty = true;
      } else if (g.drag == 9) {
        double ix = 0, iy = 0;
        screenToImage(plane, x, y, ix, iy);
        const V3 cur = imageToMm(plane, ix, iy);
        g.draft.b = cur;
        if (g.draft.kind == 3) g.draft.c = g.draft.b;
        if (g.draft.kind == 4) {
          // Карандаш: точка штриха на каждом шаге в два экранных пикселя.
          const double step = mmPerScreen(plane) * 2.0;
          if (g.draft.pts.empty() || len(sub(cur, g.draft.pts.back())) >= step) {
            g.draft.pts.push_back(cur);
          }
        }
      }
      g.last = POINT{x, y};
      // Не блокируем UI полным пересчётом на каждый WM_MOUSEMOVE:
      // только помечаем dirty, Windows сливает WM_PAINT.
      // Зум, панорама, крен и измерения тоже меняют картинку во время
      // протяжки. Раньше dirty ставился только для листания и перекрестия,
      // поэтому масштаб применялся лишь после отпускания кнопки, а линии
      // перекрестия успевали уехать с анатомии.
      if (g.drag != 0 && g.drag != 9) {
        g.progressive = true;
        g.dirty = true;
      }
      InvalidateRect(window, nullptr, FALSE);
      // WM_PAINT низкоприоритетный: пока идут движения мыши, кадр может
      // ждать. Рисуем сразу, чтобы перекрестие не отставало от руки.
      UpdateWindow(window);
      return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP: {
      const int ux = GET_X_LPARAM(lParam);
      const int uy = GET_Y_LPARAM(lParam);
      const bool menuClick = message == WM_RBUTTONUP && g.rightClick &&
                             std::abs(ux - g.rightAt.x) < 4 && std::abs(uy - g.rightAt.y) < 4;
      g.rightClick = false;
      if (menuClick) {
        g.drag = 0;
        ReleaseCapture();
        showMenu(window, ux, uy);
        return 0;
      }
      if (g.drag == 18) {
        g.drag = 0;
        g.cprDragRef = -1;
        g.progressive = false;
        ReleaseCapture();
        if (g.cprDrafting) {
          CprMeasure fin = g.cprDraft;
          const double span =
              fin.target < 0 ? std::hypot(fin.bx - fin.ax, fin.by - fin.ay) : len(sub(fin.b3, fin.a3));
          if (span >= 0.2) {
            if (fin.kind == 2) computeCprMeasureRoi(fin);
            g.cprMeasures.push_back(fin);
          }
          g.cprDrafting = false;
          g.tool = 0;
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.drag == 19) {
        g.drag = 0;
        ReleaseCapture();
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g.drag == 11 || g.drag == 13 || g.drag == 14 || g.drag == 15 || g.drag == 16 || g.drag == 17) {
        const int prevDrag = g.drag;
        const int prevRef = g.cprDragRef;
        g.drag = 0;
        g.cprDragRef = -1;
        g.progressive = false;
        ReleaseCapture();
        if (prevDrag == 11 && !g.moved) {
          V3 mm{};
          double s = 0.0, t = 0.0;
          if (cprScreenToMm(ux, uy, mm, &s, &t)) {
            if (g.cprAnatomy) {
              g.cprCursorLocked = !g.cprCursorLocked;
            }
            cprSetCursorFromPoint(mm, s, t, true);
            g.dirty = true;
            InvalidateRect(window, nullptr, FALSE);
          }
        } else if (prevDrag == 17 && !g.moved && prevRef >= 0 && prevRef < 3) {
          V3 mm{};
          if (cprRefScreenToMm(prevRef, ux, uy, mm)) {
            g.cprCursorLocked = true;
            g.cprCursorMm = mm;
            g.cprCursorValid = true;
            g.center = mm;
            publishCursor();
            g.dirty = true;
            InvalidateRect(window, nullptr, FALSE);
          }
        } else if (prevDrag == 14 || prevDrag == 15 || prevDrag == 16 || prevDrag == 17) {
          g.dirty = true;
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      if (g.drafting) {
        Measure finished = g.draft;
        bool keep = true;
        if (finished.kind == 2) computeEllipseRoi(finished);
        if (finished.kind == 4) keep = finished.pts.size() >= 2;
        if (finished.kind == 5) {
          // Пороговый VOI как в обычном режиме: коробка в индексах вокселей,
          // маска связной компоненты; клик — куб ±10 мм вокруг точки.
          computeThresholdVoi(finished);
          keep = finished.ubX1 >= finished.ubX0;  // пустая коробка тоже остаётся — её можно растянуть
        }
        if (finished.kind == 6) {
          computeSphereVoi(finished);
          keep = finished.voiRadiusMm >= 0.5;
        }
        if (keep) {
          g.measures.push_back(std::move(finished));
          ++g.measuresEpoch;
        }
        g.drafting = false;
        g.tool = 0;
      }
      // Клик без протяжки ставит 3D-курсор в точку на текущей плоскости.
      if (message == WM_LBUTTONUP && !g.moved && g.drag == 1 && g.tool == 0) {
        double ix = 0, iy = 0;
        screenToImage(g.dragPlane, ux, uy, ix, iy);
        const V3 next = imageToMm(g.dragPlane, ix, iy);
        moveCenter(next);
      }
      g.drag = 0;
      g.editMeasure = -1;
      ReleaseCapture();
      g.progressive = false;
      g.dirty = true;
      flushCursorPublish();
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      ScreenToClient(window, &pt);
      if (g.cprVisible) {
        const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        const int notches = delta / 120;
        const int count = notches == 0 ? (delta > 0 ? 1 : -1) : notches;
        const int refIdx = hitCprRefPanel(pt.x, pt.y);
        if (refIdx >= 0) {
          g.cprActiveRef = refIdx;
          if (GetKeyState(VK_CONTROL) < 0 || g.tool == 3) {
            const double factor = std::pow(1.2, static_cast<double>(count));
            g.cprRefZoom[refIdx] = std::clamp(g.cprRefZoom[refIdx] * factor, 0.5, 16.0);
          } else if (refIdx < 3) {
            const V3 n = g.startPlane[refIdx].n;
            const double step = std::max(0.2, std::fabs(n.x) * g.sx + std::fabs(n.y) * g.sy + std::fabs(n.z) * g.sz);
            if (!g.cprCursorValid) cprInitCursorDefault(false);
            V3 next = add(g.cprCursorMm, mul(n, -step * count));
            clampCenter(next);
            g.cprCursorMm = next;
            g.cprCursorLocked = true;
            g.cprCursorValid = true;
            g.center = next;
            publishCursor();
          } else {
            g.cprCursorS = std::clamp(g.cprCursorS - count * 1.5, 0.0, g.cprLengthMm);
            V3 cPt, cTan, cN, cB;
            cprSampleAt(g.cprCursorS, cPt, cTan, cN, cB);
            cprSetCursorFromPoint(cPt, g.cprCursorS, 0.0, true);
            g.cprCursorLocked = true;
          }
          g.dirty = true;
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        if (GetKeyState(VK_CONTROL) < 0 || g.tool == 3) {
          g.cprPixel = std::clamp(g.cprPixel * (count > 0 ? 0.8 : 1.25), 0.01, 5.0);
          if (g.cprMode == 0) g.cprPanY = std::clamp(g.cprPanY, 0.0, cprMaxPan());
        } else if (g.cprMode == 1) {
          // Колесо — листание по глубине вдоль нормали Π (шаг — один слой по
          // ней), а не сдвиг кадра на 48 px с пересборкой карты Вороного.
          const CprProj pr = cprProjection();
          const double step = pr.ok ? std::max(0.2, std::fabs(pr.N.x) * g.sx +
                                                       std::fabs(pr.N.y) * g.sy +
                                                       std::fabs(pr.N.z) * g.sz)
                                    : 1.0;
          g.cprDepthOff -= count * step;
        } else {
          g.cprPanY = std::clamp(g.cprPanY - count * 48.0, 0.0, cprMaxPan());
        }
        g.dirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      const int plane = hitPlane(pt.x, pt.y);
      if (plane < 0) return 0;
      g.active = plane;
      const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
      // Один щелчок колеса — один срез вдоль нормали этой плоскости,
      // а не доля минимального шага вокселя.
      const V3 n = g.plane[plane].n;
      const double step = std::max(0.2, std::fabs(n.x) * g.sx + std::fabs(n.y) * g.sy + std::fabs(n.z) * g.sz);
      const int notches = delta / 120;
      const int count = notches == 0 ? (delta > 0 ? 1 : -1) : notches;
      moveCenter(add(g.center, mul(n, -step * count)));
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    }
    case WM_CONTEXTMENU:
      return 0;
    case WM_KEYDOWN: {
      const bool ctrl = GetKeyState(VK_CONTROL) < 0;
      if (wParam == VK_TAB) {
        // Tab — переключить режим CPR: выпрямленный ↔ изогнутый.
        if (g.cprVisible) toggleCprMode();
      } else if (wParam == VK_F3 && ctrl) {
        g.dirty = true;
        for (int i = 0; i < 3; ++i) {
          g.plane[i].panX = 0;
          g.plane[i].panY = 0;
        }
      } else if (g.cprVisible && (wParam == 'Q' || (wParam == VK_F3 && !ctrl))) {
        // Q / F3 в CPR — переключить синхронную панель анатомии и 3D-курсор.
        g.cprAnatomy = !g.cprAnatomy;
        g.cprCursorLocked = false;
        if (g.cprAnatomy) {
          V3 mm{};
          double s = 0.0, t = 0.0;
          if (g.hoverValid && cprScreenToMm(g.hover.x, g.hover.y, mm, &s, &t)) {
            cprSetCursorFromPoint(mm, s, t, true);
          } else if (!g.cprCursorValid) {
            cprInitCursorDefault(true);
          } else {
            publishCursor();
          }
        }
        cprFitView();
        g.dirty = true;
      } else if (g.cprVisible && wParam == 'V') {
        // V в CPR — перевернуть ориентацию (голова/дистальный отдел сверху ↔ снизу).
        g.cprFlipped = !g.cprFlipped;
        buildCprCurve();
        if (g.cprCursorValid) {
          g.cprCursorS = std::clamp(g.cprLengthMm - g.cprCursorS, 0.0, g.cprLengthMm);
        }
        ++g.cprEpoch;
        g.dirty = true;
      } else if (wParam == VK_F3) {
        g.axes = !g.axes;
      } else if (wParam == VK_F2) {
        cycleSlabMode();
      } else if (wParam == VK_ESCAPE) {
        if (g.tool == 12 && g.cprVisible) {
          g.tool = 0;
          g.autoTrackWaypoints.clear();
          g.autoTrackSegCounts.clear();
          g.dirty = true;
        } else if (g.cprVisible) {
          if (g.cprCursorValid) {
            g.center = g.cprCursorMm;
            recenterIfNeeded();
            publishCursor();
          }
          g.cprVisible = false;
          g.dirty = true;
        } else if (g.tool != 0 || g.angleStage != 0 || !g.cprPts.empty() || g.drafting) {
          resetDraftState();
          g.tool = 0;
          g.dirty = true;
        }
      } else if (g.cprVisible && g.cprMode == 0 &&
                 (wParam == '[' || wParam == VK_OEM_4 || wParam == ']' || wParam == VK_OEM_6)) {
        const bool widen = (wParam == ']' || wParam == VK_OEM_6);
        g.cprFovMm = std::clamp(g.cprFovMm * (widen ? 1.25 : 0.8), 10.0, 150.0);
        g.dirty = true;
      } else if (wParam == '[' || wParam == VK_OEM_4) {
        // WM_KEYDOWN шлёт VK_OEM_4/VK_OEM_6 (219/221), а не код символа.
        adjustThresholdPercent(-5);
      } else if (wParam == ']' || wParam == VK_OEM_6) {
        adjustThresholdPercent(+5);
      } else if (wParam == 'L') {
        resetDraftState();
        g.tool = 5;
      } else if (wParam == 'E') {
        resetDraftState();
        g.tool = 6;
      } else if (wParam == 'A') {
        resetDraftState();
        g.tool = 7;
      } else if (wParam == 'P') {
        resetDraftState();
        g.tool = 8;
      } else if (wParam == 'V') {
        resetDraftState();
        g.tool = 9;
      } else if (wParam == 'S') {
        resetDraftState();
        g.tool = 10;
      } else if (wParam == 'O') {
        if (g.cprVisible) { g.cprGuide = !g.cprGuide; g.dirty = true; }
      } else if (wParam == 'K') {
        if (g.cprVisible) { g.cprGuide = !g.cprGuide; g.dirty = true; }
      } else if (wParam == 'C') {
        resetDraftState();
        g.cprVisible = false;
        g.tool = 11;
      } else if (wParam == VK_BACK || wParam == VK_DELETE) {
        if (g.tool == 12 && !g.autoTrackWaypoints.empty()) {
          undoVesselAutoTrack();
        } else if (g.tool == 11 && !g.cprPts.empty()) {
          g.cprPts.pop_back();
          if (g.cprPts.empty()) g.cprPlaneSet = false;
          g.dirty = true;
        } else if (g.tool == 0 && g.angleStage == 0) {
          g.measures.clear();
          g.cprMeasures.clear();
          ++g.measuresEpoch;
        }
      } else if (wParam == VK_F4) {
        g.dirty = true;
        g.layout = (g.layout + 1) % 6;
        g.maximized = -1;
        if (g.layout == 2) { g.splitA = 1.0 / 3.0; g.splitB = 2.0 / 3.0; }
        else if (g.layout == 5) { g.splitA = 1.0 / 3.0; g.splitB = 2.0 / 3.0; }
        else { g.splitA = 0.5; g.splitB = 0.5; }
      } else if (wParam == VK_F11 && ctrl) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 1, L"Лёгкие");
        AppendMenuW(menu, MF_STRING, 2, L"Кости");
        AppendMenuW(menu, MF_STRING, 3, L"Мозг");
        AppendMenuW(menu, MF_STRING, 4, L"Ангио");
        AppendMenuW(menu, MF_STRING, 5, L"Брюшная полость");
        AppendMenuW(menu, MF_STRING, 6, L"По умолчанию");
        POINT pt{40, 40};
        ClientToScreen(window, &pt);
        const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD, pt.x, pt.y, 0, window, nullptr);
        DestroyMenu(menu);
        if (cmd == 6) {
          g.ww = g.defaultWw;
          g.wl = g.defaultWl;
          g.dirty = true;
        } else if (cmd >= 1) applyPreset(cmd - 1);
      } else if (wParam == VK_F11) {
        g.invert = !g.invert;
        g.dirty = true;
        if (HWND parent = GetParent(window)) InvalidateRect(parent, nullptr, FALSE);
      } else if (wParam == VK_F12) {
        g.overlays = !g.overlays;
      } else if (wParam == VK_RETURN || (wParam == ' ' && g.tool == 12 && !g.cprVisible)) {
        if (g.tool == 12 && g.cprPts.size() >= 2) {
          finishCprCurve(/*keepAutoTrack=*/true);
        } else if (g.tool == 11) {
          finishCprCurve();
        } else if (wParam == VK_RETURN) {
          g.dirty = true;
          g.maximized = g.maximized == g.active ? -1 : g.active;
        }
      } else if (wParam == 'Z' && ctrl) {
        if (g.tool == 12 && !g.autoTrackWaypoints.empty()) {
          undoVesselAutoTrack();
        }
      } else if (wParam == 'R' && ctrl) {
        resetScene();
      } else if (wParam == 'R') {
        g.tool = 1;
      } else if (wParam == 'T') {
        g.tool = 2;
      } else if (wParam == 'Z') {
        g.tool = 3;
      } else if (wParam == 'M') {
        g.tool = 4;
      } else if (wParam == 'W') {
        resetDraftState();
        g.tool = 0;
      } else if (wParam == VK_APPS) {
        showMenu(window, 20, 40);
      } else if (wParam == 'H') {
        g.thickness = std::min(80.0, g.thickness + 1.0);
        g.dirty = true;
      } else if (g.cprVisible && (wParam == VK_OEM_PLUS || wParam == VK_ADD)) {
        if (g.cprActiveRef >= 0 && g.cprActiveRef < 4) {
          g.cprRefZoom[g.cprActiveRef] = std::clamp(g.cprRefZoom[g.cprActiveRef] * 1.25, 0.5, 16.0);
        } else {
          g.cprPixel = std::max(0.01, g.cprPixel / 1.25);
          if (g.cprMode == 0) g.cprPanY = std::clamp(g.cprPanY, 0.0, cprMaxPan());
        }
        g.dirty = true;
      } else if (g.cprVisible && (wParam == VK_OEM_MINUS || wParam == VK_SUBTRACT)) {
        if (g.cprActiveRef >= 0 && g.cprActiveRef < 4) {
          g.cprRefZoom[g.cprActiveRef] = std::clamp(g.cprRefZoom[g.cprActiveRef] / 1.25, 0.5, 16.0);
        } else {
          g.cprPixel = std::min(5.0, g.cprPixel * 1.25);
          if (g.cprMode == 0) g.cprPanY = std::clamp(g.cprPanY, 0.0, cprMaxPan());
        }
        g.dirty = true;
      } else if (g.cprVisible && (wParam == VK_OEM_COMMA || wParam == VK_OEM_PERIOD)) {
        g.cprAngle += (wParam == VK_OEM_PERIOD ? 5.0 : -5.0) * 3.141592653589793 / 180.0;
        g.dirty = true;
      } else if (g.cprVisible && g.cprMode == 0 && (wParam == VK_OEM_4 || wParam == VK_OEM_6)) {
        g.cprFovMm = std::clamp(g.cprFovMm * (wParam == VK_OEM_6 ? 1.25 : 0.8), 10.0, 150.0);
        g.dirty = true;
      } else if (g.cprVisible && wParam == 'F') {
        // F — вписать: выпрямленный — длину кривой на всю высоту окна,
        // изогнутый — весь проекционный кадр (и сброс зума/панорамы панелей анатомии).
        cprFitView();
        cprResetRefViews();
        g.dirty = true;
      } else if (!g.cprVisible && (wParam == VK_OEM_PLUS || wParam == VK_ADD)) {
        g.thickness = std::min(80.0, g.thickness + 1.0);
        g.dirty = true;
      } else if (!g.cprVisible && (wParam == VK_OEM_MINUS || wParam == VK_SUBTRACT)) {
        g.thickness = std::max(0.0, g.thickness - 1.0);
        g.dirty = true;
      } else if (wParam == '0' && ctrl) {
        g.ww = g.defaultWw;
        g.wl = g.defaultWl;
        g.dirty = true;
      }
      InvalidateRect(window, nullptr, FALSE);
      return 0;
    }
    case WM_DESTROY:
      if (g.window == window) {
        for (Plane& plane : g.plane) releasePlaneDib(plane);
        releasePlaneDib(g.cpr);
        g.cpr.w = g.cpr.h = 0;
        g.cpr.rgb.clear();
        g.cpr.rendered = false;
        for (Plane& rp : g.cprRef) {
          releasePlaneDib(rp);
          rp.w = rp.h = 0;
          rp.rgb.clear();
          rp.rendered = false;
        }
        g.window = nullptr;
      }
      return 0;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}



inline void followPatient(const double mm[3]) {
  if (!g.window || !IsWindow(g.window) || !g.hasOrigin || g.voxels.empty()) return;
  const double dx = mm[0] - g.origin[0];
  const double dy = mm[1] - g.origin[1];
  const double dz = mm[2] - g.origin[2];
  const double ix = (dx * g.rowDir[0] + dy * g.rowDir[1] + dz * g.rowDir[2]) / std::max(g.sx, 1e-6);
  const double iy = (dx * g.colDir[0] + dy * g.colDir[1] + dz * g.colDir[2]) / std::max(g.sy, 1e-6);
  const double iz = (dx * g.nrmDir[0] + dy * g.nrmDir[1] + dz * g.nrmDir[2]) / std::max(g.sz, 1e-6);
  const V3 before = g.center;
  g.center = {ix * g.sx, iy * g.sy, iz * g.sz};
  clampCenter(g.center);
  g.dirty = true;
  keepAnatomyAfterCenterMove(before);
  recenterIfNeeded();
  InvalidateRect(g.window, nullptr, FALSE);
}


// t76u: обновить LUT/порог/видимость фьюжна без пересоздания окна.
// Раньше LUT собирался только в open(), поэтому смена карты (Hot Iron /
// Rainbow) в основном окне оставляла 3D MPR с серым/старым оверлеем.
inline void refreshFusionAppearance() {
  if (!g.window || !IsWindow(g.window)) return;
  g.dirty = true;
  const bool want =
      g_state.fusionLoaded && g_state.fusionVisible && !g_state.fusionVolume.empty() &&
      !g_state.series.color && !g_state.synthetic && !g_state.series.slices.empty();
  if (!want) {
    if (g.fusion) {
      g.fusion = false;
      g.fusionLut.clear();
      g.petAligned = pet::ResampledVolume{};
      for (int i = 0; i < 3; ++i) g.plane[i].rendered = false;
      SetWindowTextW(g.window, L"3D MPR");
      InvalidateRect(g.window, nullptr, FALSE);
    }
    return;
  }
  pet::VolumeGrid ct;
  const int w = g_state.volumeWidth > 0 ? g_state.volumeWidth : g_state.series.width;
  const int h = g_state.volumeHeight > 0 ? g_state.volumeHeight : g_state.series.height;
  const int d = g_state.volumeDepth > 0 ? g_state.volumeDepth
                                        : static_cast<int>(g_state.series.slices.size());
  pet::fillVolumeGeometry(g_state.series, w, h, d, ct);
  pet::FusionParams params = g_state.fusionParams;
  params.map = g_state.map == pet::ColourMap::Gray ? pet::ColourMap::HotIron : g_state.map;
  bool alignedOk = false;
  if (params.hasRigid()) {
    alignedOk = pet::resampleOntoRigid(g_state.fusionVolume, ct, params, g.petAligned);
  } else {
    alignedOk = pet::resampleOnto(g_state.fusionVolume, ct, g.petAligned);
  }
  if (!alignedOk || g.petAligned.empty()) {
    g.fusion = false;
    g.fusionLut.clear();
    g.petAligned = pet::ResampledVolume{};
    SetWindowTextW(g.window, L"3D MPR");
    InvalidateRect(g.window, nullptr, FALSE);
    return;
  }
  const pet::FusionWindow window = pet::fusionWindowFor(g_state.fusionVolume, params);
  g.fusionLow = window.low;
  g.fusionHigh = window.high;
  const double span = window.high - window.low;
  g.fusionThreshNorm =
      span <= 0.0 ? 0.0 : std::clamp((window.threshold - window.low) / span, 0.0, 1.0);
  g.fusionOpacity = std::clamp(params.opacity, 0.0, 1.0);
  std::vector<std::uint8_t> ramp(256);
  for (int i = 0; i < 256; ++i) ramp[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
  g.fusionLut.clear();
  pet::applyColourMap(ramp.data(), ramp.size(), params.map, g.fusionLut);
  g.fusion = true;
  for (int i = 0; i < 3; ++i) g.plane[i].rendered = false;
  SetWindowTextW(g.window, L"3D MPR · PET fusion");
  InvalidateRect(g.window, nullptr, FALSE);
}

inline bool open(HWND parent) {
  if (g_state.series.color || g_state.synthetic || g_state.series.slices.empty()) return false;
  if (!ensureVolume() || g_state.volumeVoxels.empty()) return false;
#ifndef _WIN32
  // An existing window can reopen another volume with identical dimensions.
  oblique.reset(g.window);
#endif
  g.voxels = g_state.volumeVoxels;
  g.nx = g_state.volumeWidth > 0 ? g_state.volumeWidth : g_state.series.width;
  g.ny = g_state.volumeHeight > 0 ? g_state.volumeHeight : g_state.series.height;
  g.nz = g_state.volumeDepth > 0 ? g_state.volumeDepth : g_state.sliceCount;
  g.sx = g_state.series.columnSpacing > 0.01 ? g_state.series.columnSpacing : 1.0;
  g.sy = g_state.series.pixelSpacing > 0.01 ? g_state.series.pixelSpacing : g.sx;
  g.sz = sliceSpacingMm();
  // Пиксели объёма уже в той же шкале, что показывает основное окно.
  // Повторный rescale slope у ПЭТ (около 0.02) делал реконструкцию чёрной.
  g.slope = 1;
  g.intercept = 0;
  for (int i = 0; i < 3; ++i) {
    g.origin[i] = g_state.series.origin[i];
    g.rowDir[i] = g_state.series.rowDirection[i];
    g.colDir[i] = g_state.series.columnDirection[i];
    g.nrmDir[i] = g_state.series.normalDirection[i];
  }
  g.hasOrigin = g_state.series.hasOrigin;
  g.ww = g_state.windowWidth;
  g.wl = g_state.windowLevel;
  g.defaultWw = g.ww;
  g.defaultWl = g.wl;
  for (int i = 0; i < 3; ++i) {
    g.planeWw[i] = g.ww;
    g.planeWl[i] = g.wl;
  }
  auto axisVec = [&](int patientAxis) {
    const CartAxis mapped = mapPatientAxis(g_state.series, patientAxis);
    return voxelAxis(mapped.axis, mapped.sign);
  };
  const V3 lr = axisVec(0);
  const V3 ap = axisVec(1);
  const V3 hf = axisVec(2);
  g.plane[0].u = lr; g.plane[0].v = ap; g.plane[0].n = hf;
  g.plane[1].u = lr; g.plane[1].v = mul(hf, -1); g.plane[1].n = ap;
  g.plane[2].u = ap; g.plane[2].v = mul(hf, -1); g.plane[2].n = lr;
  g.center = {(g.nx - 1) * g.sx * 0.5, (g.ny - 1) * g.sy * 0.5, (g.nz - 1) * g.sz * 0.5};
  // Без поставленного 3D-курсора окно начиналось с центра объёма, и первое
  // движение переносило основное окно с текущего среза на середину.
  if (!g_cursor3d.visible) {
    if (g_state.viewMode == 0) {
      g.center.z = std::clamp(g_state.sliceIndex, 0, std::max(g.nz - 1, 0)) * g.sz;
    } else if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
      const int fixed = mprAxes(g_state.series, g_state.viewMode).fixedAxis;
      const double at = std::clamp(g_state.mprIndex, 0, 100000) * spacingOf(fixed);
      if (fixed == 0) g.center.x = at;
      else if (fixed == 1) g.center.y = at;
      else g.center.z = at;
    }
  }
  if (g_cursor3d.visible && g.hasOrigin) {
    // Перенос точки пациента в миллиметры объёма.
    const double dx = g_cursor3d.mm[0] - g.origin[0];
    const double dy = g_cursor3d.mm[1] - g.origin[1];
    const double dz = g_cursor3d.mm[2] - g.origin[2];
    const double ix = (dx * g.rowDir[0] + dy * g.rowDir[1] + dz * g.rowDir[2]) / std::max(g.sx, 1e-6);
    const double iy = (dx * g.colDir[0] + dy * g.colDir[1] + dz * g.colDir[2]) / std::max(g.sy, 1e-6);
    const double iz = (dx * g.nrmDir[0] + dy * g.nrmDir[1] + dz * g.nrmDir[2]) / std::max(g.sz, 1e-6);
    g.center = {ix * g.sx, iy * g.sy, iz * g.sz};
  }
  g.startCenter = g.center;
  for (int i = 0; i < 3; ++i) {
    Plane& p = g.plane[i];
    p.zoom = 1;
    p.panX = p.panY = 0;
    p.anchor = g.startCenter;
    p.rendered = false;
    // Reset snapshots must never alias a live DIB or DC after a resize.
    g.startPlane[i].u = p.u;
    g.startPlane[i].v = p.v;
    g.startPlane[i].n = p.n;
  }
  g.drag = 0;
  g.drafting = g.progressive = false;
  g.measures.clear();
  ++g.measuresEpoch;
  g.angleStage = 0;
  g.cprPts.clear();
  g.cprPlaneSet = false;
  g.autoTrackWaypoints.clear();
  g.autoTrackSegCounts.clear();
  g.cprMeasures.clear();
  g.cprDrafting = false;
  g.cprDragRef = -1;
  g.cprActiveRef = -1;
  cprResetRefViews();
  g.cprCurve.clear();
  g.cprCum.clear();
  g.cprFrameT.clear();
  g.cprFrameN.clear();
  g.cprFrameB.clear();
  g.cprLengthMm = 0.0;
  g.cprPanX = 0.0;
  g.cprPanY = 0.0;
  g.cprAngle = 0.0;
  g.cprAngleStraight = 0.0;
  g.cprAngleProj = 0.0;
  g.cprDepthOff = 0.0;
  g.cprMode = 0;
  g.cprVisible = false;
  g.cprFlipped = false;
  g.cprAnatomy = false;
  g.cprStenosisVisible = false;
  g.cprStenosisEpoch = 0;
  g.cprStenosis = pet::VesselStenosisResult{};
  g.cprCursorLocked = false;
  g.cprCursorValid = false;
  g.cprProjHeavyOverlap = false;
  for (Plane& rp : g.cprRef) rp.rendered = false;
  g.cprMapNearest.clear();
  g.cprMapPx.clear();
  g.cprMapPy.clear();
  g.cprMapS.clear();
  g.cprMapDepth.clear();
  g.cprMapW = g.cprMapH = 0;
  g.cprMapPixel = -1.0;
  g.cprMapAngle = 1e30;
  g.cprMapPanX = 1e30;
  g.cprMapPanY = 1e30;
  g.hoverValid = false;
  ++g.cprEpoch;
  g.thickness = 0;
  g.dirty = true;
  // Если в основном окне уже включён фьюжн ПЭТ+КТ/МРТ — тащим его и сюда.
  g.fusion = false;
  g.petAligned = pet::ResampledVolume{};
  g.fusionLut.clear();
  if (g_state.fusionLoaded && g_state.fusionVisible && !g_state.fusionVolume.empty()) {
    pet::VolumeGrid ct;
    pet::fillVolumeGeometry(g_state.series, g.nx, g.ny, g.nz, ct);
    ct.spacingX = g.sx;
    ct.spacingY = g.sy;
    ct.spacingZ = g.sz;
    for (int i = 0; i < 3; ++i) {
      ct.origin[i] = g.origin[i];
      ct.rowDirection[i] = g.rowDir[i];
      ct.columnDirection[i] = g.colDir[i];
      ct.normalDirection[i] = g.nrmDir[i];
    }
    pet::FusionParams params = g_state.fusionParams;
    // Серая карта для фьюжна = серая тень: в 3D MPR всегда цветная карта.
    params.map = g_state.map == pet::ColourMap::Gray ? pet::ColourMap::HotIron : g_state.map;
    bool alignedOk = false;
    if (params.hasRigid()) {
      alignedOk = pet::resampleOntoRigid(g_state.fusionVolume, ct, params, g.petAligned);
    } else {
      alignedOk = pet::resampleOnto(g_state.fusionVolume, ct, g.petAligned);
    }
    if (alignedOk && !g.petAligned.empty()) {
      const pet::FusionWindow window = pet::fusionWindowFor(g_state.fusionVolume, params);
      g.fusionLow = window.low;
      g.fusionHigh = window.high;
      const double span = window.high - window.low;
      g.fusionThreshNorm =
          span <= 0.0 ? 0.0
                      : std::clamp((window.threshold - window.low) / span, 0.0, 1.0);
      g.fusionOpacity = std::clamp(params.opacity, 0.0, 1.0);
      std::vector<std::uint8_t> ramp(256);
      for (int i = 0; i < 256; ++i) ramp[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
      g.fusionLut.clear();
      pet::applyColourMap(ramp.data(), ramp.size(), params.map, g.fusionLut);
      g.fusion = true;
    } else {
      g.petAligned = pet::ResampledVolume{};
    }
  }
  g.parent = parent;
  if (g.window && IsWindow(g.window)) {
    SetWindowTextW(g.window, g.fusion ? L"3D MPR · PET fusion" : L"3D MPR");
    ShowWindow(g.window, SW_SHOW);
    SetForegroundWindow(g.window);
    InvalidateRect(g.window, nullptr, FALSE);
    return true;
  }
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.style = CS_DBLCLKS;
    cls.lpfnWndProc = proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
#ifdef _WIN32
    cls.hIcon = static_cast<HICON>(LoadImageW(cls.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                              LR_DEFAULTCOLOR));
    cls.hIconSm = static_cast<HICON>(LoadImageW(cls.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                LR_DEFAULTCOLOR));
#endif
    cls.lpszClassName = L"PetViewerMprWindow";
    RegisterClassExW(&cls);
    registered = true;
  }
  g.window = CreateWindowExW(0, L"PetViewerMprWindow",
                             g.fusion ? L"3D MPR · PET fusion" : L"3D MPR",
                             WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             CW_USEDEFAULT, CW_USEDEFAULT, 1200, 820,
                             parent, nullptr, GetModuleHandleW(nullptr), nullptr);
#ifndef _WIN32
  if (g.window) {
    g_signal_connect(g.window, "unrealize", G_CALLBACK(+[](GtkWidget* window, gpointer) {
      oblique.reset(window);
    }), nullptr);
  }
#endif
  return g.window != nullptr;
}

// t77u: выгрузка трёх плоскостей (RGB) после renderAll — для --shot / проверки
// цветного фьюжна без PrintWindow (надёжнее под Wine и headless).
inline bool exportPlanesRgb(std::vector<std::uint8_t>& rgb, int& width, int& height,
                            std::string& info) {
  if (g.voxels.empty() || g.nx <= 0) {
    info = "no volume";
    return false;
  }
  // Фиксированный layout 3 панелей ~400px каждая.
  const int pw = 400, ph = 400;
  layoutRects(pw * 3, ph + 40);
  for (int i = 0; i < 3; ++i) {
    g.plane[i].rendered = false;
    g.plane[i].dibStale = true;
  }
  g.dirty = true;
  renderAll(false);
  g.dirty = true;  // The next paint must restore the actual client dimensions.
  width = pw * 3;
  height = ph;
  rgb.assign(static_cast<std::size_t>(width) * height * 3, 0);
  int coloured = 0;
  int total = 0;
  for (int i = 0; i < 3; ++i) {
    Plane& p = g.plane[i];
    if (p.w <= 0 || p.h <= 0 || p.rgb.empty()) continue;
    const int copyW = std::min(p.w, pw);
    const int copyH = std::min(p.h, ph);
    for (int y = 0; y < copyH; ++y) {
      const std::uint8_t* src = p.rgb.data() + static_cast<std::size_t>(y) * p.w * 3;
      std::uint8_t* dst = rgb.data() + (static_cast<std::size_t>(y) * width + i * pw) * 3;
      std::memcpy(dst, src, static_cast<std::size_t>(copyW) * 3);
      for (int x = 0; x < copyW; ++x) {
        ++total;
        const std::uint8_t r = src[x * 3], gch = src[x * 3 + 1], b = src[x * 3 + 2];
        if (r != gch || gch != b) ++coloured;
      }
    }
  }
  char buf[128];
  std::snprintf(buf, sizeof(buf), "fusion=%d lut=%zu coloured=%d/%d",
                g.fusion ? 1 : 0, g.fusionLut.size(), coloured, total);
  info = buf;
  return total > 0;
}

}  // namespace mpr3d

namespace mpr3d {
inline void setInvert(bool on) {
  if (g.invert == on) return;
  g.invert = on;
  g.dirty = true;
  if (g.window && IsWindow(g.window)) InvalidateRect(g.window, nullptr, FALSE);
}
inline bool invert() { return g.invert; }
}  // namespace mpr3d
