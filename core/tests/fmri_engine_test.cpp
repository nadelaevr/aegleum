// Тесты нативного движка фМРТ (fmri_view.v1): разбор JSON, живые пороги,
// 6-связные компоненты, LI = (L-R)/(L+R), проба AAL/BA, атлас контур/заливка,
// сохранение в maps/.
#include "fmri_engine.hpp"
#include "nifti.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using pet::fmri::Thresholds;

static int g_fail = 0;
static void expect(bool ok, const std::string& what) {
  if (!ok) {
    ++g_fail;
    std::cerr << "FAIL: " << what << "\n";
  }
}

static constexpr int NX = 20, NY = 8, NZ = 8;

static std::size_t at(int i, int j, int k) {
  return (static_cast<std::size_t>(k) * NY + static_cast<std::size_t>(j)) * NX + static_cast<std::size_t>(i);
}

// RAS-объём: i растёт вдоль +RAS x (вправо), origin x = -10 => i < 10 слева.
static pet::NiftiVolume makeVol(const std::vector<float>& vals) {
  pet::NiftiVolume v;
  v.dim[0] = NX; v.dim[1] = NY; v.dim[2] = NZ;
  v.frames = 1;
  v.spacing[0] = v.spacing[1] = v.spacing[2] = 1.0f;
  v.origin[0] = -10.0f; v.origin[1] = 0.0f; v.origin[2] = 0.0f;
  v.values = vals;
  v.minValue = 0.0f; v.maxValue = 10.0f;
  return v;
}

static void writeJson(const fs::path& p, const std::string& s) {
  fs::create_directories(p.parent_path());
  std::ofstream o(p, std::ios::binary);
  o << s;
}


static pet::fmri::Cluster mkCluster(int id, double peakZ, int vox, double lpsX, const std::string& aal, const std::string& ba) {
  pet::fmri::Cluster c;
  c.id = id;
  c.peakZ = peakZ;
  c.voxels = vox;
  c.peakLps[0] = lpsX;
  c.aal = aal;
  c.ba = ba;
  return c;
}

