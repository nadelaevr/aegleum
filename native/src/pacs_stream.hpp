// pacs_stream.hpp — extracted from native/src/main.cpp (Sprint Phase 2 modular refactor).
// PACS streaming ingest: background worker, progressive series refresh, open-mode routing.
//
// Included verbatim, in the original order, from native/src/main.cpp. It relies on the
// declarations that precede the #include there (same translation unit), so it is not a
// standalone header. Keep the include position unchanged.
#pragma once

// Исследование, полученное из ПАКС: папка открывается как обычное
// перетаскивание, поэтому раскладка, список серий и фьюжн сбрасываются.
// Определение вне анонимного пространства имён: его вызывает окно ПАКС.

std::wstring g_pacsStreamFolder;
bool g_pacsStreamOpened = false;
std::size_t g_pacsStreamCount = 0;
// 0=заменить текущее, 1=добавить к текущему, 2=открыть в другом окне.
std::atomic<int> g_pacsOpenMode{0};
std::set<std::string> g_pacsStreamSeen;
std::size_t g_pacsStreamSlices = 0;

// Фоновый разбор C-STORE. t28: UI не зависал, но finished часто оставлял
// 1–2 неполные серии: directory_iterator(wstring) мог не обойти temp, а
// превью сбрасывались на каждый apply («серии крутятся»).
constexpr UINT kMsgPacsStreamApply = WM_APP + 211;

struct PacsStreamApply {
  std::wstring folder;
  std::size_t fileCount = 0;
  bool finished = false;
  std::vector<pet::SeriesRecord> panelRecords;
  std::string appendUid;
  std::vector<pet::DicomSlice> appendSlices;
  bool adopt = false;
  std::string adoptUid;
  pet::DicomSeries adoptSeries;
};

struct PacsWorkerSeries {
  pet::DicomSeries series;
  pet::SeriesRecord record;
};

struct PacsStreamWorker {
  std::mutex mutex;
  std::condition_variable cv;
  std::deque<std::string> queue;
  std::wstring folder;
  std::size_t fileCount = 0;
  bool finished = false;
  bool stop = false;
  bool running = false;
  bool reset = false;
  std::thread thread;
  std::set<std::string> seen;
  std::map<std::string, PacsWorkerSeries> byUid;
  std::string openUid;
  bool opened = false;
  ULONGLONG lastPost = 0;
  std::vector<pet::DicomSlice> pendingAppend;
  std::vector<std::string> diskFiles;
  std::size_t diskIndex = 0;
  bool diskListed = false;
};

PacsStreamWorker g_pacsWorker;

std::string pacsFileNameKey(const std::string& pathOrName) {
  if (pathOrName.empty()) return {};
  try {
    return std::filesystem::u8path(pathOrName).filename().string();
  } catch (...) {
    const auto slash = pathOrName.find_last_of("/\\");
    return slash == std::string::npos ? pathOrName : pathOrName.substr(slash + 1);
  }
}

std::string pacsAbsolutePath(const std::wstring& folder, const std::string& relative) {
  if (relative.empty()) return {};
  const std::filesystem::path path = std::filesystem::u8path(relative);
  if (path.is_absolute()) return relative;
  const std::filesystem::path absolute = nativePath(folder) / path;
#if defined(__cpp_char8_t)
  const std::u8string value = absolute.u8string();
  return std::string(reinterpret_cast<const char*>(value.data()), value.size());
#else
  return absolute.u8string();
#endif
}

