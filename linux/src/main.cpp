// Native Linux PET/CT & MRI viewer — OpenGL 4.3+ Compute Shaders for AMD Radeon 780M (Mesa radeonsi).
// Full Windows UI architecture & interaction parity (native/src/main.cpp + pacs_dialog.hpp)
// powered by OpenGL 4.3+ Compute 3D volume tracing. Zero third-party GUI frameworks.

#include <algorithm>
#include <array>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "colour_map.hpp"
#include "dicom_net.hpp"
#include "dicom_series.hpp"
#include "fusion.hpp"
#include "image_png.hpp"
#include "measurements.hpp"
#include "nifti.hpp"
#include "pet_quant.hpp"
#include "synthetic_volume.hpp"
#include "volume_grid.hpp"
#include "zip_extract.hpp"

#include "gl_compute.hpp"
#include "gl_loader.hpp"
#include "pacs_state.hpp"
#include "ui_icons.hpp"
#include "win_ui_popups.hpp"

namespace {

enum class WorkspaceTab { View = 0, Volume3D = 1, Coreg = 2 };
enum class LayoutMode { One = 0, OneByTwo = 1, TwoByOne = 2, TwoByTwo = 3, Mpr3 = 4 };
enum class ToolMode {
  Stack = 0,
  WL = 1,
  Pan = 2,
  Zoom = 3,
  Crosshair = 4,
  Rotate3D = 5,
  Ruler = 6,
  Roi = 7
};
enum class PlaneMode { Stack = 0, Axial = 1, Coronal = 2, Sagittal = 3 };

struct LoadedSeries {
  pet::SeriesRecord record;
  pet::DicomSeries series;
  pet::VolumeGrid grid;
  bool volumeBuilt = false;
  pet::SuvCalibration suv;
  double defaultWW = 400.0;
  double defaultWL = 40.0;
  double petP985 = 1000.0;
  double petP995 = 2000.0;
  double petP999 = 3500.0;
  double petLow = 0.0;
  GLuint thumbTex = 0;
  int thumbW = 0, thumbH = 0;
  bool thumbTried = false;
};

struct RulerMeas {
  bool valid = false;
  float x0 = 0.f, y0 = 0.f, x1 = 0.f, y1 = 0.f;  // normalized [0..1] in image rect
  double lengthMm = 0.0;
};

struct RoiMeas {
  bool valid = false;
  float cx = 0.5f, cy = 0.5f, rx = 0.08f, ry = 0.06f;  // normalized [0..1] in image rect
  pet::MeasurementStats stats;
  bool hasSuv = false;
  double suvMean = 0.0;
  double suvMax = 0.0;
};

struct ViewPane {
  int seriesIdx = -1;
  int fusionIdx = -1;
  bool fusionEnabled = false;
  pet::FusionParams fusionParams;
  pet::ResampledVolume resampledFusion;
  bool resampledReady = false;

  PlaneMode plane = PlaneMode::Stack;
  int sliceIdx = 0;
  double ww = 400.0;
  double wl = 40.0;
  pet::ColourMap colourMap = pet::ColourMap::Gray;
  bool invert = false;  // t88u: «Негатив» (F11) — свой у каждого окна
  float zoom = 1.0f;
  float panX = 0.0f;
  float panY = 0.0f;

  GLuint tex = 0;
  int texW = 0;
  int texH = 0;
  bool texRgb = false;
  bool dirty = true;

  RulerMeas ruler;
  RoiMeas roi;
};

struct Volume3DState {
  int seriesIdx = -1;
  int uploadedSeriesIdx = -1;
  int mode = 2;        // 2 = PET Inverted MIP, 0 = MIP, 1 = VR
  int colourMap = 0;   // 0 Gray, 1 HotIron, 2 Rainbow
  int vrPreset = 0;    // 0 Bone, 1 Angio, 2 Soft, 3 Lungs, 4 PET-Vol
  int suvPreset = 0;   // 0 = p99.5, 1 = p98.5, 2 = p99.9
  double yaw = 18.0;
  double pitch = 8.0;
  double zoom = 1.05;
  double ww = 2000.0;
  double wl = 1000.0;
  double opacity = 0.85;
  double gamma = 1.0;
  bool clipEnabled = false;
  float clipMin[3] = {0.0f, 0.0f, 0.0f};
  float clipMax[3] = {1.0f, 1.0f, 1.0f};
  bool draggingOrbit = false;
  bool dirty = true;
  int renderRes = 512;
  double pixelSizeMm = 1.0;
  double lastGpuMs = 0.0;
  RulerMeas ruler;
  RoiMeas roi;
};

struct CoregState {
  int fixedIdx = -1;
  int movingIdx = -1;
  pet::FusionParams params;
  pet::ResampledVolume alignedMoving;
  bool hasAligned = false;
  bool running = false;
  std::string status = "Выберите Fixed и Moving, затем нажмите «Совместить (6DOF)»";
  int sliceIdx = 0;
  GLuint texFixed = 0, texMoving = 0, texSub = 0;
  int texW = 0, texH = 0;
  bool dirty = true;
};

struct CtPreset {
  const char* name;
  const char* hint;
  double ww;
  double wl;
};

constexpr CtPreset kCtPresets[] = {
    {"Мягкие ткани", "400 / 40", 400.0, 40.0},
    {"Лёгкие", "1500 / -600", 1500.0, -600.0},
    {"Кости", "2000 / 400", 2000.0, 400.0},
    {"Мозг", "80 / 40", 80.0, 40.0},
    {"Печень", "150 / 30", 150.0, 30.0},
    {"Ангио", "600 / 300", 600.0, 300.0},
};

struct App {
  pvgl::GlContext glCtx;
  pvgl::UiRenderer ui;
  pvgl::GlVolumeTracer tracer;

  XIM xim = nullptr;
  XIC xic = nullptr;

  std::vector<LoadedSeries> seriesList;
  std::string studyLabel = "Нет загруженного исследования";

  WorkspaceTab activeTab = WorkspaceTab::View;
  bool tab3DOpen = false;
  bool tabCoregOpen = false;

  LayoutMode layout = LayoutMode::One;
  LayoutMode savedLayout = LayoutMode::TwoByTwo;
  bool paneMaximized = false;
  int activePane = 0;
  std::array<ViewPane, 4> panes;
  ToolMode tool = ToolMode::Stack;

  bool syncSlices = false;
  struct SyncAnchor {
    bool valid = false;
    int seriesIdx = -1;
    PlaneMode plane = PlaneMode::Axial;
    double lpsPosMm = 0.0;
  };
  std::array<SyncAnchor, 4> syncAnchors;
  bool crosshairEnabled = false;
  float crosshairNorm[3] = {0.5f, 0.5f, 0.5f};
  double crosshairMm[3] = {0.0, 0.0, 0.0};
  bool hasCrosshair = false;

  Volume3DState vol3d;
  CoregState coreg;
  pvpacs::PacsUiState pacs;

  // UI interaction state
  std::vector<pvui::Button> buttons;
  std::vector<float> toolbarSepX;
  pvui::UiPopupMenu popup;
  int hoveredBtnId = -1;
  int pressedBtnId = -1;
  float mouseX = 0.f, mouseY = 0.f;
  bool lmbDown = false;
  bool rmbDown = false;
  bool mmbDown = false;
  bool rmbDragged = false;
  float dragStartX = 0.f, dragStartY = 0.f;
  float dragLastX = 0.f, dragLastY = 0.f;
  int dragPaneIdx = -1;

  // Double-click tracking for maximize/restore pane
  std::chrono::steady_clock::time_point lastClickTime{};
  float lastClickX = -100.f, lastClickY = -100.f;
  int lastClickPane = -1;

  // Series sidebar state & drag-and-drop
  bool seriesPanelVisible = true;
  float seriesScrollY = 0.f;
  float seriesContentH = 0.f;
  pvui::Rect lastSeriesRect{};
  int dragSeriesIdx = -1;
  bool draggingSeries = false;

  pvui::Rect last3DImageRect{};
  std::array<pvui::Rect, 4> lastPaneImageRects{};
  std::array<pvui::Rect, 4> lastPaneRects{};
  std::vector<std::pair<int, pvui::Rect>> seriesItemRects;
  std::vector<std::pair<int, pvui::Rect>> seriesFusionBtnRects;
  std::vector<std::pair<int, pvui::Rect>> pacsNodeRects;
  std::vector<std::pair<int, pvui::Rect>> pacsStudyRects;
  std::vector<std::pair<int, pvui::Rect>> pacsSeriesRects;
  pvui::Rect pacsNameRect{}, pacsIdRect{}, pacsStudiesRect{}, pacsSeriesRect{};

  float uiScale = 1.f;
  bool displayInvert = false;  // Negative (F11) on the 3D / coreg tabs
  bool vol3dInvert = false;
  bool coregInvert = false;

  // t88u: негатив своего у каждого окна на вкладке просмотра.
  bool paneInvert(int i) const {
    if (i < 0 || i >= static_cast<int>(panes.size())) return false;
    return panes[static_cast<std::size_t>(i)].invert;
  }
  bool activeInvert() const {
    if (activeTab == WorkspaceTab::Volume3D) return vol3dInvert;
    if (activeTab == WorkspaceTab::Coreg) return coregInvert;
    return paneInvert(activePane);
  }
  void toggleActiveInvert() {
    if (activeTab == WorkspaceTab::Volume3D) {
      vol3dInvert = !vol3dInvert;
    } else if (activeTab == WorkspaceTab::Coreg) {
      coregInvert = !coregInvert;
    } else if (activePane >= 0 && activePane < static_cast<int>(panes.size())) {
      panes[static_cast<std::size_t>(activePane)].invert =
          !panes[static_cast<std::size_t>(activePane)].invert;
    }
  }
  pvui::Rect tabViewRect{}, tab3DRect{}, tab3DCloseRect{}, tabCoregRect{}, tabCoregCloseRect{};

  float logicalW = 1280.f;
  float logicalH = 800.f;
  bool quit = false;
  bool needsRedraw = true;
  std::string statusBanner;
  std::string tempExtractDir;
};

// Button & Popup Menu Action IDs
enum BtnId {
  BTN_OPEN = 100,
  BTN_PACS,
  BTN_LAYOUT,
  BTN_SERIES_TOGGLE,
  BTN_PLANE_AX,
  BTN_PLANE_COR,
  BTN_PLANE_SAG,
  BTN_OPEN_3D,
  BTN_OPEN_COREG,
  BTN_TOOL_STACK,
  BTN_TOOL_WL,
  BTN_TOOL_PAN,
  BTN_TOOL_ZOOM,
  BTN_TOOL_CROSSHAIR,
  BTN_TOOL_RULER,
  BTN_TOOL_ROI,
  BTN_TOGGLE_FUSION,
  BTN_CMAP,
  BTN_INVERT,
  BTN_SYNC,
  BTN_CT_PRESETS,
  BTN_RESET_VIEW,

  // 3D compact bar buttons
  BTN_3D_PET_INV = 200,
  BTN_3D_MIP,
  BTN_3D_VR,
  BTN_3D_VR_PRESET,
  BTN_3D_SUV_WIN,
  BTN_3D_CMAP,
  BTN_3D_ROTATE,
  BTN_3D_CLIP,
  BTN_3D_RESET,

  // Coreg bar buttons
  BTN_COREG_FIX_PREV = 300,
  BTN_COREG_FIX_NEXT,
  BTN_COREG_MOV_PREV,
  BTN_COREG_MOV_NEXT,
  BTN_COREG_RUN,
  BTN_COREG_RESET,

  // PACS modal buttons
  BTN_PACS_CLOSE = 400,
  BTN_PACS_ECHO,
  BTN_PACS_SEARCH,
  BTN_PACS_OPEN_SERIES,
  BTN_PACS_OPEN_STUDY,
  BTN_PACS_DATE_TODAY,
  BTN_PACS_DATE_YESTERDAY,
  BTN_PACS_DATE_7D,
  BTN_PACS_DATE_30D,
  BTN_PACS_DATE_ALL,
  BTN_PACS_MOD_ALL,
  BTN_PACS_MOD_CT,
  BTN_PACS_MOD_PT,
  BTN_PACS_MOD_MR,

  // Popup menu action IDs
  MENU_LAYOUT_1X1 = 600,
  MENU_LAYOUT_1X2,
  MENU_LAYOUT_2X1,
  MENU_LAYOUT_2X2,
  MENU_LAYOUT_MPR3,
  MENU_PRESET_BASE = 620,  // 620..625 -> kCtPresets[0..5]
  MENU_PRESET_AUTO = 630,
  MENU_CMAP_GRAY = 640,
  MENU_CMAP_HOTIRON,
  MENU_CMAP_RAINBOW,
  MENU_INVERT = 650,
  MENU_RESET_VIEW,
};

struct CartAxis {
  int axis = 0;
  int sign = 1;
};

CartAxis mapPatientAxis(const pet::DicomSeries& s, int patientAxis) {
  const double axes[3][3] = {
      {s.rowDirection[0], s.rowDirection[1], s.rowDirection[2]},
      {s.columnDirection[0], s.columnDirection[1], s.columnDirection[2]},
      {s.normalDirection[0], s.normalDirection[1], s.normalDirection[2]},
  };
  int best = patientAxis;
  double bestDot = -1.0;
  int bestSign = 1;
  for (int a = 0; a < 3; ++a) {
    const double v = axes[a][patientAxis];
    if (std::fabs(v) > bestDot) {
      bestDot = std::fabs(v);
      best = a;
      bestSign = v >= 0.0 ? 1 : -1;
    }
  }
  return {best, bestSign};
}

pet::FusionPlane makePlaneSpec(const LoadedSeries& ls, PlaneMode plane, int sliceIdx) {
  pet::FusionPlane fp{};
  if (plane == PlaneMode::Stack || plane == PlaneMode::Axial) {
    const auto z = mapPatientAxis(ls.series, 2);
    const auto x = mapPatientAxis(ls.series, 0);
    const auto y = mapPatientAxis(ls.series, 1);
    fp.fixedAxis = z.axis;
    fp.uAxis = x.axis;
    fp.vAxis = y.axis;
    fp.uFlip = (x.sign < 0);
    fp.vFlip = (y.sign < 0);
  } else if (plane == PlaneMode::Coronal) {
    const auto y = mapPatientAxis(ls.series, 1);
    const auto x = mapPatientAxis(ls.series, 0);
    const auto z = mapPatientAxis(ls.series, 2);
    fp.fixedAxis = y.axis;
    fp.uAxis = x.axis;
    fp.vAxis = z.axis;
    fp.uFlip = (x.sign < 0);
    fp.vFlip = (z.sign > 0);  // Head up
  } else {
    const auto x = mapPatientAxis(ls.series, 0);
    const auto y = mapPatientAxis(ls.series, 1);
    const auto z = mapPatientAxis(ls.series, 2);
    fp.fixedAxis = x.axis;
    fp.uAxis = y.axis;
    fp.vAxis = z.axis;
    fp.uFlip = (y.sign < 0);
    fp.vFlip = (z.sign > 0);
  }
  const int dims[3] = {ls.grid.width, ls.grid.height, ls.grid.depth};
  const int maxIdx = std::max(0, dims[fp.fixedAxis] - 1);
  fp.sliceIndex = std::clamp(sliceIdx, 0, maxIdx);
  return fp;
}

int planeSliceCount(const LoadedSeries& ls, PlaneMode plane) {
  if (!ls.volumeBuilt) return static_cast<int>(ls.series.slices.size());
  const pet::FusionPlane fp = makePlaneSpec(ls, plane, 0);
  const int dims[3] = {ls.grid.width, ls.grid.height, ls.grid.depth};
  return std::max(1, dims[fp.fixedAxis]);
}

void computeSeriesStats(LoadedSeries& ls) {
  if (!ls.volumeBuilt || ls.grid.voxels.empty()) return;
  std::vector<double> sample;
  const std::size_t total = ls.grid.voxels.size();
  const std::size_t stride = std::max<std::size_t>(1, total / 30000);
  sample.reserve(total / stride + 1);
  for (std::size_t i = 0; i < total; i += stride) {
    sample.push_back(static_cast<double>(ls.grid.voxels[i]));
  }
  std::sort(sample.begin(), sample.end());
  auto pct = [&](double p) {
    const std::size_t idx =
        std::min(sample.size() - 1, static_cast<std::size_t>(p * 0.01 * (sample.size() - 1)));
    return sample[idx];
  };
  ls.petLow = std::max(0.0, pct(5.0));
  ls.petP985 = std::max(ls.petLow + 10.0, pct(98.5));
  ls.petP995 = std::max(ls.petLow + 10.0, pct(99.5));
  ls.petP999 = std::max(ls.petLow + 10.0, pct(99.9));

  if (ls.series.modality == "CT") {
    ls.defaultWW = 400.0;
    ls.defaultWL = 40.0;
  } else if (ls.series.modality == "PT" || ls.series.modality == "PET") {
    ls.defaultWW = std::max(10.0, ls.petP995 - ls.petLow);
    ls.defaultWL = ls.petLow + ls.defaultWW * 0.5;
  } else {
    const double lo = pct(2.0);
    const double hi = pct(99.0);
    ls.defaultWW = std::max(10.0, hi - lo);
    ls.defaultWL = lo + ls.defaultWW * 0.5;
  }
  ls.suv = pet::calibrateSuv(ls.series.pet);
}

void buildSyntheticStudy(App& app) {
  app.seriesList.clear();
  app.studyLabel = "SYNTHETIC WHOLE-BODY PET/CT PHANTOM";

  // 1) Synthetic 3D CT volume (128x128x96)
  {
    LoadedSeries ct;
    ct.record.uid = "SYNTH-CT-001";
    ct.record.modality = "CT";
    ct.record.description = "CT Whole-Body 2.5mm";
    ct.record.seriesNumber = "1";
    ct.record.sliceCount = 96;
    ct.series.modality = "CT";
    ct.series.description = "CT Whole-Body 2.5mm";
    ct.series.patientName = "PHANTOM^PETCT^RADEON780M";
    ct.series.width = 128;
    ct.series.height = 128;
    ct.series.columnSpacing = 3.2;
    ct.series.pixelSpacing = 3.2;
    ct.series.sliceSpacing = 4.0;
    ct.series.origin[0] = -204.8;
    ct.series.origin[1] = -204.8;
    ct.series.origin[2] = -192.0;
    ct.series.hasOrigin = true;

    ct.grid.width = 128;
    ct.grid.height = 128;
    ct.grid.depth = 96;
    ct.grid.spacingX = 3.2;
    ct.grid.spacingY = 3.2;
    ct.grid.spacingZ = 4.0;
    ct.grid.origin[0] = -204.8;
    ct.grid.origin[1] = -204.8;
    ct.grid.origin[2] = -192.0;
    ct.grid.voxels.resize(128 * 128 * 96, -1000);

    for (int z = 0; z < 96; ++z) {
      const double zn = (z - 48.0) / 48.0;  // -1 pelvis .. +1 head
      for (int y = 0; y < 128; ++y) {
        const double yn = (y - 64.0) / 64.0;
        for (int x = 0; x < 128; ++x) {
          const double xn = (x - 64.0) / 64.0;
          std::int16_t hu = -1000;

          // Torso / head silhouette
          const double torsoRx = (zn > 0.62) ? 0.30 : (zn > 0.45 ? 0.22 : 0.62);
          const double torsoRy = (zn > 0.62) ? 0.35 : (zn > 0.45 ? 0.24 : 0.42);
          const double rBody = (xn * xn) / (torsoRx * torsoRx) + (yn * yn) / (torsoRy * torsoRy);
          if (rBody <= 1.0) {
            hu = 35;  // soft tissue
            // Lungs (air-filled)
            if (zn > -0.10 && zn < 0.42) {
              const double lx = (std::fabs(xn) - 0.24) / 0.22;
              const double ly = (yn + 0.02) / 0.25;
              const double lz = (zn - 0.16) / 0.25;
              if (lx * lx + ly * ly + lz * lz < 1.0) hu = -780;
            }
            // Spine + ribs + skull (cortical bone)
            const double sp = (xn * xn) / (0.09 * 0.09) + ((yn - 0.22) * (yn - 0.22)) / (0.09 * 0.09);
            if (sp < 1.0 && zn < 0.62) hu = 680;
            if (zn > 0.62 && rBody > 0.78) hu = 950;  // cranium
            // Ribs
            if (zn > -0.15 && zn < 0.40 && rBody > 0.76 && rBody < 0.90) {
              if (std::fmod(std::fabs(z * 1.0), 6.0) < 2.2) hu = 520;
            }
            // Liver
            if (zn > -0.45 && zn < -0.05) {
              const double lx = (xn + 0.22) / 0.26;
              const double ly = (yn + 0.04) / 0.20;
              const double lz = (zn + 0.25) / 0.18;
              if (lx * lx + ly * ly + lz * lz < 1.0) hu = 65;
            }
            // Heart
            if (zn > 0.0 && zn < 0.25) {
              const double hx = (xn - 0.08) / 0.16;
              const double hy = (yn + 0.12) / 0.15;
              const double hz = (zn - 0.12) / 0.13;
              if (hx * hx + hy * hy + hz * hz < 1.0) hu = 55;
            }
          }
          ct.grid.voxels[static_cast<std::size_t>(z) * 128 * 128 + y * 128 + x] = hu;
        }
      }
    }
    ct.volumeBuilt = true;
    computeSeriesStats(ct);
    app.seriesList.push_back(std::move(ct));
  }

  // 2) Synthetic 3D FDG-PET volume (128x128x96) with brain, myocardium, liver, bladder + hot foci
  {
    LoadedSeries pt;
    pt.record.uid = "SYNTH-PT-002";
    pt.record.modality = "PT";
    pt.record.description = "PET FDG WB AC";
    pt.record.seriesNumber = "2";
    pt.record.sliceCount = 96;
    pt.series.modality = "PT";
    pt.series.description = "PET FDG WB AC";
    pt.series.patientName = "PHANTOM^PETCT^RADEON780M";
    pt.series.width = 128;
    pt.series.height = 128;
    pt.series.columnSpacing = 3.2;
    pt.series.pixelSpacing = 3.2;
    pt.series.sliceSpacing = 4.0;
    pt.series.origin[0] = -204.8;
    pt.series.origin[1] = -204.8;
    pt.series.origin[2] = -192.0;
    pt.series.hasOrigin = true;
    pt.series.pet.units = "BQML";
    pt.series.pet.weightKg = 75.0;
    pt.series.pet.totalDoseBq = 300e6;
    pt.series.pet.halfLifeS = 6586.0;
    pt.series.pet.decayCorrection = "ADMIN";

    pt.grid.width = 128;
    pt.grid.height = 128;
    pt.grid.depth = 96;
    pt.grid.spacingX = 3.2;
    pt.grid.spacingY = 3.2;
    pt.grid.spacingZ = 4.0;
    pt.grid.origin[0] = -204.8;
    pt.grid.origin[1] = -204.8;
    pt.grid.origin[2] = -192.0;
    pt.grid.voxels.resize(128 * 128 * 96, 0);

    auto gauss = [](double dx, double dy, double dz, double sx, double sy, double sz) {
      return std::exp(-0.5 * ((dx * dx) / (sx * sx) + (dy * dy) / (sy * sy) + (dz * dz) / (sz * sz)));
    };

    for (int z = 0; z < 96; ++z) {
      const double zn = (z - 48.0) / 48.0;
      for (int y = 0; y < 128; ++y) {
        const double yn = (y - 64.0) / 64.0;
        for (int x = 0; x < 128; ++x) {
          const double xn = (x - 64.0) / 64.0;
          double val = 0.0;

          const double torsoRx = (zn > 0.62) ? 0.30 : (zn > 0.45 ? 0.22 : 0.60);
          const double torsoRy = (zn > 0.62) ? 0.35 : (zn > 0.45 ? 0.24 : 0.40);
          const double rBody = (xn * xn) / (torsoRx * torsoRx) + (yn * yn) / (torsoRy * torsoRy);
          if (rBody <= 1.0) val += 160.0 * (1.0 - 0.3 * rBody);

          // Brain (intense physiological FDG uptake)
          val += 2800.0 * gauss(xn, yn, zn - 0.78, 0.16, 0.20, 0.11);
          // Myocardium
          val += 1700.0 * gauss(xn - 0.09, yn + 0.11, zn - 0.12, 0.10, 0.10, 0.08);
          // Liver background
          val += 850.0 * gauss(xn + 0.22, yn + 0.04, zn + 0.24, 0.18, 0.14, 0.12);
          // Kidneys
          val += 1350.0 * gauss(xn - 0.22, yn - 0.10, zn + 0.35, 0.06, 0.06, 0.07);
          val += 1350.0 * gauss(xn + 0.22, yn - 0.10, zn + 0.35, 0.06, 0.06, 0.07);
          // Bladder
          val += 3200.0 * gauss(xn, yn + 0.08, zn + 0.78, 0.10, 0.09, 0.08);
          // Hypermetabolic focal lesions (lung nodule + mediastinal node + liver lesion)
          val += 3600.0 * gauss(xn - 0.24, yn + 0.02, zn - 0.22, 0.045, 0.045, 0.045);
          val += 2900.0 * gauss(xn + 0.02, yn + 0.02, zn - 0.28, 0.038, 0.038, 0.038);
          val += 3100.0 * gauss(xn + 0.25, yn + 0.06, zn + 0.22, 0.042, 0.042, 0.042);

          pt.grid.voxels[static_cast<std::size_t>(z) * 128 * 128 + y * 128 + x] =
              static_cast<std::int16_t>(std::clamp(val, 0.0, 30000.0));
        }
      }
    }
    pt.volumeBuilt = true;
    computeSeriesStats(pt);
    app.seriesList.push_back(std::move(pt));
  }
}

bool loadPathIntoApp(App& app, const std::string& rawPath, std::string& error) {
  std::string path = rawPath;
  // Handle ZIP archive directly
  if (path.size() > 4) {
    std::string ext = path.substr(path.size() - 4);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext == ".zip") {
      auto tmpDir = std::filesystem::temp_directory_path() /
                    ("pv_linux_zip_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
      std::filesystem::create_directories(tmpDir);
      pet::ZipStreamSummary summary;
      int n = pet::extractZipStreaming(path, tmpDir.string(), error, {}, &summary);
      if (n <= 0) {
        if (error.empty()) error = "ZIP archive contains no DICOM files";
        return false;
      }
      app.tempExtractDir = tmpDir.string();
      path = tmpDir.string();
    }
  }

  // Handle NIfTI (.nii / .nii.gz)
  if (pet::isNiftiPath(path)) {
    pet::NiftiVolume nv;
    if (!pet::loadNiftiFile(path, nv, error)) return false;
    pet::NiftiViewerVolume vv;
    if (!pet::niftiToViewerVolume(nv, path, vv, error)) return false;
    LoadedSeries ls;
    ls.record.uid = vv.series.seriesInstanceUid.empty() ? "NIFTI-1" : vv.series.seriesInstanceUid;
    ls.record.modality = "MR";
    ls.record.description = std::filesystem::path(path).filename().string();
    ls.record.sliceCount = nv.dim[2];
    ls.series = std::move(vv.series);
    ls.grid.width = nv.dim[0];
    ls.grid.height = nv.dim[1];
    ls.grid.depth = nv.dim[2];
    ls.grid.spacingX = ls.series.columnSpacing;
    ls.grid.spacingY = ls.series.pixelSpacing;
    ls.grid.spacingZ = ls.series.sliceSpacing;
    std::memcpy(ls.grid.origin, ls.series.origin, sizeof(ls.grid.origin));
    std::memcpy(ls.grid.rowDirection, ls.series.rowDirection, sizeof(ls.grid.rowDirection));
    std::memcpy(ls.grid.columnDirection, ls.series.columnDirection, sizeof(ls.grid.columnDirection));
    std::memcpy(ls.grid.normalDirection, ls.series.normalDirection, sizeof(ls.grid.normalDirection));
    ls.grid.voxels = std::move(vv.voxels);
    ls.volumeBuilt = true;
    computeSeriesStats(ls);
    app.seriesList.clear();
    app.seriesList.push_back(std::move(ls));
    app.studyLabel = std::filesystem::path(path).filename().string();
    return true;
  }

  // DICOM folder / DICOMDIR / single file
  std::vector<pet::SeriesRecord> recs;
  if (!pet::listDicomSeries(path, recs, error) || recs.empty()) {
    if (error.empty()) error = "No DICOM series found in " + path;
    return false;
  }
  app.seriesList.clear();
  for (const auto& rec : recs) {
    if (rec.sliceCount < 2) continue;
    LoadedSeries ls;
    ls.record = rec;
    std::string sErr;
    if (!pet::scanDicom(path, ls.series, sErr, {}, rec.uid,
                        rec.files.empty() ? nullptr : &rec.files)) {
      continue;
    }
    if (pet::buildVolumeGrid(ls.series, ls.grid, sErr)) {
      ls.volumeBuilt = true;
      computeSeriesStats(ls);
      app.seriesList.push_back(std::move(ls));
    }
  }
  if (app.seriesList.empty()) {
    error = "Could not build any 3D volume from " + path;
    return false;
  }
  app.studyLabel = app.seriesList[0].series.patientName.empty()
                       ? std::filesystem::path(rawPath).filename().string()
                       : app.seriesList[0].series.patientName;
  return true;
}

void assignDefaultPanes(App& app) {
  if (app.seriesList.empty()) return;
  int ctIdx = -1, ptIdx = -1;
  for (int i = 0; i < static_cast<int>(app.seriesList.size()); ++i) {
    const auto& m = app.seriesList[i].series.modality;
    if (ctIdx < 0 && (m == "CT" || m == "MR")) ctIdx = i;
    if (ptIdx < 0 && (m == "PT" || m == "PET")) ptIdx = i;
  }
  if (ctIdx < 0) ctIdx = 0;

  for (int p = 0; p < 4; ++p) {
    app.panes[p].seriesIdx = ctIdx;
    app.panes[p].plane = (p == 0 ? PlaneMode::Axial
                          : (p == 1 ? PlaneMode::Coronal
                             : (p == 2 ? PlaneMode::Sagittal : PlaneMode::Axial)));
    const auto& ls = app.seriesList[ctIdx];
    app.panes[p].sliceIdx = planeSliceCount(ls, app.panes[p].plane) / 2;
    app.panes[p].ww = ls.defaultWW;
    app.panes[p].wl = ls.defaultWL;
    app.panes[p].fusionIdx = ptIdx;
    app.panes[p].fusionEnabled = (ptIdx >= 0 && ptIdx != ctIdx);
    app.panes[p].fusionParams.map = pet::ColourMap::HotIron;
    app.panes[p].fusionParams.opacity = 0.60;
    app.panes[p].resampledReady = false;
    app.panes[p].dirty = true;
  }
  if (ptIdx >= 0) {
    app.panes[3].seriesIdx = ptIdx;
    app.panes[3].fusionEnabled = false;
    app.panes[3].ww = app.seriesList[ptIdx].defaultWW;
    app.panes[3].wl = app.seriesList[ptIdx].defaultWL;
    app.panes[3].colourMap = pet::ColourMap::HotIron;
    app.panes[3].sliceIdx = planeSliceCount(app.seriesList[ptIdx], PlaneMode::Axial) / 2;
  }
  app.layout = (ptIdx >= 0) ? LayoutMode::Mpr3 : LayoutMode::One;

  // Prepare 3D volume state (prefer PET for PET Inverted MIP if present)
  app.vol3d.seriesIdx = (ptIdx >= 0) ? ptIdx : ctIdx;
  app.vol3d.mode = (ptIdx >= 0) ? 2 : 1;
  app.vol3d.dirty = true;

  // Prepare Coregistration state
  app.coreg.fixedIdx = ctIdx;
  app.coreg.movingIdx = (ptIdx >= 0) ? ptIdx : (app.seriesList.size() > 1 ? 1 : ctIdx);
  app.coreg.sliceIdx = app.seriesList[ctIdx].grid.depth / 2;
  app.coreg.dirty = true;

  // Center crosshair
  const auto& g = app.seriesList[ctIdx].grid;
  pet::volumePointMm(g, g.width / 2, g.height / 2, g.depth / 2, app.crosshairMm);
  app.hasCrosshair = true;
}

void apply3DSuvWindow(App& app) {
  if (app.vol3d.seriesIdx < 0 || app.vol3d.seriesIdx >= static_cast<int>(app.seriesList.size()))
    return;
  const auto& ls = app.seriesList[app.vol3d.seriesIdx];
  if (app.vol3d.mode == 2) {
    const double hi =
        (app.vol3d.suvPreset == 0 ? ls.petP995 : (app.vol3d.suvPreset == 1 ? ls.petP985 : ls.petP999));
    app.vol3d.ww = std::max(10.0, hi - ls.petLow);
    app.vol3d.wl = ls.petLow + app.vol3d.ww * 0.5;
    app.vol3d.gamma = 1.0;  // Linear RadiAnt-style gradient
  } else if (app.vol3d.mode == 1) {
    if (ls.series.modality == "CT") {
      app.vol3d.ww = 1400.0;
      app.vol3d.wl = 300.0;
    } else {
      app.vol3d.ww = ls.defaultWW;
      app.vol3d.wl = ls.defaultWL;
    }
    app.vol3d.gamma = 1.0;
  } else {
    app.vol3d.ww = ls.defaultWW;
    app.vol3d.wl = ls.defaultWL;
    app.vol3d.gamma = 1.1;
  }
  app.vol3d.dirty = true;
}

void uploadTextureRgbOrGray(GLuint& tex, int& texW, int& texH, bool& texRgb, int w, int h,
                            const std::uint8_t* data, bool rgb) {
  if (!tex) glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (rgb) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, data);
  } else {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, data);
  }
  texW = w;
  texH = h;
  texRgb = rgb;
}

