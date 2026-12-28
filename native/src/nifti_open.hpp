#pragma once
#include <cctype>
// Открытие .nii/.nii.gz как основной серии вьюера (не модуль и не только overlay).
// 3D и 4D: кадры времени листаются Shift+колесом; TAC по курсору — клавиша C.

#include "nifti.hpp"

#include <algorithm>
#include <filesystem>

bool pathLooksLikeNiftiW(const std::wstring& path) {
  std::wstring lower = path;
  for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
  return lower.size() >= 4 &&
         (lower.compare(lower.size() - 4, 4, L".nii") == 0 ||
          (lower.size() >= 7 && lower.compare(lower.size() - 7, 7, L".nii.gz") == 0));
}

// g_niftiSource/g_niftiSourcePath/g_niftiFrame объявлены в main.cpp рядом с PaneSeries:
// при переключении панели они меняются местами со слотом, как и остальной g_state.

static void releaseVolumeGpu() {
  releaseVolumeTextures(g_state);
}

static bool packNiftiFrameIntoState(const pet::NiftiVolume& nifti, const std::string& path, int frame,
                                    bool quiet) {
  pet::NiftiViewerVolume packed;
  std::string error;
  if (!pet::niftiToViewerVolume(nifti, path, packed, error, frame)) {
    if (!quiet) showWarning(g_state.window, "NIfTI: " + error, L"PET/CT Viewer");
    g_state.error = error;
    return false;
  }
  g_state.series = std::move(packed.series);
  releaseVolumeGpu();
  g_state.volumeVoxels = std::move(packed.voxels);
  g_state.volumeWidth = g_state.series.width;
  g_state.volumeHeight = g_state.series.height;
  g_state.volumeDepth = static_cast<int>(g_state.series.slices.size());
  g_state.sliceCount = g_state.volumeDepth;
  // Как превью серии: всегда середина. Крайние срезы карт часто пустые.
  g_state.sliceIndex = g_state.sliceCount > 0 ? g_state.sliceCount / 2 : 0;
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i].sliceIndex = g_state.sliceIndex;
    g_panes[i].mprIndex = g_state.sliceCount > 0 ? g_state.sliceCount / 2 : 0;
    g_paneDirty[i] = true;
  }
  g_state.sliceWidth = 0;
  g_state.sliceHeight = 0;
  g_state.sliceDirty = true;
  setWindowLevelFromSeries();
  std::wstring title = widen(g_state.series.description.empty() ? "NIfTI" : g_state.series.description);
  if (nifti.frames > 1) {
    title += L"  [кадр ";
    title += std::to_wstring(frame + 1);
    title += L"/";
    title += std::to_wstring(nifti.frames);
    title += L"]";
  }
  g_state.title = title;
  if (g_state.window) {
    std::wstring win = L"PET/CT Viewer - ";
    win += title;
    SetWindowTextW(g_state.window, win.c_str());
  }
  return true;
}

bool setNiftiFrame(int frame) {
  if (!g_niftiSource.valid() || g_niftiSource.frames <= 1) return false;
  const int clamped = std::clamp(frame, 0, g_niftiSource.frames - 1);
  if (clamped == g_niftiFrame && !g_state.volumeVoxels.empty()) return true;
  // Переход на другой кадр времени — это не открытие нового исследования:
  // срез (и MPR-плоскость) оставляем там, где пользователь стоял.
  const int savedSlice = g_state.sliceIndex;
  int savedPaneSlice[kMaxPanes] = {0};
  int savedPaneMpr[kMaxPanes] = {0};
  for (int i = 0; i < kMaxPanes; ++i) {
    savedPaneSlice[i] = g_panes[i].sliceIndex;
    savedPaneMpr[i] = g_panes[i].mprIndex;
  }
  if (!packNiftiFrameIntoState(g_niftiSource, g_niftiSourcePath, clamped, true)) return false;
  g_niftiFrame = clamped;
  g_niftiSource.activeFrame = clamped;
  const int limit = std::max(g_state.sliceCount - 1, 0);
  g_state.sliceIndex = std::clamp(savedSlice, 0, limit);
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i].sliceIndex = std::clamp(savedPaneSlice[i], 0, limit);
    g_panes[i].mprIndex = std::clamp(savedPaneMpr[i], 0, limit);
    g_paneDirty[i] = true;
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  ++g_frameEpoch;
  return true;
}