std::vector<std::string> pacsListDcmFiles(const std::wstring& folder) {
  std::vector<std::string> files;
  std::error_code code;
  auto root = nativePath(folder);
  if (!std::filesystem::exists(root, code) || code) {
    // Zig/libcxx иногда плохо ест wstring-путь — пробуем UTF-8.
    root = std::filesystem::u8path(narrow(folder));
    code.clear();
  }
  if (!std::filesystem::exists(root, code)) return files;
  code.clear();
  for (const auto& entry : std::filesystem::directory_iterator(
           root, std::filesystem::directory_options::skip_permission_denied, code)) {
    if (code) {
      code.clear();
      continue;
    }
    if (!entry.is_regular_file(code)) {
      code.clear();
      continue;
    }
    auto name = entry.path().filename().string();
    for (char& ch : name) {
      if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".dcm") == 0) {
#if defined(__cpp_char8_t)
      const std::u8string u8 = entry.path().u8string();
      files.emplace_back(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
      files.push_back(entry.path().u8string());
#endif
    }
  }
  return files;
}

std::vector<pet::SeriesRecord> pacsPanelSnapshot(
    const std::map<std::string, PacsWorkerSeries>& byUid, bool sortBySize) {
  std::vector<pet::SeriesRecord> records;
  records.reserve(byUid.size());
  for (const auto& entry : byUid) records.push_back(entry.second.record);
  // Во время стрима не сортируем по sliceCount — иначе сайдбар постоянно
  // переставляет строки и превью «крутятся». На finish — один раз по размеру.
  if (sortBySize) {
    std::stable_sort(records.begin(), records.end(),
                     [](const pet::SeriesRecord& a, const pet::SeriesRecord& b) {
                       return a.sliceCount > b.sliceCount;
                     });
  }
  return records;
}

std::string pacsBestUid(const std::map<std::string, PacsWorkerSeries>& byUid,
                        const std::string& prefer) {
  if (!prefer.empty() && byUid.count(prefer) != 0) return prefer;
  std::string best;
  int bestSlices = -1;
  for (const auto& entry : byUid) {
    const int slices = static_cast<int>(entry.second.series.slices.size());
    if (slices > bestSlices) {
      bestSlices = slices;
      best = entry.first;
    }
  }
  return best;
}

void pacsPostApply(std::unique_ptr<PacsStreamApply> apply) {
  HWND window = g_state.window;
  if (!window || !IsWindow(window)) return;
  PostMessageW(window, kMsgPacsStreamApply, 0, reinterpret_cast<LPARAM>(apply.release()));
}