void extractPlaneGray(const LoadedSeries& ls, const pet::FusionPlane& fp, double ww, double wl,
                      int& outW, int& outH, std::vector<std::uint8_t>& gray,
                      std::vector<std::int16_t>* rawOut = nullptr) {
  const int dims[3] = {ls.grid.width, ls.grid.height, ls.grid.depth};
  outW = dims[fp.uAxis];
  outH = dims[fp.vAxis];
  gray.resize(static_cast<std::size_t>(outW) * outH);
  if (rawOut) rawOut->resize(static_cast<std::size_t>(outW) * outH);

  const double lo = wl - ww * 0.5;
  const double invW = 255.0 / std::max(1.0, ww);
  const int w = ls.grid.width;
  const int wh = ls.grid.width * ls.grid.height;

  for (int v = 0; v < outH; ++v) {
    const int vv = fp.vFlip ? (outH - 1 - v) : v;
    for (int u = 0; u < outW; ++u) {
      const int uu = fp.uFlip ? (outW - 1 - u) : u;
      int idx[3] = {0, 0, 0};
      idx[fp.fixedAxis] = fp.sliceIndex;
      idx[fp.uAxis] = uu;
      idx[fp.vAxis] = vv;
      const std::int16_t val =
          ls.grid.voxels[static_cast<std::size_t>(idx[2]) * wh + idx[1] * w + idx[0]];
      if (rawOut) (*rawOut)[static_cast<std::size_t>(v) * outW + u] = val;
      const double scaled = (static_cast<double>(val) - lo) * invW;
      gray[static_cast<std::size_t>(v) * outW + u] =
          static_cast<std::uint8_t>(std::clamp(scaled, 0.0, 255.0));
    }
  }
}

void updatePaneTexture(App& app, int paneIdx) {
  auto& pane = app.panes[paneIdx];
  if (!pane.dirty) return;
  pane.dirty = false;
  if (pane.seriesIdx < 0 || pane.seriesIdx >= static_cast<int>(app.seriesList.size())) return;
  const auto& base = app.seriesList[pane.seriesIdx];
  if (!base.volumeBuilt) return;

  const pet::FusionPlane fp = makePlaneSpec(base, pane.plane, pane.sliceIdx);
  const int dims[3] = {base.grid.width, base.grid.height, base.grid.depth};
  const int outW = dims[fp.uAxis];
  const int outH = dims[fp.vAxis];

  if (pane.fusionEnabled && pane.fusionIdx >= 0 &&
      pane.fusionIdx < static_cast<int>(app.seriesList.size()) &&
      pane.fusionIdx != pane.seriesIdx) {
    const auto& petLs = app.seriesList[pane.fusionIdx];
    if (!pane.resampledReady) {
      pet::resampleOnto(petLs.grid, base.grid, pane.resampledFusion);
      pane.resampledReady = true;
    }
    std::vector<std::uint8_t> rgb;
    std::string err;
    if (pet::makeFusionPlane(base.grid.voxels.data(), base.grid.voxels.size(), base.grid,
                             petLs.grid, fp, pane.fusionParams, pane.ww, pane.wl, rgb, err,
                             pane.resampledReady ? &pane.resampledFusion : nullptr)) {
      uploadTextureRgbOrGray(pane.tex, pane.texW, pane.texH, pane.texRgb, outW, outH, rgb.data(),
                             true);
      return;
    }
  }

  std::vector<std::uint8_t> gray;
  int gw = 0, gh = 0;
  extractPlaneGray(base, fp, pane.ww, pane.wl, gw, gh, gray);
  if (pane.colourMap != pet::ColourMap::Gray) {
    std::vector<std::uint8_t> rgb;
    pet::applyColourMap(gray.data(), gray.size(), pane.colourMap, rgb);
    uploadTextureRgbOrGray(pane.tex, pane.texW, pane.texH, pane.texRgb, gw, gh, rgb.data(), true);
  } else {
    uploadTextureRgbOrGray(pane.tex, pane.texW, pane.texH, pane.texRgb, gw, gh, gray.data(), false);
  }
}

void update3DVolume(App& app, bool measureTiming = false) {
  if (app.vol3d.seriesIdx < 0 || app.vol3d.seriesIdx >= static_cast<int>(app.seriesList.size()))
    return;
  const auto& ls = app.seriesList[app.vol3d.seriesIdx];
  if (!ls.volumeBuilt) return;

  if (app.vol3d.uploadedSeriesIdx != app.vol3d.seriesIdx) {
    app.tracer.uploadVolume(app.glCtx.gl, ls.grid.voxels.data(), ls.grid.width, ls.grid.height,
                            ls.grid.depth);
    app.vol3d.uploadedSeriesIdx = app.vol3d.seriesIdx;
    apply3DSuvWindow(app);
  }
  if (!app.vol3d.dirty) return;
  app.vol3d.dirty = false;

  pet_shader::TraceVolume tv{};
  tv.width = ls.grid.width;
  tv.height = ls.grid.height;
  tv.depth = ls.grid.depth;
  tv.spacingX = ls.grid.spacingX;
  tv.spacingY = ls.grid.spacingY;
  tv.spacingZ = ls.grid.spacingZ;
  std::memcpy(tv.rowDirection, ls.grid.rowDirection, sizeof(tv.rowDirection));
  std::memcpy(tv.columnDirection, ls.grid.columnDirection, sizeof(tv.columnDirection));
  std::memcpy(tv.normalDirection, ls.grid.normalDirection, sizeof(tv.normalDirection));

  pet_shader::TraceView view{};
  view.yawDegrees = app.vol3d.yaw;
  view.pitchDegrees = app.vol3d.pitch;
  view.zoom = app.vol3d.zoom;
  view.width = app.vol3d.renderRes;
  view.height = app.vol3d.renderRes;
  view.windowWidth = app.vol3d.ww;
  view.windowLevel = app.vol3d.wl;
  view.opacity = app.vol3d.opacity;
  view.gamma = app.vol3d.gamma;
  view.mode = app.vol3d.mode;
  view.colourMap = app.vol3d.colourMap;
  view.vrPreset = app.vol3d.vrPreset;
  view.clipEnabled = app.vol3d.clipEnabled;
  std::memcpy(view.clipMin, app.vol3d.clipMin, sizeof(view.clipMin));
  std::memcpy(view.clipMax, app.vol3d.clipMax, sizeof(view.clipMax));
  view.quality = app.vol3d.draggingOrbit ? 0.55f : 1.0f;

  // Compute physical mm per 3D output pixel for accurate 3D ruler/ROI measurements.
  const double sx = tv.width * tv.spacingX;
  const double sy = tv.height * tv.spacingY;
  const double sz = tv.depth * tv.spacingZ;
  const double radius = 0.5 * std::sqrt(sx * sx + sy * sy + sz * sz);
  app.vol3d.pixelSizeMm = 2.0 * radius / (static_cast<double>(app.vol3d.renderRes) * view.zoom);

  pet_shader::TraceParams params{};
  if (pet_shader::buildTraceParams(tv, view, params)) {
    app.tracer.dispatch(app.glCtx.gl, params, app.vol3d.renderRes, app.vol3d.renderRes,
                        measureTiming);
    if (measureTiming) app.vol3d.lastGpuMs = app.tracer.lastGpuMs;
  }
}

void updateCoregTextures(App& app) {
  if (!app.coreg.dirty) return;
  app.coreg.dirty = false;
  if (app.coreg.fixedIdx < 0 || app.coreg.fixedIdx >= static_cast<int>(app.seriesList.size()))
    return;
  if (app.coreg.movingIdx < 0 || app.coreg.movingIdx >= static_cast<int>(app.seriesList.size()))
    return;
  const auto& fixed = app.seriesList[app.coreg.fixedIdx];
  const auto& moving = app.seriesList[app.coreg.movingIdx];
  if (!fixed.volumeBuilt || !moving.volumeBuilt) return;

  const int maxSlice = std::max(0, fixed.grid.depth - 1);
  app.coreg.sliceIdx = std::clamp(app.coreg.sliceIdx, 0, maxSlice);
  const pet::FusionPlane fp = makePlaneSpec(fixed, PlaneMode::Axial, app.coreg.sliceIdx);

  int w = 0, h = 0;
  std::vector<std::uint8_t> gFixed, gMoving;
  extractPlaneGray(fixed, fp, fixed.defaultWW, fixed.defaultWL, w, h, gFixed);
  bool dummy = false;
  uploadTextureRgbOrGray(app.coreg.texFixed, app.coreg.texW, app.coreg.texH, dummy, w, h,
                         gFixed.data(), false);

  const int movSlice =
      std::clamp(app.coreg.sliceIdx * moving.grid.depth / std::max(1, fixed.grid.depth), 0,
                 std::max(0, moving.grid.depth - 1));
  const pet::FusionPlane fpMov = makePlaneSpec(moving, PlaneMode::Axial, movSlice);
  int mw = 0, mh = 0;
  extractPlaneGray(moving, fpMov, moving.defaultWW, moving.defaultWL, mw, mh, gMoving);
  uploadTextureRgbOrGray(app.coreg.texMoving, mw, mh, dummy, mw, mh, gMoving.data(), false);

  std::vector<std::uint8_t> subRgb;
  std::string err;
  pet::SubtractParams sp{};
  sp.signedDiff = true;
  sp.underlayGray = gFixed.data();
  sp.underlayBright = 0.42;
  if (pet::makeSubtractionPlane(fixed.grid, moving.grid, fp, app.coreg.params, subRgb, err,
                                app.coreg.hasAligned ? &app.coreg.alignedMoving : nullptr, sp)) {
    bool isRgb = true;
    uploadTextureRgbOrGray(app.coreg.texSub, w, h, isRgb, w, h, subRgb.data(), true);
  }
}

void runRigidCoreg(App& app) {
  if (app.coreg.fixedIdx < 0 || app.coreg.movingIdx < 0) return;
  const auto& fixed = app.seriesList[app.coreg.fixedIdx];
  const auto& moving = app.seriesList[app.coreg.movingIdx];
  std::string err;
  app.coreg.params = {};
  const bool sameMod = (fixed.series.modality == moving.series.modality);
  if (pet::estimateRigidCoregistration(fixed.grid, moving.grid, app.coreg.params, err, sameMod)) {
    pet::resampleOntoRigid(moving.grid, fixed.grid, app.coreg.params, app.coreg.alignedMoving);
    app.coreg.hasAligned = true;
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "Совмещено: ΔX=%.1f ΔY=%.1f ΔZ=%.1f мм | RX=%.1f° RY=%.1f° RZ=%.1f°",
                  app.coreg.params.translateX, app.coreg.params.translateY,
                  app.coreg.params.translateZ, app.coreg.params.rotateXDeg,
                  app.coreg.params.rotateYDeg, app.coreg.params.rotateZDeg);
    app.coreg.status = buf;
  } else {
    app.coreg.status = "Ошибка корегистрации: " + err;
  }
  app.coreg.dirty = true;
  app.needsRedraw = true;
}

void compute2DMeasurements(App& app, int paneIdx) {
  auto& pane = app.panes[paneIdx];
  if (pane.seriesIdx < 0 || pane.seriesIdx >= static_cast<int>(app.seriesList.size())) return;
  const auto& ls = app.seriesList[pane.seriesIdx];
  const pet::FusionPlane fp = makePlaneSpec(ls, pane.plane, pane.sliceIdx);
  const double sp[3] = {ls.grid.spacingX, ls.grid.spacingY, ls.grid.spacingZ};
  const int dims[3] = {ls.grid.width, ls.grid.height, ls.grid.depth};
  const double spU = sp[fp.uAxis];
  const double spV = sp[fp.vAxis];
  const int imgW = dims[fp.uAxis];
  const int imgH = dims[fp.vAxis];

  if (pane.ruler.valid) {
    const double dx = (pane.ruler.x1 - pane.ruler.x0) * imgW;
    const double dy = (pane.ruler.y1 - pane.ruler.y0) * imgH;
    pane.ruler.lengthMm = pet::distanceMm(dx, dy, spU, spV);
  }
  if (pane.roi.valid) {
    std::vector<std::uint8_t> gray;
    std::vector<std::int16_t> raw;
    int gw = 0, gh = 0;
    extractPlaneGray(ls, fp, pane.ww, pane.wl, gw, gh, gray, &raw);
    pane.roi.stats = pet::roiEllipse(raw.data(), raw.size(), gw, gh, pane.roi.cx * gw,
                                     pane.roi.cy * gh, std::max(1.0f, pane.roi.rx * gw),
                                     std::max(1.0f, pane.roi.ry * gh), spU, spV);
    if (ls.suv.available) {
      const auto suvStats = pet::toSuv(pane.roi.stats, ls.suv);
      pane.roi.hasSuv = true;
      pane.roi.suvMean = suvStats.mean;
      pane.roi.suvMax = suvStats.max;
    } else {
      pane.roi.hasSuv = false;
    }
  }
}