bool niftiStepFrame(int delta) {
  if (!g_niftiSource.valid() || g_niftiSource.frames <= 1) return false;
  return setNiftiFrame(g_niftiFrame + delta);
}

int niftiFrameCount() {
  return g_niftiSource.valid() ? g_niftiSource.frames : 0;
}

int niftiCurrentFrame() { return g_niftiFrame; }

// Кривая время–активность в точке курсора (мм пациента) по всем кадрам 4D.
bool niftiFillTacAtMm(const double mm[3], std::vector<std::pair<double, double>>& curve) {
  curve.clear();
  if (!g_niftiSource.valid() || g_niftiSource.frames <= 1) return false;
  const int saved = g_niftiSource.activeFrame;
  for (int f = 0; f < g_niftiSource.frames; ++f) {
    g_niftiSource.activeFrame = f;
    double value = 0.0;
    // g_niftiSource хранит аффин в RAS (как в файле), а mm — координаты
    // пациента LPS: без перевода x/y выборка шла бы из зеркального вокселя.
    const double mmRas[3] = {-mm[0], -mm[1], mm[2]};
    if (!g_niftiSource.sampleMm(mmRas, value)) {
      g_niftiSource.activeFrame = saved;
      curve.clear();
      return false;
    }
    const double t = static_cast<double>(f) * static_cast<double>(g_niftiSource.timeSpacing);
    curve.emplace_back(t, value);
  }
  g_niftiSource.activeFrame = saved;
  return !curve.empty();
}

inline pet::SeriesRecord makeNiftiRecord(const pet::NiftiVolume& nifti, const std::string& path) {
  pet::SeriesRecord rec;
  rec.uid = "nifti:" + path;  // уникальный: размерный uid из nifti.cpp совпадает у разных файлов
  rec.description = std::filesystem::path(path).filename().string();
  if (rec.description.empty()) rec.description = "NIfTI";
  {
    std::string lower = rec.description;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.find("pet") != std::string::npos) rec.modality = "PT";
    else if (lower.find("ct") != std::string::npos) rec.modality = "CT";
    else if (lower.find("mr") != std::string::npos) rec.modality = "MR";
    else rec.modality = "NIfTI";
  }
  if (nifti.frames > 1) rec.description += " [" + std::to_string(nifti.frames) + " frames]";
  rec.studyUid = rec.uid;
  rec.studyDescription = "NIfTI";
  rec.firstPath = path;
  rec.previewPath = path;
  rec.files = {path};
  rec.sliceCount = nifti.dim[2] > 0 ? nifti.dim[2] : 1;
  return rec;
}

inline int niftiRecordIndexByPath(const std::string& path) {
  for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
    if (g_seriesPanel.records[i].firstPath == path) return static_cast<int>(i);
  }
  return -1;
}

