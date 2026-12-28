#include "module_result_bundle.hpp"
#include "nifti.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

int g_fail = 0;

void expect(bool cond, const char* msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_fail;
  }
}

bool writeText(const std::filesystem::path& p, const std::string& body) {
  std::filesystem::create_directories(p.parent_path());
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) return false;
  ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
  return static_cast<bool>(ofs);
}

std::string readText(const std::filesystem::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  const std::filesystem::path tmpRoot =
      std::filesystem::temp_directory_path() / pet::bundleUtf8ToPath("pv_bundle_test_кириллица");
  std::error_code ec;
  std::filesystem::remove_all(tmpRoot, ec);
  std::filesystem::create_directories(tmpRoot, ec);

  // 1. Создаём исходные файлы (NIfTI, CSV, HTML, PDF) в папке с кириллицей.
  const std::filesystem::path srcDir = tmpRoot / pet::bundleUtf8ToPath("исходники_модуля");
  std::filesystem::create_directories(srcDir, ec);

  pet::NiftiVolume vol;
  vol.dim[0] = 4; vol.dim[1] = 3; vol.dim[2] = 2; vol.frames = 1;
  vol.spacing[0] = 1.5f; vol.spacing[1] = 2.0f; vol.spacing[2] = 2.5f;
  vol.origin[0] = -10.0f; vol.origin[1] = 20.0f; vol.origin[2] = -5.0f;
  vol.values.resize(24, 0.0f);
  for (int i = 0; i < 24; ++i) vol.values[static_cast<std::size_t>(i)] = static_cast<float>(i) * 0.25f;
  vol.minValue = 0.0f;
  vol.maxValue = 5.75f;

  const std::filesystem::path ov1Path = srcDir / pet::bundleUtf8ToPath("карта_иа.nii");
  const std::filesystem::path ov2Path = srcDir / pet::bundleUtf8ToPath("пэт_обраб.nii.gz");
  const std::filesystem::path mkPath = srcDir / pet::bundleUtf8ToPath("маска_ред.nii");
  const std::filesystem::path mkRawPath = srcDir / pet::bundleUtf8ToPath("маска_исх.nii");
  const std::filesystem::path tblPath = srcDir / pet::bundleUtf8ToPath("таблица_зон.csv");
  const std::filesystem::path repPath = srcDir / pet::bundleUtf8ToPath("отчёт.html");
  const std::filesystem::path pdfPath = srcDir / pet::bundleUtf8ToPath("отчёт.pdf");

  std::string err;
  expect(pet::saveNiftiFile(pet::bundlePathToUtf8(ov1Path), vol, err), "saveNiftiFile ov1");
  expect(pet::saveNiftiFile(pet::bundlePathToUtf8(mkPath), vol, err), "saveNiftiFile mk");
  expect(pet::saveNiftiFile(pet::bundlePathToUtf8(mkRawPath), vol, err), "saveNiftiFile mkRaw");
  expect(writeText(ov2Path, "FAKE_GZ_BYTES_12345"), "write ov2");
  expect(writeText(tblPath, "Зона,ИА %\nВисочная левая,-18.4\n"), "write csv");
  expect(writeText(repPath, "<html><body>Отчёт модуля</body></html>"), "write html");
  expect(writeText(pdfPath, "%PDF-1.4\n%%EOF\n"), "write pdf");

  // Проверяем round-trip saveNiftiFile -> loadNiftiFile.
  {
    pet::NiftiVolume loadedVol;
    expect(pet::loadNiftiFile(pet::bundlePathToUtf8(ov1Path), loadedVol, err), "loadNiftiFile round-trip");
    expect(loadedVol.dim[0] == 4 && loadedVol.dim[1] == 3 && loadedVol.dim[2] == 2, "nifti dim");
    expect(std::fabs(loadedVol.spacing[0] - 1.5f) < 1e-4f, "nifti spacing[0]");
    expect(std::fabs(loadedVol.origin[1] - 20.0f) < 1e-4f, "nifti origin[1]");
    expect(loadedVol.values.size() == 24 && std::fabs(loadedVol.values[10] - 2.5f) < 1e-5f, "nifti voxel");
  }

  // 2. Формируем бандл со всеми полями и кириллицей.
  pet::ModuleResultBundle orig;
  orig.moduleId = "sample-module";
  orig.moduleName = "Sample module мозга";
  orig.createdAt = "2026-12-20T01:45:00";
  orig.baseSeries.uid = "1.2.840.113619.2.55.3.123456";
  orig.baseSeries.description = "Sag 3D T1 BRAVO";
  orig.baseSeries.folder = "D:\\Пациенты\\Иванов И.И.\\T1";
  orig.baseSeries.patientName = "Иванов Иван";
  orig.baseSeries.studyDate = "20261219";

  pet::BundleOverlay o1;
  o1.path = pet::bundlePathToUtf8(ov1Path);
  o1.label = "После пермутаций";
  o1.palette = "hot";
  o1.threshold = 0.15;
  o1.upper = 0.85;
  o1.defaultThreshold = 0.10;
  o1.defaultUpper = 1.00;
  o1.opacity = 0.9;
  o1.visible = true;
  o1.smooth = true;
  orig.overlays.push_back(o1);

  pet::BundleOverlay o2;
  o2.path = pet::bundlePathToUtf8(ov2Path);
  o2.label = "ПЭТ (обраб.)";
  o2.palette = "turbo";
  o2.threshold = 0.05;
  o2.upper = 3.40;
  o2.defaultThreshold = 0.05;
  o2.defaultUpper = 3.40;
  o2.opacity = 0.8;
  o2.visible = true;
  o2.smooth = false;
  orig.overlays.push_back(o2);

  orig.activeOverlayIndex = 0;
  orig.compareMode = true;
  orig.compareLeftIndex = 0;
  orig.compareRightIndex = 1;
  orig.showMap = true;

  pet::BundleMask mk;
  mk.path = pet::bundlePathToUtf8(mkPath);
  mk.rawPath = pet::bundlePathToUtf8(mkRawPath);
  mk.label = "Поясничная мышца (лев.)";
  mk.contourBgra = 0x00FF825C;
  mk.fillBgra = 0x00D86646;
  mk.opacity = 0.75;
  mk.visible = true;
  mk.erosionVoxels = 2;
  mk.manuallyEdited = true;
  orig.masks.push_back(mk);

  orig.showMasks = true;
  orig.maskFill = false;
  orig.savedErosion = 2;
  orig.postProcModified = true;
  orig.masksManuallyEdited = true;

  orig.scalars.push_back({"PDFF медиана, лев.", 8.45, "%"});
  orig.scalars.push_back({"Объём (эр. 2), лев.", 142.3, "см³"});
  orig.originalScalars.push_back({"PDFF медиана, лев.", 8.80, "%"});
  orig.tables.push_back({pet::bundlePathToUtf8(tblPath), "Таблица зон AAL"});
  orig.curve.label = "Кривая SUV(t)";
  orig.curve.points = {{0.0, 0.1}, {5.0, 3.2}, {30.0, 1.8}};
  orig.reportText = "Строка 1\nСтрока 2 с \"кавычками\" и \\слешем";
  orig.reportHtmlPath = pet::bundlePathToUtf8(repPath);
  orig.pdfPath = pet::bundlePathToUtf8(pdfPath);
  orig.showReportPanel = true;

  const std::filesystem::path outDir =
      tmpRoot / pet::bundleUtf8ToPath("сохранённые_результаты") /
      pet::bundleUtf8ToPath(pet::makeBundleFolderName(orig.moduleId, "20261220-014500"));
  std::filesystem::path manifestPath;
  expect(pet::saveModuleResultBundle(outDir, orig, manifestPath, err), "saveModuleResultBundle");
  expect(std::filesystem::is_regular_file(manifestPath), "manifest exists");
  expect(pet::isModuleResultPath(manifestPath), "isModuleResultPath(file)");
  expect(pet::isModuleResultPath(outDir), "isModuleResultPath(dir)");

  // 3. Удаляем исходные файлы — бандл обязан оставаться полностью самодостаточным!
  std::filesystem::remove_all(srcDir, ec);
  expect(!std::filesystem::exists(ov1Path), "src deleted");

  // 4. Загружаем по пути к манифесту и проверяем все поля.
  pet::ModuleResultBundle loaded;
  expect(pet::loadModuleResultBundle(manifestPath, loaded, err), "loadModuleResultBundle(file)");
  expect(loaded.formatVersion == 1, "format_version");
  expect(loaded.moduleId == "sample-module", "module_id");
  expect(loaded.moduleName == "Sample module мозга", "module_name");
  expect(loaded.createdAt == "2026-12-20T01:45:00", "created_at");
  expect(loaded.baseSeries.uid == "1.2.840.113619.2.55.3.123456", "base_series.uid");
  expect(loaded.baseSeries.description == "Sag 3D T1 BRAVO", "base_series.description");
  expect(loaded.baseSeries.folder == "D:\\Пациенты\\Иванов И.И.\\T1", "base_series.folder");
  expect(loaded.baseSeries.patientName == "Иванов Иван", "base_series.patient_name");
  expect(loaded.overlays.size() == 2, "overlays size");
  expect(loaded.overlays[0].label == "После пермутаций", "ov0 label");
  expect(loaded.overlays[0].palette == "hot", "ov0 palette");
  expect(std::fabs(loaded.overlays[0].threshold - 0.15) < 1e-6, "ov0 threshold");
  expect(std::fabs(loaded.overlays[0].upper - 0.85) < 1e-6, "ov0 upper");
  expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(loaded.overlays[0].path)), "ov0 file copied");
  expect(loaded.overlays[1].palette == "turbo", "ov1 palette");
  expect(loaded.overlays[1].path.ends_with(".nii.gz"), "ov1 preserves .nii.gz");
  expect(readText(pet::bundleUtf8ToPath(loaded.overlays[1].path)) == "FAKE_GZ_BYTES_12345", "ov1 bytes intact");
  expect(loaded.compareMode == true && loaded.compareRightIndex == 1, "compare_mode");
  expect(loaded.masks.size() == 1, "masks size");
  expect(loaded.masks[0].label == "Поясничная мышца (лев.)", "mask0 label");
  expect(loaded.masks[0].contourBgra == 0x00FF825C, "mask0 contour color");
  expect(loaded.masks[0].fillBgra == 0x00D86646, "mask0 fill color");
  expect(loaded.masks[0].erosionVoxels == 2 && loaded.masks[0].manuallyEdited, "mask0 erosion & edited");
  expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(loaded.masks[0].path)), "mask0 copied");
  expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(loaded.masks[0].rawPath)), "mask0 raw copied");
  expect(loaded.savedErosion == 2 && loaded.postProcModified && loaded.masksManuallyEdited, "saved_erosion");
  expect(loaded.scalars.size() == 2 && loaded.scalars[0].unit == "%", "scalars");
  expect(std::fabs(loaded.scalars[0].value - 8.45) < 1e-6, "scalar0 value");
  expect(loaded.originalScalars.size() == 1, "original_scalars");
  expect(loaded.tables.size() == 1 && loaded.tables[0].label == "Таблица зон AAL", "tables");
  expect(readText(pet::bundleUtf8ToPath(loaded.tables[0].path)).find("Височная левая") != std::string::npos, "table bytes");
  expect(loaded.curve.label == "Кривая SUV(t)" && loaded.curve.points.size() == 3, "curve");
  expect(loaded.reportText == orig.reportText, "report_text escapes");
  expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(loaded.reportHtmlPath)), "report html copied");
  expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(loaded.pdfPath)), "pdf copied");

  // 5. Загрузка по папке результата (без имени файла).
  pet::ModuleResultBundle loadedFromDir;
  expect(pet::loadModuleResultBundle(outDir, loadedFromDir, err), "loadModuleResultBundle(dir)");
  expect(loadedFromDir.moduleId == "sample-module", "loadedFromDir moduleId");

  // 6. Round-trip базовой анатомии (.nii.gz с косым LPS-аффином) + DynPET/MRS в бандле.
  {
    const std::filesystem::path dynSrcDir = tmpRoot / "dynpet_temp_src";
    std::filesystem::create_directories(dynSrcDir, ec);

    // Косой сагиттальный объём (поворот на ~11.5° в LPS).
    const double ang = 0.2;
    const double ca = std::cos(ang), sa = std::sin(ang);
    pet::NiftiVolume anatLps;
    anatLps.dim[0] = 3; anatLps.dim[1] = 4; anatLps.dim[2] = 5; anatLps.frames = 1;
    anatLps.spacing[0] = 1.0f; anatLps.spacing[1] = 1.2f; anatLps.spacing[2] = 1.5f;
    anatLps.origin[0] = -80.0f; anatLps.origin[1] = -90.0f; anatLps.origin[2] = -40.0f;
    // Sagittal-like right-handed oblique LPS basis:
    anatLps.direction[0][0] = 0.0f; anatLps.direction[0][1] = static_cast<float>(ca); anatLps.direction[0][2] = static_cast<float>(sa);
    anatLps.direction[1][0] = 0.0f; anatLps.direction[1][1] = static_cast<float>(-sa); anatLps.direction[1][2] = static_cast<float>(ca);
    anatLps.direction[2][0] = 1.0f; anatLps.direction[2][1] = 0.0f; anatLps.direction[2][2] = 0.0f;
    anatLps.values.resize(60, 0.0f);
    for (int i = 0; i < 60; ++i) anatLps.values[static_cast<std::size_t>(i)] = static_cast<float>(100 + i * 10);
    anatLps.minValue = 100.0f;
    anatLps.maxValue = 690.0f;

    pet::NiftiVolume anatRas = anatLps;
    pet::niftiAffineRasToLps(anatRas);
    const std::filesystem::path anatPath = dynSrcDir / "base_anatomy.nii.gz";
    expect(pet::saveNiftiFile(pet::bundlePathToUtf8(anatPath), anatRas, err), "saveNiftiFile .nii.gz");

    // Проверяем точный round-trip LPS-геометрии через loadNiftiFile + niftiToViewerVolume.
    pet::NiftiVolume anatReloaded;
    expect(pet::loadNiftiFile(pet::bundlePathToUtf8(anatPath), anatReloaded, err), "loadNiftiFile .nii.gz");
    pet::NiftiViewerVolume packed;
    expect(pet::niftiToViewerVolume(anatReloaded, "base_anatomy.nii.gz", packed, err), "niftiToViewerVolume oblique");
    // Для исходного вокселя (ix=2, iy=3, iz=4) проверяем совпадение мировой LPS-координаты с упакованным объёмом.
    const int ix = 2, iy = 3, iz = 4;
    double origLps[3] = {anatLps.origin[0], anatLps.origin[1], anatLps.origin[2]};
    for (int c = 0; c < 3; ++c) {
      origLps[c] += ix * anatLps.spacing[0] * anatLps.direction[0][c]
                  + iy * anatLps.spacing[1] * anatLps.direction[1][c]
                  + iz * anatLps.spacing[2] * anatLps.direction[2][c];
    }
    const double targetVal = anatLps.values[static_cast<std::size_t>((iz * 4 + iy) * 3 + ix)];
    bool foundExactVoxel = false;
    for (int z = 0; z < static_cast<int>(packed.series.slices.size()); ++z) {
      for (int y = 0; y < packed.series.height; ++y) {
        for (int x = 0; x < packed.series.width; ++x) {
          const double v = static_cast<double>(packed.voxels[static_cast<std::size_t>((z * packed.series.height + y) * packed.series.width + x)])
                           * packed.series.rescaleSlope + packed.series.rescaleIntercept;
          if (std::fabs(v - targetVal) < 1.0) {
            double pLps[3];
            for (int c = 0; c < 3; ++c) {
              pLps[c] = packed.series.origin[c]
                      + x * packed.series.columnSpacing * packed.series.rowDirection[c]
                      + y * packed.series.pixelSpacing * packed.series.columnDirection[c]
                      + z * packed.series.sliceSpacing * packed.series.normalDirection[c];
            }
            const double dist = std::sqrt((pLps[0] - origLps[0]) * (pLps[0] - origLps[0]) +
                                          (pLps[1] - origLps[1]) * (pLps[1] - origLps[1]) +
                                          (pLps[2] - origLps[2]) * (pLps[2] - origLps[2]));
            if (dist < 1e-3) foundExactVoxel = true;
          }
        }
      }
    }
    expect(foundExactVoxel, "oblique base_anatomy LPS round-trip exact (<1um)");

    // Создаём артефакты DynPET и MRS во временной папке.
    const std::filesystem::path dynViewSrc = dynSrcDir / "dynpet_view.json";
    const std::filesystem::path tbr4dSrc = dynSrcDir / "tbr_4d.nii.gz";
    const std::filesystem::path brainMaskSrc = dynSrcDir / "mask_brain.nii.gz";
    const std::filesystem::path mrsViewSrc = dynSrcDir / "mrs_view.json";
    expect(writeText(dynViewSrc, "{\"mode\":\"dynamic\",\"quantification\":\"sul\"}"), "write dynpet_view.json");
    expect(pet::saveNiftiFile(pet::bundlePathToUtf8(tbr4dSrc), anatRas, err), "save tbr_4d.nii.gz");
    expect(pet::saveNiftiFile(pet::bundlePathToUtf8(brainMaskSrc), anatRas, err), "save mask_brain.nii.gz");
    expect(writeText(mrsViewSrc, "{\"voxels\":[]}"), "write mrs_view.json");

    pet::ModuleResultBundle dynOrig;
    dynOrig.moduleId = "dynpet";
    dynOrig.moduleName = "DynPET (TBR)";
    dynOrig.baseSeries.uid = "1.2.840.test.bravo";
    dynOrig.baseSeries.description = "Sag 3D T1 BRAVO";
    dynOrig.baseSeries.folder = "C:\\Temp\\deleted-pacs-folder";
    dynOrig.baseSeries.patientName = "TestPatient^Example";
    dynOrig.baseSeries.studyDate = "20261224";
    dynOrig.baseSeries.bundledPath = pet::bundlePathToUtf8(anatPath);
    dynOrig.baseSeries.modality = "MR";
    dynOrig.baseSeries.windowWidth = 1200.0;
    dynOrig.baseSeries.windowLevel = 600.0;
    dynOrig.dynPetViewPath = pet::bundlePathToUtf8(dynViewSrc);
    dynOrig.dynPetTbr4dPath = pet::bundlePathToUtf8(tbr4dSrc);
    dynOrig.dynPetBrainMaskPath = pet::bundlePathToUtf8(brainMaskSrc);
    dynOrig.dynPetThresholds.present = true;
    dynOrig.dynPetThresholds.tbr = 1.65;
    dynOrig.dynPetThresholds.sul = 1.15;
    dynOrig.dynPetThresholds.deltaTbr = 0.25;
    dynOrig.dynPetThresholds.minClusterSize = 30;
    dynOrig.dynPetThresholds.sigTimeFrom = 4.0;
    dynOrig.dynPetThresholds.maskMetric = 1;
    dynOrig.dynPetThresholds.curveMetric = 2;
    dynOrig.dynPetThresholds.showClassMask[0] = true;
    dynOrig.dynPetThresholds.showClassMask[1] = false;
    dynOrig.dynPetThresholds.showClassMask[2] = true;
    dynOrig.mrsViewPath = pet::bundlePathToUtf8(mrsViewSrc);

    const std::filesystem::path dynBundleDir = tmpRoot / "dynpet-20261225-120000";
    std::filesystem::path dynManifest;
    expect(pet::saveModuleResultBundle(dynBundleDir, dynOrig, dynManifest, err), "save DynPET bundle");

    // Удаляем все исходные временные файлы!
    std::filesystem::remove_all(dynSrcDir, ec);
    expect(!std::filesystem::exists(dynSrcDir), "dynSrcDir deleted");

    pet::ModuleResultBundle dynLoaded;
    expect(pet::loadModuleResultBundle(dynManifest, dynLoaded, err), "load DynPET bundle after temp delete");
    expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(dynLoaded.baseSeries.bundledPath)), "bundled base_anatomy exists");
    expect(dynLoaded.baseSeries.modality == "MR", "base modality preserved");
    expect(std::fabs(dynLoaded.baseSeries.windowWidth - 1200.0) < 1e-6, "window_width preserved");
    expect(std::fabs(dynLoaded.baseSeries.windowLevel - 600.0) < 1e-6, "window_level preserved");
    expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(dynLoaded.dynPetViewPath)), "dynpet_view.json exists");
    expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(dynLoaded.dynPetTbr4dPath)), "dynpet_tbr_4d exists");
    expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(dynLoaded.dynPetBrainMaskPath)), "dynpet_brain_mask exists");
    expect(std::filesystem::is_regular_file(pet::bundleUtf8ToPath(dynLoaded.mrsViewPath)), "mrs_view.json exists");
    expect(dynLoaded.dynPetThresholds.present, "dynpet_thresholds present");
    expect(std::fabs(dynLoaded.dynPetThresholds.tbr - 1.65) < 1e-6, "thr.tbr");
    expect(std::fabs(dynLoaded.dynPetThresholds.sul - 1.15) < 1e-6, "thr.sul");
    expect(std::fabs(dynLoaded.dynPetThresholds.deltaTbr - 0.25) < 1e-6, "thr.delta_tbr");
    expect(dynLoaded.dynPetThresholds.minClusterSize == 30, "thr.min_cluster_size");
    expect(std::fabs(dynLoaded.dynPetThresholds.sigTimeFrom - 4.0) < 1e-6, "thr.sig_time_from");
    expect(dynLoaded.dynPetThresholds.maskMetric == 1, "thr.mask_metric");
    expect(dynLoaded.dynPetThresholds.curveMetric == 2, "thr.curve_metric");
    expect(dynLoaded.dynPetThresholds.showClassMask[0] &&
           !dynLoaded.dynPetThresholds.showClassMask[1] &&
           dynLoaded.dynPetThresholds.showClassMask[2], "thr.show_class_mask");
  }

  // 7. Обратная совместимость: загрузка старого format_version: 1 без новых полей.
  {
    const std::string legacyJson = R"JSON({
      "format_version": 1,
      "module_id": "dynpet",
      "module_name": "DynPET (TBR)",
      "created_at": "2026-12-25T11:47:20",
      "base_series": {
        "uid": "1.2.826.0.1.3680043.8.498.1",
        "description": "Sag 3D T1 BRAVO",
        "folder": "C:\\Temp\\example-pacs\\pet-viewer-pacs-0",
        "patient_name": "TestPatient^Example^Synthetic",
        "study_date": "20261224"
      },
      "overlays": [],
      "masks": [],
      "show_report_panel": true
    })JSON";
    pet::ModuleResultBundle legacy;
    expect(pet::parseModuleResultBundleJson(legacyJson, legacy, err), "parse legacy v1 json");
    expect(legacy.moduleId == "dynpet", "legacy module_id");
    expect(legacy.baseSeries.bundledPath.empty(), "legacy bundledPath empty");
    expect(legacy.dynPetViewPath.empty(), "legacy dynPetViewPath empty");
    expect(!legacy.dynPetThresholds.present, "legacy dynPetThresholds absent");
  }

  // 8. Негативные тесты.
  pet::ModuleResultBundle bad;
  expect(!pet::parseModuleResultBundleJson("{\"format_version\": 99}", bad, err), "reject unknown format_version");
  expect(!pet::parseModuleResultBundleJson("{not json", bad, err), "reject invalid json");


  // 1.1.13 regression: realistic T1 (0..8000, W=7072 L=4316) saveNiftiFile(.nii.gz) -> loadNiftiFile -> niftiToViewerVolume
  {
    pet::NiftiVolume t1;
    t1.dim[0] = 16; t1.dim[1] = 16; t1.dim[2] = 8; t1.frames = 1;
    t1.spacing[0] = 1.0f; t1.spacing[1] = 1.0f; t1.spacing[2] = 1.2f;
    t1.origin[0] = -8.0f; t1.origin[1] = -8.0f; t1.origin[2] = -4.0f;
    t1.direction[0][0] = 1.0f; t1.direction[1][1] = 1.0f; t1.direction[2][2] = 1.0f;
    t1.values.assign(16u * 16u * 8u, 0.0f);
    for (int z = 0; z < 8; ++z) {
      for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
          const int dx = x - 8, dy = y - 8;
          const std::size_t idx = (static_cast<std::size_t>(z) * 16u + y) * 16u + x;
          if (dx * dx + dy * dy <= 25) {
            t1.values[idx] = static_cast<float>(3000 + (x * 150) + (y * 120) + (z * 100));
          }
        }
      }
    }
    t1.minValue = 0.0f;
    t1.maxValue = 8000.0f;
    const std::filesystem::path t1Path = tmpRoot / "t1_roundtrip_113.nii.gz";
    std::string t1Err;
    expect(pet::saveNiftiFile(pet::bundlePathToUtf8(t1Path), t1, t1Err), "saveNiftiFile T1 .nii.gz");

    pet::NiftiVolume t1Loaded;
    expect(pet::loadNiftiFile(pet::bundlePathToUtf8(t1Path), t1Loaded, t1Err), "loadNiftiFile T1 .nii.gz");
    expect(t1Loaded.maxValue > 4000.0f, "loaded T1 maxValue > 4000 (not all zero)");

    pet::NiftiViewerVolume packed;
    expect(pet::niftiToViewerVolume(t1Loaded, "base_anatomy.nii.gz", packed, t1Err), "niftiToViewerVolume T1");
    std::int16_t mn = packed.voxels[0], mx = packed.voxels[0];
    for (std::int16_t v : packed.voxels) {
      if (v < mn) mn = v;
      if (v > mx) mx = v;
    }
    expect(mx > mn + 500, "packed T1 voxels have full dynamic range (not flat gray)");
    const double slope = std::fabs(packed.series.rescaleSlope) > 1e-9 ? packed.series.rescaleSlope : 1.0;
    const double inter = packed.series.rescaleIntercept;
    const double restoredW = 7072.0 / slope;
    const double restoredL = (4316.0 - inter) / slope;
    // Air (stored=0) under restored W/L must be below lower bound (pure black)!
    expect(0.0 < restoredL - restoredW * 0.5, "restored T1 W/L keeps air below window lower bound");
  }

  std::filesystem::remove_all(tmpRoot, ec);

  if (g_fail > 0) {
    std::cerr << g_fail << " failure(s)\n";
    return 1;
  }
  std::cout << "module_result_bundle_test: PASS\n";
  return 0;
}