void compute3DMeasurements(App& app) {
  if (app.vol3d.seriesIdx < 0 || app.vol3d.seriesIdx >= static_cast<int>(app.seriesList.size()))
    return;
  const auto& ls = app.seriesList[app.vol3d.seriesIdx];
  const double res = static_cast<double>(app.vol3d.renderRes);
  if (app.vol3d.ruler.valid) {
    const double dx = (app.vol3d.ruler.x1 - app.vol3d.ruler.x0) * res;
    const double dy = (app.vol3d.ruler.y1 - app.vol3d.ruler.y0) * res;
    app.vol3d.ruler.lengthMm = std::hypot(dx, dy) * app.vol3d.pixelSizeMm;
  }
  if (app.vol3d.roi.valid) {
    // Sample 3D rays inside the ROI ellipse using the exact TraceParams camera.
    pet_shader::TraceVolume tv{};
    tv.width = ls.grid.width;
    tv.height = ls.grid.height;
    tv.depth = ls.grid.depth;
    tv.spacingX = ls.grid.spacingX;
    tv.spacingY = ls.grid.spacingY;
    tv.spacingZ = ls.grid.spacingZ;
    std::memcpy(tv.rowDirection, ls.grid.rowDirection, sizeof(tv.rowDirection));
    std::memcpy(tv.columnDirection, ls.grid.columnDirection, sizeof(tv.columnDirection));
    std::memcpy(tv.normalDirection, ls.grid.normalDirection, sizeof(tv.normalDirection));

    pet_shader::TraceView view{};
    view.yawDegrees = app.vol3d.yaw;
    view.pitchDegrees = app.vol3d.pitch;
    view.zoom = app.vol3d.zoom;
    view.width = app.vol3d.renderRes;
    view.height = app.vol3d.renderRes;
    view.mode = app.vol3d.mode;
    pet_shader::TraceParams p{};
    if (pet_shader::buildTraceParams(tv, view, p)) {
      std::vector<double> rayMaxVals;
      const int cx = static_cast<int>(app.vol3d.roi.cx * res);
      const int cy = static_cast<int>(app.vol3d.roi.cy * res);
      const int rx = std::max(2, static_cast<int>(app.vol3d.roi.rx * res));
      const int ry = std::max(2, static_cast<int>(app.vol3d.roi.ry * res));
      const int step = std::max(1, std::min(rx, ry) / 10);
      const int maxSteps = static_cast<int>(p.dims[3]);
      const int w = ls.grid.width, h = ls.grid.height, d = ls.grid.depth;
      for (int py = cy - ry; py <= cy + ry; py += step) {
        for (int px = cx - rx; px <= cx + rx; px += step) {
          const double nx = (px - cx) / static_cast<double>(rx);
          const double ny = (py - cy) / static_cast<double>(ry);
          if (nx * nx + ny * ny > 1.0) continue;
          double maxV = -1e9;
          bool hit = false;
          for (int t = 0; t < maxSteps; t += 2) {
            const int vx = static_cast<int>(p.origin[0] + p.rightStep[0] * px + p.upStep[0] * py +
                                            p.forwardStep[0] * t);
            const int vy = static_cast<int>(p.origin[1] + p.rightStep[1] * px + p.upStep[1] * py +
                                            p.forwardStep[1] * t);
            const int vz = static_cast<int>(p.origin[2] + p.rightStep[2] * px + p.upStep[2] * py +
                                            p.forwardStep[2] * t);
            if (vx >= 0 && vx < w && vy >= 0 && vy < h && vz >= 0 && vz < d) {
              const double v =
                  static_cast<double>(ls.grid.voxels[static_cast<std::size_t>(vz) * w * h + vy * w + vx]);
              if (!hit || v > maxV) {
                maxV = v;
                hit = true;
              }
            }
          }
          if (hit) rayMaxVals.push_back(maxV);
        }
      }
      const double unitArea = app.vol3d.pixelSizeMm * app.vol3d.pixelSizeMm * step * step;
      app.vol3d.roi.stats = pet::collectValues(rayMaxVals, unitArea);
      if (ls.suv.available && app.vol3d.roi.stats.valid) {
        const auto s = pet::toSuv(app.vol3d.roi.stats, ls.suv);
        app.vol3d.roi.hasSuv = true;
        app.vol3d.roi.suvMean = s.mean;
        app.vol3d.roi.suvMax = s.max;
      } else {
        app.vol3d.roi.hasSuv = false;
      }
    }
  }
}


// Windows-parity layout metrics (native/src/main.cpp): toolbar 56, tabs 26, series panel 240.
constexpr float kToolbarH = 56.f;
constexpr float kTabBarH = 26.f;
constexpr float kBodyTop = kToolbarH + kTabBarH;
constexpr float kSideW = 240.f;
constexpr float kStatusH = 24.f;
constexpr float kSubBarH = 38.f;

int visiblePaneCount(LayoutMode m) {
  switch (m) {
    case LayoutMode::One: return 1;
    case LayoutMode::OneByTwo: return 2;
    case LayoutMode::TwoByOne: return 2;
    case LayoutMode::TwoByTwo: return 4;
    case LayoutMode::Mpr3: return 4;
  }
  return 1;
}