bool openNiftiAsSeries(const std::wstring& pathW, bool quiet) {
  const std::string path = narrow(pathW);
  pet::NiftiVolume nifti;
  std::string error;
  if (!pet::loadNiftiFile(path, nifti, error)) {
    if (!quiet) showWarning(g_state.window, "NIfTI: " + error, L"PET/CT Viewer");
    g_state.error = error;
    return false;
  }
  g_niftiSource = nifti;
  g_niftiSourcePath = path;
  g_niftiFrame = 0;
  g_niftiSource.activeFrame = 0;

  g_state.synthetic = false;
  g_state.memoryVolume = true;
  g_state.cache.clear();
  g_state.fusionLoaded = false;
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;
  ++g_frameEpoch;
  g_state.fusionVolume = pet::VolumeGrid{};
  g_state.fusionSeries = pet::DicomSeries{};
  g_state.suv = pet::SuvCalibration{};
  g_state.suvLbm = pet::SuvCalibration{};
  g_annotations.clear();
  clearThresholdBank();
  g_handle = ThresholdHandleDrag{};
  resetViewForNewStudy();
  g_state.suvMode = kSuvBw;
  g_state.suvPeak = 0.0;
  g_state.viewMode = 0;
  g_state.mprIndex = 0;
  g_state.mprCenterPending = true;

  if (!packNiftiFrameIntoState(g_niftiSource, path, 0, quiet)) {
    g_niftiSource = pet::NiftiVolume{};
    return false;
  }
  // UID NIfTI-серии — по полному пути: размерный uid из nifti.cpp совпадает
  // у разных файлов с одинаковыми размерами, а запись в панели должна быть
  // одна и та же для выбора/подсветки.
  g_state.series.seriesInstanceUid = "nifti:" + path;
  g_state.series.studyInstanceUid = g_state.series.seriesInstanceUid;

  // Список серий: NIfTI-исследование может содержать несколько файлов —
  // прежние NIfTI-записи сохраняем, DICOM-исследование заменяем как раньше.
  bool anyDicom = false;
  for (const pet::SeriesRecord& existing : g_seriesPanel.records) {
    if (!(existing.modality == "NIfTI" || pathLooksLikeNiftiW(widen(existing.firstPath)))) {
      anyDicom = true;
      break;
    }
  }
  if (anyDicom) {
    g_seriesPanel.records.clear();
    g_seriesPanel.thumbs.clear();
  }
  pet::SeriesRecord rec = makeNiftiRecord(g_niftiSource, path);
  rec.sliceCount = g_state.sliceCount;
  int index = niftiRecordIndexByPath(path);
  if (index >= 0) {
    g_seriesPanel.records[static_cast<std::size_t>(index)] = std::move(rec);
    if (g_seriesPanel.thumbs.size() <= static_cast<std::size_t>(index))
      g_seriesPanel.thumbs.resize(static_cast<std::size_t>(index) + 1);
  } else {
    g_seriesPanel.records.push_back(std::move(rec));
    if (g_seriesPanel.thumbs.size() < g_seriesPanel.records.size())
      g_seriesPanel.thumbs.emplace_back();
    index = static_cast<int>(g_seriesPanel.records.size()) - 1;
  }
  g_seriesPanel.selected = index;
  g_seriesPanel.visible = true;
  g_seriesPanel.root = std::filesystem::path(path).parent_path().string();
  g_seriesPanel.fusion = -1;
  return true;
}

// Добавить NIfTI-файл записью в список серий (без открытия): второй и
// последующие файлы из «Открыть NIfTI…», папки или «Добавить папку…».
inline int appendNiftiRecord(const std::wstring& pathW) {
  const std::string path = narrow(pathW);
  const int existing = niftiRecordIndexByPath(path);
  if (existing >= 0) return existing;
  pet::NiftiVolume nifti;
  std::string error;
  if (!pet::loadNiftiFile(path, nifti, error)) return -1;
  pet::SeriesRecord rec = makeNiftiRecord(nifti, path);
  g_seriesPanel.records.push_back(std::move(rec));
  if (g_seriesPanel.thumbs.size() < g_seriesPanel.records.size()) g_seriesPanel.thumbs.emplace_back();
  return static_cast<int>(g_seriesPanel.records.size()) - 1;
}

// Собрать NIfTI-файлы папки (рекурсивно, без служебных каталогов) по имени.
inline std::vector<std::wstring> collectNiftiFilesInFolder(const std::wstring& rootW) {
  std::vector<std::wstring> found;
  std::error_code code;
  const auto root = nativePath(rootW);
  if (!std::filesystem::is_directory(root, code)) return found;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(
           root, std::filesystem::directory_options::skip_permission_denied, code)) {
    if (code) break;
    bool skip = false;
    for (const auto& part : entry.path()) {
      const std::string name = part.string();
      if (name == ".git" || name == ".venv" || name == "venv" || name == "__pycache__" ||
          name == "node_modules" || name == ".pytest_cache") {
        skip = true;
        break;
      }
    }
    if (skip) continue;
    if (!entry.is_regular_file(code)) continue;
    if (pathLooksLikeNiftiW(widePath(entry.path()))) found.push_back(widePath(entry.path()));
  }
  std::sort(found.begin(), found.end());
  return found;
}

// Открыть исследование из набора NIfTI-файлов: первый показываем, остальные —
// записями в панели серий (можно открыть рядом Ctrl+кликом или перетащить).
inline bool openNiftiStudyFiles(const std::vector<std::wstring>& files, bool quiet) {
  if (files.empty()) return false;
  if (!openNiftiAsSeries(files.front(), quiet)) return false;
  for (std::size_t i = 1; i < files.size(); ++i) appendNiftiRecord(files[i]);
  return true;
}
