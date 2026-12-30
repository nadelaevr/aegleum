#pragma once
// Нативная интерактивная научная панель DynPET (динамическая ПЭТ / TBR-кинетика)
// внутри Aegleum. Активируется при получении артефакта kind = "dynpet_view" (dynpet_view.json).
// Работает одинаково на Windows (Win32 GDI) и Linux (GTK3/Cairo compat shim).

#include "mrs_view_panel.hpp"
#include "dynpet_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace dynpet_ui {

struct DynPetCluster {
  std::string id;
  std::string label;
  int classId = 0;            // 1=rising, 2=falling, 3=plateau
  std::string curveClass;     // "falling" | "plateau" | "rising"
  std::string classShort;     // "Вымывание" | "Плато" | "Нарастание"
  std::string classType;      // "Тип III (вымывание / high-grade)"
  COLORREF color = RGB(240, 100, 100);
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
  bool hasCenter = false;
  double centerLps[3] = {0.0, 0.0, 0.0};
  std::vector<double> tacTbrMean;
  std::vector<double> tacTbrMax;
  std::vector<double> tacSulMean;
};

struct DynPetCard {
  std::string severity;  // "high" | "moderate" | "low" | "info"
  std::string title;
  std::string body;
};

struct DynPetMapMeta {
  std::string key;
  std::string label;
  std::string file;
  std::string unit;
};

struct DynPetHit {
  RECT rect{0, 0, 0, 0};
  int kind = 0;  // 1=cluster, 2=jump, 3=compareAll, 4=mapSwitch, 5=chartMode, 6=toggleLayer, 9=copy, 10=html
  int index = 0;
  std::wstring tip;
};

struct DynPetViewState {
  bool loaded = false;
  std::string jsonPath;
  std::string mode;
  std::string quantification;
  std::string activityUnits;
  std::string baseFolder;
  std::string anatomySeriesUid;
  std::string anatomyFolder;
  std::string anatomyDescription;
  std::vector<std::string> selectedPetSeries;
  std::string htmlReportPath;
  std::string reportText;

  // Пути к NIfTI-объёмам для живого пересчёта кластеров и TAC любого вокселя
  std::string volTbr4dPath;
  std::string volBrainMaskPath;
  std::string volTbrmaxPath;
  std::string volTbrpeakPath;
  std::string volSulmaxPath;
  std::string volSlopePath;
  std::string volClustersPath;
  double peakVolumeMl = 1.0;
  double top10Mean = 0.0;

  // Study & parameters
  int nFrames = 0;
  double timeSpanMin = 0.0;
  double sigTimeFromMin = 0.0;
  double tbrThreshold = 2.0;
  bool hasSulThreshold = false;
  double sulThreshold = 2.0;
  double deltaThreshold = 0.3;
  std::string maskMetric;
  int minClusterSize = 45;

  // Summary
  int nSignificant = 0;
  double btvMl = 0.0;
  int nRising = 0;
  int nFalling = 0;
  int nPlateau = 0;
  double btvRisingMl = 0.0;
  double btvFallingMl = 0.0;
  double btvPlateauMl = 0.0;
  bool hasTbrPeak = false;
  double tbrPeak = 0.0;
  bool hasSulPeak = false;
  double sulPeak = 0.0;
  bool hasTbrMax = false;
  double tbrMax = 0.0;
  bool hasPeakTime = false;
  double peakTimeMin = 0.0;
  bool hasPeakLps = false;
  double peakLps[3] = {0.0, 0.0, 0.0};
  std::string dominantClass;

  std::vector<double> timePointsMin;
  std::vector<double> bgSulMean;
  std::vector<DynPetMapMeta> maps;
  std::vector<DynPetCluster> clusters;
  std::vector<DynPetCard> cards;

  // Интерактивное состояние (всё учитывается в overlaySignature()!)
  int selectedCluster = 0;
  bool compareAll = false;
  int chartMode = 0;       // 0=TBR (анализ), 1=Вся кривая (болюс), 2=SUL(t)
  bool showPeakCurve = true;
  bool showSlopeFit = true;
  bool showBgCurve = true;
  bool voxelMode = false;     // true = акцент на кривой вокселя под 3D-курсором
  bool showThresholds = true; // секция живых порогов кластеров
  bool showClassMask[3] = {true, true, true};  // [0]=Тип III вымывание, [1]=Тип II плато, [2]=Тип I рост
  pet::dynpet::Thresholds thr;
  pet::dynpet::Thresholds defaultThr;
  pet::dynpet::LiveVolumes liveVols;
  bool liveVolumesLoaded = false;
  pet::dynpet::VoxelTac cursorVoxel;
  bool hasLastSampledLps = false;
  double lastSampledLps[3] = {0.0, 0.0, 0.0};
  int recomputeGen = 0;
  int scrollY = 0;
  int maxScroll = 0;
  int hoverX = -1;
  int hoverY = -1;
  std::wstring copiedToast;

  RECT panelRect{0, 0, 0, 0};
  RECT plotRect{0, 0, 0, 0};
  RECT miniPlotRect{0, 0, 0, 0};
  RECT scrollRect{0, 0, 0, 0};
  std::vector<DynPetHit> hits;
};

inline void readDoubleArray(const mrs_ui::JsonVal* arr, std::vector<double>& out) {
  out.clear();
  if (!arr || arr->kind != mrs_ui::JsonVal::Arr) return;
  out.reserve(arr->arr.size());
  for (const auto& v : arr->arr) out.push_back(v.kind == mrs_ui::JsonVal::Num ? v.num : 0.0);
}