bool pacsIngestOne(PacsStreamWorker& worker, const std::string& pathOrName) {
  const std::string key = pacsFileNameKey(pathOrName);
  if (key.empty() || worker.seen.count(key) != 0) return false;
  const std::string absolute = pacsAbsolutePath(worker.folder, pathOrName);
  if (absolute.empty()) return false;
  std::vector<std::string> single{absolute};
  pet::DicomSeries one;
  std::string error;
  if (!pet::scanDicom(narrow(worker.folder), one, error, {}, {}, &single)) return false;
  if (one.slices.empty() || one.seriesInstanceUid.empty()) return false;
  worker.seen.insert(key);
  PacsWorkerSeries& slot = worker.byUid[one.seriesInstanceUid];
  if (slot.record.uid.empty()) {
    slot.record.uid = one.seriesInstanceUid;
    slot.record.description = one.description;
    slot.record.modality = one.modality;
    slot.record.seriesNumber = one.seriesNumber;
    slot.record.patientName = one.patientName;
    slot.record.studyDate = one.studyDate;
    slot.record.studyUid = one.studyInstanceUid;
    slot.record.studyDescription = one.studyDescription;
    slot.record.firstPath = absolute;
    slot.record.previewPath = absolute;
    slot.series = one;
    slot.series.slices.clear();
  }
  if (slot.record.studyUid.empty() && !one.studyInstanceUid.empty()) {
    slot.record.studyUid = one.studyInstanceUid;
  }
  if (slot.record.studyDescription.empty() && !one.studyDescription.empty()) {
    slot.record.studyDescription = one.studyDescription;
  }
  if (slot.record.patientName.empty() && !one.patientName.empty()) {
    slot.record.patientName = one.patientName;
  }
  if (slot.record.studyDate.empty() && !one.studyDate.empty()) {
    slot.record.studyDate = one.studyDate;
  }
  if (std::find(slot.record.files.begin(), slot.record.files.end(), absolute) ==
      slot.record.files.end()) {
    slot.record.files.push_back(absolute);
  }
  for (const pet::DicomSlice& slice : one.slices) {
    bool duplicate = false;
    for (const pet::DicomSlice& existing : slot.series.slices) {
      if (existing.path == slice.path && existing.frame == slice.frame) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    auto at = std::lower_bound(slot.series.slices.begin(), slot.series.slices.end(), slice,
                               [](const pet::DicomSlice& a, const pet::DicomSlice& b) {
                                 return a.position < b.position;
                               });
    slot.series.slices.insert(at, slice);
    if (!worker.openUid.empty() && worker.openUid == one.seriesInstanceUid) {
      worker.pendingAppend.push_back(slice);
    }
  }
  slot.record.sliceCount = static_cast<int>(slot.series.slices.size());
  // Превью из середины серии по положению, а не первый принятый файл.
  if (!slot.series.slices.empty()) {
    slot.record.previewPath = slot.series.slices[slot.series.slices.size() / 2].path;
  }
  if (slot.series.description.empty()) slot.series.description = one.description;
  if (slot.series.modality.empty()) slot.series.modality = one.modality;
  if (slot.series.width <= 0) {
    slot.series.width = one.width;
    slot.series.height = one.height;
    slot.series.pixelSpacing = one.pixelSpacing;
    slot.series.columnSpacing = one.columnSpacing;
    slot.series.rescaleSlope = one.rescaleSlope;
    slot.series.rescaleIntercept = one.rescaleIntercept;
    slot.series.windowCenter = one.windowCenter;
    slot.series.windowWidth = one.windowWidth;
    slot.series.hasOrientation = one.hasOrientation;
    for (int i = 0; i < 3; ++i) {
      slot.series.rowDirection[i] = one.rowDirection[i];
      slot.series.columnDirection[i] = one.columnDirection[i];
      slot.series.normalDirection[i] = one.normalDirection[i];
      slot.series.origin[i] = one.origin[i];
    }
    slot.series.hasOrigin = one.hasOrigin;
    slot.series.pet = one.pet;
    slot.series.color = one.color;
    slot.series.sliceSpacing = one.sliceSpacing;
    slot.series.sliceThickness = one.sliceThickness;
  }
  // 1.1.8: критично для синхронизации серий из PACS — origin и sliceSpacing
  // всегда должны соответствовать первому срезу в отсортированном списке, а не
  // первому случайно пришедшему по сети файлу.
  pet::syncSeriesOriginFromSlices(slot.series);
  return true;
}

void pacsWorkerMain() {
  while (true) {
    std::wstring folder;
    std::vector<std::string> batch;
    bool wantFinish = false;
    bool reset = false;
    {
      std::unique_lock<std::mutex> lock(g_pacsWorker.mutex);
      g_pacsWorker.cv.wait(lock, [] {
        return g_pacsWorker.stop || g_pacsWorker.reset || g_pacsWorker.finished ||
               !g_pacsWorker.queue.empty() ||
               (g_pacsWorker.diskListed &&
                g_pacsWorker.diskIndex < g_pacsWorker.diskFiles.size());
      });
      if (g_pacsWorker.stop && g_pacsWorker.queue.empty() && !g_pacsWorker.finished &&
          !g_pacsWorker.reset &&
          !(g_pacsWorker.diskListed &&
            g_pacsWorker.diskIndex < g_pacsWorker.diskFiles.size())) {
        break;
      }
      reset = g_pacsWorker.reset;
      if (reset) {
        g_pacsWorker.reset = false;
        g_pacsWorker.seen.clear();
        g_pacsWorker.byUid.clear();
        g_pacsWorker.openUid.clear();
        g_pacsWorker.opened = false;
        g_pacsWorker.pendingAppend.clear();
        g_pacsWorker.lastPost = 0;
        g_pacsWorker.diskFiles.clear();
        g_pacsWorker.diskIndex = 0;
        g_pacsWorker.diskListed = false;
      }
      folder = g_pacsWorker.folder;
      wantFinish = g_pacsWorker.finished;
      while (!g_pacsWorker.queue.empty() && batch.size() < 24) {
        batch.push_back(std::move(g_pacsWorker.queue.front()));
        g_pacsWorker.queue.pop_front();
      }
    }
    if (folder.empty() && batch.empty() && !wantFinish) continue;

    bool any = false;
    for (const std::string& path : batch) {
      if (pacsIngestOne(g_pacsWorker, path)) any = true;
    }

    // Finished: полный список с диска порциями — источник истины, не очередь progress.
    bool finishComplete = false;
    if (wantFinish && batch.empty()) {
      if (!g_pacsWorker.diskListed) {
        g_pacsWorker.diskFiles = pacsListDcmFiles(folder);
        std::size_t expected = 0;
        {
          std::lock_guard<std::mutex> lock(g_pacsWorker.mutex);
          expected = g_pacsWorker.fileCount;
        }
        // Пустой листинг при ненулевом progress (часто wstring-path на Zig) —
        // не помечаем listed, иначе finishComplete с парой серий из очереди.
        if (g_pacsWorker.diskFiles.empty() && expected > g_pacsWorker.seen.size()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          g_pacsWorker.diskFiles = pacsListDcmFiles(folder);
        }
        if (g_pacsWorker.diskFiles.empty() && expected > g_pacsWorker.seen.size()) {
          // Ещё пусто: отложим finished, UI покажет текущий прогресс.
          finishComplete = false;
        } else {
          g_pacsWorker.diskIndex = 0;
          g_pacsWorker.diskListed = true;
          {
            std::lock_guard<std::mutex> lock(g_pacsWorker.mutex);
            if (g_pacsWorker.diskFiles.size() > g_pacsWorker.fileCount) {
              g_pacsWorker.fileCount = g_pacsWorker.diskFiles.size();
            }
          }
        }
      }
      if (g_pacsWorker.diskListed) {
        std::size_t taken = 0;
        while (g_pacsWorker.diskIndex < g_pacsWorker.diskFiles.size() && taken < 40) {
          const std::string& path = g_pacsWorker.diskFiles[g_pacsWorker.diskIndex++];
          if (pacsIngestOne(g_pacsWorker, path)) any = true;
          ++taken;
        }
        finishComplete = g_pacsWorker.diskIndex >= g_pacsWorker.diskFiles.size();
      }
    }

    const ULONGLONG now = GetTickCount64();
    const bool due = finishComplete || any || now - g_pacsWorker.lastPost >= 250;
    if (!due) continue;

    auto apply = std::make_unique<PacsStreamApply>();
    apply->folder = folder;
    {
      std::lock_guard<std::mutex> lock(g_pacsWorker.mutex);
      apply->fileCount = g_pacsWorker.fileCount;
    }
    apply->finished = finishComplete;
    apply->panelRecords = pacsPanelSnapshot(g_pacsWorker.byUid, finishComplete);
    if (!g_pacsWorker.pendingAppend.empty()) {
      apply->appendUid = g_pacsWorker.openUid;
      apply->appendSlices = std::move(g_pacsWorker.pendingAppend);
      g_pacsWorker.pendingAppend.clear();
    }

    // Ранний preview: не с первой крохи, а когда в лучшей серии уже есть объём.
    if (!g_pacsWorker.opened) {
      const std::string best = pacsBestUid(g_pacsWorker.byUid, {});
      if (!best.empty()) {
        const auto& slot = g_pacsWorker.byUid[best];
        if (slot.series.slices.size() >= 16 || finishComplete) {
          g_pacsWorker.openUid = best;
          g_pacsWorker.opened = true;
          apply->adopt = true;
          apply->adoptUid = best;
          apply->adoptSeries = slot.series;
        }
      }
    } else if (finishComplete) {
      // Догружаем ту серию, которую уже открыли превью, а не «лучшую»:
      // иначе поверх пользовательской раскладки/фьюжна прилетала чужая серия.
      const std::string uid = !g_pacsWorker.openUid.empty()
                                  ? g_pacsWorker.openUid
                                  : pacsBestUid(g_pacsWorker.byUid, {});
      if (!uid.empty()) {
        apply->adopt = true;
        apply->adoptUid = uid;
        apply->adoptSeries = g_pacsWorker.byUid[uid].series;
        apply->appendSlices.clear();
        apply->appendUid.clear();
        g_pacsWorker.openUid = uid;
      }
    }

    g_pacsWorker.lastPost = now;
    pacsPostApply(std::move(apply));

    if (finishComplete) {
      std::lock_guard<std::mutex> lock(g_pacsWorker.mutex);
      g_pacsWorker.finished = false;
      g_pacsWorker.opened = false;
      g_pacsWorker.openUid.clear();
      g_pacsWorker.byUid.clear();
      g_pacsWorker.seen.clear();
      g_pacsWorker.pendingAppend.clear();
      g_pacsWorker.folder.clear();
      g_pacsWorker.fileCount = 0;
      g_pacsWorker.diskFiles.clear();
      g_pacsWorker.diskIndex = 0;
      g_pacsWorker.diskListed = false;
    } else if (wantFinish) {
      // Ещё не добили диск: короткий sleep, чтобы UI успел применить порцию.
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      g_pacsWorker.cv.notify_one();
    }
  }
}

void pacsEnsureWorker() {
  if (g_pacsWorker.running) return;
  g_pacsWorker.running = true;
  g_pacsWorker.stop = false;
  g_pacsWorker.thread = std::thread([] {
    pacsWorkerMain();
    g_pacsWorker.running = false;
  });
  g_pacsWorker.thread.detach();
}


// Обновление срезов текущей серии по ходу/в конце C-STORE без сброса
// раскладки, фьюжна, окна и активной панели.
void softRefreshStreamSeries(pet::DicomSeries series) {
  if (series.slices.empty()) return;
  const int oldIndex = g_state.sliceIndex;
  std::vector<int> paneSlices(kMaxPanes);
  for (int i = 0; i < kMaxPanes; ++i) paneSlices[i] = g_panes[i].sliceIndex;
  g_state.series = std::move(series);
  g_state.synthetic = false;
  g_state.cache.clear();
  releaseVolumeTextures(g_state);
  g_state.volumeVoxels.clear();
  g_state.volumeDepth = 0;
  g_state.sliceCount = static_cast<int>(g_state.series.slices.size());
  g_state.sliceIndex = std::clamp(oldIndex, 0, std::max(g_state.sliceCount - 1, 0));
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i].sliceIndex =
        std::clamp(paneSlices[static_cast<std::size_t>(i)], 0, std::max(g_state.sliceCount - 1, 0));
    g_paneDirty[i] = true;
  }
  g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  g_pacsStreamOpened = true;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  // Фьюжн aligned-кэш мог устареть по числу срезов — только пометить эпоху.
  ++g_frameEpoch;
}