std::string formatPatientName(std::string s) {
  for (char& c : s) {
    if (c == '^') c = ' ';
  }
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

std::string formatDicomDate(const std::string& d) {
  if (d.size() == 8) return d.substr(6, 2) + "." + d.substr(4, 2) + "." + d.substr(0, 4);
  return d;
}

const char* planeTitleUpper(PlaneMode p) {
  switch (p) {
    case PlaneMode::Axial: return "AXIAL";
    case PlaneMode::Coronal: return "CORONAL";
    case PlaneMode::Sagittal: return "SAGITTAL";
    case PlaneMode::Stack: return "STACK";
  }
  return "STACK";
}

void applyCtPresetToActivePane(App& app, double ww, double wl, const char* label = nullptr) {
  if (app.activeTab == WorkspaceTab::Volume3D) {
    app.vol3d.ww = ww;
    app.vol3d.wl = wl;
    app.vol3d.dirty = true;
  } else {
    auto& ap = app.panes[app.activePane];
    ap.ww = ww;
    ap.wl = wl;
    ap.dirty = true;
  }
  if (label) app.statusBanner = std::string("Окно: ") + label;
  app.needsRedraw = true;
}

void applyAutoWindowToActivePane(App& app) {
  auto& ap = app.panes[app.activePane];
  if (ap.seriesIdx >= 0 && ap.seriesIdx < static_cast<int>(app.seriesList.size())) {
    const auto& ls = app.seriesList[ap.seriesIdx];
    ap.ww = ls.defaultWW;
    ap.wl = ls.defaultWL;
    ap.dirty = true;
    app.statusBanner = "Автоокно применено";
    app.needsRedraw = true;
  }
}

void syncCrosshairToPanes(App& app) {
  const int nPanes = visiblePaneCount(app.layout);
  for (int i = 0; i < nPanes; ++i) {
    auto& p = app.panes[i];
    if (p.seriesIdx < 0 || p.seriesIdx >= static_cast<int>(app.seriesList.size())) continue;
    const auto& ls = app.seriesList[p.seriesIdx];
    const int maxS = std::max(1, planeSliceCount(ls, p.plane));
    float frac = app.crosshairNorm[2];
    if (p.plane == PlaneMode::Coronal) frac = app.crosshairNorm[1];
    else if (p.plane == PlaneMode::Sagittal) frac = app.crosshairNorm[0];
    const int target = std::clamp(static_cast<int>(std::round(frac * (maxS - 1))), 0, maxS - 1);
    if (p.sliceIdx != target) {
      p.sliceIdx = target;
      p.dirty = true;
    }
  }
}

void toggleMaximizePane(App& app, int paneIdx) {
  if (app.activeTab != WorkspaceTab::View) return;
  if (!app.paneMaximized && app.layout != LayoutMode::One) {
    app.savedLayout = app.layout;
    app.paneMaximized = true;
    if (paneIdx != 0 && paneIdx >= 0 && paneIdx < 4) {
      std::swap(app.panes[0], app.panes[paneIdx]);
    }
    app.activePane = 0;
    app.layout = LayoutMode::One;
    app.panes[0].dirty = true;
    app.statusBanner = "Окно развёрнуто (двойной клик или Space — вернуть)";
  } else if (app.paneMaximized) {
    app.layout = app.savedLayout;
    app.paneMaximized = false;
    for (auto& p : app.panes) p.dirty = true;
    app.statusBanner = "Сетка окон восстановлена";
  }
  app.needsRedraw = true;
}

void openLayoutPopup(App& app, const pvui::Rect& anchor) {
  std::vector<pvui::PopupItem> items = {
      {MENU_LAYOUT_1X1, "1×1 (одно окно)", "", app.layout == LayoutMode::One, false, false},
      {MENU_LAYOUT_1X2, "1×2 (два рядом)", "", app.layout == LayoutMode::OneByTwo, false, false},
      {MENU_LAYOUT_2X1, "2×1 (два вертикально)", "", app.layout == LayoutMode::TwoByOne, false, false},
      {MENU_LAYOUT_2X2, "2×2 (четыре окна)", "", app.layout == LayoutMode::TwoByTwo, false, false},
      {0, "", "", false, true, false},
      {MENU_LAYOUT_MPR3, "3D MPR (AX + COR + SAG + ПЭТ)", "", app.layout == LayoutMode::Mpr3, false, false},
  };
  app.popup.openAt(app.ui, anchor.x, anchor.y + anchor.h + 2.f, std::move(items), app.logicalW,
                   app.logicalH);
}

void openCtPresetsPopup(App& app, float x, float y, bool fullContextMenu) {
  std::vector<pvui::PopupItem> items;
  for (int i = 0; i < static_cast<int>(std::size(kCtPresets)); ++i) {
    items.push_back({MENU_PRESET_BASE + i, kCtPresets[i].name, kCtPresets[i].hint, false, false, false});
  }
  items.push_back({MENU_PRESET_AUTO, "Автоокно", "", false, false, false});

  if (fullContextMenu) {
    const auto& ap = app.panes[app.activePane];
    const pet::ColourMap cm = ap.fusionEnabled ? ap.fusionParams.map : ap.colourMap;
    items.push_back({0, "", "", false, true, false});
    items.push_back({MENU_CMAP_GRAY, "Палитра: Серая (Gray)", "", cm == pet::ColourMap::Gray, false, false});
    items.push_back({MENU_CMAP_HOTIRON, "Палитра: Hot Iron (ПЭТ)", "", cm == pet::ColourMap::HotIron, false, false});
    items.push_back({MENU_CMAP_RAINBOW, "Палитра: Радуга (Rainbow)", "", cm == pet::ColourMap::Rainbow, false, false});
    items.push_back({0, "", "", false, true, false});
    items.push_back({MENU_INVERT, "Негатив", "F11", app.activeInvert(), false, false});
    items.push_back({MENU_RESET_VIEW, "Сбросить вид", "R", false, false, false});
  }
  app.popup.openAt(app.ui, x, y, std::move(items), app.logicalW, app.logicalH);
}

void buildToolbarButtons(App& app, float W) {
  app.buttons.clear();
  app.toolbarSepX.clear();
  const bool in3D = (app.activeTab == WorkspaceTab::Volume3D);
  const auto& ap = app.panes[app.activePane];

  const float bw = 38.f;
  const float bh = 38.f;
  const float by = (kToolbarH - 1.f - bh) * 0.5f;
  const float gap = 3.f;
  float x = 10.f;

  auto addSep = [&]() {
    x += 4.f;
    app.toolbarSepX.push_back(x);
    x += 6.f;
  };
  auto addFlat = [&](int id, pvui::Icon icon, const std::string& tip, bool active = false,
                     bool disabled = false, bool green = false, bool dropdown = false) {
    pvui::Button b;
    b.id = id;
    b.rect = {x, by, bw, bh};
    b.icon = icon;
    b.tooltip = tip;
    b.active = active;
    b.disabled = disabled;
    b.flat = true;
    b.greenActive = green;
    b.dropdown = dropdown;
    app.buttons.push_back(std::move(b));
    x += bw + gap;
  };

  // Group 1: Study / PACS / Layout / Series sidebar
  addFlat(BTN_OPEN, pvui::Icon::Folder, "Открыть папку DICOM / ZIP / NIfTI (Ctrl+O)");
  addFlat(BTN_PACS, pvui::Icon::Pacs, "PACS: поиск и загрузка исследований (Ctrl+P)", app.pacs.open);
  addFlat(BTN_LAYOUT, pvui::Icon::Layout, "Макет окон: 1×1, 1×2, 2×1, 2×2, 3D MPR",
          app.layout != LayoutMode::One, false, false, true);
  addFlat(BTN_SERIES_TOGGLE, pvui::Icon::SeriesSidebar, "Панель серий (показать / скрыть)",
          app.seriesPanelVisible);

  // Group 2: Planes (blocked & dimmed in 3D tab!)
  addSep();
  addFlat(BTN_PLANE_AX, pvui::Icon::Axial,
          in3D ? "Аксиальная плоскость (заблокировано в 3D)" : "Аксиальная плоскость (1)",
          !in3D && ap.plane == PlaneMode::Axial, in3D);
  addFlat(BTN_PLANE_COR, pvui::Icon::Coronal,
          in3D ? "Корональная плоскость (заблокировано в 3D)" : "Корональная плоскость (2)",
          !in3D && ap.plane == PlaneMode::Coronal, in3D);
  addFlat(BTN_PLANE_SAG, pvui::Icon::Sagittal,
          in3D ? "Сагиттальная плоскость (заблокировано в 3D)" : "Сагиттальная плоскость (Shift+3)",
          !in3D && ap.plane == PlaneMode::Sagittal, in3D);

  // Group 3: 3D & Coregistration modules
  addSep();
  addFlat(BTN_OPEN_3D, pvui::Icon::Cube3D, "3D объём (ПЭТ-инверсия / MIP / VR на GPU)", in3D);
  addFlat(BTN_OPEN_COREG, pvui::Icon::Coreg, "Коррегистрация (6DOF совмещение и вычитание)",
          app.activeTab == WorkspaceTab::Coreg);

  // Group 4: Interaction tools
  addSep();
  addFlat(BTN_TOOL_STACK, pvui::Icon::Stack, "Стек / листание срезов (B)",
          app.tool == ToolMode::Stack);
  addFlat(BTN_TOOL_WL, pvui::Icon::WL, "Окно / уровень W/L (также ПКМ-перетаскивание)",
          app.tool == ToolMode::WL);
  addFlat(BTN_TOOL_PAN, pvui::Icon::Pan, "Панорама (также СКМ-перетаскивание)",
          app.tool == ToolMode::Pan);
  addFlat(BTN_TOOL_ZOOM, pvui::Icon::Zoom, "Масштаб (также Ctrl+колесо)",
          app.tool == ToolMode::Zoom);
  addFlat(BTN_TOOL_CROSSHAIR, pvui::Icon::Crosshair, "3D-перекрестие (C)",
          app.tool == ToolMode::Crosshair || app.crosshairEnabled);
  addFlat(BTN_TOOL_RULER, pvui::Icon::Ruler, "Линейка (мм)", app.tool == ToolMode::Ruler);
  addFlat(BTN_TOOL_ROI, pvui::Icon::Roi, "ROI эллипс (HU / SUV)", app.tool == ToolMode::Roi);

  // Group 5: Display / Fusion / Negative / Sync / Presets / Reset
  addSep();
  addFlat(BTN_TOGGLE_FUSION, pvui::Icon::Fusion, "ПЭТ/КТ фьюжн (F, Shift+колесо — прозрачность)",
          ap.fusionEnabled);
  addFlat(BTN_CMAP, pvui::Icon::Colormap, "Цветовая палитра (Gray / Hot Iron / Rainbow)",
          (ap.fusionEnabled ? ap.fusionParams.map : ap.colourMap) != pet::ColourMap::Gray);
  addFlat(BTN_INVERT, pvui::Icon::Invert, "Негатив (F11)", app.activeInvert());
  addFlat(BTN_SYNC, pvui::Icon::Sync, "Синхронизация срезов между окнами", app.syncSlices, false,
          true);
  addFlat(BTN_CT_PRESETS, pvui::Icon::Presets, "КТ-пресеты окна (или ПКМ по снимку)", false, false,
          false, true);
  addFlat(BTN_RESET_VIEW, pvui::Icon::Reset, "Сбросить вид (R)");

  // Sub-bar buttons for 3D tab
  const float sideW = app.seriesPanelVisible ? kSideW : 0.f;
  if (app.activeTab == WorkspaceTab::Volume3D) {
    float sx = sideW + 10.f;
    const float sy = kBodyTop + 5.f;
    const float sh = 28.f;
    auto add3D = [&](int id, pvui::Icon ic, const std::string& lbl, const std::string& tip,
                     bool active = false, float minW = 76.f) {
      float w = std::max(minW, app.ui.fontSmall.measureWidth(lbl) + (ic != pvui::Icon::NoIcon ? 34.f : 20.f));
      if (sx + w > W - 8.f) return;
      app.buttons.push_back({id, {sx, sy, w, sh}, ic, lbl, tip, active, false, false, false, false});
      sx += w + 5.f;
    };
    const char* vrNames[] = {"Кости", "Сосуды", "Мягкие", "Лёгкие", "ПЭТ-объём"};
    const char* suvNames[] = {"p99.5", "p98.5", "p99.9"};
    const char* cmNames[] = {"Gray", "HotIron", "Rainbow"};

    add3D(BTN_3D_PET_INV, pvui::Icon::Invert, "ПЭТ Инверсия", "3D ПЭТ-инверсия MIP (как в RadiAnt)",
          app.vol3d.mode == 2, 108.f);
    add3D(BTN_3D_MIP, pvui::Icon::NoIcon, "MIP", "3D Maximum Intensity Projection",
          app.vol3d.mode == 0, 52.f);
    add3D(BTN_3D_VR, pvui::Icon::Cube3D, "3D VR", "Объёмный рендеринг с освещением",
          app.vol3d.mode == 1, 76.f);
    if (app.vol3d.mode == 1) {
      add3D(BTN_3D_VR_PRESET, pvui::Icon::Presets, std::string("VR: ") + vrNames[app.vol3d.vrPreset % 5],
            "Переключить пресет 3D VR", false, 106.f);
    } else {
      add3D(BTN_3D_SUV_WIN, pvui::Icon::WL, std::string("SUV: ") + suvNames[app.vol3d.suvPreset % 3],
            "Переключить SUV-окно", false, 96.f);
      add3D(BTN_3D_CMAP, pvui::Icon::Colormap, cmNames[app.vol3d.colourMap % 3],
            "Цветовая палитра 3D", false, 84.f);
    }
    add3D(BTN_3D_ROTATE, pvui::Icon::Rotate, "R Вращение", "Вращение 3D-объёма ЛКМ (R)",
          app.tool == ToolMode::Rotate3D, 98.f);
    add3D(BTN_3D_CLIP, pvui::Icon::Clip, "Обрезка", "Вкл/выкл Clip Box по Z",
          app.vol3d.clipEnabled, 84.f);
    add3D(BTN_3D_RESET, pvui::Icon::Reset, "Сброс", "Сбросить камеру и окно 3D", false, 72.f);
  } else if (app.activeTab == WorkspaceTab::Coreg) {
    float sx = sideW + 10.f;
    const float sy = kBodyTop + 5.f;
    const float sh = 28.f;
    auto addC = [&](int id, pvui::Icon ic, const std::string& lbl, const std::string& tip,
                    bool active = false, float w = 0.f) {
      if (w <= 0.f) w = app.ui.fontSmall.measureWidth(lbl) + (ic != pvui::Icon::NoIcon ? 32.f : 18.f);
      app.buttons.push_back({id, {sx, sy, w, sh}, ic, lbl, tip, active, false, false, false, false});
      sx += w + 5.f;
    };
    addC(BTN_COREG_FIX_PREV, pvui::Icon::NoIcon, "<", "Предыдущая Fixed серия", false, 24.f);
    std::string fLbl = "Fixed: —";
    if (app.coreg.fixedIdx >= 0 && app.coreg.fixedIdx < static_cast<int>(app.seriesList.size())) {
      fLbl = "Fixed: #" + std::to_string(app.coreg.fixedIdx + 1) + " " +
             app.seriesList[app.coreg.fixedIdx].series.modality;
    }
    addC(BTN_COREG_FIX_NEXT, pvui::Icon::NoIcon, fLbl + " >", "Следующая Fixed серия", false, 118.f);
    sx += 4.f;
    addC(BTN_COREG_MOV_PREV, pvui::Icon::NoIcon, "<", "Предыдущая Moving серия", false, 24.f);
    std::string mLbl = "Moving: —";
    if (app.coreg.movingIdx >= 0 && app.coreg.movingIdx < static_cast<int>(app.seriesList.size())) {
      mLbl = "Moving: #" + std::to_string(app.coreg.movingIdx + 1) + " " +
             app.seriesList[app.coreg.movingIdx].series.modality;
    }
    addC(BTN_COREG_MOV_NEXT, pvui::Icon::NoIcon, mLbl + " >", "Следующая Moving серия", false, 126.f);
    sx += 8.f;
    addC(BTN_COREG_RUN, pvui::Icon::Coreg, "Совместить (6DOF)", "Запустить жёсткую 6DOF коррегистрацию",
         app.coreg.hasAligned, 152.f);
    addC(BTN_COREG_RESET, pvui::Icon::Reset, "Сброс", "Сбросить сдвиг коррегистрации", false, 78.f);
  }

  // PACS dialog buttons (when open)
  if (app.pacs.open) {
    const float mw = std::min(920.f, W - 48.f);
    const float mh = std::min(580.f, app.logicalH - 72.f);
    const float mx = (W - mw) * 0.5f;
    const float my = (app.logicalH - mh) * 0.5f;

    app.buttons.push_back({BTN_PACS_CLOSE, {mx + mw - 34.f, my + 8.f, 26.f, 24.f}, pvui::Icon::Close,
                           "", "Закрыть окно PACS (Esc)", false, false, false, false, false});

    // Row of Date filter pills
    const std::pair<int, const char*> dates[] = {
        {BTN_PACS_DATE_TODAY, "Сегодня"},
        {BTN_PACS_DATE_YESTERDAY, "Вчера"},
        {BTN_PACS_DATE_7D, "7 дней"},
        {BTN_PACS_DATE_30D, "30 дней"},
        {BTN_PACS_DATE_ALL, "Все"},
    };
    float dx = mx + 14.f;
    const float filterY = my + 122.f;
    for (const auto& d : dates) {
      const float dw = app.ui.fontSmall.measureWidth(d.second) + 18.f;
      app.buttons.push_back({d.first, {dx, filterY, dw, 24.f}, pvui::Icon::NoIcon, d.second,
                             "Фильтр по дате", app.pacs.datePreset == d.second, false, false, false, false});
      dx += dw + 4.f;
    }

    // Modality filter pills
    dx += 14.f;
    const std::pair<int, const char*> mods[] = {
        {BTN_PACS_MOD_ALL, "Все"},
        {BTN_PACS_MOD_CT, "CT"},
        {BTN_PACS_MOD_PT, "PT"},
        {BTN_PACS_MOD_MR, "MR"},
    };
    for (const auto& m : mods) {
      const std::string fval = (m.first == BTN_PACS_MOD_ALL) ? "" : m.second;
      const float dw = app.ui.fontSmall.measureWidth(m.second) + 18.f;
      app.buttons.push_back({m.first, {dx, filterY, dw, 24.f}, pvui::Icon::NoIcon, m.second,
                             "Фильтр по модальности", app.pacs.modalityFilter == fval, false, false, false, false});
      dx += dw + 4.f;
    }

    // Echo & Search on right of filter row
    app.buttons.push_back({BTN_PACS_SEARCH, {mx + mw - 104.f, filterY - 1.f, 90.f, 26.f},
                           pvui::Icon::Pacs, "Поиск", "Выполнить C-FIND (Enter)", true, false, false, false, false});
    app.buttons.push_back({BTN_PACS_ECHO, {mx + mw - 196.f, filterY - 1.f, 86.f, 26.f},
                           pvui::Icon::NoIcon, "Echo", "Проверить C-ECHO", false, false, false, false, false});

    // Bottom action buttons
    const float botY = my + mh - 36.f;
    app.buttons.push_back({BTN_PACS_OPEN_SERIES, {mx + 14.f, botY, 152.f, 26.f}, pvui::Icon::Folder,
                           "Открыть серию", "Загрузить выбранную серию (C-MOVE)", false,
                           app.pacs.selectedStudy < 0, false, false, false});
    app.buttons.push_back({BTN_PACS_OPEN_STUDY, {mx + 174.f, botY, 186.f, 26.f}, pvui::Icon::Folder,
                           "Открыть исследование", "Загрузить всё исследование (C-MOVE)", false,
                           app.pacs.selectedStudy < 0, false, false, false});
  }
}

void renderFrame(App& app, bool toOffscreenFbo, bool measure3DTiming = false);

void retrieveAndOpenPacs(App& app, bool wholeStudy) {
  auto& ps = app.pacs;
  if (!ps.validNode() || ps.selectedStudy < 0 || ps.selectedStudy >= static_cast<int>(ps.studies.size())) {
    ps.statusLine = "Сначала найдите и выберите исследование";
    return;
  }
  const pet::PacsNode node = ps.nodes[ps.selectedNode];
  const pet::PacsStudy study = ps.studies[ps.selectedStudy];
  const std::string seriesUid =
      (!wholeStudy && ps.selectedSeries >= 0 && ps.selectedSeries < static_cast<int>(ps.series.size()))
          ? ps.series[ps.selectedSeries].seriesInstanceUid
          : std::string();
  ps.statusLine = "Загрузка с " + node.aeTitle + " ...";
  renderFrame(app, false, false);

  const std::filesystem::path folder =
      std::filesystem::temp_directory_path() /
      ("pv_linux_pacs_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);

  pet::PacsScpOptions opt;
  opt.aeTitle = ps.localAe;
  opt.host = "0.0.0.0";
  opt.port = ps.localPort;
  opt.folder = folder;
  pet::PacsScp scp;
  std::string err;
  if (!scp.start(opt, err)) {
    opt.port = 0;
    err.clear();
    if (!scp.start(opt, err)) {
      ps.statusLine = "Не удалось запустить локальный приёмник: " + err;
      return;
    }
  }
  pet::PacsClient client(ps.localAe);
  bool moved = false;
  if (!seriesUid.empty()) {
    moved = client.forwardSeries(node, ps.localAe, study.studyInstanceUid, seriesUid, err);
    if (!moved) {
      err.clear();
      moved = client.forwardStudy(node, ps.localAe, study.studyInstanceUid, err);
    }
  } else {
    moved = client.forwardStudy(node, ps.localAe, study.studyInstanceUid, err);
  }
  if (!moved) {
    scp.stop();
    ps.statusLine = "C-MOVE ошибка (" + node.aeTitle + "): " + err;
    return;
  }
  std::size_t last = 0;
  int stable = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    const std::size_t count = scp.received().size();
    if (count == last && count > 0) {
      if (++stable >= (scp.activeAssociations() == 0 ? 3 : 20)) break;
    } else {
      stable = 0;
    }
    last = count;
  }
  const std::size_t got = scp.received().size();
  scp.stop();
  if (got == 0) {
    ps.statusLine = "PACS не передал ни одного файла";
    return;
  }
  std::string lerr;
  if (loadPathIntoApp(app, folder.string(), lerr)) {
    assignDefaultPanes(app);
    app.activeTab = WorkspaceTab::View;
    ps.open = false;
    app.statusBanner = "Загружено из PACS " + node.aeTitle + ": " + std::to_string(got) + " файлов";
    ps.statusLine = app.statusBanner;
  } else {
    ps.statusLine = "Ошибка открытия полученных файлов: " + lerr;
  }
}

void openFolderDialog(App& app) {
  FILE* fp = popen("zenity --file-selection --directory --title='Выберите папку DICOM' 2>/dev/null",
                   "r");
  if (!fp) return;
  char buf[2048] = {};
  if (fgets(buf, sizeof(buf), fp)) {
    std::string p(buf);
    while (!p.empty() && (p.back() == '\n' || p.back() == '\r')) p.pop_back();
    if (!p.empty()) {
      std::string err;
      if (loadPathIntoApp(app, p, err)) {
        assignDefaultPanes(app);
        app.statusBanner = "Загружено: " + app.studyLabel;
      } else {
        app.statusBanner = "Ошибка: " + err;
      }
      app.needsRedraw = true;
    }
  }
  pclose(fp);
}

void handleMenuAction(App& app, int id) {
  auto& ap = app.panes[app.activePane];
  if (id >= MENU_PRESET_BASE && id < MENU_PRESET_BASE + static_cast<int>(std::size(kCtPresets))) {
    const auto& pr = kCtPresets[id - MENU_PRESET_BASE];
    applyCtPresetToActivePane(app, pr.ww, pr.wl, pr.name);
    return;
  }
  switch (id) {
    case MENU_LAYOUT_1X1:
      app.paneMaximized = false;
      app.layout = LayoutMode::One;
      app.activePane = 0;
      break;
    case MENU_LAYOUT_1X2:
      app.paneMaximized = false;
      app.layout = LayoutMode::OneByTwo;
      if (app.activePane >= 2) app.activePane = 0;
      break;
    case MENU_LAYOUT_2X1:
      app.paneMaximized = false;
      app.layout = LayoutMode::TwoByOne;
      if (app.activePane >= 2) app.activePane = 0;
      break;
    case MENU_LAYOUT_2X2:
      app.paneMaximized = false;
      app.layout = LayoutMode::TwoByTwo;
      break;
    case MENU_LAYOUT_MPR3:
      app.paneMaximized = false;
      app.layout = LayoutMode::Mpr3;
      app.panes[0].plane = PlaneMode::Axial;
      app.panes[1].plane = PlaneMode::Coronal;
      app.panes[2].plane = PlaneMode::Sagittal;
      for (int i = 0; i < 4; ++i) app.panes[i].dirty = true;
      break;
    case MENU_PRESET_AUTO:
      applyAutoWindowToActivePane(app);
      break;
    case MENU_CMAP_GRAY:
      if (ap.fusionEnabled) ap.fusionParams.map = pet::ColourMap::Gray;
      else ap.colourMap = pet::ColourMap::Gray;
      ap.dirty = true;
      break;
    case MENU_CMAP_HOTIRON:
      if (ap.fusionEnabled) ap.fusionParams.map = pet::ColourMap::HotIron;
      else ap.colourMap = pet::ColourMap::HotIron;
      ap.dirty = true;
      break;
    case MENU_CMAP_RAINBOW:
      if (ap.fusionEnabled) ap.fusionParams.map = pet::ColourMap::Rainbow;
      else ap.colourMap = pet::ColourMap::Rainbow;
      ap.dirty = true;
      break;
    case MENU_INVERT:
      app.toggleActiveInvert();
      app.statusBanner = app.activeInvert() ? "Негатив: вкл (F11)" : "Негатив: выкл";
      break;
    case MENU_RESET_VIEW:
      for (auto& p : app.panes) {
        p.zoom = 1.f;
        p.panX = p.panY = 0.f;
        if (p.seriesIdx >= 0 && p.seriesIdx < static_cast<int>(app.seriesList.size())) {
          p.ww = app.seriesList[p.seriesIdx].defaultWW;
          p.wl = app.seriesList[p.seriesIdx].defaultWL;
        }
        p.ruler.valid = false;
        p.roi.valid = false;
        p.dirty = true;
      }
      app.statusBanner = "Вид сброшен";
      break;
    default:
      break;
  }
  app.needsRedraw = true;
}

void handleButtonAction(App& app, int id, const pvui::Rect& btnRect) {
  auto& ap = app.panes[app.activePane];
  switch (id) {
    case BTN_OPEN:
      openFolderDialog(app);
      break;
    case BTN_PACS:
      app.pacs.open = !app.pacs.open;
      if (app.pacs.open && app.pacs.nodes.empty()) app.pacs.loadConfig();
      break;
    case BTN_LAYOUT:
      openLayoutPopup(app, btnRect);
      break;
    case BTN_SERIES_TOGGLE:
      app.seriesPanelVisible = !app.seriesPanelVisible;
      break;
    case BTN_PLANE_AX:
      if (app.activeTab == WorkspaceTab::View) {
        ap.plane = PlaneMode::Axial;
        ap.dirty = true;
      }
      break;
    case BTN_PLANE_COR:
      if (app.activeTab == WorkspaceTab::View) {
        ap.plane = PlaneMode::Coronal;
        ap.dirty = true;
      }
      break;
    case BTN_PLANE_SAG:
      if (app.activeTab == WorkspaceTab::View) {
        ap.plane = PlaneMode::Sagittal;
        ap.dirty = true;
      }
      break;
    case BTN_OPEN_3D:
      app.tab3DOpen = true;
      app.activeTab = WorkspaceTab::Volume3D;
      app.tool = ToolMode::Rotate3D;
      app.vol3d.dirty = true;
      break;
    case BTN_OPEN_COREG:
      app.tabCoregOpen = true;
      app.activeTab = WorkspaceTab::Coreg;
      app.coreg.dirty = true;
      break;
    case BTN_TOOL_STACK:
      app.tool = ToolMode::Stack;
      break;
    case BTN_TOOL_WL:
      app.tool = ToolMode::WL;
      break;
    case BTN_TOOL_PAN:
      app.tool = ToolMode::Pan;
      break;
    case BTN_TOOL_ZOOM:
      app.tool = ToolMode::Zoom;
      break;
    case BTN_TOOL_CROSSHAIR:
      if (app.tool == ToolMode::Crosshair) {
        app.crosshairEnabled = !app.crosshairEnabled;
        if (!app.crosshairEnabled) app.tool = ToolMode::Stack;
      } else {
        app.tool = ToolMode::Crosshair;
        app.crosshairEnabled = true;
        syncCrosshairToPanes(app);
      }
      break;
    case BTN_TOOL_RULER:
      app.tool = ToolMode::Ruler;
      break;
    case BTN_TOOL_ROI:
      app.tool = ToolMode::Roi;
      break;
    case BTN_TOGGLE_FUSION:
      ap.fusionEnabled = !ap.fusionEnabled;
      ap.dirty = true;
      break;
    case BTN_CMAP:
      if (ap.fusionEnabled) {
        ap.fusionParams.map = pet::nextColourMap(ap.fusionParams.map);
      } else {
        ap.colourMap = pet::nextColourMap(ap.colourMap);
      }
      ap.dirty = true;
      break;
    case BTN_INVERT:
      app.toggleActiveInvert();
      app.statusBanner = app.activeInvert() ? "Негатив: вкл (F11)" : "Негатив: выкл";
      break;
    case BTN_SYNC:
      app.syncSlices = !app.syncSlices;
      for (auto& a : app.syncAnchors) a = {};
      if (app.syncSlices) {
        const int nPanes = visiblePaneCount(app.layout);
        for (int i = 0; i < nPanes; ++i) {
          const auto& pn = app.panes[i];
          if (pn.seriesIdx < 0 || pn.seriesIdx >= static_cast<int>(app.seriesList.size())) continue;
          const auto& ls = app.seriesList[pn.seriesIdx];
          const int fixedAxis = (pn.plane == PlaneMode::Coronal) ? 1
                                : (pn.plane == PlaneMode::Sagittal ? 0 : 2);
          const int lpsAxis = fixedAxis;
          const int ix = fixedAxis == 0 ? pn.sliceIdx : ls.grid.width / 2;
          const int iy = fixedAxis == 1 ? pn.sliceIdx : ls.grid.height / 2;
          const int iz = fixedAxis == 2 ? pn.sliceIdx : ls.grid.depth / 2;
          double mm[3] = {0, 0, 0};
          pet::volumePointMm(ls.grid, ix, iy, iz, mm);
          app.syncAnchors[i] = {true, pn.seriesIdx, pn.plane, mm[lpsAxis]};
        }
      }
      app.statusBanner = app.syncSlices ? "Синхронизация срезов: вкл (Y)" : "Синхронизация срезов: выкл";
      break;
    case BTN_CT_PRESETS:
      openCtPresetsPopup(app, btnRect.x, btnRect.y + btnRect.h + 2.f, false);
      break;
    case BTN_RESET_VIEW:
      handleMenuAction(app, MENU_RESET_VIEW);
      break;
    case BTN_3D_ROTATE:
      app.tool = ToolMode::Rotate3D;
      break;
    case BTN_3D_PET_INV:
      app.vol3d.mode = 2;
      apply3DSuvWindow(app);
      break;
    case BTN_3D_MIP:
      app.vol3d.mode = 0;
      apply3DSuvWindow(app);
      break;
    case BTN_3D_VR:
      app.vol3d.mode = 1;
      apply3DSuvWindow(app);
      break;
    case BTN_3D_SUV_WIN:
      app.vol3d.suvPreset = (app.vol3d.suvPreset + 1) % 3;
      apply3DSuvWindow(app);
      break;
    case BTN_3D_CMAP:
      app.vol3d.colourMap = (app.vol3d.colourMap + 1) % 3;
      app.vol3d.dirty = true;
      break;
    case BTN_3D_VR_PRESET:
      app.vol3d.vrPreset = (app.vol3d.vrPreset + 1) % 5;
      app.vol3d.dirty = true;
      break;
    case BTN_3D_CLIP:
      app.vol3d.clipEnabled = !app.vol3d.clipEnabled;
      app.vol3d.clipMin[2] = app.vol3d.clipEnabled ? 0.12f : 0.0f;
      app.vol3d.clipMax[2] = app.vol3d.clipEnabled ? 0.88f : 1.0f;
      app.vol3d.dirty = true;
      break;
    case BTN_3D_RESET:
      app.vol3d.yaw = 18.0;
      app.vol3d.pitch = 8.0;
      app.vol3d.zoom = 1.05;
      app.vol3d.ruler.valid = false;
      app.vol3d.roi.valid = false;
      apply3DSuvWindow(app);
      break;
    case BTN_COREG_FIX_PREV:
      if (!app.seriesList.empty()) {
        const int n = static_cast<int>(app.seriesList.size());
        app.coreg.fixedIdx = (app.coreg.fixedIdx - 1 + n) % n;
        app.coreg.hasAligned = false;
        app.coreg.dirty = true;
      }
      break;
    case BTN_COREG_FIX_NEXT:
      if (!app.seriesList.empty()) {
        const int n = static_cast<int>(app.seriesList.size());
        app.coreg.fixedIdx = (app.coreg.fixedIdx + 1) % n;
        app.coreg.hasAligned = false;
        app.coreg.dirty = true;
      }
      break;
    case BTN_COREG_MOV_PREV:
      if (!app.seriesList.empty()) {
        const int n = static_cast<int>(app.seriesList.size());
        app.coreg.movingIdx = (app.coreg.movingIdx - 1 + n) % n;
        app.coreg.hasAligned = false;
        app.coreg.dirty = true;
      }
      break;
    case BTN_COREG_MOV_NEXT:
      if (!app.seriesList.empty()) {
        const int n = static_cast<int>(app.seriesList.size());
        app.coreg.movingIdx = (app.coreg.movingIdx + 1) % n;
        app.coreg.hasAligned = false;
        app.coreg.dirty = true;
      }
      break;
    case BTN_COREG_RUN:
      runRigidCoreg(app);
      break;
    case BTN_COREG_RESET:
      app.coreg.params = {};
      app.coreg.hasAligned = false;
      app.coreg.status = "Сдвиг сброшен";
      app.coreg.dirty = true;
      break;
    case BTN_PACS_CLOSE:
      app.pacs.open = false;
      app.pacs.activeField = 0;
      break;
    case BTN_PACS_ECHO:
      app.pacs.statusLine = "C-ECHO ...";
      renderFrame(app, false, false);
      app.pacs.runEcho();
      break;
    case BTN_PACS_SEARCH:
      app.pacs.statusLine = "C-FIND ...";
      renderFrame(app, false, false);
      app.pacs.runSearch();
      break;
    case BTN_PACS_OPEN_SERIES:
      retrieveAndOpenPacs(app, false);
      break;
    case BTN_PACS_OPEN_STUDY:
      retrieveAndOpenPacs(app, true);
      break;
    case BTN_PACS_DATE_TODAY: app.pacs.datePreset = "Сегодня"; break;
    case BTN_PACS_DATE_YESTERDAY: app.pacs.datePreset = "Вчера"; break;
    case BTN_PACS_DATE_7D: app.pacs.datePreset = "7 дней"; break;
    case BTN_PACS_DATE_30D: app.pacs.datePreset = "30 дней"; break;
    case BTN_PACS_DATE_ALL: app.pacs.datePreset = "Все"; break;
    case BTN_PACS_MOD_ALL: app.pacs.modalityFilter = ""; break;
    case BTN_PACS_MOD_CT: app.pacs.modalityFilter = "CT"; break;
    case BTN_PACS_MOD_PT: app.pacs.modalityFilter = "PT"; break;
    case BTN_PACS_MOD_MR: app.pacs.modalityFilter = "MR"; break;
    default:
      break;
  }
  app.needsRedraw = true;
}

void drawMeasurementsOverlay(const pvgl::GlProcs& gl, pvgl::UiRenderer& ui, const pvui::Rect& r,
                             const RulerMeas& ruler, const RoiMeas& roi) {
  if (ruler.valid) {
    const float x0 = r.x + ruler.x0 * r.w;
    const float y0 = r.y + ruler.y0 * r.h;
    const float x1 = r.x + ruler.x1 * r.w;
    const float y1 = r.y + ruler.y1 * r.h;
    ui.drawLine(gl, x0, y0, x1, y1, pvgl::rgba(255, 214, 64, 255), 2.0f);
    ui.fillRect(gl, x0 - 3.f, y0 - 3.f, 6.f, 6.f, pvgl::rgba(96, 148, 240, 255));
    ui.strokeRect(gl, x0 - 3.f, y0 - 3.f, 6.f, 6.f, pvgl::rgba(255, 255, 255, 255), 1.f);
    ui.fillRect(gl, x1 - 3.f, y1 - 3.f, 6.f, 6.f, pvgl::rgba(96, 148, 240, 255));
    ui.strokeRect(gl, x1 - 3.f, y1 - 3.f, 6.f, 6.f, pvgl::rgba(255, 255, 255, 255), 1.f);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f мм", ruler.lengthMm);
    const float tw = ui.fontSmall.measureWidth(buf);
    const float lx = std::clamp((x0 + x1) * 0.5f + 6.f, r.x + 4.f, r.x + r.w - tw - 12.f);
    const float ly = std::clamp((y0 + y1) * 0.5f - 14.f, r.y + 4.f, r.y + r.h - 20.f);
    ui.fillRect(gl, lx - 4.f, ly - 2.f, tw + 8.f, 18.f, pvgl::rgba(14, 18, 26, 218));
    ui.strokeRect(gl, lx - 4.f, ly - 2.f, tw + 8.f, 18.f, pvgl::rgba(255, 214, 64, 180), 1.f);
    ui.drawText(gl, lx, ly, buf, pvgl::rgba(255, 232, 128, 255), true);
  }
  if (roi.valid) {
    const float cx = r.x + roi.cx * r.w;
    const float cy = r.y + roi.cy * r.h;
    const float rx = std::max(3.f, roi.rx * r.w);
    const float ry = std::max(3.f, roi.ry * r.h);
    ui.drawEllipseOutline(gl, cx, cy, rx, ry, pvgl::rgba(255, 168, 72, 255), 2.0f, 48);
    char buf[160];
    if (roi.hasSuv) {
      std::snprintf(buf, sizeof(buf), "SUV макс %.2f · ср %.2f · %.0f мм²", roi.suvMax,
                    roi.suvMean, roi.stats.extent);
    } else {
      std::snprintf(buf, sizeof(buf), "ср %.1f · макс %.0f · SD %.1f · %.0f мм²", roi.stats.mean,
                    roi.stats.max, roi.stats.sd, roi.stats.extent);
    }
    const float tw = ui.fontSmall.measureWidth(buf);
    const float lx = std::clamp(cx - tw * 0.5f, r.x + 4.f, std::max(r.x + 4.f, r.x + r.w - tw - 12.f));
    const float ly = std::clamp(cy + ry + 6.f, r.y + 4.f, r.y + r.h - 22.f);
    ui.fillRect(gl, lx - 4.f, ly - 2.f, tw + 8.f, 18.f, pvgl::rgba(14, 18, 26, 220));
    ui.strokeRect(gl, lx - 4.f, ly - 2.f, tw + 8.f, 18.f, pvgl::rgba(255, 168, 72, 180), 1.f);
    ui.drawText(gl, lx, ly, buf, pvgl::rgba(255, 212, 148, 255), true);
  }
}

void ensureSeriesThumb(App& app, LoadedSeries& ls) {
  if (ls.thumbTried) return;
  ls.thumbTried = true;
  if (!ls.volumeBuilt) return;
  const int mid = std::max(0, planeSliceCount(ls, PlaneMode::Axial) / 2);
  const pet::FusionPlane fp = makePlaneSpec(ls, PlaneMode::Axial, mid);
  std::vector<std::uint8_t> gray;
  int gw = 0, gh = 0;
  extractPlaneGray(ls, fp, ls.defaultWW, ls.defaultWL, gw, gh, gray, nullptr);
  if (gw > 0 && gh > 0 && !gray.empty()) {
    bool isRgb = false;
    uploadTextureRgbOrGray(ls.thumbTex, ls.thumbW, ls.thumbH, isRgb, gw, gh, gray.data(), false);
  }
}

void drawScaleBar(const pvgl::GlProcs& gl, pvgl::UiRenderer& ui, const pvui::Rect& paneRect,
                  double mmPerLogicalPx) {
  if (!(mmPerLogicalPx > 1e-5)) return;
  const double candidates[] = {10.0, 20.0, 50.0, 100.0, 200.0};
  double chosenMm = 50.0;
  float barPx = 60.f;
  for (double mm : candidates) {
    const float px = static_cast<float>(mm / mmPerLogicalPx);
    if (px >= 38.f && px <= std::min(130.f, paneRect.w * 0.34f)) {
      chosenMm = mm;
      barPx = px;
      break;
    }
  }
  barPx = std::clamp(barPx, 28.f, std::max(28.f, paneRect.w * 0.35f));
  const float x1 = paneRect.x + paneRect.w - 14.f;
  const float x0 = x1 - barPx;
  const float y = paneRect.y + paneRect.h - 14.f;
  const pvgl::Color col = pvgl::rgba(220, 232, 246, 220);
  ui.drawLine(gl, x0, y, x1, y, col, 1.8f);
  ui.drawLine(gl, x0, y - 5.f, x0, y + 1.f, col, 1.8f);
  ui.drawLine(gl, x1, y - 5.f, x1, y + 1.f, col, 1.8f);
  ui.drawLine(gl, (x0 + x1) * 0.5f, y - 3.f, (x0 + x1) * 0.5f, y + 1.f, col, 1.3f);
  char lbl[32];
  std::snprintf(lbl, sizeof(lbl), "%.0f мм", chosenMm);
  const float tw = ui.fontSmall.measureWidth(lbl);
  ui.drawText(gl, (x0 + x1 - tw) * 0.5f, y - 18.f, lbl, col, true);
}

void drawPaneHud(App& app, int idx, const pvui::Rect& pr, const pvui::Rect& ir) {
  const auto& gl = app.glCtx.gl;
  const auto& p = app.panes[idx];
  if (p.seriesIdx < 0 || p.seriesIdx >= static_cast<int>(app.seriesList.size())) return;
  const auto& ls = app.seriesList[p.seriesIdx];
  const pet::FusionPlane fp = makePlaneSpec(ls, p.plane, p.sliceIdx);
  const double sp[3] = {ls.grid.spacingX, ls.grid.spacingY, ls.grid.spacingZ};
  const int dims[3] = {ls.grid.width, ls.grid.height, ls.grid.depth};
  const int maxS = std::max(1, planeSliceCount(ls, p.plane));

  // Top-left: Modality + Plane + Slice, Description, Z coordinate
  const pvgl::Color bright = pvgl::rgba(232, 240, 250, 242);
  const pvgl::Color muted = pvgl::rgba(164, 180, 204, 232);
  const std::string line1 = (ls.series.modality.empty() ? std::string("IMG") : ls.series.modality) +
                            " " + planeTitleUpper(p.plane) + "  " +
                            std::to_string(p.sliceIdx + 1) + "/" + std::to_string(maxS);
  app.ui.drawText(gl, pr.x + 8.f, pr.y + 6.f, line1, bright, true);
  if (!ls.series.description.empty()) {
    const std::string desc = app.ui.truncateText(ls.series.description, pr.w * 0.52f, true);
    app.ui.drawText(gl, pr.x + 8.f, pr.y + 21.f, desc, muted, true);
  }
  const double posMm = ls.grid.origin[fp.fixedAxis] + p.sliceIdx * sp[fp.fixedAxis];
  char zbuf[48];
  std::snprintf(zbuf, sizeof(zbuf), "Pos: %.1f мм", posMm);
  app.ui.drawText(gl, pr.x + 8.f, pr.y + 36.f, zbuf, muted, true);

  // Top-right: Patient name, Study date + matrix
  const std::string pname = app.ui.truncateText(formatPatientName(ls.series.patientName), pr.w * 0.42f, true);
  if (!pname.empty()) {
    const float pw = app.ui.fontSmall.measureWidth(pname);
    app.ui.drawText(gl, pr.x + pr.w - pw - 8.f, pr.y + 6.f, pname, muted, true);
  }
  std::string meta = formatDicomDate(ls.series.studyDate);
  char mat[32];
  std::snprintf(mat, sizeof(mat), "%dx%d", dims[fp.uAxis], dims[fp.vAxis]);
  if (!meta.empty()) meta += " · ";
  meta += mat;
  const float mw = app.ui.fontSmall.measureWidth(meta);
  app.ui.drawText(gl, pr.x + pr.w - mw - 8.f, pr.y + 21.f, meta, muted, true);

  // 4-edge Orientation letters (A/P, R/L, S/I)
  const char* topL = "A";
  const char* botL = "P";
  const char* leftL = "R";
  const char* rightL = "L";
  if (p.plane == PlaneMode::Coronal) {
    topL = "S"; botL = "I"; leftL = "R"; rightL = "L";
  } else if (p.plane == PlaneMode::Sagittal) {
    topL = "S"; botL = "I"; leftL = "A"; rightL = "P";
  }
  const pvgl::Color oriCol = pvgl::rgba(200, 218, 240, 210);
  app.ui.drawText(gl, pr.x + pr.w * 0.5f - 4.f, pr.y + 6.f, topL, oriCol, true);
  app.ui.drawText(gl, pr.x + pr.w * 0.5f - 4.f, pr.y + pr.h - 19.f, botL, oriCol, true);
  app.ui.drawText(gl, pr.x + 8.f, pr.y + pr.h * 0.5f - 7.f, leftL, oriCol, true);
  app.ui.drawText(gl, pr.x + pr.w - 16.f, pr.y + pr.h * 0.5f - 7.f, rightL, oriCol, true);

  // Synchronized 3D Crosshair overlay
  if (app.crosshairEnabled && ir.w > 4.f && ir.h > 4.f) {
    float cxN = app.crosshairNorm[0];
    float cyN = app.crosshairNorm[1];
    if (p.plane == PlaneMode::Coronal) {
      cxN = app.crosshairNorm[0];
      cyN = 1.f - app.crosshairNorm[2];
    } else if (p.plane == PlaneMode::Sagittal) {
      cxN = app.crosshairNorm[1];
      cyN = 1.f - app.crosshairNorm[2];
    }
    const float cx = ir.x + cxN * ir.w;
    const float cy = ir.y + cyN * ir.h;
    const pvgl::Color chCol = pvgl::rgba(74, 186, 255, 200);
    app.ui.drawDashedLine(gl, pr.x + 2.f, cy, cx - 10.f, cy, chCol, 1.2f, 6.f, 4.f);
    app.ui.drawDashedLine(gl, cx + 10.f, cy, pr.x + pr.w - 2.f, cy, chCol, 1.2f, 6.f, 4.f);
    app.ui.drawDashedLine(gl, cx, pr.y + 2.f, cx, cy - 10.f, chCol, 1.2f, 6.f, 4.f);
    app.ui.drawDashedLine(gl, cx, cy + 10.f, cx, pr.y + pr.h - 2.f, chCol, 1.2f, 6.f, 4.f);
  }

  // Live pixel readout under mouse cursor (HU / SUV + mm coordinates)
  if (!app.pacs.open && !app.popup.open && ir.contains(app.mouseX, app.mouseY) && ir.w > 2.f &&
      ir.h > 2.f) {
    const float nu = (app.mouseX - ir.x) / ir.w;
    const float nv = (app.mouseY - ir.y) / ir.h;
    const int iu = std::clamp(static_cast<int>(nu * dims[fp.uAxis]), 0, dims[fp.uAxis] - 1);
    const int iv = std::clamp(static_cast<int>(nv * dims[fp.vAxis]), 0, dims[fp.vAxis] - 1);
    int vidx[3] = {0, 0, 0};
    vidx[fp.uAxis] = fp.uFlip ? (dims[fp.uAxis] - 1 - iu) : iu;
    vidx[fp.vAxis] = fp.vFlip ? (dims[fp.vAxis] - 1 - iv) : iv;
    vidx[fp.fixedAxis] = std::clamp(fp.sliceIndex, 0, dims[fp.fixedAxis] - 1);
    const std::size_t off = static_cast<std::size_t>(vidx[2]) * ls.grid.width * ls.grid.height +
                            static_cast<std::size_t>(vidx[1]) * ls.grid.width + vidx[0];
    if (off < ls.grid.voxels.size()) {
      const double rawVal = static_cast<double>(ls.grid.voxels[off]);
      const double xmm = ls.grid.origin[0] + vidx[0] * ls.grid.spacingX;
      const double ymm = ls.grid.origin[1] + vidx[1] * ls.grid.spacingY;
      const double zmm = ls.grid.origin[2] + vidx[2] * ls.grid.spacingZ;
      char pbuf[128];
      if (ls.suv.available) {
        std::snprintf(pbuf, sizeof(pbuf), "SUV: %.2f  (%.0f, %.0f, %.0f мм)",
                      rawVal * ls.suv.factor, xmm, ymm, zmm);
      } else if (ls.series.modality == "CT") {
        std::snprintf(pbuf, sizeof(pbuf), "HU: %.0f  (%.0f, %.0f, %.0f мм)", rawVal, xmm, ymm, zmm);
      } else {
        std::snprintf(pbuf, sizeof(pbuf), "Val: %.0f  (%.0f, %.0f, %.0f мм)", rawVal, xmm, ymm, zmm);
      }
      app.ui.drawText(gl, pr.x + 8.f, pr.y + pr.h - 36.f, pbuf, pvgl::rgba(116, 224, 255, 245), true);
    }
  }

  // Bottom-left: W/L, Zoom%, Fusion info, Negative badge
  char wbuf[160];
  if (p.fusionEnabled) {
    std::snprintf(wbuf, sizeof(wbuf), "W:%.0f L:%.0f · %.0f%% · Фьюжн %s %.0f%%", p.ww, p.wl,
                  p.zoom * 100.f, pet::colourMapName(p.fusionParams.map),
                  p.fusionParams.opacity * 100.0);
  } else {
    std::snprintf(wbuf, sizeof(wbuf), "W:%.0f L:%.0f · %.0f%%", p.ww, p.wl, p.zoom * 100.f);
  }
  std::string botLine = wbuf;
  if (p.invert) botLine += " · НЕГАТИВ";
  app.ui.drawText(gl, pr.x + 8.f, pr.y + pr.h - 20.f,
                  app.ui.truncateText(botLine, pr.w - 110.f, true),
                  pvgl::rgba(182, 198, 220, 236), true);

  // Bottom-right: calibrated mm scale bar
  if (ir.w > 8.f && dims[fp.uAxis] > 0) {
    const double mmPerPx = (dims[fp.uAxis] * sp[fp.uAxis]) / static_cast<double>(ir.w);
    drawScaleBar(gl, app.ui, pr, mmPerPx);
  }
}

void drawSeriesPanel(App& app, float bodyTop, float bodyH) {
  const auto& gl = app.glCtx.gl;
  const float sideW = kSideW;
  app.lastSeriesRect = {0.f, bodyTop, sideW, bodyH};

  app.ui.fillRect(gl, 0.f, bodyTop, sideW, bodyH, pvgl::rgba(19, 23, 30, 255));
  app.ui.fillRect(gl, sideW - 1.f, bodyTop, 1.f, bodyH, pvgl::rgba(54, 62, 78, 255));

  // Header
  app.ui.drawText(gl, 10.f, bodyTop + 8.f,
                  "Серии (" + std::to_string(app.seriesList.size()) + ")",
                  pvgl::rgba(226, 234, 246, 255), false);
  app.ui.drawText(gl, 10.f, bodyTop + 28.f,
                  app.ui.truncateText("клик / перетянуть · F — фьюжн", sideW - 20.f, true),
                  pvgl::rgba(136, 150, 172, 255), true);
  app.ui.fillRect(gl, 8.f, bodyTop + 48.f, sideW - 16.f, 1.f, pvgl::rgba(42, 48, 60, 255));

  const float listTop = bodyTop + 52.f;
  const float listH = std::max(10.f, bodyH - 54.f);
  app.seriesItemRects.clear();
  app.seriesFusionBtnRects.clear();

  // Group series by study (patientName + studyDate)
  struct StudyGroup {
    std::string key;
    std::string patient;
    std::string date;
    std::string desc;
    std::vector<int> indices;
  };
  std::vector<StudyGroup> groups;
  std::map<std::string, std::size_t> gmap;
  for (int i = 0; i < static_cast<int>(app.seriesList.size()); ++i) {
    const auto& s = app.seriesList[i].series;
    const std::string key = s.patientName + "|" + s.studyDate + "|" + s.studyDescription;
    auto it = gmap.find(key);
    if (it == gmap.end()) {
      gmap[key] = groups.size();
      groups.push_back({key, formatPatientName(s.patientName), formatDicomDate(s.studyDate),
                        s.studyDescription, {i}});
    } else {
      groups[it->second].indices.push_back(i);
    }
  }

  // Compute total content height for scrollbar
  float totalH = 0.f;
  for (const auto& g : groups) {
    totalH += 36.f + static_cast<float>(g.indices.size()) * 78.f + 4.f;
  }
  app.seriesContentH = totalH;
  const float maxScroll = std::max(0.f, totalH - listH);
  app.seriesScrollY = std::clamp(app.seriesScrollY, 0.f, maxScroll);

  app.ui.setClip(0.f, listTop, sideW - 1.f, listH);
  float sy = listTop - app.seriesScrollY;
  const float cardW = sideW - (maxScroll > 1.f ? 16.f : 10.f);

  for (const auto& g : groups) {
    // Study group header
    if (sy + 32.f >= listTop && sy <= listTop + listH) {
      app.ui.fillRect(gl, 4.f, sy, cardW, 32.f, pvgl::rgba(30, 38, 52, 255));
      app.ui.strokeRect(gl, 4.f, sy, cardW, 32.f, pvgl::rgba(48, 60, 82, 255), 1.f);
      const std::string pn = g.patient.empty() ? "Исследование" : g.patient;
      app.ui.drawText(gl, 10.f, sy + 2.f, app.ui.truncateText(pn, cardW - 12.f, true),
                      pvgl::rgba(208, 222, 242, 255), true);
      std::string sub = g.date;
      if (!g.desc.empty()) sub += (sub.empty() ? "" : " · ") + g.desc;
      app.ui.drawText(gl, 10.f, sy + 16.f, app.ui.truncateText(sub, cardW - 12.f, true),
                      pvgl::rgba(132, 148, 172, 255), true);
    }
    sy += 36.f;

    for (int i : g.indices) {
      auto& ls = app.seriesList[i];
      pvui::Rect r{4.f, sy, cardW, 74.f};
      if (sy + 74.f >= listTop && sy <= listTop + listH) {
        ensureSeriesThumb(app, ls);
        const bool isPrimary = (app.panes[app.activePane].seriesIdx == i);
        const bool isFused = (app.panes[app.activePane].fusionEnabled &&
                              app.panes[app.activePane].fusionIdx == i);
        const bool hov = (!app.pacs.open && !app.popup.open && r.contains(app.mouseX, app.mouseY));

        const pvgl::Color cardBg = isPrimary
                                       ? pvgl::rgba(38, 54, 82, 255)
                                       : (hov ? pvgl::rgba(32, 40, 54, 255)
                                              : pvgl::rgba(24, 29, 38, 255));
        const pvgl::Color cardEdge = isPrimary
                                         ? pvgl::rgba(76, 152, 238, 255)
                                         : (isFused ? pvgl::rgba(235, 134, 42, 255)
                                                    : pvgl::rgba(46, 54, 68, 255));
        app.ui.fillRect(gl, r.x, r.y, r.w, r.h, cardBg);
        app.ui.strokeRect(gl, r.x, r.y, r.w, r.h, cardEdge, isPrimary ? 1.5f : 1.f);

        // 48x48 middle-slice thumbnail
        const float tx = r.x + 6.f, ty = r.y + 13.f, ts = 48.f;
        app.ui.fillRect(gl, tx, ty, ts, ts, pvgl::rgba(6, 8, 12, 255));
        if (ls.thumbTex) {
          app.ui.drawTexture(gl, ls.thumbTex, tx, ty, ts, ts, true, {1, 1, 1, 1}, false);
        }
        app.ui.strokeRect(gl, tx, ty, ts, ts, pvgl::rgba(62, 72, 90, 255), 1.f);

        // Modality pill + series number
        const float ix = tx + ts + 8.f;
        const std::string mod = ls.series.modality.empty() ? "OT" : ls.series.modality;
        pvgl::Color modBg = pvgl::rgba(68, 78, 94, 255);
        if (mod == "CT") modBg = pvgl::rgba(42, 108, 198, 255);
        else if (mod == "PT") modBg = pvgl::rgba(208, 106, 26, 255);
        else if (mod == "MR") modBg = pvgl::rgba(36, 146, 94, 255);
        const float mw = std::max(26.f, app.ui.fontSmall.measureWidth(mod) + 10.f);
        app.ui.fillRect(gl, ix, r.y + 7.f, mw, 16.f, modBg);
        app.ui.drawText(gl, ix + 5.f, r.y + 8.f, mod, pvgl::rgba(255, 255, 255, 255), true);

        const std::string snum = "#" + std::to_string(i + 1);
        app.ui.drawText(gl, ix + mw + 6.f, r.y + 8.f, snum, pvgl::rgba(164, 180, 204, 255), true);

        // Description (truncated cleanly)
        const std::string desc = ls.series.description.empty() ? "Серия" : ls.series.description;
        app.ui.drawText(gl, ix, r.y + 27.f,
                        app.ui.truncateText(desc, r.x + r.w - ix - 8.f, true),
                        pvgl::rgba(222, 232, 246, 255), true);

        // Dimensions + slice count
        char dbuf[48];
        std::snprintf(dbuf, sizeof(dbuf), "%dx%d · %d ср.", ls.grid.width, ls.grid.height,
                      ls.grid.depth);
        app.ui.drawText(gl, ix, r.y + 46.f,
                        app.ui.truncateText(dbuf, r.x + r.w - ix - 62.f, true),
                        pvgl::rgba(136, 152, 174, 255), true);

        // Clickable F / ПОВЕРХ fusion button
        const std::string flbl = isFused ? "ПОВЕРХ" : "F";
        const float fw = isFused ? 54.f : 22.f;
        pvui::Rect fr{r.x + r.w - fw - 6.f, r.y + r.h - 24.f, fw, 18.f};
        app.ui.fillRect(gl, fr.x, fr.y, fr.w, fr.h,
                        isFused ? pvgl::rgba(218, 114, 28, 255) : pvgl::rgba(38, 46, 62, 255));
        app.ui.strokeRect(gl, fr.x, fr.y, fr.w, fr.h,
                          isFused ? pvgl::rgba(255, 176, 86, 255) : pvgl::rgba(74, 88, 112, 255),
                          1.f);
        const float ftw = app.ui.fontSmall.measureWidth(flbl);
        app.ui.drawText(gl, fr.x + (fr.w - ftw) * 0.5f, fr.y + 1.f, flbl,
                        isFused ? pvgl::rgba(255, 255, 255, 255) : pvgl::rgba(182, 198, 222, 255),
                        true);

        app.seriesItemRects.push_back({i, r});
        app.seriesFusionBtnRects.push_back({i, fr});
      }
      sy += 78.f;
    }
    sy += 4.f;
  }
  app.ui.clearClip();

  // Thin Windows-style scrollbar when scrollable
  if (maxScroll > 1.f) {
    const float sbX = sideW - 8.f;
    app.ui.fillRect(gl, sbX, listTop + 2.f, 5.f, listH - 4.f, pvgl::rgba(28, 34, 44, 255));
    const float thumbH = std::max(28.f, (listH / totalH) * (listH - 4.f));
    const float thumbY = listTop + 2.f + (app.seriesScrollY / maxScroll) * (listH - 4.f - thumbH);
    app.ui.fillRect(gl, sbX, thumbY, 5.f, thumbH, pvgl::rgba(92, 112, 144, 255));
  }
}

void drawPacsDialog(App& app, float W, float H) {
  const auto& gl = app.glCtx.gl;
  app.ui.fillRect(gl, 0.f, 0.f, W, H, pvgl::rgba(0, 0, 0, 155));
  const float mw = std::min(920.f, W - 48.f);
  const float mh = std::min(580.f, H - 72.f);
  const float mx = (W - mw) * 0.5f;
  const float my = (H - mh) * 0.5f;

  // Dialog shadow + frame
  app.ui.fillRect(gl, mx + 4.f, my + 5.f, mw, mh, pvgl::rgba(0, 0, 0, 140));
  app.ui.fillRect(gl, mx, my, mw, mh, pvgl::rgba(22, 26, 34, 255));
  app.ui.strokeRect(gl, mx, my, mw, mh, pvgl::rgba(76, 94, 122, 255), 1.5f);

  // Title bar
  app.ui.fillRect(gl, mx + 1.f, my + 1.f, mw - 2.f, 38.f, pvgl::rgba(28, 34, 46, 255));
  app.ui.fillRect(gl, mx + 1.f, my + 39.f, mw - 2.f, 1.f, pvgl::rgba(56, 68, 88, 255));
  app.ui.drawText(gl, mx + 14.f, my + 11.f,
                  "PACS (DICOM C-ECHO / C-FIND / C-MOVE)   ·   Local AE: " + app.pacs.localAe +
                      ":" + std::to_string(app.pacs.localPort),
                  pvgl::rgba(232, 240, 252, 255), false);

  // Row 1: Server pills
  app.pacsNodeRects.clear();
  float nx = mx + 14.f;
  const float ny = my + 48.f;
  app.ui.drawText(gl, nx, ny + 5.f, "Сервер:", pvgl::rgba(150, 166, 190, 255), true);
  nx += 54.f;
  for (int i = 0; i < static_cast<int>(app.pacs.nodes.size()); ++i) {
    const auto& n = app.pacs.nodes[i];
    const std::string lbl = n.aeTitle;
    const float w = std::max(54.f, app.ui.fontSmall.measureWidth(lbl) + 18.f);
    if (nx + w > mx + mw - 160.f) break;
    pvui::Rect nr{nx, ny, w, 25.f};
    const bool sel = (i == app.pacs.selectedNode);
    const bool hov = nr.contains(app.mouseX, app.mouseY);
    app.ui.fillRect(gl, nr.x, nr.y, nr.w, nr.h,
                    sel ? pvgl::rgba(52, 116, 214, 255)
                        : (hov ? pvgl::rgba(46, 56, 74, 255) : pvgl::rgba(32, 38, 50, 255)));
    app.ui.strokeRect(gl, nr.x, nr.y, nr.w, nr.h,
                      sel ? pvgl::rgba(110, 170, 255, 255) : pvgl::rgba(62, 74, 94, 255), 1.f);
    const float tw = app.ui.fontSmall.measureWidth(lbl);
    app.ui.drawText(gl, nr.x + (nr.w - tw) * 0.5f, nr.y + 5.f, lbl,
                    sel ? pvgl::rgba(255, 255, 255, 255) : pvgl::rgba(206, 218, 236, 255), true);
    app.pacsNodeRects.push_back({i, nr});
    nx += w + 5.f;
  }
  if (app.pacs.validNode()) {
    const auto& sn = app.pacs.nodes[app.pacs.selectedNode];
    const std::string addr = sn.host + ":" + std::to_string(sn.port);
    const float aw = app.ui.fontSmall.measureWidth(addr);
    app.ui.drawText(gl, mx + mw - aw - 14.f, ny + 5.f, addr, pvgl::rgba(146, 170, 204, 255), true);
  }

  // Row 2: Editable UTF-8 text inputs (ФИО пациента & Patient ID)
  const float inY = my + 84.f;
  const float nameW = (mw - 40.f) * 0.60f;
  const float idW = (mw - 40.f) * 0.40f;
  app.pacsNameRect = {mx + 14.f, inY, nameW, 28.f};
  app.pacsIdRect = {mx + 26.f + nameW, inY, idW, 28.f};

  auto drawInput = [&](const pvui::Rect& r, const std::string& val, const std::string& placeholder,
                       bool focused) {
    app.ui.fillRect(gl, r.x, r.y, r.w, r.h, pvgl::rgba(14, 17, 23, 255));
    app.ui.strokeRect(gl, r.x, r.y, r.w, r.h,
                      focused ? pvgl::rgba(82, 158, 255, 255) : pvgl::rgba(62, 74, 94, 255),
                      focused ? 1.5f : 1.f);
    app.ui.setClip(r.x + 4.f, r.y + 2.f, r.w - 8.f, r.h - 4.f);
    const float ty = r.y + (r.h - app.ui.fontSmall.lineHeight) * 0.5f;
    if (val.empty() && !focused) {
      app.ui.drawText(gl, r.x + 8.f, ty, placeholder, pvgl::rgba(104, 118, 140, 255), true);
    } else {
      app.ui.drawText(gl, r.x + 8.f, ty, val, pvgl::rgba(236, 242, 252, 255), true);
      if (focused) {
        const float cx = r.x + 9.f + app.ui.fontSmall.measureWidth(val);
        app.ui.fillRect(gl, cx, r.y + 5.f, 1.5f, r.h - 10.f, pvgl::rgba(110, 182, 255, 255));
      }
    }
    app.ui.clearClip();
  };
  drawInput(app.pacsNameRect, app.pacs.patientQuery, "ФИО пациента (можно кириллицей, Enter — поиск)",
            app.pacs.activeField == 1);
  drawInput(app.pacsIdRect, app.pacs.patientIdQuery, "Patient ID", app.pacs.activeField == 2);

  // Tables area: Studies (left 62%) and Series (right 38%)
  const float tblTop = my + 158.f;
  const float tblH = mh - 204.f;
  const float studyW = (mw - 36.f) * 0.62f;
  const float serW = (mw - 36.f) * 0.38f;
  app.pacsStudiesRect = {mx + 14.f, tblTop, studyW, tblH};
  app.pacsSeriesRect = {mx + 22.f + studyW, tblTop, serW, tblH};

  // Studies table
  app.ui.fillRect(gl, app.pacsStudiesRect.x, app.pacsStudiesRect.y, app.pacsStudiesRect.w,
                  app.pacsStudiesRect.h, pvgl::rgba(14, 17, 23, 255));
  app.ui.strokeRect(gl, app.pacsStudiesRect.x, app.pacsStudiesRect.y, app.pacsStudiesRect.w,
                    app.pacsStudiesRect.h, pvgl::rgba(56, 68, 88, 255), 1.f);
  app.ui.fillRect(gl, app.pacsStudiesRect.x + 1.f, app.pacsStudiesRect.y + 1.f,
                  app.pacsStudiesRect.w - 2.f, 24.f, pvgl::rgba(28, 34, 46, 255));
  app.ui.drawText(gl, app.pacsStudiesRect.x + 8.f, app.pacsStudiesRect.y + 5.f, "Пациент",
                  pvgl::rgba(182, 198, 222, 255), true);
  app.ui.drawText(gl, app.pacsStudiesRect.x + studyW * 0.44f, app.pacsStudiesRect.y + 5.f, "Дата",
                  pvgl::rgba(182, 198, 222, 255), true);
  app.ui.drawText(gl, app.pacsStudiesRect.x + studyW * 0.62f, app.pacsStudiesRect.y + 5.f, "Мод.",
                  pvgl::rgba(182, 198, 222, 255), true);
  app.ui.drawText(gl, app.pacsStudiesRect.x + studyW * 0.74f, app.pacsStudiesRect.y + 5.f, "Описание",
                  pvgl::rgba(182, 198, 222, 255), true);

  app.pacsStudyRects.clear();
  app.ui.setClip(app.pacsStudiesRect.x + 1.f, app.pacsStudiesRect.y + 25.f,
                 app.pacsStudiesRect.w - 2.f, app.pacsStudiesRect.h - 26.f);
  const float rowH = 24.f;
  const int maxStudyRows = std::max(1, static_cast<int>((app.pacsStudiesRect.h - 26.f) / rowH));
  if (app.pacs.studies.empty()) {
    app.ui.drawText(gl, app.pacsStudiesRect.x + 12.f, app.pacsStudiesRect.y + 38.f,
                    "Нет результатов — выберите сервер и нажмите «Поиск»",
                    pvgl::rgba(122, 136, 158, 255), true);
  } else {
    for (int i = app.pacs.scrollOffset;
         i < static_cast<int>(app.pacs.studies.size()) && i < app.pacs.scrollOffset + maxStudyRows + 1;
         ++i) {
      const float ry = app.pacsStudiesRect.y + 26.f + (i - app.pacs.scrollOffset) * rowH;
      pvui::Rect rr{app.pacsStudiesRect.x + 2.f, ry, app.pacsStudiesRect.w - 4.f, rowH - 1.f};
      const bool sel = (i == app.pacs.selectedStudy);
      const bool hov = rr.contains(app.mouseX, app.mouseY);
      if (sel || hov || (i % 2 == 1)) {
        app.ui.fillRect(gl, rr.x, rr.y, rr.w, rr.h,
                        sel ? pvgl::rgba(46, 102, 192, 255)
                            : (hov ? pvgl::rgba(34, 42, 56, 255) : pvgl::rgba(18, 22, 30, 255)));
      }
      const auto& st = app.pacs.studies[i];
      const pvgl::Color fg = sel ? pvgl::rgba(255, 255, 255, 255) : pvgl::rgba(216, 226, 240, 255);
      app.ui.drawText(gl, rr.x + 6.f, ry + 4.f,
                      app.ui.truncateText(formatPatientName(st.patientName), studyW * 0.41f, true), fg, true);
      app.ui.drawText(gl, rr.x + studyW * 0.44f - 2.f, ry + 4.f, formatDicomDate(st.studyDate), fg, true);
      app.ui.drawText(gl, rr.x + studyW * 0.62f - 2.f, ry + 4.f,
                      app.ui.truncateText(st.modalities, studyW * 0.11f, true), fg, true);
      app.ui.drawText(gl, rr.x + studyW * 0.74f - 2.f, ry + 4.f,
                      app.ui.truncateText(st.studyDescription, studyW * 0.24f, true), fg, true);
      app.pacsStudyRects.push_back({i, rr});
    }
  }
  app.ui.clearClip();

  // Series table
  app.ui.fillRect(gl, app.pacsSeriesRect.x, app.pacsSeriesRect.y, app.pacsSeriesRect.w,
                  app.pacsSeriesRect.h, pvgl::rgba(14, 17, 23, 255));
  app.ui.strokeRect(gl, app.pacsSeriesRect.x, app.pacsSeriesRect.y, app.pacsSeriesRect.w,
                    app.pacsSeriesRect.h, pvgl::rgba(56, 68, 88, 255), 1.f);
  app.ui.fillRect(gl, app.pacsSeriesRect.x + 1.f, app.pacsSeriesRect.y + 1.f,
                  app.pacsSeriesRect.w - 2.f, 24.f, pvgl::rgba(28, 34, 46, 255));
  app.ui.drawText(gl, app.pacsSeriesRect.x + 8.f, app.pacsSeriesRect.y + 5.f, "Мод.",
                  pvgl::rgba(182, 198, 222, 255), true);
  app.ui.drawText(gl, app.pacsSeriesRect.x + 52.f, app.pacsSeriesRect.y + 5.f, "Описание серии",
                  pvgl::rgba(182, 198, 222, 255), true);
  app.ui.drawText(gl, app.pacsSeriesRect.x + serW - 52.f, app.pacsSeriesRect.y + 5.f, "Кадры",
                  pvgl::rgba(182, 198, 222, 255), true);

  app.pacsSeriesRects.clear();
  app.ui.setClip(app.pacsSeriesRect.x + 1.f, app.pacsSeriesRect.y + 25.f,
                 app.pacsSeriesRect.w - 2.f, app.pacsSeriesRect.h - 26.f);
  if (app.pacs.series.empty()) {
    app.ui.drawText(gl, app.pacsSeriesRect.x + 12.f, app.pacsSeriesRect.y + 38.f,
                    "Выберите исследование слева", pvgl::rgba(122, 136, 158, 255), true);
  } else {
    for (int i = app.pacs.seriesScrollOffset;
         i < static_cast<int>(app.pacs.series.size()) &&
         i < app.pacs.seriesScrollOffset + maxStudyRows + 1;
         ++i) {
      const float ry = app.pacsSeriesRect.y + 26.f + (i - app.pacs.seriesScrollOffset) * rowH;
      pvui::Rect rr{app.pacsSeriesRect.x + 2.f, ry, app.pacsSeriesRect.w - 4.f, rowH - 1.f};
      const bool sel = (i == app.pacs.selectedSeries);
      const bool hov = rr.contains(app.mouseX, app.mouseY);
      if (sel || hov || (i % 2 == 1)) {
        app.ui.fillRect(gl, rr.x, rr.y, rr.w, rr.h,
                        sel ? pvgl::rgba(46, 102, 192, 255)
                            : (hov ? pvgl::rgba(34, 42, 56, 255) : pvgl::rgba(18, 22, 30, 255)));
      }
      const auto& sr = app.pacs.series[i];
      const pvgl::Color fg = sel ? pvgl::rgba(255, 255, 255, 255) : pvgl::rgba(216, 226, 240, 255);
      app.ui.drawText(gl, rr.x + 6.f, ry + 4.f, sr.modality, fg, true);
      app.ui.drawText(gl, rr.x + 50.f, ry + 4.f,
                      app.ui.truncateText(sr.seriesDescription, serW - 108.f, true), fg, true);
      app.ui.drawText(gl, rr.x + serW - 48.f, ry + 4.f, std::to_string(sr.imageCount), fg, true);
      app.pacsSeriesRects.push_back({i, rr});
    }
  }
  app.ui.clearClip();

  // Status line on bottom-right of PACS dialog
  app.ui.drawText(gl, mx + 372.f, my + mh - 30.f,
                  app.ui.truncateText(app.pacs.statusLine, mw - 386.f, true),
                  pvgl::rgba(164, 194, 232, 255), true);
}

void renderFrame(App& app, bool toOffscreenFbo, bool measure3DTiming) {
  const auto& gl = app.glCtx.gl;
  const float W = static_cast<float>(app.glCtx.width) / app.uiScale;
  const float H = static_cast<float>(app.glCtx.height) / app.uiScale;
  app.logicalW = W;
  app.logicalH = H;

  buildToolbarButtons(app, W);
  app.ui.beginFrame(gl, app.glCtx.width, app.glCtx.height, toOffscreenFbo);

  // 1) Top Toolbar (Windows 56px flat dark bar)
  app.ui.fillRect(gl, 0.f, 0.f, W, kToolbarH, pvgl::rgba(24, 26, 30, 255));
  app.ui.fillRect(gl, 0.f, kToolbarH - 1.f, W, 1.f, pvgl::rgba(48, 52, 58, 255));

  for (float sx : app.toolbarSepX) {
    app.ui.fillRect(gl, sx, 11.f, 1.f, kToolbarH - 22.f, pvgl::rgba(58, 62, 70, 255));
  }

  // Right-aligned compact GPU badge (never collides with toolbar buttons)
  float maxBtnRight = 10.f;
  for (const auto& b : app.buttons) {
    if (b.flat) maxBtnRight = std::max(maxBtnRight, b.rect.x + b.rect.w);
  }
  const float availRight = W - maxBtnRight - 22.f;
  if (availRight > 72.f) {
    std::string gpuShort = app.glCtx.renderer;
    if (gpuShort.find("780M") != std::string::npos) gpuShort = "AMD Radeon 780M · GL4.3";
    else gpuShort = app.ui.truncateText(gpuShort, availRight, true);
    const float gw = app.ui.fontSmall.measureWidth(gpuShort);
    if (gw <= availRight) {
      app.ui.drawText(gl, W - gw - 12.f, (kToolbarH - app.ui.fontSmall.lineHeight) * 0.5f, gpuShort,
                      pvgl::rgba(146, 156, 172, 255), true);
    }
  }

  // 2) Workspace Tabs Strip (Windows 26px)
  app.ui.fillRect(gl, 0.f, kToolbarH, W, kTabBarH, pvgl::rgba(18, 22, 30, 255));
  app.ui.fillRect(gl, 0.f, kBodyTop - 1.f, W, 1.f, pvgl::rgba(50, 62, 82, 255));

  float tx = 8.f;
  auto drawTab = [&](const std::string& label, bool active, bool closable, pvui::Rect& outRect,
                     pvui::Rect& outClose) {
    float tw = std::clamp(app.ui.fontSmall.measureWidth(label) + 26.f, 98.f, 184.f);
    if (closable) tw += 20.f;
    outRect = {tx, kToolbarH + 3.f, tw, kTabBarH - 5.f};
    const bool hov = (!app.pacs.open && !app.popup.open && outRect.contains(app.mouseX, app.mouseY));
    app.ui.fillRect(gl, outRect.x, outRect.y, outRect.w, outRect.h,
                    active ? pvgl::rgba(36, 52, 78, 255)
                           : (hov ? pvgl::rgba(30, 40, 56, 255) : pvgl::rgba(24, 30, 40, 255)));
    if (active) {
      app.ui.fillRect(gl, outRect.x, outRect.y + outRect.h - 2.f, outRect.w, 2.f,
                      pvgl::rgba(70, 150, 230, 255));
    }
    const float lw = app.ui.fontSmall.measureWidth(label);
    const float labelArea = closable ? tw - 20.f : tw;
    app.ui.drawText(gl, outRect.x + (labelArea - lw) * 0.5f,
                    outRect.y + (outRect.h - app.ui.fontSmall.lineHeight) * 0.5f, label,
                    active ? pvgl::rgba(232, 240, 252, 255)
                           : (hov ? pvgl::rgba(202, 216, 236, 255) : pvgl::rgba(150, 165, 185, 255)),
                    true);
    if (closable) {
      outClose = {outRect.x + outRect.w - 20.f, outRect.y + 3.f, 16.f, outRect.h - 6.f};
      const bool chov = (!app.pacs.open && outClose.contains(app.mouseX, app.mouseY));
      if (chov) {
        app.ui.fillRect(gl, outClose.x, outClose.y, outClose.w, outClose.h,
                        pvgl::rgba(180, 62, 62, 220));
      }
      pvui::drawIcon(gl, app.ui, pvui::Icon::Close, outClose.x + 8.f, outClose.y + outClose.h * 0.5f,
                     3.8f, chov ? pvgl::rgba(255, 255, 255, 255) : pvgl::rgba(180, 190, 205, 255));
    } else {
      outClose = {};
    }
    tx += tw + 4.f;
  };

  pvui::Rect dummyClose{};
  drawTab("Просмотр", app.activeTab == WorkspaceTab::View, false, app.tabViewRect, dummyClose);
  app.tab3DRect = app.tab3DCloseRect = {};
  app.tabCoregRect = app.tabCoregCloseRect = {};
  if (app.tab3DOpen) {
    drawTab("3D", app.activeTab == WorkspaceTab::Volume3D, true, app.tab3DRect, app.tab3DCloseRect);
  }
  if (app.tabCoregOpen) {
    drawTab("Коррегистрация", app.activeTab == WorkspaceTab::Coreg, true, app.tabCoregRect,
            app.tabCoregCloseRect);
  }

  // 3) Left Series Sidebar (collapsible 240px)
  const float sideW = app.seriesPanelVisible ? kSideW : 0.f;
  const float bodyH = std::max(40.f, H - kBodyTop - kStatusH);
  if (app.seriesPanelVisible) {
    drawSeriesPanel(app, kBodyTop, bodyH);
  } else {
    app.lastSeriesRect = {};
    app.seriesItemRects.clear();
    app.seriesFusionBtnRects.clear();
  }

  // 4) Main Workspace Area
  const float wx = sideW;
  const float wy = kBodyTop;
  const float ww = std::max(40.f, W - sideW);
  const float wh = bodyH;

  if (app.activeTab == WorkspaceTab::View) {
    const int nPanes = visiblePaneCount(app.layout);
    for (int i = 0; i < 4; ++i) {
      app.lastPaneRects[i] = {};
      app.lastPaneImageRects[i] = {};
    }
    for (int i = 0; i < nPanes; ++i) {
      pvui::Rect pr{};
      if (app.layout == LayoutMode::One) {
        pr = {wx, wy, ww, wh};
      } else if (app.layout == LayoutMode::OneByTwo) {
        const float pw = ww * 0.5f;
        pr = {wx + i * pw, wy, pw, wh};
      } else if (app.layout == LayoutMode::TwoByOne) {
        const float ph = wh * 0.5f;
        pr = {wx, wy + i * ph, ww, ph};
      } else {
        const float pw = ww * 0.5f;
        const float ph = wh * 0.5f;
        pr = {wx + (i % 2) * pw, wy + (i / 2) * ph, pw, ph};
      }
      app.lastPaneRects[i] = pr;

      if (app.panes[i].dirty) updatePaneTexture(app, i);
      const auto& p = app.panes[i];

      app.ui.setClip(pr.x, pr.y, pr.w, pr.h);
      app.ui.fillRect(gl, pr.x, pr.y, pr.w, pr.h, pvgl::rgba(5, 7, 10, 255));

      pvui::Rect ir{};
      if (p.tex && p.texW > 0 && p.texH > 0) {
        double aspect = static_cast<double>(p.texW) / static_cast<double>(p.texH);
        if (p.seriesIdx >= 0 && p.seriesIdx < static_cast<int>(app.seriesList.size())) {
          const auto& ls = app.seriesList[p.seriesIdx];
          const pet::FusionPlane fp = makePlaneSpec(ls, p.plane, p.sliceIdx);
          const double sp[3] = {ls.grid.spacingX, ls.grid.spacingY, ls.grid.spacingZ};
          const double physW = p.texW * sp[fp.uAxis];
          const double physH = p.texH * sp[fp.vAxis];
          if (physW > 0.0 && physH > 0.0) aspect = physW / physH;
        }
        const float pad = 4.f;
        const float availW = std::max(10.f, pr.w - pad * 2.f);
        const float availH = std::max(10.f, pr.h - pad * 2.f);
        float dw = availW;
        float dh = static_cast<float>(dw / aspect);
        if (dh > availH) {
          dh = availH;
          dw = static_cast<float>(dh * aspect);
        }
        dw *= p.zoom;
        dh *= p.zoom;
        ir = {pr.x + (pr.w - dw) * 0.5f + p.panX, pr.y + (pr.h - dh) * 0.5f + p.panY, dw, dh};
        app.lastPaneImageRects[i] = ir;
        app.ui.drawTexture(gl, p.tex, ir.x, ir.y, ir.w, ir.h, !p.texRgb, {1, 1, 1, 1},
                           p.invert);
        drawMeasurementsOverlay(gl, app.ui, ir, p.ruler, p.roi);
      } else {
        const std::string emptyMsg = "Перетащите серию сюда или откройте папку (Ctrl+O)";
        const float ew = app.ui.fontSmall.measureWidth(emptyMsg);
        app.ui.drawText(gl, pr.x + (pr.w - ew) * 0.5f, pr.y + pr.h * 0.5f - 8.f, emptyMsg,
                        pvgl::rgba(96, 108, 128, 255), true);
      }

      drawPaneHud(app, i, pr, ir);

      // Pane border (blue for active, glowing orange/blue when drag-dropping series)
      const bool dropTarget = app.draggingSeries && pr.contains(app.mouseX, app.mouseY);
      const pvgl::Color bcol = dropTarget
                                   ? pvgl::rgba(255, 168, 56, 255)
                                   : ((i == app.activePane) ? pvgl::rgba(66, 146, 238, 255)
                                                            : pvgl::rgba(42, 48, 60, 255));
      app.ui.strokeRect(gl, pr.x + 0.5f, pr.y + 0.5f, pr.w - 1.f, pr.h - 1.f, bcol,
                        (dropTarget || i == app.activePane) ? 2.f : 1.f);
      app.ui.clearClip();
    }
  } else if (app.activeTab == WorkspaceTab::Volume3D) {
    // Compact 3D control bar
    app.ui.fillRect(gl, wx, wy, ww, kSubBarH, pvgl::rgba(22, 26, 34, 255));
    app.ui.fillRect(gl, wx, wy + kSubBarH - 1.f, ww, 1.f, pvgl::rgba(48, 56, 70, 255));

    const pvui::Rect vr{wx, wy + kSubBarH, ww, std::max(40.f, wh - kSubBarH)};
    app.ui.setClip(vr.x, vr.y, vr.w, vr.h);
    const bool whiteBg = (app.vol3d.mode == 2 && !app.vol3dInvert) ||
                         (app.vol3d.mode != 2 && app.vol3dInvert);
    app.ui.fillRect(gl, vr.x, vr.y, vr.w, vr.h,
                    whiteBg ? pvgl::rgba(250, 250, 252, 255) : pvgl::rgba(5, 7, 10, 255));

    if (app.vol3d.dirty || measure3DTiming) update3DVolume(app, measure3DTiming);
    if (app.tracer.outputTex) {
      const float s = std::max(20.f, std::min(vr.w, vr.h) - 12.f);
      const pvui::Rect ir{vr.x + (vr.w - s) * 0.5f, vr.y + (vr.h - s) * 0.5f, s, s};
      app.last3DImageRect = ir;
      app.ui.drawTexture(gl, app.tracer.outputTex, ir.x, ir.y, ir.w, ir.h, false, {1, 1, 1, 1},
                         app.vol3dInvert);
      drawMeasurementsOverlay(gl, app.ui, ir, app.vol3d.ruler, app.vol3d.roi);
    }

    // 3D HUD overlay
    const pvgl::Color hudCol =
        whiteBg ? pvgl::rgba(32, 42, 56, 235) : pvgl::rgba(218, 228, 244, 240);
    const char* modeLbl =
        (app.vol3d.mode == 2) ? "3D ПЭТ Инверсия (GPU)"
                              : (app.vol3d.mode == 1 ? "3D VR (GPU)" : "3D MIP (GPU)");
    char h1[128];
    std::snprintf(h1, sizeof(h1), "%s  ·  Yaw %.0f°  Pitch %.0f°  Zoom %.0f%%", modeLbl,
                  app.vol3d.yaw, app.vol3d.pitch, app.vol3d.zoom * 100.0);
    app.ui.drawText(gl, vr.x + 12.f, vr.y + 8.f, h1, hudCol, true);
    char h2[128];
    const double fps = app.vol3d.lastGpuMs > 0.01 ? (1000.0 / app.vol3d.lastGpuMs) : 0.0;
    std::snprintf(h2, sizeof(h2), "W:%.0f L:%.0f · GPU %.2f мс (%.0f FPS)", app.vol3d.ww,
                  app.vol3d.wl, app.vol3d.lastGpuMs, fps);
    const float h2w = app.ui.fontSmall.measureWidth(h2);
    app.ui.drawText(gl, vr.x + vr.w - h2w - 12.f, vr.y + vr.h - 22.f, h2, hudCol, true);
    app.ui.clearClip();
  } else if (app.activeTab == WorkspaceTab::Coreg) {
    app.ui.fillRect(gl, wx, wy, ww, kSubBarH, pvgl::rgba(22, 26, 34, 255));
    app.ui.fillRect(gl, wx, wy + kSubBarH - 1.f, ww, 1.f, pvgl::rgba(48, 56, 70, 255));

    if (app.coreg.dirty) updateCoregTextures(app);
    const float cy = wy + kSubBarH;
    const float ch = std::max(40.f, wh - kSubBarH);
    const float pw = ww / 3.f;
    const GLuint texes[3] = {app.coreg.texFixed, app.coreg.texMoving, app.coreg.texSub};
    const char* titles[3] = {"Fixed (опорная)", "Moving (совмещаемая)", "Вычитание (Fixed − Moving)"};
    for (int i = 0; i < 3; ++i) {
      const pvui::Rect pr{wx + i * pw, cy, pw, ch};
      app.ui.setClip(pr.x, pr.y, pr.w, pr.h);
      app.ui.fillRect(gl, pr.x, pr.y, pr.w, pr.h, pvgl::rgba(6, 8, 12, 255));
      if (texes[i] && app.coreg.texW > 0 && app.coreg.texH > 0) {
        const float s = std::max(20.f, std::min(pr.w - 12.f, pr.h - 36.f));
        app.ui.drawTexture(gl, texes[i], pr.x + (pr.w - s) * 0.5f, pr.y + 26.f + (pr.h - 34.f - s) * 0.5f,
                           s, s, true, {1, 1, 1, 1}, app.coregInvert);
      }
      app.ui.drawText(gl, pr.x + 10.f, pr.y + 8.f, titles[i], pvgl::rgba(222, 232, 246, 255), true);
      app.ui.strokeRect(gl, pr.x + 0.5f, pr.y + 0.5f, pr.w - 1.f, pr.h - 1.f,
                        pvgl::rgba(46, 54, 68, 255), 1.f);
      app.ui.clearClip();
    }
  }

  // 5) Draw toolbar & sub-bar buttons (non-PACS first)
  for (const auto& b : app.buttons) {
    if (b.id >= BTN_PACS_CLOSE && b.id < MENU_LAYOUT_1X1) continue;
    const bool hov = (!app.pacs.open && !app.popup.open && b.id == app.hoveredBtnId);
    const bool prs = (!app.pacs.open && !app.popup.open && b.id == app.pressedBtnId);
    pvui::drawButton(gl, app.ui, b, hov, prs);
  }

  // 6) Bottom Status Bar (Windows 24px)
  app.ui.fillRect(gl, 0.f, H - kStatusH, W, kStatusH, pvgl::rgba(20, 23, 29, 255));
  app.ui.fillRect(gl, 0.f, H - kStatusH, W, 1.f, pvgl::rgba(46, 52, 64, 255));
  std::string status = app.statusBanner;
  if (status.empty()) {
    status = app.studyLabel + "  ·  ЛКМ: инструмент  ·  ПКМ-тянуть: W/L  ·  ПКМ-клик: меню  ·  Колесо: срезы  ·  Ctrl+колесо: зум  ·  F11: негатив";
  }
  app.ui.drawText(gl, 10.f, H - kStatusH + 4.f, app.ui.truncateText(status, W - 20.f, true),
                  pvgl::rgba(164, 178, 198, 255), true);

  // 7) Drag-and-drop series ghost card
  if (app.draggingSeries && app.dragSeriesIdx >= 0 &&
      app.dragSeriesIdx < static_cast<int>(app.seriesList.size())) {
    const auto& ls = app.seriesList[app.dragSeriesIdx];
    const float gw = 168.f, gh = 34.f;
    const float gx = app.mouseX + 12.f, gy = app.mouseY + 12.f;
    app.ui.fillRect(gl, gx, gy, gw, gh, pvgl::rgba(36, 56, 88, 235));
    app.ui.strokeRect(gl, gx, gy, gw, gh, pvgl::rgba(104, 174, 255, 255), 1.5f);
    const std::string lbl = "#" + std::to_string(app.dragSeriesIdx + 1) + " " +
                            ls.series.modality + " " + ls.series.description;
    app.ui.drawText(gl, gx + 8.f, gy + 9.f, app.ui.truncateText(lbl, gw - 16.f, true),
                    pvgl::rgba(245, 248, 255, 255), true);
  }

  // 8) PACS Modal Dialog (and its buttons)
  if (app.pacs.open) {
    drawPacsDialog(app, W, H);
    for (const auto& b : app.buttons) {
      if (b.id < BTN_PACS_CLOSE || b.id >= MENU_LAYOUT_1X1) continue;
      pvui::drawButton(gl, app.ui, b, b.id == app.hoveredBtnId, b.id == app.pressedBtnId);
    }
  }

  // 9) Floating Popup Menu (context menu / layout dropdown / CT presets)
  if (app.popup.open) {
    app.popup.draw(gl, app.ui);
  }

  // 10) Hover Tooltip (on top of everything except open popup)
  if (!app.popup.open && app.hoveredBtnId >= 0) {
    for (const auto& b : app.buttons) {
      if (b.id == app.hoveredBtnId && !b.tooltip.empty()) {
        if (app.pacs.open && (b.id < BTN_PACS_CLOSE || b.id >= MENU_LAYOUT_1X1)) break;
        pvui::drawTooltip(gl, app.ui, b.tooltip, b.rect, W, H);
        break;
      }
    }
  }

  if (!toOffscreenFbo) {
    glXSwapBuffers(app.glCtx.display, app.glCtx.window);
  }
}

bool saveShot(App& app, const std::string& pngPath, bool measure3DTiming = false) {
  renderFrame(app, true, measure3DTiming);
  std::vector<std::uint8_t> rgb;
  app.ui.readFramebufferRgb(rgb);
  const std::size_t n = static_cast<std::size_t>(app.glCtx.width) * app.glCtx.height;
  std::vector<std::uint8_t> rgba(n * 4);
  for (std::size_t i = 0; i < n; ++i) {
    rgba[i * 4 + 0] = rgb[i * 3 + 0];
    rgba[i * 4 + 1] = rgb[i * 3 + 1];
    rgba[i * 4 + 2] = rgb[i * 3 + 2];
    rgba[i * 4 + 3] = 255;
  }
  if (!pet::writePngRgba(pngPath, app.glCtx.width, app.glCtx.height, rgba.data())) {
    std::fprintf(stderr, "Failed to save %s\n", pngPath.c_str());
    return false;
  }
  return true;
}

void runShotAll(App& app, const std::string& outDir) {
  std::error_code ec;
  std::filesystem::create_directories(outDir, ec);

  // 1) Main 2x2 MPR + Fusion + Crosshair + Series thumbnails + HUD + Scale bar
  app.pacs.open = false;
  app.popup.close();
  app.activeTab = WorkspaceTab::View;
  app.layout = LayoutMode::Mpr3;
  app.panes[0].plane = PlaneMode::Axial;
  app.panes[1].plane = PlaneMode::Coronal;
  app.panes[2].plane = PlaneMode::Sagittal;
  app.crosshairEnabled = true;
  syncCrosshairToPanes(app);
  app.mouseX = 480.f;
  app.mouseY = 260.f;
  for (auto& p : app.panes) p.dirty = true;
  saveShot(app, outDir + "/winparity-view.png");

  // 2) Right-click CT presets context menu open over active pane
  openCtPresetsPopup(app, 420.f, 180.f, true);
  app.popup.hoveredIdx = 1;
  saveShot(app, outDir + "/winparity-menu.png");
  app.popup.close();

  // 3) 3D Tab: PET Inverted MIP + 3D VR
  app.tab3DOpen = true;
  app.activeTab = WorkspaceTab::Volume3D;
  app.tool = ToolMode::Rotate3D;
  app.vol3d.mode = 2;
  apply3DSuvWindow(app);
  saveShot(app, outDir + "/winparity-3d-pet.png", true);
  std::printf("BENCH 3D_PET_INV_MS=%.2f\n", app.vol3d.lastGpuMs);

  app.vol3d.mode = 1;
  app.vol3d.vrPreset = 0;
  apply3DSuvWindow(app);
  saveShot(app, outDir + "/winparity-3d-vr.png", true);
  std::printf("BENCH 3D_VR_MS=%.2f\n", app.vol3d.lastGpuMs);

  // 4) PACS Dialog with text inputs, date/modality pills, and all 6 servers
  app.activeTab = WorkspaceTab::View;
  app.pacs.open = true;
  app.pacs.activeField = 1;
  app.pacs.patientQuery = "Иванов";
  saveShot(app, outDir + "/winparity-pacs.png");
  app.pacs.open = false;
  app.pacs.patientQuery.clear();
  app.pacs.activeField = 0;
}

void scrollPaneSlices(App& app, int paneIdx, int delta) {
  auto& p = app.panes[paneIdx];
  if (p.seriesIdx < 0 || p.seriesIdx >= static_cast<int>(app.seriesList.size())) return;
  const int maxS = std::max(1, planeSliceCount(app.seriesList[p.seriesIdx], p.plane));
  const int nextS = std::clamp(p.sliceIdx + delta, 0, maxS - 1);
  if (nextS == p.sliceIdx) return;
  p.sliceIdx = nextS;
  p.dirty = true;
  const float frac = (maxS > 1) ? static_cast<float>(p.sliceIdx) / static_cast<float>(maxS - 1) : 0.5f;
  if (p.plane == PlaneMode::Axial || p.plane == PlaneMode::Stack) app.crosshairNorm[2] = frac;
  else if (p.plane == PlaneMode::Coronal) app.crosshairNorm[1] = frac;
  else if (p.plane == PlaneMode::Sagittal) app.crosshairNorm[0] = frac;

  if (app.syncSlices) {
    const auto& activeLs = app.seriesList[p.seriesIdx];
    const int fixedAxis = (p.plane == PlaneMode::Coronal) ? 1
                          : (p.plane == PlaneMode::Sagittal ? 0 : 2);
    const int lpsAxis = fixedAxis;
    auto sampleLps = [](const LoadedSeries& ls, PlaneMode pm, int slice) {
      const int fa = (pm == PlaneMode::Coronal) ? 1 : (pm == PlaneMode::Sagittal ? 0 : 2);
      const int ix = fa == 0 ? slice : ls.grid.width / 2;
      const int iy = fa == 1 ? slice : ls.grid.height / 2;
      const int iz = fa == 2 ? slice : ls.grid.depth / 2;
      double mm[3] = {0, 0, 0};
      pet::volumePointMm(ls.grid, ix, iy, iz, mm);
      return mm[fa];
    };
    const double curLps = sampleLps(activeLs, p.plane, p.sliceIdx);
    if (!app.syncAnchors[paneIdx].valid || app.syncAnchors[paneIdx].seriesIdx != p.seriesIdx ||
        app.syncAnchors[paneIdx].plane != p.plane) {
      app.syncAnchors[paneIdx] = {true, p.seriesIdx, p.plane,
                                  sampleLps(activeLs, p.plane, p.sliceIdx - delta)};
    }
    const double deltaLpsMm = curLps - app.syncAnchors[paneIdx].lpsPosMm;
    const int nPanes = visiblePaneCount(app.layout);
    for (int i = 0; i < nPanes; ++i) {
      if (i == paneIdx) continue;
      auto& op = app.panes[i];
      if (op.seriesIdx < 0 || op.seriesIdx >= static_cast<int>(app.seriesList.size())) continue;
      if (op.plane == p.plane) {
        const auto& ols = app.seriesList[op.seriesIdx];
        if (!app.syncAnchors[i].valid || app.syncAnchors[i].seriesIdx != op.seriesIdx ||
            app.syncAnchors[i].plane != op.plane) {
          app.syncAnchors[i] = {true, op.seriesIdx, op.plane,
                                sampleLps(ols, op.plane, op.sliceIdx)};
        }
        const int oMax = std::max(1, planeSliceCount(ols, op.plane));
        op.sliceIdx = pet::computeManualSyncSliceIndex(
            ols.grid, fixedAxis, lpsAxis, app.syncAnchors[i].lpsPosMm, deltaLpsMm, oMax - 1);
        op.dirty = true;
      }
    }
  }
  app.needsRedraw = true;
}

void zoomPaneAroundCursor(App& app, int paneIdx, float factor, float mx, float my) {
  auto& p = app.panes[paneIdx];
  const float oldZ = p.zoom;
  const float newZ = std::clamp(oldZ * factor, 0.25f, 12.0f);
  if (std::fabs(newZ - oldZ) < 1e-4f) return;
  const auto& pr = app.lastPaneRects[paneIdx];
  const float cx = pr.x + pr.w * 0.5f + p.panX;
  const float cy = pr.y + pr.h * 0.5f + p.panY;
  const float ratio = newZ / oldZ;
  p.panX = (mx - (pr.x + pr.w * 0.5f)) - (mx - cx) * ratio;
  p.panY = (my - (pr.y + pr.h * 0.5f)) - (my - cy) * ratio;
  p.zoom = newZ;
  app.needsRedraw = true;
}

void handleEvent(App& app, XEvent& ev) {
  if (ev.type == ClientMessage) {
    if (static_cast<Atom>(ev.xclient.data.l[0]) == app.glCtx.wmDeleteWindow) {
      app.quit = true;
    }
    return;
  }
  if (ev.type == ConfigureNotify) {
    if (ev.xconfigure.width > 0 && ev.xconfigure.height > 0 &&
        (ev.xconfigure.width != app.glCtx.width || ev.xconfigure.height != app.glCtx.height)) {
      app.glCtx.width = ev.xconfigure.width;
      app.glCtx.height = ev.xconfigure.height;
      app.popup.close();
      app.needsRedraw = true;
    }
    return;
  }
  if (ev.type == Expose) {
    app.needsRedraw = true;
    return;
  }

  if (ev.type == KeyPress) {
    const unsigned int st = ev.xkey.state;
    const bool ctrl = (st & ControlMask) != 0;
    const bool shift = (st & ShiftMask) != 0;
    KeySym ks = XLookupKeysym(&ev.xkey, 0);

    // UTF-8 text input when PACS search field is focused
    if (app.pacs.open && (app.pacs.activeField == 1 || app.pacs.activeField == 2)) {
      std::string& target = (app.pacs.activeField == 1) ? app.pacs.patientQuery : app.pacs.patientIdQuery;
      if (ks == XK_Escape) {
        app.pacs.open = false;
        app.pacs.activeField = 0;
        app.needsRedraw = true;
        return;
      }
      if (ks == XK_Return || ks == XK_KP_Enter) {
        app.pacs.statusLine = "C-FIND ...";
        renderFrame(app, false, false);
        app.pacs.runSearch();
        app.needsRedraw = true;
        return;
      }
      if (ks == XK_Tab) {
        app.pacs.activeField = (app.pacs.activeField == 1) ? 2 : 1;
        app.needsRedraw = true;
        return;
      }
      if (ks == XK_BackSpace) {
        pvpacs::PacsUiState::popUtf8Char(target);
        app.needsRedraw = true;
        return;
      }
      char buf[64] = {};
      int len = 0;
      if (app.xic) {
        Status status = 0;
        KeySym dummy = NoSymbol;
        len = Xutf8LookupString(app.xic, &ev.xkey, buf, sizeof(buf) - 1, &dummy, &status);
      } else {
        len = XLookupString(&ev.xkey, buf, sizeof(buf) - 1, &ks, nullptr);
      }
      if (len > 0 && !ctrl) {
        bool printable = true;
        for (int i = 0; i < len; ++i) {
          const unsigned char c = static_cast<unsigned char>(buf[i]);
          if (c < 32 || c == 127) { printable = false; break; }
        }
        if (printable && target.size() < 96) {
          target.append(buf, static_cast<std::size_t>(len));
          app.needsRedraw = true;
          return;
        }
      }
      return;
    }

    if (ks == XK_Escape) {
      if (app.popup.open) {
        app.popup.close();
      } else if (app.pacs.open) {
        app.pacs.open = false;
      } else {
        app.tool = ToolMode::Stack;
      }
      app.needsRedraw = true;
      return;
    }
    if (ctrl && (ks == XK_o || ks == XK_O)) { openFolderDialog(app); return; }
    if (ctrl && (ks == XK_p || ks == XK_P)) {
      app.pacs.open = !app.pacs.open;
      if (app.pacs.open && app.pacs.nodes.empty()) app.pacs.loadConfig();
      app.needsRedraw = true;
      return;
    }
    if (ks == XK_F11) {
      handleMenuAction(app, MENU_INVERT);
      return;
    }
    if (ks == XK_space && app.activeTab == WorkspaceTab::View && !app.pacs.open) {
      toggleMaximizePane(app, app.activePane);
      return;
    }
    if (ks == XK_b || ks == XK_B) { app.tool = ToolMode::Stack; app.needsRedraw = true; return; }
    if (ks == XK_y || ks == XK_Y) { handleButtonClick(app, BTN_SYNC, {}); app.needsRedraw = true; return; }
    if (ks == XK_c || ks == XK_C) {
      app.crosshairEnabled = !app.crosshairEnabled;
      if (app.crosshairEnabled) {
        app.tool = ToolMode::Crosshair;
        syncCrosshairToPanes(app);
      }
      app.needsRedraw = true;
      return;
    }
    if (ks == XK_f || ks == XK_F) {
      app.panes[app.activePane].fusionEnabled = !app.panes[app.activePane].fusionEnabled;
      app.panes[app.activePane].dirty = true;
      app.needsRedraw = true;
      return;
    }
    if (ks == XK_r || ks == XK_R) {
      if (app.activeTab == WorkspaceTab::Volume3D) {
        app.tool = ToolMode::Rotate3D;
      } else {
        handleMenuAction(app, MENU_RESET_VIEW);
      }
      app.needsRedraw = true;
      return;
    }
    if (ks == XK_Delete) {
      if (app.activeTab == WorkspaceTab::Volume3D) {
        app.vol3d.ruler.valid = false;
        app.vol3d.roi.valid = false;
      } else {
        app.panes[app.activePane].ruler.valid = false;
        app.panes[app.activePane].roi.valid = false;
      }
      app.needsRedraw = true;
      return;
    }
    // 1/2/Shift+3 planes (blocked in 3D!)
    if (app.activeTab == WorkspaceTab::View) {
      if (ks == XK_1) { app.panes[app.activePane].plane = PlaneMode::Axial; app.panes[app.activePane].dirty = true; app.needsRedraw = true; return; }
      if (ks == XK_2) { app.panes[app.activePane].plane = PlaneMode::Coronal; app.panes[app.activePane].dirty = true; app.needsRedraw = true; return; }
      if ((ks == XK_3 || ks == XK_numbersign) && shift) {
        app.panes[app.activePane].plane = PlaneMode::Sagittal;
        app.panes[app.activePane].dirty = true;
        app.needsRedraw = true;
        return;
      }
      // Number keys 3..7 CT presets (Windows parity)
      if (!shift && ks >= XK_3 && ks <= XK_7) {
        const int pidx = static_cast<int>(ks - XK_3);
        if (pidx < static_cast<int>(std::size(kCtPresets))) {
          applyCtPresetToActivePane(app, kCtPresets[pidx].ww, kCtPresets[pidx].wl, kCtPresets[pidx].name);
          return;
        }
      }
      if (ks == XK_Up || ks == XK_Prior) { scrollPaneSlices(app, app.activePane, (ks == XK_Prior) ? -10 : -1); return; }
      if (ks == XK_Down || ks == XK_Next) { scrollPaneSlices(app, app.activePane, (ks == XK_Next) ? 10 : 1); return; }
      if (ks == XK_Home) { scrollPaneSlices(app, app.activePane, -100000); return; }
      if (ks == XK_End) { scrollPaneSlices(app, app.activePane, 100000); return; }
    }
    return;
  }

  if (ev.type == MotionNotify) {
    const float mx = static_cast<float>(ev.xmotion.x) / app.uiScale;
    const float my = static_cast<float>(ev.xmotion.y) / app.uiScale;
    const float dx = mx - app.dragLastX;
    const float dy = my - app.dragLastY;
    app.mouseX = mx;
    app.mouseY = my;

    if (app.popup.open) {
      app.popup.updateHover(mx, my);
      app.needsRedraw = true;
      return;
    }

    // Hover button tracking
    int newHov = -1;
    for (const auto& b : app.buttons) {
      if (app.pacs.open && (b.id < BTN_PACS_CLOSE || b.id >= MENU_LAYOUT_1X1)) continue;
      if (!app.pacs.open && (b.id >= BTN_PACS_CLOSE && b.id < MENU_LAYOUT_1X1)) continue;
      if (!b.disabled && b.rect.contains(mx, my)) {
        newHov = b.id;
        break;
      }
    }
    if (newHov != app.hoveredBtnId) {
      app.hoveredBtnId = newHov;
      app.needsRedraw = true;
    }

    // Live HU/SUV readout refresh when moving over any viewport pane
    if (app.activeTab == WorkspaceTab::View && !app.pacs.open) {
      for (int i = 0; i < visiblePaneCount(app.layout); ++i) {
        if (app.lastPaneImageRects[i].contains(mx, my)) {
          app.needsRedraw = true;
          break;
        }
      }
    }

    // Series drag-and-drop initiation
    if (app.lmbDown && app.dragSeriesIdx >= 0 && !app.draggingSeries) {
      if (std::hypot(mx - app.dragStartX, my - app.dragStartY) > 6.f) {
        app.draggingSeries = true;
      }
    }
    if (app.draggingSeries) {
      app.dragLastX = mx;
      app.dragLastY = my;
      app.needsRedraw = true;
      return;
    }

    // RMB drag -> ALWAYS Window Width / Level (in 2D, MPR, AND 3D!)
    if (app.rmbDown) {
      if (std::hypot(mx - app.dragStartX, my - app.dragStartY) > 4.f) app.rmbDragged = true;
      if (app.rmbDragged) {
        if (app.activeTab == WorkspaceTab::Volume3D) {
          app.vol3d.ww = std::max(10.0, app.vol3d.ww + dx * 6.0);
          app.vol3d.wl += dy * 4.0;
          app.vol3d.dirty = true;
        } else if (app.dragPaneIdx >= 0) {
          auto& p = app.panes[app.dragPaneIdx];
          p.ww = std::max(10.0, p.ww + dx * 4.0);
          p.wl += dy * 3.0;
          p.dirty = true;
        }
        app.needsRedraw = true;
      }
      app.dragLastX = mx;
      app.dragLastY = my;
      return;
    }

    // MMB drag -> ALWAYS Pan
    if (app.mmbDown && app.activeTab == WorkspaceTab::View && app.dragPaneIdx >= 0) {
      app.panes[app.dragPaneIdx].panX += dx;
      app.panes[app.dragPaneIdx].panY += dy;
      app.dragLastX = mx;
      app.dragLastY = my;
      app.needsRedraw = true;
      return;
    }

    // LMB drag in active workspace
    if (app.lmbDown && app.pressedBtnId < 0 && !app.pacs.open) {
      if (app.activeTab == WorkspaceTab::Volume3D) {
        if (app.tool == ToolMode::Rotate3D || app.vol3d.draggingOrbit) {
          app.vol3d.yaw += dx * 0.45;
          app.vol3d.pitch = std::clamp(app.vol3d.pitch + dy * 0.45, -89.0, 89.0);
          app.vol3d.dirty = true;
        } else if (app.tool == ToolMode::WL) {
          app.vol3d.ww = std::max(10.0, app.vol3d.ww + dx * 6.0);
          app.vol3d.wl += dy * 4.0;
          app.vol3d.dirty = true;
        } else if (app.tool == ToolMode::Zoom) {
          app.vol3d.zoom = std::clamp(app.vol3d.zoom * (1.0 - dy * 0.006), 0.35, 5.0);
          app.vol3d.dirty = true;
        } else if (app.tool == ToolMode::Ruler && app.last3DImageRect.w > 4.f) {
          app.vol3d.ruler.x1 = std::clamp((mx - app.last3DImageRect.x) / app.last3DImageRect.w, 0.f, 1.f);
          app.vol3d.ruler.y1 = std::clamp((my - app.last3DImageRect.y) / app.last3DImageRect.h, 0.f, 1.f);
          app.vol3d.ruler.valid = true;
          compute3DMeasurements(app);
        } else if (app.tool == ToolMode::Roi && app.last3DImageRect.w > 4.f) {
          const float x0 = std::clamp((app.dragStartX - app.last3DImageRect.x) / app.last3DImageRect.w, 0.f, 1.f);
          const float y0 = std::clamp((app.dragStartY - app.last3DImageRect.y) / app.last3DImageRect.h, 0.f, 1.f);
          const float x1 = std::clamp((mx - app.last3DImageRect.x) / app.last3DImageRect.w, 0.f, 1.f);
          const float y1 = std::clamp((my - app.last3DImageRect.y) / app.last3DImageRect.h, 0.f, 1.f);
          app.vol3d.roi.cx = (x0 + x1) * 0.5f;
          app.vol3d.roi.cy = (y0 + y1) * 0.5f;
          app.vol3d.roi.rx = std::max(0.01f, std::fabs(x1 - x0) * 0.5f);
          app.vol3d.roi.ry = std::max(0.01f, std::fabs(y1 - y0) * 0.5f);
          app.vol3d.roi.valid = true;
          compute3DMeasurements(app);
        }
        app.needsRedraw = true;
      } else if (app.activeTab == WorkspaceTab::View && app.dragPaneIdx >= 0) {
        auto& p = app.panes[app.dragPaneIdx];
        const auto& ir = app.lastPaneImageRects[app.dragPaneIdx];
        if (app.tool == ToolMode::Stack) {
          const int step = static_cast<int>(std::round(dy * 0.35f));
          if (step != 0) scrollPaneSlices(app, app.dragPaneIdx, step);
        } else if (app.tool == ToolMode::WL) {
          p.ww = std::max(10.0, p.ww + dx * 4.0);
          p.wl += dy * 3.0;
          p.dirty = true;
        } else if (app.tool == ToolMode::Pan) {
          p.panX += dx;
          p.panY += dy;
        } else if (app.tool == ToolMode::Zoom) {
          zoomPaneAroundCursor(app, app.dragPaneIdx, 1.0f - dy * 0.008f, app.dragStartX, app.dragStartY);
        } else if (app.tool == ToolMode::Crosshair && ir.w > 4.f && ir.h > 4.f) {
          const float nu = std::clamp((mx - ir.x) / ir.w, 0.f, 1.f);
          const float nv = std::clamp((my - ir.y) / ir.h, 0.f, 1.f);
          if (p.plane == PlaneMode::Axial || p.plane == PlaneMode::Stack) {
            app.crosshairNorm[0] = nu; app.crosshairNorm[1] = nv;
          } else if (p.plane == PlaneMode::Coronal) {
            app.crosshairNorm[0] = nu; app.crosshairNorm[2] = 1.f - nv;
          } else if (p.plane == PlaneMode::Sagittal) {
            app.crosshairNorm[1] = nu; app.crosshairNorm[2] = 1.f - nv;
          }
          syncCrosshairToPanes(app);
        } else if (app.tool == ToolMode::Ruler && ir.w > 4.f && ir.h > 4.f) {
          p.ruler.x1 = std::clamp((mx - ir.x) / ir.w, 0.f, 1.f);
          p.ruler.y1 = std::clamp((my - ir.y) / ir.h, 0.f, 1.f);
          p.ruler.valid = true;
          compute2DMeasurements(app, app.dragPaneIdx);
        } else if (app.tool == ToolMode::Roi && ir.w > 4.f && ir.h > 4.f) {
          const float x0 = std::clamp((app.dragStartX - ir.x) / ir.w, 0.f, 1.f);
          const float y0 = std::clamp((app.dragStartY - ir.y) / ir.h, 0.f, 1.f);
          const float x1 = std::clamp((mx - ir.x) / ir.w, 0.f, 1.f);
          const float y1 = std::clamp((my - ir.y) / ir.h, 0.f, 1.f);
          p.roi.cx = (x0 + x1) * 0.5f;
          p.roi.cy = (y0 + y1) * 0.5f;
          p.roi.rx = std::max(0.01f, std::fabs(x1 - x0) * 0.5f);
          p.roi.ry = std::max(0.01f, std::fabs(y1 - y0) * 0.5f);
          p.roi.valid = true;
          compute2DMeasurements(app, app.dragPaneIdx);
        }
        app.needsRedraw = true;
      }
    }
    app.dragLastX = mx;
    app.dragLastY = my;
    return;
  }

  if (ev.type == ButtonPress) {
    const float mx = static_cast<float>(ev.xbutton.x) / app.uiScale;
    const float my = static_cast<float>(ev.xbutton.y) / app.uiScale;
    const unsigned int btn = ev.xbutton.button;
    const unsigned int st = ev.xbutton.state;
    const bool ctrl = (st & ControlMask) != 0;
    const bool shift = (st & ShiftMask) != 0;
    app.mouseX = mx;
    app.mouseY = my;

    // Mouse wheel (Button4 = up, Button5 = down)
    if (btn == 4 || btn == 5) {
      const int delta = (btn == 4) ? -1 : 1;
      if (app.pacs.open) {
        if (app.pacsStudiesRect.contains(mx, my)) {
          app.pacs.scrollOffset = std::clamp(app.pacs.scrollOffset + delta, 0,
                                             std::max(0, static_cast<int>(app.pacs.studies.size()) - 1));
        } else if (app.pacsSeriesRect.contains(mx, my)) {
          app.pacs.seriesScrollOffset = std::clamp(app.pacs.seriesScrollOffset + delta, 0,
                                                   std::max(0, static_cast<int>(app.pacs.series.size()) - 1));
        }
        app.needsRedraw = true;
        return;
      }
      if (app.seriesPanelVisible && app.lastSeriesRect.contains(mx, my)) {
        app.seriesScrollY = std::max(0.f, app.seriesScrollY + delta * 36.f);
        app.needsRedraw = true;
        return;
      }
      if (app.activeTab == WorkspaceTab::Volume3D) {
        app.vol3d.zoom = std::clamp(app.vol3d.zoom * (delta < 0 ? 1.08 : 0.92), 0.35, 5.0);
        app.vol3d.dirty = true;
        app.needsRedraw = true;
        return;
      }
      if (app.activeTab == WorkspaceTab::Coreg) {
        if (app.coreg.fixedIdx >= 0 && app.coreg.fixedIdx < static_cast<int>(app.seriesList.size())) {
          const int maxS = std::max(1, app.seriesList[app.coreg.fixedIdx].grid.depth);
          app.coreg.sliceIdx = std::clamp(app.coreg.sliceIdx + delta, 0, maxS - 1);
          app.coreg.dirty = true;
          app.needsRedraw = true;
        }
        return;
      }
      // 2D/MPR pane wheel
      for (int i = 0; i < visiblePaneCount(app.layout); ++i) {
        if (app.lastPaneRects[i].contains(mx, my)) {
          app.activePane = i;
          if (ctrl) {
            zoomPaneAroundCursor(app, i, delta < 0 ? 1.12f : 0.89f, mx, my);
          } else if (shift && app.panes[i].fusionEnabled) {
            app.panes[i].fusionParams.opacity =
                std::clamp(app.panes[i].fusionParams.opacity + (delta < 0 ? 0.05 : -0.05), 0.0, 1.0);
            app.panes[i].dirty = true;
            app.needsRedraw = true;
          } else {
            scrollPaneSlices(app, i, delta);
          }
          return;
        }
      }
      return;
    }

    // Popup menu click / dismiss
    if (app.popup.open) {
      const int idx = app.popup.hitIndex(mx, my);
      const int actId = (idx >= 0) ? app.popup.items[idx].id : -1;
      app.popup.close();
      if (actId > 0) handleMenuAction(app, actId);
      app.needsRedraw = true;
      return;
    }

    // PACS modal clicks
    if (app.pacs.open) {
      if (btn == 1) {
        app.pacs.activeField = 0;
        if (app.pacsNameRect.contains(mx, my)) { app.pacs.activeField = 1; app.needsRedraw = true; return; }
        if (app.pacsIdRect.contains(mx, my)) { app.pacs.activeField = 2; app.needsRedraw = true; return; }
        for (const auto& [idx, r] : app.pacsNodeRects) {
          if (r.contains(mx, my)) {
            app.pacs.selectedNode = idx;
            app.pacs.statusLine = "Выбран сервер " + app.pacs.nodes[idx].aeTitle;
            app.needsRedraw = true;
            return;
          }
        }
        for (const auto& [idx, r] : app.pacsStudyRects) {
          if (r.contains(mx, my)) {
            app.pacs.selectedStudy = idx;
            app.pacs.loadSeriesForSelected();
            app.needsRedraw = true;
            return;
          }
        }
        for (const auto& [idx, r] : app.pacsSeriesRects) {
          if (r.contains(mx, my)) {
            app.pacs.selectedSeries = idx;
            app.needsRedraw = true;
            return;
          }
        }
        for (const auto& b : app.buttons) {
          if (b.id >= BTN_PACS_CLOSE && b.id < MENU_LAYOUT_1X1 && !b.disabled &&
              b.rect.contains(mx, my)) {
            app.pressedBtnId = b.id;
            app.lmbDown = true;
            app.needsRedraw = true;
            return;
          }
        }
      }
      return;
    }

    // RMB press -> start W/L drag (or open context menu on short click at release)
    if (btn == 3) {
      app.rmbDown = true;
      app.rmbDragged = false;
      app.dragStartX = app.dragLastX = mx;
      app.dragStartY = app.dragLastY = my;
      app.dragPaneIdx = app.activePane;
      if (app.activeTab == WorkspaceTab::View) {
        for (int i = 0; i < visiblePaneCount(app.layout); ++i) {
          if (app.lastPaneRects[i].contains(mx, my)) {
            app.activePane = i;
            app.dragPaneIdx = i;
            break;
          }
        }
      }
      app.needsRedraw = true;
      return;
    }

    // MMB press -> Pan
    if (btn == 2) {
      app.mmbDown = true;
      app.dragStartX = app.dragLastX = mx;
      app.dragStartY = app.dragLastY = my;
      app.dragPaneIdx = app.activePane;
      for (int i = 0; i < visiblePaneCount(app.layout); ++i) {
        if (app.lastPaneRects[i].contains(mx, my)) {
          app.activePane = i;
          app.dragPaneIdx = i;
          break;
        }
      }
      return;
    }

    // LMB press
    if (btn == 1) {
      app.lmbDown = true;
      app.dragStartX = app.dragLastX = mx;
      app.dragStartY = app.dragLastY = my;
      app.pressedBtnId = -1;
      app.dragSeriesIdx = -1;
      app.draggingSeries = false;

      // Check toolbar / sub-bar buttons
      for (const auto& b : app.buttons) {
        if (b.id >= BTN_PACS_CLOSE && b.id < MENU_LAYOUT_1X1) continue;
        if (!b.disabled && b.rect.contains(mx, my)) {
          app.pressedBtnId = b.id;
          app.needsRedraw = true;
          return;
        }
      }

      // Check Workspace Tabs
      if (app.tabViewRect.contains(mx, my)) {
        app.activeTab = WorkspaceTab::View;
        app.needsRedraw = true;
        return;
      }
      if (app.tab3DOpen) {
        if (app.tab3DCloseRect.contains(mx, my)) {
          app.tab3DOpen = false;
          if (app.activeTab == WorkspaceTab::Volume3D) app.activeTab = WorkspaceTab::View;
          app.needsRedraw = true;
          return;
        }
        if (app.tab3DRect.contains(mx, my)) {
          app.activeTab = WorkspaceTab::Volume3D;
          app.tool = ToolMode::Rotate3D;
          app.vol3d.dirty = true;
          app.needsRedraw = true;
          return;
        }
      }
      if (app.tabCoregOpen) {
        if (app.tabCoregCloseRect.contains(mx, my)) {
          app.tabCoregOpen = false;
          if (app.activeTab == WorkspaceTab::Coreg) app.activeTab = WorkspaceTab::View;
          app.needsRedraw = true;
          return;
        }
        if (app.tabCoregRect.contains(mx, my)) {
          app.activeTab = WorkspaceTab::Coreg;
          app.coreg.dirty = true;
          app.needsRedraw = true;
          return;
        }
      }

      // Check Series panel fusion badges first, then series cards (click or drag-and-drop)
      for (const auto& [idx, fr] : app.seriesFusionBtnRects) {
        if (fr.contains(mx, my)) {
          auto& ap = app.panes[app.activePane];
          if (ap.fusionEnabled && ap.fusionIdx == idx) {
            ap.fusionEnabled = false;
          } else {
            ap.fusionIdx = idx;
            ap.fusionEnabled = true;
            ap.resampledReady = false;
          }
          ap.dirty = true;
          app.needsRedraw = true;
          return;
        }
      }
      for (const auto& [idx, sr] : app.seriesItemRects) {
        if (sr.contains(mx, my)) {
          app.dragSeriesIdx = idx;
          return;
        }
      }

      // Check Viewport Panes
      if (app.activeTab == WorkspaceTab::View) {
        for (int i = 0; i < visiblePaneCount(app.layout); ++i) {
          if (app.lastPaneRects[i].contains(mx, my)) {
            // Double-click detection -> maximize / restore pane!
            const auto now = std::chrono::steady_clock::now();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - app.lastClickTime).count();
            if (ms < 360 && i == app.lastClickPane &&
                std::hypot(mx - app.lastClickX, my - app.lastClickY) < 8.f) {
              toggleMaximizePane(app, i);
              app.lastClickPane = -1;
              return;
            }
            app.lastClickTime = now;
            app.lastClickX = mx;
            app.lastClickY = my;
            app.lastClickPane = i;

            app.activePane = i;
            app.dragPaneIdx = i;
            const auto& ir = app.lastPaneImageRects[i];
            if (app.tool == ToolMode::Crosshair && ir.w > 4.f && ir.h > 4.f) {
              const float nu = std::clamp((mx - ir.x) / ir.w, 0.f, 1.f);
              const float nv = std::clamp((my - ir.y) / ir.h, 0.f, 1.f);
              auto& p = app.panes[i];
              if (p.plane == PlaneMode::Axial || p.plane == PlaneMode::Stack) {
                app.crosshairNorm[0] = nu; app.crosshairNorm[1] = nv;
              } else if (p.plane == PlaneMode::Coronal) {
                app.crosshairNorm[0] = nu; app.crosshairNorm[2] = 1.f - nv;
              } else if (p.plane == PlaneMode::Sagittal) {
                app.crosshairNorm[1] = nu; app.crosshairNorm[2] = 1.f - nv;
              }
              syncCrosshairToPanes(app);
            } else if (app.tool == ToolMode::Ruler && ir.w > 4.f && ir.h > 4.f) {
              app.panes[i].ruler.x0 = std::clamp((mx - ir.x) / ir.w, 0.f, 1.f);
              app.panes[i].ruler.y0 = std::clamp((my - ir.y) / ir.h, 0.f, 1.f);
              app.panes[i].ruler.x1 = app.panes[i].ruler.x0;
              app.panes[i].ruler.y1 = app.panes[i].ruler.y0;
              app.panes[i].ruler.valid = true;
            }
            app.needsRedraw = true;
            return;
          }
        }
      } else if (app.activeTab == WorkspaceTab::Volume3D) {
        if (app.tool == ToolMode::Rotate3D) {
          app.vol3d.draggingOrbit = true;
        } else if (app.tool == ToolMode::Ruler && app.last3DImageRect.w > 4.f) {
          app.vol3d.ruler.x0 = std::clamp((mx - app.last3DImageRect.x) / app.last3DImageRect.w, 0.f, 1.f);
          app.vol3d.ruler.y0 = std::clamp((my - app.last3DImageRect.y) / app.last3DImageRect.h, 0.f, 1.f);
          app.vol3d.ruler.x1 = app.vol3d.ruler.x0;
          app.vol3d.ruler.y1 = app.vol3d.ruler.y0;
          app.vol3d.ruler.valid = true;
        }
      }
    }
    return;
  }

  if (ev.type == ButtonRelease) {
    const float mx = static_cast<float>(ev.xbutton.x) / app.uiScale;
    const float my = static_cast<float>(ev.xbutton.y) / app.uiScale;
    const unsigned int btn = ev.xbutton.button;
    const bool shift = (ev.xbutton.state & ShiftMask) != 0;

    if (btn == 3) {
      const bool wasDrag = app.rmbDragged;
      app.rmbDown = false;
      app.rmbDragged = false;
      if (!wasDrag && !app.pacs.open && my >= kBodyTop) {
        openCtPresetsPopup(app, mx, my, true);
        app.needsRedraw = true;
      }
      return;
    }
    if (btn == 2) {
      app.mmbDown = false;
      return;
    }
    if (btn == 1) {
      app.lmbDown = false;
      app.vol3d.draggingOrbit = false;

      // Finish button click
      if (app.pressedBtnId >= 0) {
        const int pid = app.pressedBtnId;
        app.pressedBtnId = -1;
        for (const auto& b : app.buttons) {
          if (b.id == pid && !b.disabled && b.rect.contains(mx, my)) {
            handleButtonAction(app, pid, b.rect);
            break;
          }
        }
        app.needsRedraw = true;
        return;
      }

      // Finish series drag-and-drop OR single click
      if (app.dragSeriesIdx >= 0) {
        const int sidx = app.dragSeriesIdx;
        const bool wasDrag = app.draggingSeries;
        app.dragSeriesIdx = -1;
        app.draggingSeries = false;

        if (wasDrag && app.activeTab == WorkspaceTab::View) {
          for (int i = 0; i < visiblePaneCount(app.layout); ++i) {
            if (app.lastPaneRects[i].contains(mx, my)) {
              auto& p = app.panes[i];
              const bool dropAsFusion =
                  shift || (p.seriesIdx >= 0 && p.seriesIdx != sidx &&
                            app.seriesList[sidx].series.modality == "PT" &&
                            app.seriesList[p.seriesIdx].series.modality == "CT");
              if (dropAsFusion) {
                p.fusionIdx = sidx;
                p.fusionEnabled = true;
                p.resampledReady = false;
                app.statusBanner = "Серия #" + std::to_string(sidx + 1) + " наложена поверх (фьюжн)";
              } else {
                p.seriesIdx = sidx;
                p.ww = app.seriesList[sidx].defaultWW;
                p.wl = app.seriesList[sidx].defaultWL;
                p.sliceIdx = planeSliceCount(app.seriesList[sidx], p.plane) / 2;
                p.resampledReady = false;
                app.statusBanner = "Серия #" + std::to_string(sidx + 1) + " открыта в окне " + std::to_string(i + 1);
              }
              p.dirty = true;
              app.activePane = i;
              app.needsRedraw = true;
              return;
            }
          }
        } else if (!wasDrag) {
          if (app.activeTab == WorkspaceTab::Volume3D) {
            app.vol3d.seriesIdx = sidx;
            apply3DSuvWindow(app);
          } else {
            auto& p = app.panes[app.activePane];
            p.seriesIdx = sidx;
            p.ww = app.seriesList[sidx].defaultWW;
            p.wl = app.seriesList[sidx].defaultWL;
            p.sliceIdx = planeSliceCount(app.seriesList[sidx], p.plane) / 2;
            p.resampledReady = false;
            p.dirty = true;
          }
          app.needsRedraw = true;
        }
      }
      app.dragPaneIdx = -1;
    }
  }
}


}  // namespace