static void testProtocol() {
  using namespace pet::fmri;
  expect(aalToRussian("Precentral_L") == "прецентральная извилина", "aal precentral");
  expect(aalToRussian("Postcentral_R") == "постцентральная извилина", "aal postcentral");
  expect(aalToRussian("Supp_Motor_Area_L") == "дополнительная моторная кора (SMA)", "aal sma");
  expect(aalToRussian("Frontal_Inf_Tri_L") == "нижняя лобная извилина, треугольная часть", "aal tri");
  expect(aalToRussian("Temporal_Sup_L") == "верхняя височная извилина", "aal tsup");
  expect(aalToRussian("Temporal_Mid_R") == "средняя височная извилина", "aal tmid");
  expect(aalToRussian("Angular_L") == "угловая извилина", "aal angular");
  expect(aalToRussian("Calcarine_L") == "шпорная борозда", "aal calcarine");
  expect(aalToRussian("UnknownLabel_L") == "UnknownLabel", "aal fallback strips side");

  Contrast hand; hand.paradigm = "lmhand"; hand.contrast = "motor"; hand.side = "L"; hand.title = "Мотор: левая кисть";
  hand.defaults.cluster = 10;
  Contrast foot; foot.paradigm = "lmfoot"; foot.contrast = "motor"; foot.side = "L"; foot.title = "Мотор: левая стопа";
  foot.defaults.cluster = 10;
  Contrast broca; broca.paradigm = "verbs_12x25"; broca.contrast = "broca"; broca.title = "Брока";
  broca.defaults.cluster = 10;
  Contrast wern; wern.paradigm = "words_12x25"; wern.contrast = "words_gt_tones"; wern.title = "Вернике";
  wern.defaults.cluster = 10;
  Contrast empty; empty.paradigm = "visual"; empty.contrast = "visual"; empty.title = "Зрительная";
  empty.defaults.cluster = 10;

  Thresholds thHand = hand.defaults; thHand.tThr = 5.0;
  Thresholds thFoot = foot.defaults; thFoot.pUnc = 0.01;
  Thresholds thBroca = broca.defaults; thBroca.pUnc = 0.001;
  Thresholds thWern = wern.defaults; thWern.pUnc = 0.001;
  Thresholds thEmpty = empty.defaults; thEmpty.pUnc = 0.05;

  Evaluation evHand; evHand.ok = true;
  // LPS +X = left. Main left precentral, SMA left, weaker right postcentral.
  evHand.clusters.push_back(mkCluster(1, 7.0, 120, 40.0, "Precentral_L", "BA6"));
  evHand.clusters.push_back(mkCluster(2, 6.0, 40, 8.0, "Supp_Motor_Area_L", "BA6"));
  evHand.clusters.push_back(mkCluster(3, 5.5, 30, -42.0, "Postcentral_R", "BA4"));

  Evaluation evFoot; evFoot.ok = true;
  evFoot.clusters.push_back(mkCluster(1, 4.2, 12, -10.0, "Postcentral_R", "BA3"));

  Evaluation evBroca; evBroca.ok = true;
  evBroca.clusters.push_back(mkCluster(1, 6.5, 80, 48.0, "Frontal_Inf_Tri_L", "BA45"));
  evBroca.laterality.hasWhole = true; evBroca.laterality.whole = 0.8;

  Evaluation evWern; evWern.ok = true;
  evWern.clusters.push_back(mkCluster(1, 6.0, 90, 55.0, "Temporal_Sup_L", "BA22"));
  evWern.clusters.push_back(mkCluster(2, 5.0, 50, 50.0, "Temporal_Mid_L", "BA21"));
  evWern.clusters.push_back(mkCluster(3, 4.5, 30, 45.0, "Angular_L", "BA39"));

  Evaluation evEmpty; evEmpty.ok = true;

  std::vector<ReportContrast> items = {
      {&hand, thHand, &evHand}, {&foot, thFoot, &evFoot}, {&broca, thBroca, &evBroca},
      {&wern, thWern, &evWern}, {&empty, thEmpty, &evEmpty}};
  const std::string text = generateFmriClinicalReport(items, true, true);
  std::cout << "----- protocol -----\n" << text << "--------------------\n";
  expect(text.find("Кисть / стопа — блочный мотор") != std::string::npos, "motor line grouped");
  expect(text.find("Брока — генерация глаголов") != std::string::npos, "broca line");
  expect(text.find("Вернике — предложения против тонов") != std::string::npos, "wernicke line");
  expect(text.find("Зрительная — блочная зрительная стимуляция") != std::string::npos, "visual line present because contrast exists");
  expect(text.find("Фонемы —") == std::string::npos, "phonemes absent");
  expect(text.find("кисть t≥5") != std::string::npos, "hand threshold");
  expect(text.find("стопа p<0,01") != std::string::npos, "foot threshold");
  expect(text.find("Брока и Вернике p<0,001") != std::string::npos, "grouped thresholds: " + text);
  expect(text.find("Подписи извилин и зон Бродмана — атласы AAL и Brodmann.") != std::string::npos, "atlas line");
  expect(text.find("Кисть (левая).") != std::string::npos, "hand title");
  expect(text.find("прецентральная извилина") != std::string::npos, "russian gyrus");
  expect(text.find("есть SMA") != std::string::npos, "sma note");
  expect(text.find("Активация двусторонняя, сильнее слева") != std::string::npos, "bilateral stronger left (LPS +X)");
  expect(text.find("Стопа (левая).") != std::string::npos, "foot title");
  expect(text.find("справа") != std::string::npos, "foot right hemisphere");
  expect(text.find("BA3") != std::string::npos, "foot BA3");
  expect(text.find("Зона Брока.") != std::string::npos, "broca title");
  expect(text.find("нижняя лобная извилина, треугольная часть") != std::string::npos, "broca gyrus");
  expect(text.find("BA45") != std::string::npos, "broca BA45");
  expect(text.find("Типичная зона Брока.") != std::string::npos, "typical broca");
  expect(text.find("Зона Вернике, предложения > тоны.") != std::string::npos, "wernicke title");
  expect(text.find("Слева:") != std::string::npos, "wernicke left");
  expect(text.find("угловая извилина") != std::string::npos, "angular");
  expect(text.find("Зрительная кора. Значимых кластеров активации при заданном пороге не выявлено.") != std::string::npos,
         "empty fallback");

  // Right-sided peak must be reported as right: LPS x < 0.
  Evaluation evRight; evRight.ok = true;
  evRight.clusters.push_back(mkCluster(1, 5.0, 20, -35.0, "Precentral_R", "BA4"));
  Contrast rh = hand; rh.paradigm = "rmhand"; rh.side = "R";
  std::vector<ReportContrast> one = {{&rh, thHand, &evRight}};
  const std::string t2 = generateFmriClinicalReport(one, false, false);
  expect(t2.find("Кисть (правая).") != std::string::npos, "right hand title");
  expect(t2.find("справа") != std::string::npos, "right hemisphere from negative LPS x: " + t2);
  expect(t2.find("слева") == std::string::npos, "not left: " + t2);
  expect(t2.find("Кисть — блочный мотор") != std::string::npos, "single motor line");
  expect(t2.find("Подписи") == std::string::npos, "no atlas line when atlases absent");
}