void applyAdoptedSeries(pet::DicomSeries series, const std::wstring& folder, bool keepLayout) {
  // Сначала сбрасываем панели: clearPaneSeries обменивает g_state.series со
  // слотом панели, поэтому новую серию кладём уже после сброса.
  if (!keepLayout) resetViewForNewStudy();
  g_state.series = std::move(series);
  g_state.synthetic = false;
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
  g_state.suvMode = kSuvBw;
  g_state.suvPeak = 0.0;
  if (!keepLayout) {
    g_state.viewMode = 0;
    g_state.mprIndex = 0;
  }
  g_state.mprCenterPending = true;
  releaseVolumeTextures(g_state);
  g_state.sliceCount = static_cast<int>(g_state.series.slices.size());
  g_state.sliceIndex = keepLayout ? g_state.sliceCount / 2 : 0;
  if (keepLayout) preparePanesForSeries();
  g_state.sliceWidth = 0;
  g_state.sliceHeight = 0;
  g_state.sliceDirty = true;
  setWindowLevelFromSeries();
  std::wstring title = widen(g_state.series.description);
  if (title.empty()) {
    title = widen(g_state.series.modality.empty() ? "DICOM" : g_state.series.modality);
  }
  g_state.title = title;
  g_seriesPanel.root = narrow(seriesRoot(folder));
  g_seriesPanel.listedRoot = g_seriesPanel.root;
  g_seriesPanel.fusion = -1;
  g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  g_pacsStreamOpened = !g_state.series.slices.empty();
  g_allPanesDirty = true;
}