float roundQuarter(float v) { return std::round(v * 4.f) / 4.f; }

float parseScaleEnv(const char* name, float base) {
  const char* e = std::getenv(name);
  if (!e || !*e) return 0.f;
  char* end = nullptr;
  const float v = std::strtof(e, &end);
  if (end == e || !(v > 0.f)) return 0.f;
  return v * base;
}

float readXftDpi(Display* dpy) {
  const char* rms = XResourceManagerString(dpy);
  if (!rms) return 0.f;
  const std::string rs(rms);
  std::size_t at = rs.find("Xft.dpi:");
  if (at == std::string::npos) return 0.f;
  return std::strtof(rs.c_str() + at + 8, nullptr);
}

float readGnomeScale() {
  float best = 0.f;
  FILE* fp = popen(
      "gsettings get org.gnome.desktop.interface text-scaling-factor 2>/dev/null; "
      "gsettings get org.gnome.desktop.interface scaling-factor 2>/dev/null",
      "r");
  if (!fp) return 0.f;
  char buf[128];
  int line = 0;
  while (fgets(buf, sizeof(buf), fp)) {
    const char* p = buf;
    while (*p && !((*p >= '0' && *p <= '9'))) ++p;
    const float v = std::strtof(p, nullptr);
    if (line == 0 && v > 0.f) best = v;             // text-scaling-factor
    if (line == 1 && v >= 1.f && v > best) best = v;  // integer scaling-factor
    ++line;
  }
  pclose(fp);
  return best;
}

