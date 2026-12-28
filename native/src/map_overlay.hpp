#pragma once
// Слой карты и масок инструмента: NIfTI-результат (PDFF, AI, TBR, сегментация)
// поверх анатомии. Растеризация идёт через pet::rasterizeMapOverlayBGRA /
// pet::rasterizeMaskOverlayBGRA с линейным аффинным шагом, 3D bounding-box
// отсечением и прямой записью в 32-битный DIB-буфер g_state.overlayBits
// (без GDI SetPixelV) — прокрутка срезов остаётся плавной (60+ FPS).
//
// Включается в main.cpp после объявления AppState и хелперов плоскости.

#include "nifti.hpp"
#include "overlay_raster.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>

struct MapOverlayState {
  pet::NiftiVolume volume;
  pet::OverlayBBox bbox;
  bool loaded = false;
  bool visible = true;
  std::string path;
  std::string label;
  std::string tool;
  double threshold = 0.0;         // показывать значения не ниже
  double upper = 0.0;             // 0 — без верхней отсечки
  double defaultThreshold = 0.0;  // исходный порог (для сброса)
  double defaultUpper = 0.0;      // исходный верхний порог (0 — максимум)
  std::size_t above = 0;   // вокселей выше порога (кэш)
  double aboveCm3 = 0.0;
  double pixelStep = 0.0;  // шаг колеса: 1/100 диапазона (Ctrl — крупнее)
  int drawnLastFrame = 0;
  std::uint32_t contourBgra = 0x0030E0B4;  // RGB(48, 224, 180)
  std::uint32_t fillBgra = 0x0024B896;     // RGB(36, 184, 150)
  pet::MapPalette palette = pet::MapPalette::Hot;
  bool smooth = true;
  double opacity = 0.78;  // 0.05..1.0 динамическая прозрачность слоя
};

inline pet::MapPalette parseMapPaletteName(const std::string& name) {
  if (name == "turbo") return pet::MapPalette::Turbo;
  if (name == "viridis") return pet::MapPalette::Viridis;
  if (name == "plasma") return pet::MapPalette::Plasma;
  if (name == "coolwarm" || name == "cool-warm" || name == "cool_warm") return pet::MapPalette::CoolWarm;
  return pet::MapPalette::Hot;
}

inline std::string mapPaletteKey(pet::MapPalette palette) {
  switch (palette) {
    case pet::MapPalette::Turbo: return "turbo";
    case pet::MapPalette::Viridis: return "viridis";
    case pet::MapPalette::Plasma: return "plasma";
    case pet::MapPalette::CoolWarm: return "coolwarm";
    case pet::MapPalette::Hot:
    default: return "hot";
  }
}

inline const wchar_t* mapPaletteName(pet::MapPalette palette) {
  switch (palette) {
    case pet::MapPalette::Turbo: return L"Турбо (Turbo)";
    case pet::MapPalette::Viridis: return L"Виридис (Viridis)";
    case pet::MapPalette::Plasma: return L"Плазма (Plasma)";
    case pet::MapPalette::CoolWarm: return L"Холод-Тепло (Cool-Warm)";
    case pet::MapPalette::Hot:
    default: return L"Оранжевая (Hot)";
  }
}

inline MapOverlayState g_mapOverlay;
inline MapOverlayState g_maskOverlay;

// Форварды для вкладок результатов модулей (реализация в module_result_tab.hpp).
inline bool isModuleResultTabActive();
inline MapOverlayState* activeModuleMapOverlay();
inline void drawActiveModuleOverlays(HDC dc, int width, int height);