void applyPacsStreamResult(LPARAM payload) {
  std::unique_ptr<PacsStreamApply> apply(reinterpret_cast<PacsStreamApply*>(payload));
  if (!apply) return;
  g_pacsStreamCount = apply->fileCount;
  g_pacsStreamFolder = apply->folder;

  if (!apply->panelRecords.empty()) {
    std::map<std::string, std::vector<std::uint8_t>> thumbsByUid;
    std::map<std::string, std::string> previewByUid;
    for (std::size_t i = 0; i < g_seriesPanel.records.size() && i < g_seriesPanel.thumbs.size();
         ++i) {
      const std::string& uid = g_seriesPanel.records[i].uid;
      if (!uid.empty() && !g_seriesPanel.thumbs[i].empty()) {
        thumbsByUid[uid] = std::move(g_seriesPanel.thumbs[i]);
        previewByUid[uid] = g_seriesPanel.records[i].previewPath;
      }
    }
    g_seriesPanel.root = narrow(apply->folder);
    g_seriesPanel.listedRoot = g_seriesPanel.root;
    g_seriesPanel.visible = true;
    g_seriesPanel.records = std::move(apply->panelRecords);
    g_seriesPanel.thumbs.assign(g_seriesPanel.records.size(), {});
    for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
      const auto found = thumbsByUid.find(g_seriesPanel.records[i].uid);
      // Сохраняем превью только если средний срез не сменился.
      if (found != thumbsByUid.end() &&
          previewByUid[g_seriesPanel.records[i].uid] == g_seriesPanel.records[i].previewPath) {
        g_seriesPanel.thumbs[i] = std::move(found->second);
      }
    }
    // Превью по UID сохранены; пустые добирает tickSeriesThumbs с начала.
    g_thumbPending = 0;
    g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  }

  if (apply->adopt && !apply->adoptSeries.slices.empty()) {
    if (g_pacsStreamOpened) {
      // Пользователь уже смотрит исследование: не подменяем другой серией.
      if (apply->adoptUid == g_state.series.seriesInstanceUid) {
        softRefreshStreamSeries(std::move(apply->adoptSeries));
      }
      // Иначе только panelRecords выше обновили список — раскладку не трогаем.
    } else {
      applyAdoptedSeries(std::move(apply->adoptSeries), apply->folder, false);
    }
  } else if (!apply->appendUid.empty() && !apply->appendSlices.empty() &&
             apply->appendUid == g_state.series.seriesInstanceUid) {
    pet::DicomSeries& target = g_state.series;
    for (const pet::DicomSlice& slice : apply->appendSlices) {
      bool duplicate = false;
      for (const pet::DicomSlice& existing : target.slices) {
        if (existing.path == slice.path && existing.frame == slice.frame) {
          duplicate = true;
          break;
        }
      }
      if (duplicate) continue;
      auto at = std::lower_bound(target.slices.begin(), target.slices.end(), slice,
                                 [](const pet::DicomSlice& a, const pet::DicomSlice& b) {
                                   return a.position < b.position;
                                 });
      target.slices.insert(at, slice);
      ++g_pacsStreamSlices;
    }
    g_state.sliceCount = static_cast<int>(target.slices.size());
    g_state.sliceIndex = std::clamp(g_state.sliceIndex, 0, std::max(g_state.sliceCount - 1, 0));
    for (int i = 0; i < kMaxPanes; ++i) {
      g_panes[i].sliceIndex =
          std::clamp(g_panes[i].sliceIndex, 0, std::max(g_state.sliceCount - 1, 0));
    }
    g_state.sliceDirty = true;
  }

  beginLoadProgress(L"Получение из ПАКС: файлов " + std::to_wstring(g_pacsStreamCount) +
                    L" · серий " + std::to_wstring(g_seriesPanel.records.size()) +
                    L" · срезов " + std::to_wstring(g_state.sliceCount));
  updateLoadProgress(L"", g_pacsStreamCount, 0);

  if (apply->finished) {
    endLoadProgress();
    const bool hadOpen = g_pacsStreamOpened;
    g_pacsStreamOpened = false;
    g_pacsStreamFolder.clear();
    g_pacsStreamSeen.clear();
    g_pacsStreamSlices = 0;
    g_pacsStreamCount = 0;
    // Сбрасываем только GPU-кэш объёма, чтобы MPR пересобрал данные.
    // Центр MPR и раскладку не трогаем, если пользователь уже работал.
    g_state.cache.clear();
    releaseVolumeTextures(g_state);
    g_state.volumeVoxels.clear();
    g_state.volumeDepth = 0;
    if (!hadOpen) g_state.mprCenterPending = true;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
  }
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void streamPacsStudy(const std::wstring& folder, std::size_t count, bool finished,
                     const std::vector<std::string>* newFiles) {
  if (folder.empty()) return;
  pacsEnsureWorker();

  {
    std::lock_guard<std::mutex> lock(g_pacsWorker.mutex);
    if (g_pacsWorker.folder != folder) {
      g_pacsWorker.folder = folder;
      g_pacsWorker.fileCount = 0;
      g_pacsWorker.finished = false;
      g_pacsWorker.queue.clear();
      g_pacsWorker.reset = true;
      g_pacsStreamFolder = folder;
      g_pacsStreamOpened = false;
      g_pacsStreamCount = 0;
      g_pacsStreamSeen.clear();
      g_pacsStreamSlices = 0;
      g_seriesPanel.root = narrow(folder);
      g_seriesPanel.visible = true;
      g_seriesPanel.records.clear();
      g_seriesPanel.thumbs.clear();
      g_thumbPending = 0;
    }
    if (count > g_pacsWorker.fileCount) g_pacsWorker.fileCount = count;
    if (count > g_pacsStreamCount) g_pacsStreamCount = count;
    if (newFiles) {
      for (const std::string& path : *newFiles) g_pacsWorker.queue.push_back(path);
    }
    if (finished) g_pacsWorker.finished = true;
  }
  g_pacsWorker.cv.notify_one();

  beginLoadProgress(L"Получение из ПАКС: файлов " + std::to_wstring(g_pacsStreamCount));
  updateLoadProgress(L"", g_pacsStreamCount, 0);
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void setPacsOpenMode(int mode) {
  g_pacsOpenMode.store(mode);
}

int pacsOpenMode() {
  return g_pacsOpenMode.load();
}

void appendStudyFromPacs(const std::wstring& folder) {
  if (folder.empty()) return;
  const bool hadSeries = !g_state.series.slices.empty();
  if (!hadSeries) {
    // Нечего сохранять — открываем как обычное исследование в ЭТОМ окне.
    setPacsOpenMode(0);
    openDroppedStudy({folder});
    return;
  }
  if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
    pacs_dialog::setStatus(L"Разбор серий для добавления…");
  }
  // listDicomSeries на больших исследованиях долгий — прокачиваем очередь,
  // иначе окно «замирает» и следующий клик «Скачать» кажется мёртвым.
  beginLoadProgress(L"Добавление исследования");
  appendSeriesFromRoot(folder);
  endLoadProgress();
  g_seriesPanel.visible = true;
  g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

#ifdef _WIN32
// Кавычки аргумента командной строки по правилам CommandLineToArgvW:
// обратные слэши перед кавычкой и перед закрывающей кавычкой удваиваются.
std::wstring quoteCommandLineArg(const std::wstring& arg) {
  std::wstring out = L"\"";
  std::size_t slashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    if (c == L'"') {
      out.append(slashes * 2 + 1, L'\\');
    } else {
      out.append(slashes, L'\\');
    }
    slashes = 0;
    out.push_back(c);
  }
  out.append(slashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}
#endif

// Папки, скачанные из ПАКС режимом «Открыть в другом окне» (по одной на
// серию/исследование), копятся до конца пакета и уходят ОДНОМУ новому
// процессу — все выбранные серии открываются вместе в одном окне.
std::vector<std::wstring> g_pacsNewWindowPending;

void openPacsFoldersInNewWindow(const std::vector<std::wstring>& folders);

void queuePacsFolderForNewWindow(const std::wstring& folder, bool finalJob) {
  if (!folder.empty() &&
      std::find(g_pacsNewWindowPending.begin(), g_pacsNewWindowPending.end(), folder) ==
          g_pacsNewWindowPending.end()) {
    g_pacsNewWindowPending.push_back(folder);
  }
  if (!finalJob) return;
  std::vector<std::wstring> batch;
  batch.swap(g_pacsNewWindowPending);
  if (!batch.empty()) openPacsFoldersInNewWindow(batch);
}

void openPacsFolderInNewWindow(const std::wstring& folder) {
  if (folder.empty()) return;
  openPacsFoldersInNewWindow({folder});
}

void openPacsFoldersInNewWindow(const std::vector<std::wstring>& folders) {
  std::vector<std::wstring> clean;
  for (const std::wstring& folder : folders) {
    if (!folder.empty()) clean.push_back(folder);
  }
  if (clean.empty()) return;
#ifndef _WIN32
  if (!linuxLaunchViewer(clean))
    showWarning(g_state.window, "не удалось открыть другое окно", L"Aegleum");
#else
  wchar_t module[32768] = {0};
  GetModuleFileNameW(nullptr, module, 32768);
  std::wstring command = quoteCommandLineArg(module);
  for (const std::wstring& folder : clean) {
    command.push_back(L' ');
    command += quoteCommandLineArg(folder);
  }
  // Ограничение CreateProcessW — 32767 символов. Если папок очень много,
  // передаём список файлом (--open-list <файл>, UTF-8, по пути в строке).
  std::wstring listFile;
  if (command.size() > 32000 && clean.size() > 1) {
    wchar_t temp[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, temp);
    listFile = std::wstring(temp) + L"pet-viewer-open-list-" +
               std::to_wstring(GetCurrentProcessId()) + L"-" +
               std::to_wstring(GetTickCount64()) + L".txt";
    std::string body;
    for (const std::wstring& folder : clean) body += narrow(folder) + "\n";
    FILE* f = _wfopen(listFile.c_str(), L"wb");
    if (!f) {
      showWarning(g_state.window, "не удалось открыть другое окно", L"Aegleum");
      return;
    }
    std::fwrite(body.data(), 1, body.size(), f);
    std::fclose(f);
    command = quoteCommandLineArg(module) + L" --open-list " + quoteCommandLineArg(listFile);
  }
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION info{};
  std::vector<wchar_t> cmdline(command.begin(), command.end());
  cmdline.push_back(0);
  if (!CreateProcessW(module, cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                      &startup, &info)) {
    if (!listFile.empty()) DeleteFileW(listFile.c_str());
    showWarning(g_state.window, "не удалось открыть другое окно", L"Aegleum");
    return;
  }
  if (info.hThread) CloseHandle(info.hThread);
  if (info.hProcess) CloseHandle(info.hProcess);
#endif
}

void openStudyFromPacs(const std::wstring& folder) {
  openDroppedStudy({folder});
}