struct ScaleInfo {
  float scale = 1.f;
  std::string source;
  float xftDpi = 0.f;
};

ScaleInfo detectUiScale(Display* dpy, int screen, float forced) {
  ScaleInfo si;
  si.xftDpi = dpy ? readXftDpi(dpy) : 0.f;
  auto finish = [&](float v, const char* src) {
    si.scale = std::clamp(roundQuarter(v), 1.0f, 3.0f);
    si.source = src;
    return si;
  };
  if (forced >= 0.75f && forced <= 4.f) return finish(forced, "--scale");
  if (const char* e = std::getenv("PET_VIEWER_SCALE")) {
    const float v = std::strtof(e, nullptr);
    if (v >= 0.75f && v <= 4.f) return finish(v, "PET_VIEWER_SCALE");
  }
  if (si.xftDpi > 0.f && std::fabs(si.xftDpi - 96.f) > 1.f) return finish(si.xftDpi / 96.f, "Xft.dpi");
  if (float v = parseScaleEnv("GDK_SCALE", 1.f); v > 1.01f) return finish(v, "GDK_SCALE");
  if (float v = parseScaleEnv("QT_SCALE_FACTOR", 1.f); v > 1.01f) return finish(v, "QT_SCALE_FACTOR");
  if (float v = readGnomeScale(); v > 1.01f) return finish(v, "GNOME scaling");
  if (dpy) {
    const int pw = DisplayWidth(dpy, screen);
    const int mm = DisplayWidthMM(dpy, screen);
    // Physical DPI is only meaningful for a single screen; multi-monitor X screens merge mm.
    if (pw > 0 && mm > 0 && ScreenCount(dpy) > 0) {
      const float dpi = static_cast<float>(pw) * 25.4f / static_cast<float>(mm);
      if (pw >= 2560 && dpi > 120.f && dpi < 400.f) {
        // Use DPI only if it is plausible for this screen.
        return finish(dpi / 96.f, "physical DPI");
      }
    }
    if (pw >= 3600) return finish(2.0f, "high-res screen default");
    if (pw >= 2560) return finish(1.5f, "high-res screen default");
  }
  return finish(1.f, "default");
}