inline void mapRecountState(MapOverlayState& map) {
  map.above = 0;
  map.aboveCm3 = 0.0;
  map.bbox = pet::OverlayBBox{};
  if (!map.loaded || !map.volume.valid()) return;
  const double high = map.upper > map.threshold ? map.upper
                                                : static_cast<double>(map.volume.maxValue);
  for (float value : map.volume.values) {
    if (!std::isfinite(value)) continue;
    if (value >= map.threshold && static_cast<double>(value) <= high) ++map.above;
  }
  map.aboveCm3 = static_cast<double>(map.above) * map.volume.voxelMm3() / 1000.0;
  map.bbox = pet::computeOverlayBBox(map.volume, map.threshold);
}

inline void mapRecount() {
  if (MapOverlayState* modMap = activeModuleMapOverlay()) {
    mapRecountState(*modMap);
  } else {
    mapRecountState(g_mapOverlay);
  }
}

inline bool mapLoadInto(MapOverlayState& map, const std::string& path, const std::string& label,
                        std::string& error) {
  pet::NiftiVolume volume;
  if (!pet::loadNiftiFile(path, volume, error)) return false;
  pet::niftiAffineRasToLps(volume);
  map = MapOverlayState{};
  map.volume = std::move(volume);
  map.loaded = true;
  map.visible = true;
  map.path = path;
  map.label = label.empty() ? std::filesystem::path(path).filename().string() : label;
  const double vmin = static_cast<double>(map.volume.minValue);
  const double vmax = static_cast<double>(map.volume.maxValue);
  const double range = vmax - vmin;
  // Знаковые карты (z-stat): порог от нуля/положительной части, иначе
  // заливается весь FOV EPI белым прямоугольником.
  if (vmin < 0.0 && vmax > 0.0) {
    map.threshold = std::max(0.0, 0.2 * vmax);
  } else {
    map.threshold = vmin + 0.2 * range;
  }
  map.upper = 0.0;
  map.defaultThreshold = map.threshold;
  map.defaultUpper = 0.0;
  map.pixelStep = range > 0.0 ? range / 100.0 : 0.0;
  mapRecountState(map);
  return true;
}

inline bool mapLoad(const std::string& path, const std::string& label, std::string& error) {
  return mapLoadInto(g_mapOverlay, path, label, error);
}

inline void mapClear() {
  g_mapOverlay = MapOverlayState{};
}

inline bool maskLoadInto(MapOverlayState& map, const std::string& path, const std::string& label,
                         std::string& error, int paletteIndex = 0) {
  pet::NiftiVolume volume;
  if (!pet::loadNiftiFile(path, volume, error)) return false;
  pet::niftiAffineRasToLps(volume);
  map = MapOverlayState{};
  map.volume = std::move(volume);
  map.loaded = true;
  map.visible = true;
  map.path = path;
  map.label = label.empty() ? std::filesystem::path(path).filename().string() : label;
  map.threshold = 0.5 * (static_cast<double>(map.volume.minValue) + static_cast<double>(map.volume.maxValue));
  if (!(map.threshold > map.volume.minValue)) map.threshold = static_cast<double>(map.volume.minValue) + 1e-3;
  map.upper = 0.0;
  map.pixelStep = 0.0;
  map.above = 0;
  for (float value : map.volume.values) {
    if (std::isfinite(value) && value >= map.threshold) ++map.above;
  }
  map.aboveCm3 = static_cast<double>(map.above) * map.volume.voxelMm3() / 1000.0;
  map.bbox = pet::computeOverlayBBox(map.volume, map.threshold);

  // Палитра для нескольких масок (например, левая/правая поясничные мышцы).
  struct MaskPalette { std::uint32_t contour; std::uint32_t fill; };
  static constexpr MaskPalette kPalettes[] = {
      {0x0030E0B4, 0x0024B896},  // изумрудно-бирюзовый (RGB 48, 224, 180)
      {0x00FF825C, 0x00D86646},  // кораллово-оранжевый (RGB 255, 130, 92)
      {0x0060B0FF, 0x004690DC},  // небесно-голубой     (RGB 96, 176, 255)
      {0x00C480FF, 0x009E62DC},  // сиреневый           (RGB 196, 128, 255)
      {0x00FFE048, 0x00D8BA38},  // золотисто-жёлтый    (RGB 255, 224, 72)
  };
  const MaskPalette& pal = kPalettes[static_cast<std::size_t>(paletteIndex) % (sizeof(kPalettes) / sizeof(kPalettes[0]))];
  map.contourBgra = pal.contour;
  map.fillBgra = pal.fill;
  return true;
}