int main() {
  const fs::path root = fs::temp_directory_path() / "aegleum_fmri_engine_test";
  testProtocol();

  fs::remove_all(root);
  fs::create_directories(root / "coreg");
  fs::create_directories(root / "atlases");
  std::string err;

  std::vector<float> z(NX * NY * NZ, 0.0f), t(NX * NY * NZ, 0.0f);
  auto blob = [&](int i0, int i1, int j0, int j1, int k0, int k1, float zv) {
    for (int k = k0; k <= k1; ++k)
      for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i) {
          z[at(i, j, k)] = zv;
          t[at(i, j, k)] = zv + 0.5f;
        }
  };
  // Левый кластер 3x3x3 = 27 вокселей (i 2..4), пик 6.
  blob(2, 4, 2, 4, 2, 4, 5.0f);
  z[at(3, 3, 3)] = 6.0f; t[at(3, 3, 3)] = 6.5f;
  // Правый кластер 2x2x2 = 8 вокселей (i 15..16).
  blob(15, 16, 2, 3, 2, 3, 4.5f);
  // Одиночный воксель слева (диагональный сосед левого кластера не связан 6-связностью? ставим далеко).
  z[at(6, 6, 6)] = 4.0f; t[at(6, 6, 6)] = 4.2f;
  // Подпороговый шум.
  z[at(8, 1, 1)] = 2.0f;

  expect(pet::saveNiftiFile((root / "coreg" / "z.nii").string(), makeVol(z), err), "write z: " + err);
  expect(pet::saveNiftiFile((root / "coreg" / "t.nii").string(), makeVol(t), err), "write t: " + err);

  std::vector<float> aal(NX * NY * NZ, 0.0f), ba(NX * NY * NZ, 0.0f);
  for (int k = 0; k < NZ; ++k)
    for (int j = 0; j < NY; ++j)
      for (int i = 0; i < NX; ++i) {
        aal[at(i, j, k)] = i < 10 ? 11.0f : 12.0f;
        ba[at(i, j, k)] = i < 10 ? 44.0f : 4.0f;
      }
  expect(pet::saveNiftiFile((root / "atlases" / "aal.nii").string(), makeVol(aal), err), "write aal");
  expect(pet::saveNiftiFile((root / "atlases" / "ba.nii").string(), makeVol(ba), err), "write ba");

  writeJson(root / "fmri_view.json", R"({
  "schema": "fmri_view.v1",
  "anatomy_path": "anat.nii",
  "anatomy_series_uid": "1.2.3.4",
  "patient": {"name": "Test^P", "id": "T1", "date": "20260101"},
  "atlases": {"aal": {"path": "atlases/aal.nii", "labels": {"11": "Frontal_Inf_Tri_L", "12": "Frontal_Inf_Tri_R"}},
              "ba": {"path": "atlases/ba.nii", "labels": {"44": "BA44", "4": "BA4"}}},
  "contrasts": [{
    "key": "run01__broca", "run": "run01", "paradigm": "verbs_12x25", "contrast": "broca",
    "title": "Брока", "color": "#22c55e",
    "z_path": "coreg/z.nii", "t_path": "coreg/t.nii", "map_dir": "maps/run01_broca",
    "df": 60, "voxel_mm3": 1.0, "func_voxel_mm3": 1.0, "side": "L",
    "defaults": {"p_unc": 0.001, "t_thr": 0.0, "z_thr": 0.0, "pct_max": 0.0, "cluster": 1,
                 "hemi": "both", "keep_n_clusters": 0, "midline_margin": 0.0}
  }],
  "warnings": ["регистрация частичная"],
  "status": "partial",
  "maps_dir": "maps"
})");

  pet::fmri::View view;
  expect(pet::fmri::parseViewJson((root / "fmri_view.json").string(), view, err), "parse view: " + err);
  expect(view.contrasts.size() == 1, "one contrast");
  expect(view.anatomySeriesUid == "1.2.3.4", "anatomy uid");
  expect(view.patientName == "Test^P", "patient name");
  expect(view.warnings.size() == 1, "warnings");
  expect(view.status == "partial", "status");
  if (!view.contrasts.empty()) {
    const auto& c = view.contrasts[0];
    expect(c.key == "run01__broca" && c.paradigm == "verbs_12x25", "contrast identity");
    expect(c.side == "L", "side");
    expect(std::fabs(c.defaults.pUnc - 0.001) < 1e-12, "default p");
    expect(fs::path(c.zPath).is_absolute(), "z path resolved");
  }
  expect(view.aal.labels.count(11) && view.aal.labels.at(11) == "Frontal_Inf_Tri_L", "aal lut");
  expect(view.ba.labels.count(44) && view.ba.labels.at(44) == "BA44", "ba lut");

  // zFromP: p=0.001 -> z ~ 3.0902
  expect(std::fabs(pet::fmri::zFromP(0.001) - 3.0902323) < 1e-4, "zFromP 0.001");
  expect(std::fabs(pet::fmri::zFromP(0.05) - 1.6448536) < 1e-4, "zFromP 0.05");

  // minimum cluster: EPI voxel equivalents
  expect(pet::fmri::minimumCluster(10, 27.0, 1.0, 0.0) == 270, "cluster epi equivalents");
  expect(pet::fmri::minimumCluster(10, 27.0, 1.0, 5.0) == 5, "cluster mm3 override");

  pet::fmri::Engine eng;
  expect(eng.load((root / "fmri_view.json").string(), err), "engine load: " + err);
  expect(eng.reference() != nullptr, "reference");
  expect(eng.hasAtlas(pet::fmri::AtlasMode::Both), "atlases loaded");

  Thresholds thr = view.contrasts[0].defaults;
  thr.cluster = 1;
  auto ev = eng.evaluate(0, thr);
  expect(ev.ok, "evaluate ok");
  // p=0.001 => z>=3.09: left 27 + right 8 + single 1 = 36
  expect(ev.clusters.size() == 3, "3 clusters at p<0.001, got " + std::to_string(ev.clusters.size()));
  expect(ev.voxels == 36, "36 voxels, got " + std::to_string(ev.voxels));
  expect(ev.hasPeak && std::fabs(ev.peakZ - 6.0) < 1e-4, "peak z 6");
  // LI whole brain: L 28, R 8 => (28-8)/36 = 0.5556
  expect(ev.laterality.hasWhole && std::fabs(ev.laterality.whole - (28.0 - 8.0) / 36.0) < 1e-6,
         "LI (L-R)/(L+R), got " + std::to_string(ev.laterality.whole));
  bool peakAal = false;
  for (const auto& cl : ev.clusters) {
    if (std::fabs(cl.peakZ - 6.0) < 1e-4) {
      peakAal = cl.aal == "Frontal_Inf_Tri_L" && cl.ba.rfind("BA44", 0) == 0 && cl.voxels == 27;
    }
  }
  expect(peakAal, "peak cluster AAL/BA and size");

  // cluster size filter removes the single voxel and (cluster 9) the right blob
  thr.cluster = 9;
  ev = eng.evaluate(0, thr);
  expect(ev.clusters.size() == 1 && ev.voxels == 27, "cluster>=9 keeps left blob only, got " +
         std::to_string(ev.clusters.size()));
  thr.cluster = 1;

  // z threshold
  thr.zThr = 5.5;
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 1, "z>5.5 keeps peak voxel, got " + std::to_string(ev.voxels));
  thr.zThr = 0.0;

  // t threshold overrides p
  thr.tThr = 5.4;
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 27, "t>5.4 keeps left blob (t=5.5/6.5), got " + std::to_string(ev.voxels));
  thr.tThr = 0.0;

  // pct of peak: 80% of 6 = 4.8 -> left blob only (5 and 6)
  thr.pctMax = 80.0;
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 27, "pct 80 keeps left blob, got " + std::to_string(ev.voxels));
  thr.pctMax = 0.0;

  // hemisphere: right only
  thr.hemi = "right";
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 8, "hemi right keeps 8, got " + std::to_string(ev.voxels));
  // LI is computed before hemi filter
  expect(ev.laterality.hasWhole && std::fabs(ev.laterality.whole - 20.0 / 36.0) < 1e-6, "LI before hemi filter");
  thr.hemi = "left";
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 28, "hemi left keeps 28, got " + std::to_string(ev.voxels));
  // side L: contra = right, ipsi = left
  thr.hemi = "contra";
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 8, "contra of L is right, got " + std::to_string(ev.voxels));
  thr.hemi = "ipsi";
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 28, "ipsi of L is left, got " + std::to_string(ev.voxels));
  thr.hemi = "both";

  // keep top N by size
  thr.keepNClusters = 2;
  thr.keepBy = "size";
  ev = eng.evaluate(0, thr);
  expect(ev.clusters.size() == 2 && ev.voxels == 35, "top 2 by size, got " + std::to_string(ev.clusters.size()));
  thr.keepNClusters = 1;
  thr.keepBy = "peak";
  ev = eng.evaluate(0, thr);
  expect(ev.clusters.size() == 1 && std::fabs(ev.clusters[0].peakZ - 6.0) < 1e-4, "top 1 by peak");
  thr.keepNClusters = 0;

  // world box: RAS x >= 0 keeps right side
  thr.world[0] = 0.0;
  ev = eng.evaluate(0, thr);
  expect(ev.voxels == 8, "world xmin 0 keeps right, got " + std::to_string(ev.voxels));
  thr.world[0] = NAN;

  // overlay: NaN outside mask, z inside
  ev = eng.evaluate(0, thr);
  int finite = 0;
  for (float x : ev.overlayZ.values) if (std::isfinite(x)) ++finite;
  expect(finite == ev.voxels, "overlay finite count equals voxels");

  // probe at peak voxel (3,3,3)
  auto pr = eng.probeVoxel(0, 3, 3, 3, &ev);
  expect(pr.valid, "probe valid");
  expect(pr.aal == "Frontal_Inf_Tri_L", "probe aal: " + pr.aal);
  expect(pr.ba.rfind("BA44", 0) == 0, "probe ba: " + pr.ba);
  expect(std::fabs(pr.z - 6.0) < 1e-4, "probe z");
  expect(std::fabs(pr.t - 6.5) < 1e-4, "probe t");
  expect(pr.clusterId > 0 && pr.inMask, "probe cluster");
  auto pr2 = eng.probeVoxel(0, 15, 2, 2, &ev);
  expect(pr2.aal == "Frontal_Inf_Tri_R" && pr2.ba.rfind("BA4", 0) == 0, "probe right labels");
  // LPS of voxel (3,3,3): RAS x = -10+3 = -7 => LPS x = 7
  auto pr3 = eng.probeLps(0, pr.lps, &ev);
  expect(pr3.valid && pr3.ijk[0] == 3 && pr3.ijk[1] == 3 && pr3.ijk[2] == 3, "probeLps round trip");
  expect(std::fabs(pr.lps[0] - 7.0) < 1e-3, "peak LPS x = -RAS x, got " + std::to_string(pr.lps[0]));

  // atlas contour vs fill
  const auto& grid = eng.atlasGrid(true);
  std::size_t boundary = at(9, 3, 3), interior = at(3, 3, 3);
  (void)grid;
  std::uint8_t rgb[3];
  expect(eng.atlasVoxelColor(interior, pet::fmri::AtlasMode::Aal, pet::fmri::AtlasStyle::Fill, rgb), "fill interior colored");
  expect(!eng.atlasVoxelColor(interior, pet::fmri::AtlasMode::Aal, pet::fmri::AtlasStyle::Contour, rgb), "contour interior empty");
  expect(eng.atlasVoxelColor(boundary, pet::fmri::AtlasMode::Aal, pet::fmri::AtlasStyle::Contour, rgb), "contour boundary colored");
  expect(!eng.atlasVoxelColor(interior, pet::fmri::AtlasMode::None, pet::fmri::AtlasStyle::Fill, rgb), "atlas none");

  // save maps
  std::string outDir;
  expect(eng.saveMaps(0, ev, "t1", outDir, err), "save maps: " + err);
  expect(fs::is_regular_file(fs::path(outDir) / "mask.nii.gz"), "mask saved");
  expect(fs::is_regular_file(fs::path(outDir) / "z.nii.gz"), "z saved");
  expect(fs::is_regular_file(fs::path(outDir) / "clusters.csv"), "csv saved");
  expect(fs::is_regular_file(fs::path(outDir) / "params.json"), "params saved");
  expect(fs::path(outDir).filename() == "run01_broca_t1", "maps dir name: " + fs::path(outDir).filename().string());
  pet::NiftiVolume back;
  expect(pet::loadNiftiFile((fs::path(outDir) / "mask.nii.gz").string(), back, err), "reload mask: " + err);
  int ones = 0;
  for (float x : back.values) if (x > 0.5f) ++ones;
  expect(ones == ev.voxels, "saved mask voxel count");
  // geometry preserved: origin RAS x = -10
  expect(std::fabs(back.origin[0] + 10.0f) < 1e-3f, "saved mask RAS origin, got " + std::to_string(back.origin[0]));

  // 1.2.4: BA names for every area, lookup on every contrast and background voxels,
  // cached atlas colors, slice raster cost.
  {
    expect(eng.baName(6).find("BA6") != std::string::npos, "ba6 number");
    expect(eng.baName(6).find("премоторная") != std::string::npos, "ba6 functional name: " + eng.baName(6));
    expect(eng.baName(4).find("моторная") != std::string::npos, "ba4 functional name: " + eng.baName(4));
    expect(eng.baName(22).find("Вернике") != std::string::npos, "ba22 name");
    expect(eng.baName(44).find("Брока") != std::string::npos, "ba44 name: " + eng.baName(44));

    auto bgProbe = eng.probeVoxel(0, 8, 1, 1, &ev);
    const double bg[3] = {bgProbe.lps[0], bgProbe.lps[1], bgProbe.lps[2]};
    auto pr = eng.probeLps(0, bg, &ev);
    expect(pr.valid, "probe background valid");
    expect(!pr.aal.empty(), "probe background aal: " + pr.aal);
    expect(!pr.ba.empty(), "probe background ba: " + pr.ba);
    expect(pr.ba.find("BA") != std::string::npos, "probe ba label");

    writeJson(root / "fmri_view_two.json", R"({
  "schema": "fmri_view.v1",
  "atlases": {"aal": {"path": "atlases/aal.nii", "labels": {"11": "Frontal_Inf_Tri_L", "12": "Frontal_Inf_Tri_R"}},
              "ba": {"path": "atlases/ba.nii", "labels": {"44": "BA44", "4": "BA4"}}},
  "contrasts": [
    {"key": "broca", "paradigm": "verbs_12x25", "contrast": "broca", "title": "Брока",
     "z_path": "coreg/z.nii", "t_path": "coreg/t.nii",
     "defaults": {"p_unc": 0.001, "cluster": 1, "hemi": "both"}},
    {"key": "motor", "paradigm": "lmhand", "contrast": "motor", "title": "Кисть",
     "z_path": "coreg/z.nii", "t_path": "coreg/t.nii",
     "defaults": {"p_unc": 0.001, "cluster": 1, "hemi": "both"}}
  ]
})");
    pet::fmri::Engine two;
    expect(two.load((root / "fmri_view_two.json").string(), err), "load two contrasts: " + err);
    Thresholds th = two.view.contrasts[0].defaults;
    th.cluster = 1;
    for (int ci = 0; ci < 2; ++ci) {
      auto e = two.evaluate(ci, th);
      expect(e.ok && !e.clusters.empty(), "contrast " + std::to_string(ci) + " clusters");
      bool anyBa = false, anyAal = false;
      for (const auto& cl : e.clusters) {
        if (!cl.ba.empty()) anyBa = true;
        if (!cl.aal.empty()) anyAal = true;
      }
      expect(anyBa, "BA present on contrast " + std::to_string(ci));
      expect(anyAal, "AAL present on contrast " + std::to_string(ci));
      auto p2 = two.probeLps(ci, bg, &e);
      expect(!p2.ba.empty() && !p2.aal.empty(), "probe atlases on contrast " + std::to_string(ci) + " ba=" + p2.ba);
    }

    const auto& fill = eng.atlasColorVolume(pet::fmri::AtlasMode::Aal, pet::fmri::AtlasStyle::Fill);
    const auto& contour = eng.atlasColorVolume(pet::fmri::AtlasMode::Both, pet::fmri::AtlasStyle::Contour);
    expect(!fill.empty() && !contour.empty(), "atlas color volumes");
    std::uint8_t rgb[3];
    const std::size_t interior = at(3, 3, 3);
    expect(eng.atlasVoxelColor(interior, pet::fmri::AtlasMode::Aal, pet::fmri::AtlasStyle::Fill, rgb), "cached fill");
    expect(fill[interior] != 0, "fill lut nonzero");

    const auto t0 = std::chrono::steady_clock::now();
    int painted = 0;
    const int reps = 40;
    for (int rep = 0; rep < reps; ++rep) {
      const auto& vol = eng.atlasColorVolume(pet::fmri::AtlasMode::Both, pet::fmri::AtlasStyle::Contour);
      for (int j = 0; j < NY; ++j) {
        for (int i = 0; i < NX; ++i) {
          const std::size_t v = at(i, j, 3);
          if (v < vol.size() && vol[v] != 0) ++painted;
        }
      }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / reps;
    std::cout << "atlas slice raster " << ms << " ms, painted " << painted << "\n";
    expect(ms < 3.0, "atlas slice raster under 3 ms, got " + std::to_string(ms));
    expect(painted > 0, "contour slice has edges");
  }

  fs::remove_all(root);
  if (g_fail) {
    std::cerr << g_fail << " failure(s)\n";
    return 1;
  }
  std::cout << "fmri_engine_test ok\n";
  return 0;
}