int main(int argc, char** argv) {
  std::setlocale(LC_ALL, "");
  XSetLocaleModifiers("");

  std::string inputPath;
  std::string shotAllDir;
  std::string selftestPrefix;
  bool useSynthetic = false;
  int winW = 1280;
  int winH = 800;
  bool sizeGiven = false;
  float forcedScale = 0.f;
  bool printScale = false;
  bool openPacsShot = false;
  bool invertShot = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--synthetic") {
      useSynthetic = true;
    } else if (arg == "--shot-all" && i + 1 < argc) {
      shotAllDir = argv[++i];
    } else if (arg == "--selftest" && i + 1 < argc) {
      selftestPrefix = argv[++i];
    } else if (arg == "--size" && i + 1 < argc) {
      std::sscanf(argv[++i], "%dx%d", &winW, &winH);
      sizeGiven = true;
    } else if (arg.rfind("--scale=", 0) == 0) {
      forcedScale = std::strtof(arg.c_str() + 8, nullptr);
    } else if (arg == "--scale" && i + 1 < argc) {
      forcedScale = std::strtof(argv[++i], nullptr);
    } else if (arg == "--open-pacs") {
      openPacsShot = true;
    } else if (arg == "--invert") {
      invertShot = true;
    } else if (arg == "--print-scale") {
      printScale = true;
    } else if (arg == "--help" || arg == "-h") {
      std::printf(
          "pet-viewer-linux — Native Linux PET/CT & MRI Viewer (OpenGL 4.3+ Compute / Radeon 780M)\n"
          "Usage: %s [dicom_folder | study.zip | volume.nii.gz] [--synthetic] [--shot-all <dir>]\n",
          argv[0]);
      return 0;
    } else if (!arg.empty() && arg[0] != '-') {
      inputPath = arg;
    }
  }

  if (!selftestPrefix.empty()) {
    App stApp;
    std::string stErr;
    if (inputPath.empty()) {
      buildSyntheticStudy(stApp);
      assignDefaultPanes(stApp);
    } else if (!loadPathIntoApp(stApp, inputPath, stErr)) {
      std::fprintf(stderr, "selftest load failed: %s\n", stErr.c_str());
      return 2;
    }
    const auto& ls = stApp.seriesList[0];
    std::printf("selftest ok: %dx%dx%d slices=%zu series=%zu\n", ls.grid.width, ls.grid.height,
                ls.grid.depth, ls.series.slices.size(), stApp.seriesList.size());
    return 0;
  }

  App app;
  const bool headless = !shotAllDir.empty();
  std::string err;
  if (!app.glCtx.init(winW, winH, "PET Viewer — Linux (OpenGL 4.3+ Compute)", headless, err)) {
    std::fprintf(stderr, "OpenGL init error: %s\n", err.c_str());
    return 1;
  }
  const ScaleInfo scaleInfo = detectUiScale(app.glCtx.display, app.glCtx.screen, forcedScale);
  app.uiScale = scaleInfo.scale;
  std::fprintf(stderr, "pet-viewer UI scale: %.2f (%s, Xft.dpi=%.0f)\n", app.uiScale,
               scaleInfo.source.c_str(), scaleInfo.xftDpi);
  if (printScale) {
    app.glCtx.destroy();
    return 0;
  }
  if (!headless && !sizeGiven && app.uiScale > 1.f) {
    const int pw = static_cast<int>(winW * app.uiScale);
    const int ph = static_cast<int>(winH * app.uiScale);
    XResizeWindow(app.glCtx.display, app.glCtx.window, static_cast<unsigned int>(pw),
                  static_cast<unsigned int>(ph));
    XSync(app.glCtx.display, False);
    app.glCtx.width = pw;
    app.glCtx.height = ph;
  }

  // Initialize XIM/XIC for native Cyrillic & Latin UTF-8 typing in PACS search inputs.
  if (!headless && app.glCtx.display && app.glCtx.window) {
    app.xim = XOpenIM(app.glCtx.display, nullptr, nullptr, nullptr);
    if (app.xim) {
      app.xic = XCreateIC(app.xim, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                          XNClientWindow, app.glCtx.window, nullptr);
    }
  }

  if (!app.ui.init(app.glCtx.gl, err) || !app.tracer.init(app.glCtx.gl, err)) {
    std::fprintf(stderr, "Shader/UI init error: %s\n", err.c_str());
    app.glCtx.destroy();
    return 1;
  }
  app.ui.setUiScale(app.uiScale);
  app.pacs.loadConfig();

  if (!inputPath.empty()) {
    if (!loadPathIntoApp(app, inputPath, err)) {
      std::fprintf(stderr, "Load error: %s\n", err.c_str());
      if (headless) {
        app.glCtx.destroy();
        return 2;
      }
      app.statusBanner = "Ошибка загрузки: " + err;
    } else {
      assignDefaultPanes(app);
    }
  } else if (useSynthetic || headless) {
    buildSyntheticStudy(app);
    assignDefaultPanes(app);
  }

  if (openPacsShot) app.pacs.open = true;
  if (invertShot) {
    app.displayInvert = true;
    for (auto& p : app.panes) p.invert = true;
    app.vol3dInvert = true;
    app.coregInvert = true;
  }

  if (headless) {
    runShotAll(app, shotAllDir);
  } else {
    while (!app.quit) {
      while (XPending(app.glCtx.display) > 0) {
        XEvent ev;
        XNextEvent(app.glCtx.display, &ev);
        if (XFilterEvent(&ev, None)) continue;
        handleEvent(app, ev);
      }
        // t88u: 3D-перекрестие — над окном крестик вместо стрелки, а пока ЛКМ
        // зажата и тянется перекрестие, системный курсор скрыт полностью.
        {
          static Cursor crossCursor = 0;
          static Cursor blankCursor = 0;
          static int shownCursor = 0;  // 0 стрелка, 1 крестик, 2 скрыт
          Display* dpy = app.glCtx.display;
          if (!crossCursor) crossCursor = XCreateFontCursor(dpy, XC_crosshair);
          if (!blankCursor) {
            char zero[8] = {0};
            Pixmap pm = XCreateBitmapFromData(dpy, app.glCtx.window, zero, 8, 8);
            XColor black{};
            blankCursor = XCreatePixmapCursor(dpy, pm, pm, &black, &black, 0, 0);
            XFreePixmap(dpy, pm);
          }
          int want = 0;
          if (app.tool == ToolMode::Crosshair && app.activeTab == WorkspaceTab::View) {
            bool overPane = false;
            for (int i = 0; i < 4; ++i) {
              if (app.lastPaneRects[i].w > 0 && app.lastPaneRects[i].contains(app.mouseX, app.mouseY)) overPane = true;
            }
            if (overPane) want = app.lmbDown ? 2 : 1;
          }
          if (want != shownCursor) {
            if (want == 2) XDefineCursor(dpy, app.glCtx.window, blankCursor);
            else if (want == 1) XDefineCursor(dpy, app.glCtx.window, crossCursor);
            else XUndefineCursor(dpy, app.glCtx.window);
            shownCursor = want;
          }
        }
      if (app.needsRedraw) {
        app.needsRedraw = false;
        renderFrame(app, false, false);
      } else {
        struct timespec ts{0, 8000000};
        nanosleep(&ts, nullptr);
      }
    }
  }

  if (app.xic) XDestroyIC(app.xic);
  if (app.xim) XCloseIM(app.xim);
  app.tracer.destroy(app.glCtx.gl);
  app.ui.destroy(app.glCtx.gl);
  app.glCtx.destroy();
  if (!app.tempExtractDir.empty()) {
    std::error_code ec;
    std::filesystem::remove_all(app.tempExtractDir, ec);
  }
  return 0;
}