inline bool maskLoad(const std::string& path, const std::string& label, std::string& error) {
  return maskLoadInto(g_maskOverlay, path, label, error, 0);
}

inline MapOverlayState* currentMapOverlay() {
  if (isModuleResultTabActive()) return activeModuleMapOverlay();
  if (g_activeTab == 0 && g_mapOverlay.loaded) return &g_mapOverlay;
  return nullptr;
}

// dir > 0 — порог выше, dir < 0 — ниже; Shift двигает верхнюю отсечку.
inline void mapAdjustThreshold(int dir, bool upperBound) {
  MapOverlayState* ptr = currentMapOverlay();
  if (!ptr || !ptr->loaded) return;
  MapOverlayState& map = *ptr;
  const double range = static_cast<double>(map.volume.maxValue) - map.volume.minValue;
  const bool coarse = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const double base = map.pixelStep > 0.0 ? map.pixelStep : (range > 0.0 ? range / 100.0 : 1.0);
  const double step = coarse ? base * 10.0 : base;
  if (upperBound) {
    if (map.upper <= 0.0) map.upper = static_cast<double>(map.volume.maxValue);
    map.upper = std::clamp(map.upper + dir * step, map.threshold,
                           static_cast<double>(map.volume.maxValue));
  } else {
    map.threshold = std::clamp(map.threshold + dir * step,
                               static_cast<double>(map.volume.minValue),
                               static_cast<double>(map.volume.maxValue));
    if (map.upper > 0.0 && map.upper < map.threshold) map.upper = map.threshold;
  }
  mapRecountState(map);
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

inline std::wstring mapStatus() {
  const MapOverlayState* ptr = currentMapOverlay();
  if (!ptr || !ptr->loaded) return L"";
  const MapOverlayState& map = *ptr;
  wchar_t buffer[320];
  const double upper = map.upper > 0.0 ? map.upper : static_cast<double>(map.volume.maxValue);
  swprintf(buffer, 320, L"карта %ls: %.1f см³ · %.2f…%.2f · , . / Shift · Ctrl крупнее",
           widen(map.label).c_str(), map.aboveCm3, map.threshold, upper);
  return buffer;
}

inline COLORREF mapColour(double value, double low, double high,
                          pet::MapPalette palette = pet::MapPalette::Hot) {
  const double span = high - low > 1e-9 ? high - low : 1.0;
  const double t = std::clamp((value - low) / span, 0.0, 1.0);
  const std::uint32_t bgra = pet::sampleMapPaletteBgra(palette, t, 0);
  return RGB((bgra >> 16) & 0xFFu, (bgra >> 8) & 0xFFu, bgra & 0xFFu);
}

inline pet::OverlayViewTransform makeOverlayViewTransform(const PlaneView& view) {
  pet::OverlayViewTransform vt;
  vt.areaLeft = view.area.left;
  vt.areaTop = view.area.top;
  vt.areaRight = view.area.right;
  vt.areaBottom = view.area.bottom;
  vt.viewWidth = view.scale.viewWidth;
  vt.viewHeight = view.scale.viewHeight;
  vt.panX = view.scale.panX;
  vt.panY = view.scale.panY;
  vt.scaleX = view.scale.scaleX;
  vt.scaleY = view.scale.scaleY;
  vt.viewMode = view.viewMode;
  vt.sliceIndex = view.index;
  if (view.viewMode >= 1 && view.viewMode <= 3) {
    const MprAxes axes = mprAxes(view.viewMode);
    vt.uAxis = axes.u.axis;
    vt.uSign = axes.u.sign;
    vt.uSize = axisSize(axes.u.axis);
    vt.vAxis = axes.v.axis;
    vt.vFlip = axes.vFlip;
    vt.vSize = axisSize(axes.v.axis);
    vt.fixedAxis = axes.fixedAxis;
  }
  return vt;
}

// DIB оверлея на Linux HiDPI создаётся в физических пикселях (device_scale =
// uiScale), а раскладка и GDI-координаты — логические. Растеризаторы пишут
// пиксели в буфер напрямую, мимо масштабирования GDI, поэтому их система
// координат — физические пиксели DIB: область панели и размеры буфера
// умножаются на device scale. Иначе строки ложатся с неверным шагом (stride)
// и карта/маска уезжают относительно анатомии.
inline int overlayDeviceScale() {
  return g_state.overlayScale > 1 ? g_state.overlayScale : 1;
}

inline pet::OverlayViewTransform makeOverlayDeviceTransform(const PlaneView& view,
                                                            int deviceScale) {
  pet::OverlayViewTransform vt = makeOverlayViewTransform(view);
  if (deviceScale > 1) {
    vt.areaLeft *= deviceScale;
    vt.areaTop *= deviceScale;
    vt.areaRight *= deviceScale;
    vt.areaBottom *= deviceScale;
  }
  return vt;
}

// Быстрая растеризация карты напрямую в DIB-буфер g_state.overlayBits.
inline void drawMapOverlayState(MapOverlayState& map, const PlaneView& view,
                                bool translucent = true) {
  map.drawnLastFrame = 0;
  if (!map.loaded || !map.visible || !map.volume.valid()) return;
  if (!g_state.overlayBits || g_state.overlayWidth <= 0 || g_state.overlayHeight <= 0) return;
  if (view.viewMode < 0 || view.viewMode > 3) return;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return;
  const double low = map.threshold;
  const double high = map.upper > low ? map.upper : static_cast<double>(map.volume.maxValue);
  const int deviceScale = overlayDeviceScale();
  const pet::OverlayViewTransform vt = makeOverlayDeviceTransform(view, deviceScale);
  map.drawnLastFrame = pet::rasterizeMapOverlayBGRA(
      static_cast<std::uint32_t*>(g_state.overlayBits), g_state.overlayWidth * deviceScale,
      g_state.overlayHeight * deviceScale, ct, map.volume, map.bbox, vt, low, high, translucent,
      map.palette, map.smooth, map.opacity);
}

// Быстрая растеризация маски напрямую в DIB-буфер g_state.overlayBits.
inline void drawMaskOverlayState(MapOverlayState& map, const PlaneView& view,
                                 bool fillInterior = true) {
  map.drawnLastFrame = 0;
  if (!map.loaded || !map.visible || !map.volume.valid()) return;
  if (!g_state.overlayBits || g_state.overlayWidth <= 0 || g_state.overlayHeight <= 0) return;
  if (view.viewMode < 0 || view.viewMode > 3) return;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return;
  const int deviceScale = overlayDeviceScale();
  const pet::OverlayViewTransform vt = makeOverlayDeviceTransform(view, deviceScale);
  map.drawnLastFrame = pet::rasterizeMaskOverlayBGRA(
      static_cast<std::uint32_t*>(g_state.overlayBits), g_state.overlayWidth * deviceScale,
      g_state.overlayHeight * deviceScale, ct, map.volume, map.bbox, vt, map.threshold,
      map.contourBgra, map.fillBgra, fillInterior, map.opacity);
}

inline void drawMapOverlay(HDC, const PlaneView& view) {
  drawMapOverlayState(g_mapOverlay, view, true);
}

inline void drawMaskOverlay(HDC, const PlaneView& view) {
  drawMaskOverlayState(g_maskOverlay, view, true);
}

inline void drawMapLegendInPane(HDC dc, const MapOverlayState& map, const PlaneView& view) {
  if (!map.loaded || !map.visible || !map.volume.valid()) return;
  const int paneWidth = view.area.right - view.area.left;
  const int paneHeight = view.area.bottom - view.area.top;
  if (paneWidth < 220 || paneHeight < 180) return;
  const int barWidth = 14;
  const int barHeight = std::min(160, paneHeight - 90);
  const int left = view.area.right - 88;
  const int top = view.area.top + 44;
  RECT backdrop{left - 6, top - 8, left + 62, top + barHeight + 24};
  HBRUSH backdropBrush = CreateSolidBrush(RGB(18, 22, 28));
  FillRect(dc, &backdrop, backdropBrush);
  DeleteObject(backdropBrush);
  const double low = map.threshold;
  const double high = map.upper > 0.0 ? map.upper : static_cast<double>(map.volume.maxValue);
  for (int y = 0; y < barHeight; ++y) {
    const double t = 1.0 - static_cast<double>(y) / std::max(barHeight - 1, 1);
    const COLORREF colour = mapColour(low + (high - low) * t, low, high, map.palette);
    HBRUSH brush = CreateSolidBrush(colour);
    RECT row{left, top + y, left + barWidth, top + y + 1};
    FillRect(dc, &row, brush);
    DeleteObject(brush);
  }
  HPEN border = CreatePen(PS_SOLID, 1, RGB(190, 198, 210));
  HGDIOBJ oldPen = SelectObject(dc, border);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Rectangle(dc, left, top, left + barWidth, top + barHeight);
  SetTextColor(dc, RGB(230, 236, 246));
  wchar_t buffer[64];
  swprintf(buffer, 64, L"%.2f", high);
  TextOutW(dc, left + barWidth + 6, top - 4, buffer, static_cast<int>(wcslen(buffer)));
  swprintf(buffer, 64, L"%.2f", low);
  TextOutW(dc, left + barWidth + 6, top + barHeight - 12, buffer,
           static_cast<int>(wcslen(buffer)));
  SetTextColor(dc, RGB(255, 214, 96));
  TextOutW(dc, left - 2, top + barHeight + 4, L"порог", 5);
  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(border);
}

inline void drawMapLegendFor(HDC dc, const MapOverlayState& map, int width, int height) {
  drawMapLegendInPane(dc, map, planeViewOf(g_activePane, width, height));
}

inline void drawMapOverlays(HDC dc, int width, int height) {
  // Сбрасываем буфер GDI перед прямой записью пикселей в DIB overlayBits.
  GdiFlush();
  // На вкладке результатов модуля рисуем ТОЛЬКО её собственные слои.
  if (isModuleResultTabActive()) {
    drawActiveModuleOverlays(dc, width, height);
    return;
  }
  // На вкладке «Просмотр» рисуем только явно загруженные вне модулей слои
  // (например, CLI --map). Модули никогда не загрязняют g_mapOverlay / g_maskOverlay.
  if (g_activeTab != 0) return;
  if (!g_mapOverlay.loaded && !g_maskOverlay.loaded) return;
  for (int pane = 0; pane < g_layout; ++pane) {
    const int saved = SaveDC(dc);
    const PlaneView view = planeViewOf(pane, width, height);
    IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
    if (g_mapOverlay.loaded && g_mapOverlay.visible) drawMapOverlay(dc, view);
    if (g_maskOverlay.loaded && g_maskOverlay.visible) drawMaskOverlay(dc, view);
    RestoreDC(dc, saved);
  }
  if (g_mapOverlay.loaded && g_mapOverlay.visible) {
    const int saved = SaveDC(dc);
    const PlaneView active = planeViewOf(g_activePane, width, height);
    IntersectClipRect(dc, active.area.left, active.area.top, active.area.right, active.area.bottom);
    drawMapLegendFor(dc, g_mapOverlay, width, height);
    RestoreDC(dc, saved);
  }
}