inline bool loadDynPetViewJson(const std::string& path, DynPetViewState& st) {
  st = DynPetViewState{};
  std::ifstream in(mrs_ui::moduleViewPathFromUtf8(path), std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  if (text.empty()) return false;

  mrs_ui::JsonParser parser{text, 0};
  mrs_ui::JsonVal root;
  if (!parser.parseValue(root) || root.kind != mrs_ui::JsonVal::Obj) return false;

  st.jsonPath = path;
  st.mode = root.asStr("mode", "dynamic");
  st.quantification = root.asStr("quantification", "sul");
  st.activityUnits = root.asStr("activity_units", "SUL");
  st.baseFolder = root.asStr("base_folder", "");
  st.anatomySeriesUid = root.asStr("anatomy_series_uid", "");
  st.anatomyFolder = root.asStr("anatomy_folder", "");
  st.anatomyDescription = root.asStr("anatomy_description", "");
  if (const mrs_ui::JsonVal* ps = root.get("selected_pet_series"); ps && ps->kind == mrs_ui::JsonVal::Arr) {
    for (const auto& it : ps->arr) {
      if (it.kind == mrs_ui::JsonVal::Str && !it.str.empty()) st.selectedPetSeries.push_back(it.str);
    }
  }
  if (const mrs_ui::JsonVal* vj = root.get("volumes"); vj && vj->kind == mrs_ui::JsonVal::Obj) {
    st.volTbr4dPath = vj->asStr("tbr_4d", "");
    st.volBrainMaskPath = vj->asStr("brain_mask", "");
    st.volTbrmaxPath = vj->asStr("map_tbrmax", "");
    st.volTbrpeakPath = vj->asStr("map_tbrpeak", "");
    st.volSulmaxPath = vj->asStr("map_sulmax", "");
    st.volSlopePath = vj->asStr("map_slope", "");
    st.volClustersPath = vj->asStr("mask_clusters", "");
  }
  st.htmlReportPath = root.asStr("html_report_path", "");
  st.reportText = root.asStr("report_text", "");

  if (const mrs_ui::JsonVal* sj = root.get("study"); sj && sj->kind == mrs_ui::JsonVal::Obj) {
    st.nFrames = static_cast<int>(sj->asNum("n_frames", 0.0));
    st.timeSpanMin = sj->asNum("time_span_min", 0.0);
    st.sigTimeFromMin = sj->asNum("sig_time_from_min", 0.0);
  }
  if (const mrs_ui::JsonVal* pj = root.get("parameters"); pj && pj->kind == mrs_ui::JsonVal::Obj) {
    st.tbrThreshold = pj->asNum("tbr_threshold", 2.0);
    st.hasSulThreshold = pj->hasNum("sul_threshold");
    st.sulThreshold = pj->asNum("sul_threshold", 2.0);
    st.deltaThreshold = pj->asNum("tbr_delta_threshold", 0.3);
    st.maskMetric = pj->asStr("mask_metric", "peak");
    st.minClusterSize = static_cast<int>(pj->asNum("min_cluster_size", 45.0));
    st.peakVolumeMl = pj->asNum("peak_volume_ml", 1.0);
  }
  st.thr.tbrThreshold = st.tbrThreshold;
  st.thr.sulThreshold = st.hasSulThreshold ? st.sulThreshold : 0.0;
  st.thr.deltaTbr = st.deltaThreshold;
  st.thr.minClusterSize = st.minClusterSize;
  st.thr.sigTimeFrom = st.sigTimeFromMin;
  st.thr.maskMetric = (st.maskMetric == "voxel") ? 1 : 0;
  st.thr.curveMetric = 0;
  st.defaultThr = st.thr;
  if (const mrs_ui::JsonVal* sum = root.get("summary"); sum && sum->kind == mrs_ui::JsonVal::Obj) {
    st.nSignificant = static_cast<int>(sum->asNum("n_significant_voxels", 0.0));
    st.btvMl = sum->asNum("btv_ml", 0.0);
    st.nRising = static_cast<int>(sum->asNum("n_rising", 0.0));
    st.nFalling = static_cast<int>(sum->asNum("n_falling", 0.0));
    st.nPlateau = static_cast<int>(sum->asNum("n_plateau", 0.0));
    st.btvRisingMl = sum->asNum("btv_rising_ml", 0.0);
    st.btvFallingMl = sum->asNum("btv_falling_ml", 0.0);
    st.btvPlateauMl = sum->asNum("btv_plateau_ml", 0.0);
    st.hasTbrPeak = sum->hasNum("tbr_peak");
    st.tbrPeak = sum->asNum("tbr_peak", 0.0);
    st.hasSulPeak = sum->hasNum("sul_peak");
    st.sulPeak = sum->asNum("sul_peak", 0.0);
    st.hasTbrMax = sum->hasNum("tbr_max");
    st.tbrMax = sum->asNum("tbr_max", 0.0);
    st.top10Mean = sum->asNum("top10_mean", 0.0);
    st.hasPeakTime = sum->hasNum("peak_time_min");
    st.peakTimeMin = sum->asNum("peak_time_min", 0.0);
    st.dominantClass = sum->asStr("dominant_class", "none");
    if (const mrs_ui::JsonVal* pl = sum->get("peak_lps");
        pl && pl->kind == mrs_ui::JsonVal::Arr && pl->arr.size() >= 3) {
      st.hasPeakLps = true;
      for (int k = 0; k < 3; ++k) st.peakLps[k] = pl->arr[static_cast<std::size_t>(k)].num;
    }
  }

  readDoubleArray(root.get("time_points_min"), st.timePointsMin);
  readDoubleArray(root.get("bg_sul_mean"), st.bgSulMean);

  if (const mrs_ui::JsonVal* mArr = root.get("maps"); mArr && mArr->kind == mrs_ui::JsonVal::Arr) {
    for (const auto& mj : mArr->arr) {
      if (mj.kind != mrs_ui::JsonVal::Obj) continue;
      DynPetMapMeta m;
      m.key = mj.asStr("key");
      m.label = mj.asStr("label");
      m.file = mj.asStr("file");
      m.unit = mj.asStr("unit");
      if (!m.key.empty()) st.maps.push_back(std::move(m));
    }
  }

  if (const mrs_ui::JsonVal* cArr = root.get("clusters"); cArr && cArr->kind == mrs_ui::JsonVal::Arr) {
    for (const auto& cj : cArr->arr) {
      if (cj.kind != mrs_ui::JsonVal::Obj) continue;
      DynPetCluster c;
      c.id = cj.asStr("id", "C1");
      c.label = cj.asStr("label", c.id);
      c.classId = static_cast<int>(cj.asNum("class_id", 0.0));
      c.curveClass = cj.asStr("curve_class", "none");
      c.classShort = cj.asStr("class_short", "");
      c.classType = cj.asStr("class_type", "");
      c.color = mrs_ui::parseHexColor(cj.asStr("color"), RGB(240, 100, 100));
      c.nVoxels = static_cast<int>(cj.asNum("n_voxels", 0.0));
      c.volumeMl = cj.asNum("volume_ml", 0.0);
      c.tbrMax = cj.asNum("tbr_max", 0.0);
      c.tbrPeak = cj.asNum("tbr_peak", 0.0);
      c.tbrMean = cj.asNum("tbr_mean", 0.0);
      c.sulMax = cj.asNum("sul_max", 0.0);
      c.ttpMin = cj.asNum("ttp_min", 0.0);
      c.slopeTbrPerMin = cj.asNum("slope_tbr_per_min", 0.0);
      c.slopePctPerH = cj.asNum("slope_pct_per_h", 0.0);
      c.deltaTbr = cj.asNum("delta_tbr", 0.0);
      c.slopeIntercept = cj.asNum("slope_intercept", 0.0);
      c.slopeStartMin = cj.asNum("slope_start_min", 0.0);
      c.slopeEndMin = cj.asNum("slope_end_min", 0.0);
      const mrs_ui::JsonVal* peakLpsJ = cj.get("peak_lps");
      const mrs_ui::JsonVal* cl = (peakLpsJ && peakLpsJ->kind == mrs_ui::JsonVal::Arr &&
                                   peakLpsJ->arr.size() >= 3)
                                      ? peakLpsJ
                                      : cj.get("center_lps");
      if (cl && cl->kind == mrs_ui::JsonVal::Arr && cl->arr.size() >= 3) {
        c.hasCenter = true;
        for (int k = 0; k < 3; ++k) c.centerLps[k] = cl->arr[static_cast<std::size_t>(k)].num;
      }
      readDoubleArray(cj.get("tac_tbr_mean"), c.tacTbrMean);
      readDoubleArray(cj.get("tac_tbr_max"), c.tacTbrMax);
      readDoubleArray(cj.get("tac_sul_mean"), c.tacSulMean);
      st.clusters.push_back(std::move(c));
    }
  }

  if (const mrs_ui::JsonVal* kArr = root.get("cards"); kArr && kArr->kind == mrs_ui::JsonVal::Arr) {
    for (const auto& kj : kArr->arr) {
      if (kj.kind != mrs_ui::JsonVal::Obj) continue;
      DynPetCard card;
      card.severity = kj.asStr("severity", "info");
      card.title = kj.asStr("title", "");
      card.body = kj.asStr("body", "");
      if (!card.title.empty() || !card.body.empty()) st.cards.push_back(std::move(card));
    }
  }

  st.loaded = true;
  return true;
}

inline bool loadLiveVolumes(DynPetViewState& st) {
  if (st.liveVolumesLoaded) return st.liveVols.canRecompute();
  st.liveVolumesLoaded = true;
  auto loadLps = [](const std::string& p, pet::NiftiVolume& out) {
    if (p.empty()) return false;
    std::string err;
    if (!pet::loadNiftiFile(p, out, err)) return false;
    pet::niftiAffineRasToLps(out);
    return true;
  };
  loadLps(st.volTbr4dPath, st.liveVols.tbr4d);
  loadLps(st.volBrainMaskPath, st.liveVols.brainMask);
  loadLps(st.volTbrmaxPath, st.liveVols.mapTbrmax);
  loadLps(st.volTbrpeakPath, st.liveVols.mapTbrpeak);
  loadLps(st.volSulmaxPath, st.liveVols.mapSulmax);
  loadLps(st.volSlopePath, st.liveVols.mapSlope);

  st.liveVols.timePointsMin = st.timePointsMin;
  st.liveVols.bgSulMean = st.bgSulMean;
  st.liveVols.hasSul = (st.quantification == "sul");
  st.liveVols.peakVolumeMl = st.peakVolumeMl > 0.05 ? st.peakVolumeMl : 1.0;
  st.liveVols.timeSpanMin = st.timeSpanMin > 1.0
                                ? st.timeSpanMin
                                : (!st.timePointsMin.empty()
                                       ? std::max(1.0, st.timePointsMin.back() - st.timePointsMin.front())
                                       : 40.0);
  st.liveVols.buildSphereKernel();
  return st.liveVols.canRecompute();
}

inline void applyRecomputeResult(DynPetViewState& st, const pet::dynpet::RecomputeResult& r) {
  if (!r.ok) return;
  st.tbrThreshold = st.thr.tbrThreshold;
  st.sulThreshold = st.thr.sulThreshold;
  st.deltaThreshold = st.thr.deltaTbr;
  st.minClusterSize = st.thr.minClusterSize;
  st.sigTimeFromMin = st.thr.sigTimeFrom;
  st.maskMetric = (st.thr.maskMetric == 1) ? "voxel" : "peak";

  st.nSignificant = r.nSignificant;
  st.btvMl = r.btvMl;
  st.nRising = r.nRising;
  st.nFalling = r.nFalling;
  st.nPlateau = r.nPlateau;
  st.btvRisingMl = r.btvRisingMl;
  st.btvFallingMl = r.btvFallingMl;
  st.btvPlateauMl = r.btvPlateauMl;
  st.hasTbrMax = r.nSignificant > 0;
  st.tbrMax = r.tbrMax;
  st.hasTbrPeak = r.nSignificant > 0;
  st.tbrPeak = r.tbrPeak;
  st.hasSulPeak = r.nSignificant > 0 && r.sulPeak > 0.0;
  st.sulPeak = r.sulPeak;
  st.top10Mean = r.top10Mean;
  st.hasPeakTime = r.hasPeakTime;
  st.peakTimeMin = r.peakTimeMin;
  st.hasPeakLps = r.hasPeakLps;
  for (int k = 0; k < 3; ++k) st.peakLps[k] = r.peakLps[k];
  st.dominantClass = r.dominantClass;

  st.clusters.clear();
  st.clusters.reserve(r.clusters.size());
  for (const auto& cr : r.clusters) {
    DynPetCluster c;
    c.id = cr.id;
    c.label = cr.label;
    c.classId = cr.classId;
    c.curveClass = cr.klass;
    c.classShort = cr.classShort;
    if (cr.classId == 2) {
      c.color = RGB(240, 100, 100);
      c.classType = "Тип III (вымывание)";
    } else if (cr.classId == 3) {
      c.color = RGB(245, 183, 71);
      c.classType = "Тип II (плато)";
    } else {
      c.color = RGB(92, 200, 255);
      c.classType = "Тип I (нарастание)";
    }
    c.nVoxels = cr.nVoxels;
    c.volumeMl = cr.volumeMl;
    c.tbrMax = cr.tbrMax;
    c.tbrPeak = cr.tbrPeak;
    c.tbrMean = cr.tbrMean;
    c.sulMax = cr.sulMax;
    c.ttpMin = cr.ttpMin;
    c.slopeTbrPerMin = cr.slopeTbrPerMin;
    c.slopePctPerH = cr.slopePctPerH;
    c.deltaTbr = cr.deltaTbr;
    c.slopeIntercept = cr.slopeIntercept;
    c.slopeStartMin = cr.slopeStartMin;
    c.slopeEndMin = cr.slopeEndMin;
    c.hasCenter = true;
    for (int k = 0; k < 3; ++k) c.centerLps[k] = cr.centerLps[k];
    c.tacTbrMean = cr.tacTbrMean;
    c.tacTbrMax = cr.tacTbrMax;
    c.tacSulMean = cr.tacSulMean;
    st.clusters.push_back(std::move(c));
  }
  if (st.selectedCluster >= static_cast<int>(st.clusters.size())) {
    st.selectedCluster = std::max(0, static_cast<int>(st.clusters.size()) - 1);
  }

  // Пересобираем клинические карточки и текст протокола под живые пороги
  st.cards.clear();
  char buf[512]{};
  if (st.nSignificant > 0) {
    const double pctFall = 100.0 * st.nFalling / std::max(1, st.nSignificant);
    const double pctPlat = 100.0 * st.nPlateau / std::max(1, st.nSignificant);
    const double pctRise = 100.0 * st.nRising / std::max(1, st.nSignificant);
    if (st.nFalling > 0 && (pctFall >= 25.0 || st.dominantClass == "falling")) {
      std::snprintf(buf, sizeof(buf),
                    "Вымывание занимает %.1f%% очага (%.2f см³). По критериям EANM/RANO для FET-ПЭТ "
                    "отрицательный наклон TAC характерен для высокозлокачественной глиальной ткани (WHO grade 3-4 / активный рецидив).",
                    pctFall, st.btvFallingMl);
      st.cards.push_back({"high", "Тип III — ранний пик и вымывание (washout)", buf});
    } else if (st.dominantClass == "plateau") {
      std::snprintf(buf, sizeof(buf),
                    "Плато составляет %.1f%% очага (%.2f см³; вымывание %.1f%%, рост %.1f%%). "
                    "Промежуточный кинетический профиль — требуется сопоставление с МРТ и клиникой.",
                    pctPlat, st.btvPlateauMl, pctFall, pctRise);
      st.cards.push_back({"moderate", "Тип II — плато (стабильное накопление)", buf});
    } else {
      std::snprintf(buf, sizeof(buf),
                    "Нарастание занимает %.1f%% очага (%.2f см³). Поздний подъём TAC чаще соответствует "
                    "низкозлокачественной глиоме или постлучевым изменениям.",
                    pctRise, st.btvRisingMl);
      st.cards.push_back({"low", "Тип I — постепенное нарастание", buf});
    }
    std::snprintf(buf, sizeof(buf),
                  "BTV = %.2f см³ (%d вокс.) · TBRpeak = %.2f · TBRmax = %.2f · Top10%% = %.2f. "
                  "Пороги: TBR > %.2f (%s), SUL > %.2f, ΔTBR > %.2f, мин. кластер %d вокс.",
                  st.btvMl, st.nSignificant, st.tbrPeak, st.tbrMax, st.top10Mean,
                  st.thr.tbrThreshold, st.thr.maskMetric == 0 ? "сфера 1 см³" : "воксель",
                  st.thr.sulThreshold, st.thr.deltaTbr, st.thr.minClusterSize);
    st.cards.push_back({"info", "Количественные показатели (PERCIST / EANM)", buf});
  } else {
    std::snprintf(buf, sizeof(buf),
                  "При порогах TBR > %.2f, SUL > %.2f, ΔTBR > %.2f (мин. кластер %d вокс.) "
                  "значимых кластеров не выявлено.",
                  st.thr.tbrThreshold, st.thr.sulThreshold, st.thr.deltaTbr, st.thr.minClusterSize);
    st.cards.push_back({"info", "Значимые очаги при данных порогах не выявлены", buf});
  }

  std::ostringstream rep;
  rep << "ДИНАМИЧЕСКАЯ ПЭТ ГОЛОВНОГО МОЗГА (DynPET / TBR-кинетика)\n"
      << "Пороги: TBR > " << st.thr.tbrThreshold << " (" << (st.thr.maskMetric == 0 ? "сфера 1 см³" : "воксель")
      << "), SUL > " << st.thr.sulThreshold << ", ΔTBR > " << st.thr.deltaTbr
      << ", с " << st.thr.sigTimeFrom << " мин, мин. кластер " << st.thr.minClusterSize << " вокс.\n"
      << "BTV: " << st.btvMl << " см³ (" << st.nSignificant << " вокс.) — "
      << "Вымывание: " << st.btvFallingMl << " см³, Плато: " << st.btvPlateauMl
      << " см³, Рост: " << st.btvRisingMl << " см³\n";
  if (st.nSignificant > 0) {
    rep << "TBRpeak = " << st.tbrPeak << ", TBRmax = " << st.tbrMax;
    if (st.hasSulPeak) rep << ", SULpeak = " << st.sulPeak;
    if (st.hasPeakTime) rep << ", TTP = " << st.peakTimeMin << " мин";
    rep << "\n";
  }
  st.reportText = rep.str();
  ++st.recomputeGen;
}

inline void drawPolyline(HDC dc, const std::vector<POINT>& pts, COLORREF color, int width, int style = PS_SOLID) {
  if (pts.size() < 2) return;
  HPEN pen = CreatePen(style, width, color);
  HGDIOBJ oldP = SelectObject(dc, pen);
  MoveToEx(dc, pts[0].x, pts[0].y, nullptr);
  for (std::size_t i = 1; i < pts.size(); ++i) {
    LineTo(dc, pts[i].x, pts[i].y);
  }
  SelectObject(dc, oldP);
  DeleteObject(pen);
}

inline COLORREF severityColor(const std::string& sev) {
  if (sev == "high") return RGB(240, 100, 100);
  if (sev == "moderate") return RGB(245, 183, 71);
  if (sev == "low") return RGB(92, 200, 255);
  return RGB(56, 189, 248);
}

inline void drawTacPlot(
    HDC dc,
    const DynPetViewState& dv,
    const RECT& box,
    bool miniOverview,
    HFONT fSmall,
    HFONT fTiny) {
  // Фон графика
  HBRUSH bg = CreateSolidBrush(RGB(10, 14, 22));
  FillRect(dc, &box, bg);
  DeleteObject(bg);
  HPEN brd = CreatePen(PS_SOLID, 1, ui_tokens::kBorderHairline);
  HGDIOBJ oldP = SelectObject(dc, brd);
  HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Rectangle(dc, box.left, box.top, box.right, box.bottom);
  SelectObject(dc, oldB);
  SelectObject(dc, oldP);
  DeleteObject(brd);

  if (dv.timePointsMin.size() < 2) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(130, 146, 170));
    HGDIOBJ oldF = SelectObject(dc, fSmall);
    RECT r = box;
    DrawTextW(dc, L"Нет временной кривой (TAC)", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldF);
    return;
  }

  const int padL = miniOverview ? 28 : 40;
  const int padR = 12;
  const int padT = miniOverview ? 6 : 22;
  const int padB = miniOverview ? 14 : 22;
  const int pw = std::max(20, static_cast<int>(box.right - box.left) - padL - padR);
  const int ph = std::max(20, static_cast<int>(box.bottom - box.top) - padT - padB);
  const int ox = box.left + padL;
  const int oy = box.top + padT;

  const bool useSul = (!miniOverview && dv.chartMode == 2);
  const double tMinAll = dv.timePointsMin.front();
  const double tMaxAll = std::max(tMinAll + 1.0, dv.timePointsMin.back());
  const bool clipBolus = (!miniOverview && dv.chartMode == 0 && dv.sigTimeFromMin > tMinAll + 0.5 &&
                          dv.sigTimeFromMin < tMaxAll - 2.0);
  const double tMin = clipBolus ? dv.sigTimeFromMin : tMinAll;
  const double tMax = tMaxAll;

  // Определяем диапазон Y
  double yMin = 0.0;
  double yMax = useSul ? 2.5 : std::max(2.5, dv.tbrThreshold + 0.6);
  auto extendRange = [&](const std::vector<double>& arr) {
    for (std::size_t i = 0; i < arr.size() && i < dv.timePointsMin.size(); ++i) {
      if (dv.timePointsMin[i] < tMin) continue;
      if (arr[i] > yMax) yMax = arr[i];
    }
  };
  if (dv.compareAll && !miniOverview) {
    for (const auto& c : dv.clusters) {
      extendRange(useSul && !c.tacSulMean.empty() ? c.tacSulMean : c.tacTbrMean);
    }
  } else if (!dv.clusters.empty()) {
    const int ci = std::clamp(dv.selectedCluster, 0, static_cast<int>(dv.clusters.size()) - 1);
    const auto& c = dv.clusters[static_cast<std::size_t>(ci)];
    extendRange(useSul && !c.tacSulMean.empty() ? c.tacSulMean : c.tacTbrMean);
    if (!useSul && dv.showPeakCurve && !miniOverview) extendRange(c.tacTbrMax);
  }
  if (dv.cursorVoxel.valid) {
    extendRange(useSul && !dv.cursorVoxel.tacSul.empty() ? dv.cursorVoxel.tacSul : dv.cursorVoxel.tacTbr);
    if (!useSul && dv.showPeakCurve && !miniOverview) extendRange(dv.cursorVoxel.tacPeak);
  }
  if (useSul && dv.showBgCurve) extendRange(dv.bgSulMean);
  yMax = std::ceil(yMax * 1.15 * 2.0) / 2.0;
  if (yMax < 1.0) yMax = 1.0;

  auto tx = [&](double t) -> int {
    const double u = std::clamp((t - tMin) / std::max(1e-6, tMax - tMin), 0.0, 1.0);
    return ox + static_cast<int>(std::lround(u * pw));
  };
  auto ty = [&](double y) -> int {
    const double u = std::clamp((y - yMin) / std::max(1e-6, yMax - yMin), 0.0, 1.0);
    return oy + ph - static_cast<int>(std::lround(u * ph));
  };

  // Затенение болюсной фазы (0 .. sigTimeFromMin) на полной кривой
  if (dv.sigTimeFromMin > tMin + 0.1 && dv.sigTimeFromMin < tMax) {
    RECT bolusR{ox, oy, tx(dv.sigTimeFromMin), oy + ph};
    HBRUSH bb = CreateSolidBrush(RGB(22, 30, 46));
    FillRect(dc, &bolusR, bb);
    DeleteObject(bb);
  }

  // Сетка
  HPEN gridPen = CreatePen(PS_DOT, 1, RGB(26, 36, 54));
  HGDIOBJ oldGridP = SelectObject(dc, gridPen);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(120, 138, 166));
  HGDIOBJ oldF = SelectObject(dc, fTiny);

  const int yTicks = miniOverview ? 2 : 4;
  for (int i = 0; i <= yTicks; ++i) {
    const double v = yMin + (yMax - yMin) * (static_cast<double>(i) / yTicks);
    const int py = ty(v);
    MoveToEx(dc, ox, py, nullptr);
    LineTo(dc, ox + pw, py);
    wchar_t lb[16];
    std::swprintf(lb, 16, L"%.1f", v);
    RECT lr{box.left + 2, py - 7, ox - 4, py + 7};
    DrawTextW(dc, lb, -1, &lr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
  }
  const int xTicks = miniOverview ? 3 : 5;
  for (int i = 0; i <= xTicks; ++i) {
    const double t = tMin + (tMax - tMin) * (static_cast<double>(i) / xTicks);
    const int px = tx(t);
    MoveToEx(dc, px, oy, nullptr);
    LineTo(dc, px, oy + ph);
    wchar_t lb[20];
    std::swprintf(lb, 20, i == xTicks ? L"%.0f м" : L"%.0f", t);
    RECT lr{px - 18, oy + ph + 2, px + 18, box.bottom - 1};
    DrawTextW(dc, lb, -1, &lr, DT_CENTER | DT_TOP | DT_SINGLELINE);
  }
  SelectObject(dc, oldGridP);
  DeleteObject(gridPen);

  // Горизонтальная линия порога TBR
  if (!useSul && dv.tbrThreshold > yMin && dv.tbrThreshold < yMax) {
    const int py = ty(dv.tbrThreshold);
    HPEN thrPen = CreatePen(PS_DOT, 1, RGB(148, 163, 184));
    HGDIOBJ op = SelectObject(dc, thrPen);
    MoveToEx(dc, ox, py, nullptr);
    LineTo(dc, ox + pw, py);
    SelectObject(dc, op);
    DeleteObject(thrPen);
    if (!miniOverview) {
      wchar_t tb[32];
      std::swprintf(tb, 32, L"TBR %.1f", dv.tbrThreshold);
      SetTextColor(dc, RGB(148, 163, 184));
      RECT tr{ox + pw - 56, py - 14, ox + pw - 2, py - 1};
      DrawTextW(dc, tb, -1, &tr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
  }

  // Линия фона (SULmean в режиме SUL или TBR=1.0 в режиме TBR)
  if (dv.showBgCurve) {
    if (useSul && dv.bgSulMean.size() == dv.timePointsMin.size()) {
      std::vector<POINT> pts;
      for (std::size_t i = 0; i < dv.timePointsMin.size(); ++i) {
        if (dv.timePointsMin[i] < tMin) continue;
        pts.push_back(POINT{tx(dv.timePointsMin[i]), ty(dv.bgSulMean[i])});
      }
      drawPolyline(dc, pts, RGB(110, 128, 155), 1, PS_DOT);
    } else if (!useSul && 1.0 > yMin && 1.0 < yMax) {
      const int py = ty(1.0);
      HPEN bgPen = CreatePen(PS_DOT, 1, RGB(88, 108, 136));
      HGDIOBJ op = SelectObject(dc, bgPen);
      MoveToEx(dc, ox, py, nullptr);
      LineTo(dc, ox + pw, py);
      SelectObject(dc, op);
      DeleteObject(bgPen);
    }
  }

  // Рисуем кривые кластеров
  auto buildPts = [&](const std::vector<double>& ys) {
    std::vector<POINT> pts;
    for (std::size_t i = 0; i < ys.size() && i < dv.timePointsMin.size(); ++i) {
      if (dv.timePointsMin[i] < tMin) continue;
      pts.push_back(POINT{tx(dv.timePointsMin[i]), ty(ys[i])});
    }
    return pts;
  };

  if (dv.compareAll && !miniOverview) {
    for (std::size_t ci = 0; ci < dv.clusters.size(); ++ci) {
      const auto& c = dv.clusters[ci];
      const auto& ys = (useSul && !c.tacSulMean.empty()) ? c.tacSulMean : c.tacTbrMean;
      drawPolyline(dc, buildPts(ys), c.color, (static_cast<int>(ci) == dv.selectedCluster) ? 2 : 1);
    }
  } else if (!dv.clusters.empty()) {
    const int ci = std::clamp(dv.selectedCluster, 0, static_cast<int>(dv.clusters.size()) - 1);
    const auto& c = dv.clusters[static_cast<std::size_t>(ci)];
    if (!useSul && dv.showPeakCurve && !miniOverview && !c.tacTbrMax.empty()) {
      drawPolyline(dc, buildPts(c.tacTbrMax), RGB(255, 198, 112), 1, PS_DOT);
    }
    const auto& ys = (useSul && !c.tacSulMean.empty()) ? c.tacSulMean : c.tacTbrMean;
    drawPolyline(dc, buildPts(ys), c.color, miniOverview ? 1 : 2);

    // Линия линейного наклона (регрессия) и маркер TTP
    if (!useSul && !miniOverview && dv.showSlopeFit && c.slopeEndMin > c.slopeStartMin) {
      const double t0 = std::max(tMin, c.slopeStartMin);
      const double t1 = std::min(tMax, c.slopeEndMin);
      if (t1 > t0) {
        const double y0 = c.slopeTbrPerMin * t0 + c.slopeIntercept;
        const double y1 = c.slopeTbrPerMin * t1 + c.slopeIntercept;
        std::vector<POINT> fitPts = {POINT{tx(t0), ty(y0)}, POINT{tx(t1), ty(y1)}};
        drawPolyline(dc, fitPts, RGB(226, 232, 240), 1, PS_DOT);
      }
    }
    if (!miniOverview && c.ttpMin >= tMin && c.ttpMin <= tMax) {
      const int px = tx(c.ttpMin);
      HPEN ttpPen = CreatePen(PS_DOT, 1, RGB(56, 189, 248));
      HGDIOBJ op = SelectObject(dc, ttpPen);
      MoveToEx(dc, px, oy, nullptr);
      LineTo(dc, px, oy + ph);
      SelectObject(dc, op);
      DeleteObject(ttpPen);
      wchar_t tb[32];
      std::swprintf(tb, 32, L"TTP %.0fм", c.ttpMin);
      SetTextColor(dc, RGB(56, 189, 248));
      RECT tr{std::max<int>(ox, px - 28), oy + 2, std::min<int>(ox + pw, px + 34), oy + 15};
      DrawTextW(dc, tb, -1, &tr, DT_CENTER | DT_TOP | DT_SINGLELINE);
    }
  }

  // Живая кривая вокселя под 3D-курсором (выбор любого вокселя на срезе)
  if (dv.cursorVoxel.valid) {
    const auto& vCurve = (useSul && !dv.cursorVoxel.tacSul.empty()) ? dv.cursorVoxel.tacSul : dv.cursorVoxel.tacTbr;
    if (!vCurve.empty()) {
      const COLORREF vCol = RGB(56, 189, 248);
      drawPolyline(dc, buildPts(vCurve), vCol, miniOverview ? 1 : 2, PS_SOLID);
      if (!useSul && !miniOverview && dv.showPeakCurve && !dv.cursorVoxel.tacPeak.empty()) {
        drawPolyline(dc, buildPts(dv.cursorVoxel.tacPeak), RGB(125, 211, 252), 1, PS_DOT);
      }
      if (!miniOverview && dv.showSlopeFit && (dv.voxelMode || dv.clusters.empty()) &&
          dv.cursorVoxel.slopeEndMin > dv.cursorVoxel.slopeStartMin) {
        const double t0 = std::max(tMin, dv.cursorVoxel.slopeStartMin);
        const double t1 = std::min(tMax, dv.cursorVoxel.slopeEndMin);
        if (t1 > t0) {
          const double y0 = dv.cursorVoxel.slope * t0 + dv.cursorVoxel.slopeIntercept;
          const double y1 = dv.cursorVoxel.slope * t1 + dv.cursorVoxel.slopeIntercept;
          drawPolyline(dc, {POINT{tx(t0), ty(y0)}, POINT{tx(t1), ty(y1)}}, RGB(226, 232, 240), 1, PS_DOT);
        }
      }
    }
  }

  // Легенда сверху основного графика
  if (!miniOverview) {
    int lx = ox + 2;
    const int ly = box.top + 4;
    auto drawLegItem = [&](COLORREF col, const wchar_t* text) {
      RECT sw{lx, ly + 4, lx + 10, ly + 8};
      HBRUSH b = CreateSolidBrush(col);
      FillRect(dc, &sw, b);
      DeleteObject(b);
      SetTextColor(dc, RGB(188, 202, 224));
      RECT tr{lx + 13, ly, lx + 115, ly + 15};
      DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
      SIZE sz{};
      GetTextExtentPoint32W(dc, text, static_cast<int>(std::wcslen(text)), &sz);
      lx += 20 + sz.cx;
    };
    if (dv.compareAll) {
      drawLegItem(RGB(240, 100, 100), L"Тип III");
      drawLegItem(RGB(245, 183, 71), L"Тип II");
      drawLegItem(RGB(92, 200, 255), L"Тип I");
    } else if (!dv.clusters.empty()) {
      const int ci = std::clamp(dv.selectedCluster, 0, static_cast<int>(dv.clusters.size()) - 1);
      drawLegItem(dv.clusters[static_cast<std::size_t>(ci)].color, useSul ? L"SUL ср." : L"TBR ср.");
      if (!useSul && dv.showPeakCurve) drawLegItem(RGB(255, 198, 112), L"Пик вокс.");
      if (!useSul && dv.showSlopeFit) drawLegItem(RGB(226, 232, 240), L"Наклон");
    }
    if (dv.cursorVoxel.valid) drawLegItem(RGB(56, 189, 248), L"Воксель");
    if (dv.showBgCurve) drawLegItem(RGB(110, 128, 155), L"Фон");
  } else {
    SetTextColor(dc, RGB(130, 146, 170));
    RECT tr{ox + 4, box.top + 3, ox + 150, box.top + 16};
    DrawTextW(dc, L"Вся кривая (с болюсом)", -1, &tr, DT_LEFT | DT_TOP | DT_SINGLELINE);
  }

  // Интерактивное наведение (crosshair + readout)
  if (!miniOverview && dv.hoverX >= ox && dv.hoverX <= ox + pw &&
      dv.hoverY >= oy && dv.hoverY <= oy + ph) {
    const double frac = static_cast<double>(dv.hoverX - ox) / std::max(1, pw);
    const double tHover = tMin + frac * (tMax - tMin);
    std::size_t bestIdx = 0;
    double bestDist = 1e18;
    for (std::size_t i = 0; i < dv.timePointsMin.size(); ++i) {
      const double d = std::fabs(dv.timePointsMin[i] - tHover);
      if (d < bestDist) { bestDist = d; bestIdx = i; }
    }
    const int hx = tx(dv.timePointsMin[bestIdx]);
    HPEN hPen = CreatePen(PS_SOLID, 1, RGB(148, 163, 184));
    HGDIOBJ op = SelectObject(dc, hPen);
    MoveToEx(dc, hx, oy, nullptr);
    LineTo(dc, hx, oy + ph);
    SelectObject(dc, op);
    DeleteObject(hPen);

    wchar_t info[192]{};
    const double vBg = bestIdx < dv.bgSulMean.size() ? dv.bgSulMean[bestIdx] : 0.0;
    if (dv.cursorVoxel.valid) {
      const auto& vCurve = (useSul && !dv.cursorVoxel.tacSul.empty()) ? dv.cursorVoxel.tacSul : dv.cursorVoxel.tacTbr;
      const double vv = bestIdx < vCurve.size() ? vCurve[bestIdx] : 0.0;
      const double vp = bestIdx < dv.cursorVoxel.tacPeak.size() ? dv.cursorVoxel.tacPeak[bestIdx] : 0.0;
      if (useSul) {
        if (bestIdx < dv.bgSulMean.size()) {
          std::swprintf(info, 192, L"t=%.1f м · Вокс. SUL=%.2f · Фон=%.2f",
                        dv.timePointsMin[bestIdx], vv, vBg);
        } else {
          std::swprintf(info, 192, L"t=%.1f м · Вокс. SUL=%.2f",
                        dv.timePointsMin[bestIdx], vv);
        }
      } else {
        std::swprintf(info, 192, L"t=%.1f м · Вокс. TBR=%.2f · Сф.1см³=%.2f",
                      dv.timePointsMin[bestIdx], vv, vp);
      }
    } else if (!dv.clusters.empty()) {
      const int ci = std::clamp(dv.selectedCluster, 0, static_cast<int>(dv.clusters.size()) - 1);
      const auto& c = dv.clusters[static_cast<std::size_t>(ci)];
      const double vMean = (useSul && bestIdx < c.tacSulMean.size())
                               ? c.tacSulMean[bestIdx]
                               : (bestIdx < c.tacTbrMean.size() ? c.tacTbrMean[bestIdx] : 0.0);
      const double vPeak = bestIdx < c.tacTbrMax.size() ? c.tacTbrMax[bestIdx] : 0.0;
      if (useSul) {
        std::swprintf(info, 192, L"t=%.1f м · Кл. C%d ср.=%.2f · Фон=%.2f",
                      dv.timePointsMin[bestIdx], ci + 1, vMean, vBg);
      } else {
        std::swprintf(info, 192, L"t=%.1f м · Кл. C%d ср.=%.2f · Пик=%.2f",
                      dv.timePointsMin[bestIdx], ci + 1, vMean, vPeak);
      }
    } else {
      std::swprintf(info, 192, L"t=%.1f мин", dv.timePointsMin[bestIdx]);
    }
    RECT pill{ox + 4, oy + ph - 20, std::min<int>(ox + pw - 4, ox + 305), oy + ph - 3};
    HBRUSH pb = CreateSolidBrush(ui_tokens::kSurfaceElevated);
    FillRect(dc, &pill, pb);
    DeleteObject(pb);
    SetTextColor(dc, RGB(230, 238, 250));
    RECT pt{pill.left + 6, pill.top, pill.right - 4, pill.bottom};
    DrawTextW(dc, info, -1, &pt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  }

  SelectObject(dc, oldF);
}

}  // namespace dynpet_ui
