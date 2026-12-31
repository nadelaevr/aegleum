// coreg_workspace.hpp — extracted from native/src/main.cpp (Sprint Phase 2 modular refactor).
// Coregistration / compare / subtract workspace: panel, workflows and background job outcome.
//
// Included verbatim, in the original order, from native/src/main.cpp. It relies on the
// declarations that precede the #include there (same translation unit), so it is not a
// standalone header. Keep the include position unchanged.
#pragma once

int coregDefaultMovingRecord(int fixedRecord) {
  if (g_state.fusionLoaded) return -2;  // фьюжн
  if (g_seriesPanel.records.size() >= 2) {
    int other = 0;
    if (fixedRecord >= 0 && fixedRecord + 1 < static_cast<int>(g_seriesPanel.records.size()))
      other = fixedRecord + 1;
    else if (fixedRecord > 0)
      other = fixedRecord - 1;
    return other;
  }
  return -1;
}

bool coregLoadNiftiPath(const std::string& path, pet::VolumeGrid& grid, pet::DicomSeries* keepSeries,
                        std::string& error) {
  pet::NiftiVolume nifti;
  if (!pet::loadNiftiFile(path, nifti, error)) return false;
  pet::NiftiViewerVolume packed;
  if (!pet::niftiToViewerVolume(nifti, path, packed, error)) return false;
  pet::fillVolumeGeometry(packed.series, packed.series.width, packed.series.height,
                          static_cast<int>(packed.series.slices.size()), grid);
  grid.voxels = std::move(packed.voxels);
  if (keepSeries) *keepSeries = std::move(packed.series);
  return true;
}

bool coregLoadRecordVolume(int record, pet::VolumeGrid& grid, pet::DicomSeries* keepSeries,
                           std::string& error) {
  if (record == -2) {
    if (!g_state.fusionLoaded || g_state.fusionVolume.empty()) {
      error = "фьюжн не загружен";
      return false;
    }
    grid = g_state.fusionVolume;
    if (keepSeries) *keepSeries = g_state.fusionSeries;
    return true;
  }
  if (record < 0) {
    if (g_state.series.slices.empty()) {
      error = "нет активной серии";
      return false;
    }
    // NIfTI / memoryVolume: воксели уже в volumeVoxels, DICOM-файлов нет.
    if (g_state.memoryVolume && !g_state.volumeVoxels.empty() && g_state.volumeWidth > 0 &&
        g_state.volumeHeight > 0 && g_state.volumeDepth > 0) {
      pet::fillVolumeGeometry(g_state.series, g_state.volumeWidth, g_state.volumeHeight,
                              g_state.volumeDepth, grid);
      grid.voxels = g_state.volumeVoxels;
      if (keepSeries) *keepSeries = g_state.series;
      return true;
    }
    if (!pet::buildVolumeGrid(g_state.series, grid, error)) return false;
    if (keepSeries) *keepSeries = g_state.series;
    return true;
  }
  if (record >= static_cast<int>(g_seriesPanel.records.size())) {
    error = "нет такой серии в списке";
    return false;
  }
  const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(record)];
  if (!rec.files.empty() && pet::isNiftiPath(rec.files.front())) {
    return coregLoadNiftiPath(rec.files.front(), grid, keepSeries, error);
  }
  if (pet::isNiftiPath(rec.firstPath)) {
    return coregLoadNiftiPath(rec.firstPath, grid, keepSeries, error);
  }
  pet::DicomSeries series;
  // Корень: папка серии (firstPath/files), а не g_seriesPanel.root — иначе
  // «Добавить к текущему» / --append из другой папки не находится при корегистрации.
  std::wstring root = widen(g_seriesPanel.root);
  if (!rec.files.empty()) {
    root = widePath(nativePath(widen(rec.files.front())).parent_path());
  } else if (!rec.firstPath.empty()) {
    const auto fp = nativePath(widen(rec.firstPath));
    root = widePath(std::filesystem::is_directory(fp) ? fp : fp.parent_path());
  }
  if (!pet::scanDicom(narrow(root), series, error, {}, scanUidForRecord(rec.uid), &rec.files)) {
    return false;
  }
  if (!pet::buildVolumeGrid(series, grid, error)) return false;
  if (keepSeries) *keepSeries = std::move(series);
  return true;
}

std::wstring coregRecordLabel(int record) {
  if (record == -2) {
    if (!g_state.fusionLoaded) return L"(фьюжн не загружен)";
    std::wstring s = L"Фьюжн: ";
    s += widen(g_state.fusionSeries.description.empty() ? g_state.fusionSeries.modality
                                                        : g_state.fusionSeries.description);
    return s;
  }
  if (record < 0) {
    std::wstring s = L"Активная: ";
    s += g_state.title.empty() ? L"серия" : g_state.title;
    return s;
  }
  if (record >= static_cast<int>(g_seriesPanel.records.size())) return L"(нет)";
  const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(record)];
  std::wstring s = widen(rec.modality);
  if (!rec.seriesNumber.empty()) s += L" #" + widen(rec.seriesNumber);
  if (!s.empty()) s += L" · ";
  s += widen(rec.description.empty() ? rec.uid.substr(0, 12) : rec.description);
  if (rec.studyDate.size() >= 8) {
    s += L" (" + widen(rec.studyDate.substr(6, 2) + "." + rec.studyDate.substr(4, 2) + "." +
                       rec.studyDate.substr(2, 2)) + L")";
  }
  if (s.size() > 46) s = s.substr(0, 44) + L"…";
  return s;
}

// --- UX: умный автовыбор серий для «Сравнение и вычитание» ---
static bool coregIsAnatomyMod(const std::string& m) {
  return m == "MR" || m == "CT" || m == "MG" || m == "US";
}

static int coregFindPetForStudy(const std::string& studyUid) {
  // 1) Если пользователь уже наложил конкретную ПЭТ-серию этого исследования
  //    (например, AC/MAC с SUV во вкладке «Просмотр»), берём именно её —
  //    а не первую попавшуюся NAC-серию без калибровки SUV.
  auto matchLoadedPet = [&](const pet::DicomSeries& s) -> int {
    if (s.modality != "PT" || s.seriesInstanceUid.empty()) return -1;
    const int idx = seriesPanelIndex(s.seriesInstanceUid);
    if (idx < 0) return -1;
    const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(idx)];
    if (!studyUid.empty() && !rec.studyUid.empty() && rec.studyUid != studyUid) return -1;
    return idx;
  };
  if (g_state.fusionLoaded) {
    const int hit = matchLoadedPet(g_state.fusionSeries);
    if (hit >= 0) return hit;
  }
  for (int p = 0; p < kMaxPanes; ++p) {
    if (g_paneFusion[p].loaded) {
      const int hit = matchLoadedPet(g_paneFusion[p].series);
      if (hit >= 0) return hit;
    }
  }
  for (const WorkspaceTab& tab : g_tabs) {
    if (!tab.occupied) continue;
    for (int p = 0; p < kMaxPanes; ++p) {
      if (tab.fusion[p].loaded) {
        const int hit = matchLoadedPet(tab.fusion[p].series);
        if (hit >= 0) return hit;
      }
    }
  }

  // 2) Иначе выбираем лучшую количественную ПЭТ-серию (AC/MAC/Q.Clear/TOF выше NAC/MIP).
  int best = -1;
  int bestScore = -1000000;
  for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
    const pet::SeriesRecord& r = g_seriesPanel.records[static_cast<std::size_t>(i)];
    if (r.modality != "PT") continue;
    if (!studyUid.empty() && r.studyUid != studyUid) continue;
    const int score = pet::scorePetSeriesForFusion(r.description, r.sliceCount);
    if (score > bestScore) {
      bestScore = score;
      best = i;
    }
  }
  return best;
}

static int coregFindAnatomyForStudy(const std::string& studyUid) {
  int best = -1;
  int bestScore = -1;
  for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
    const pet::SeriesRecord& r = g_seriesPanel.records[static_cast<std::size_t>(i)];
    if (!studyUid.empty() && r.studyUid != studyUid) continue;
    if (!coregIsAnatomyMod(r.modality)) continue;
    int score = r.sliceCount;
    const std::string d = r.description;
    // Prefer T1 / Dixon / in-phase style anatomy for PET-MR fusion.
    if (d.find("T1") != std::string::npos || d.find("t1") != std::string::npos) score += 5000;
    if (d.find("DIXON") != std::string::npos || d.find("Dixon") != std::string::npos) score += 3000;
    if (d.find("FLAIR") != std::string::npos) score += 2000;
    if (score > bestScore) {
      bestScore = score;
      best = i;
    }
  }
  return best;
}

static int coregPaneRecord(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return -1;
  std::string uid;
  if (pane == g_activeSeriesPane) uid = g_state.series.seriesInstanceUid;
  else if (g_paneSeries[pane].loaded) uid = g_paneSeries[pane].uid;
  if (uid.empty()) return -1;
  return seriesPanelIndex(uid);
}

void coregSmartAutoSelect() {
  const int n = static_cast<int>(g_seriesPanel.records.size());
  if (n <= 0) {
    g_coreg.fixedRecord = -1;
    g_coreg.movingRecord = -1;
    g_coreg.status = L"Нет серий в списке — откройте папку с исследованиями";
    return;
  }

  // 1) Если в двух окнах уже разные серии — берём их.
  const int p0 = coregPaneRecord(0);
  const int p1 = (g_layout >= 2) ? coregPaneRecord(1) : -1;
  if (p0 >= 0 && p1 >= 0 && p0 != p1) {
    g_coreg.fixedRecord = p0;   // A / Новое / Окно 1
    g_coreg.movingRecord = p1;  // B / Старое / Окно 2
    const auto& a = g_seriesPanel.records[static_cast<std::size_t>(p0)];
    const auto& b = g_seriesPanel.records[static_cast<std::size_t>(p1)];
    g_coreg.withPetFusion =
        coregFindPetForStudy(a.studyUid) >= 0 || coregFindPetForStudy(b.studyUid) >= 0;
    g_coreg.status = L"Окна уже заполнены — можно запускать";
    return;
  }

  // 2) Группируем исследования по studyUid (fallback: studyDate).
  struct StudyBucket {
    std::string key;
    std::string date;
    std::string studyUid;
    std::vector<int> indices;
  };
  std::vector<StudyBucket> studies;
  for (int i = 0; i < n; ++i) {
    const pet::SeriesRecord& r = g_seriesPanel.records[static_cast<std::size_t>(i)];
    std::string key = r.studyUid.empty() ? (r.studyDate + "|" + r.patientName) : r.studyUid;
    StudyBucket* bucket = nullptr;
    for (StudyBucket& s : studies) {
      if (s.key == key) {
        bucket = &s;
        break;
      }
    }
    if (!bucket) {
      studies.push_back(StudyBucket{key, r.studyDate, r.studyUid, {}});
      bucket = &studies.back();
    }
    bucket->indices.push_back(i);
    if (bucket->date.empty() && !r.studyDate.empty()) bucket->date = r.studyDate;
    if (bucket->studyUid.empty() && !r.studyUid.empty()) bucket->studyUid = r.studyUid;
  }
  std::sort(studies.begin(), studies.end(),
            [](const StudyBucket& a, const StudyBucket& b) { return a.date > b.date; });

  auto pickInStudy = [&](const StudyBucket& s, bool wantPet) -> int {
    if (wantPet) {
      const int pet = coregFindPetForStudy(s.studyUid);
      if (pet >= 0) return pet;
    }
    if (g_coreg.uiMode == 0) {
      const int anat = coregFindAnatomyForStudy(s.studyUid);
      if (anat >= 0) return anat;
    } else {
      // Subtract: prefer matching modality pairs (PT-PT, else FLAIR/MR).
      const int pet = coregFindPetForStudy(s.studyUid);
      if (pet >= 0) return pet;
      const int anat = coregFindAnatomyForStudy(s.studyUid);
      if (anat >= 0) return anat;
    }
    return s.indices.empty() ? -1 : s.indices.front();
  };

  if (studies.size() >= 2) {
    const bool preferPet = (g_coreg.uiMode == 1) ||
                           (coregFindPetForStudy(studies[0].studyUid) >= 0 &&
                            coregFindPetForStudy(studies[1].studyUid) >= 0);
    g_coreg.fixedRecord = pickInStudy(studies[0], preferPet && g_coreg.uiMode == 1);
    g_coreg.movingRecord = pickInStudy(studies[1], preferPet && g_coreg.uiMode == 1);
    // Compare: anatomy for registration + PET fusion checkbox.
    if (g_coreg.uiMode == 0) {
      const int aAnat = coregFindAnatomyForStudy(studies[0].studyUid);
      const int bAnat = coregFindAnatomyForStudy(studies[1].studyUid);
      if (aAnat >= 0) g_coreg.fixedRecord = aAnat;
      if (bAnat >= 0) g_coreg.movingRecord = bAnat;
      g_coreg.withPetFusion =
          coregFindPetForStudy(studies[0].studyUid) >= 0 &&
          coregFindPetForStudy(studies[1].studyUid) >= 0;
    } else {
      g_coreg.withPetFusion = false;
    }
    g_coreg.status = L"Авто: новое vs старое исследование";
    return;
  }

  // 3) Одно исследование — две разные серии.
  if (n >= 2) {
    g_coreg.withPetFusion = false;
    auto pickPair = [&](bool wantPet) {
      if (wantPet) {
        std::vector<int> pets;
        for (int i = 0; i < n; ++i) {
          if (g_seriesPanel.records[static_cast<std::size_t>(i)].modality == "PT") pets.push_back(i);
        }
        if (pets.size() >= 2) return std::make_pair(pets[0], pets[1]);
      }
      // Одна модальность, две серии: предпочитаем различающиеся описанием.
      for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
          const auto& a = g_seriesPanel.records[static_cast<std::size_t>(i)];
          const auto& b = g_seriesPanel.records[static_cast<std::size_t>(j)];
          if (!a.modality.empty() && a.modality == b.modality && a.description != b.description) {
            return std::make_pair(i, j);
          }
        }
      }
      for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
          const auto& a = g_seriesPanel.records[static_cast<std::size_t>(i)];
          const auto& b = g_seriesPanel.records[static_cast<std::size_t>(j)];
          if (!a.modality.empty() && a.modality == b.modality) return std::make_pair(i, j);
        }
      }
      return std::make_pair(0, 1);
    };
    const auto pair = pickPair(g_coreg.uiMode == 1);
    g_coreg.fixedRecord = pair.first;
    g_coreg.movingRecord = pair.second;
    g_coreg.status = L"Авто: две серии одного исследования";
    return;
  }
  g_coreg.fixedRecord = 0;
  g_coreg.movingRecord = -1;
  g_coreg.status = L"Нужна вторая серия / исследование";
}

void coregEnsureRecordsDistinct() {
  if (g_coreg.fixedRecord >= 0 && g_coreg.fixedRecord == g_coreg.movingRecord) {
    g_coreg.movingRecord = coregDefaultMovingRecord(g_coreg.fixedRecord);
    if (g_coreg.movingRecord == g_coreg.fixedRecord) {
      for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
        if (i != g_coreg.fixedRecord) {
          g_coreg.movingRecord = i;
          break;
        }
      }
    }
  }
}

static int coregPetSibling(int record) {
  if (record < 0 || record >= static_cast<int>(g_seriesPanel.records.size())) return -1;
  return coregFindPetForStudy(g_seriesPanel.records[static_cast<std::size_t>(record)].studyUid);
}

void finishCompareWorkflow() {
  g_coreg.compact = true;
  g_coreg.visible = true;
  g_coreg.subtractDisplayPane = -1;
  g_coreg.pendingWorkflow = 0;
  g_coreg.status = L"● Связано";
  if (g_coreg.linkParams.hasRigid()) {
    wchar_t buf[96];
    swprintf(buf, 96, L"● Связано · Δ %.1f/%.1f/%.1f мм", g_coreg.linkParams.translateX,
             g_coreg.linkParams.translateY, g_coreg.linkParams.translateZ);
    g_coreg.status = buf;
  }
  g_syncMode = 1;
  ++g_frameEpoch;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void clearPaneFusionSlot(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return;
  if (g_activeSeriesPane == pane) {
    g_state.fusionLoaded = false;
    g_state.fusionVisible = false;
    g_state.fusionSubtract = false;
    g_state.fusionVolume = pet::VolumeGrid{};
    g_state.fusionSeries = pet::DicomSeries{};
    g_state.fusionParams = pet::FusionParams{};
    g_state.suv = pet::SuvCalibration{};
    g_state.suvLbm = pet::SuvCalibration{};
    g_state.suvMode = kSuvRaw;
    g_state.suvPeak = 0.0;
  }
  g_paneFusion[pane] = PaneFusion{};
  g_panes[pane].layer = 0;
  g_panes[pane].ignoreFusionMap = true;
}

void finishSubtractWorkflow() {
  // 1×3: Новое | Старое | Разница. Без ПЭТ-фьюжна (t67u) — только выбранные серии.
  setLayout(1, 3);
  const int recA = g_coreg.subtractSlotA >= 0 ? g_coreg.subtractSlotA : g_coreg.fixedRecord;
  const int recB = g_coreg.subtractSlotB >= 0 ? g_coreg.subtractSlotB : g_coreg.movingRecord;
  g_coreg.fixedRecord = recA;
  g_coreg.movingRecord = recB;
  g_coreg.subtractSlotA = -1;
  g_coreg.subtractSlotB = -1;
  if (recA >= 0) applySeriesToPane(recA, 0);
  if (recB >= 0) applySeriesToPane(recB, 1);
  if (recA >= 0) applySeriesToPane(recA, 2);  // подложка разницы = геометрия Нового

  // Явно сбросить любой унаследованный/авто-ПЭТ на всех трёх окнах.
  for (int p = 0; p < 3 && p < kMaxPanes; ++p) clearPaneFusionSlot(p);
  g_coreg.subtractPetsReady = false;
  g_coreg.subtractOldPet = pet::VolumeGrid{};
  g_coreg.subtractNewPet = pet::VolumeGrid{};

  // Если А и Б — сами ПЭТ, захватить их как пару для ΔSUV (не фьюжн-оверлей).
  auto modalityOf = [](int rec) -> std::string {
    if (rec < 0 || rec >= static_cast<int>(g_seriesPanel.records.size())) return {};
    return g_seriesPanel.records[static_cast<std::size_t>(rec)].modality;
  };
  if (modalityOf(recA) == "PT" && modalityOf(recB) == "PT") {
    // Серии в окнах уже ПЭТ — положить объёмы в subtract* через primary series.
    activatePaneSeries(0);
    if (g_state.series.modality == "PT" && !g_state.volumeVoxels.empty()) {
      pet::fillVolumeGeometry(g_state.series, g_state.volumeWidth, g_state.volumeHeight,
                              g_state.volumeDepth, g_coreg.subtractNewPet);
      g_coreg.subtractNewPet.voxels = g_state.volumeVoxels;
    } else {
      std::string err;
      coregLoadRecordVolume(recA, g_coreg.subtractNewPet, nullptr, err);
    }
    activatePaneSeries(1);
    if (g_state.series.modality == "PT" && !g_state.volumeVoxels.empty()) {
      pet::fillVolumeGeometry(g_state.series, g_state.volumeWidth, g_state.volumeHeight,
                              g_state.volumeDepth, g_coreg.subtractOldPet);
      g_coreg.subtractOldPet.voxels = g_state.volumeVoxels;
    } else {
      std::string err;
      coregLoadRecordVolume(recB, g_coreg.subtractOldPet, nullptr, err);
    }
    g_coreg.subtractPetsReady =
        !g_coreg.subtractNewPet.empty() && !g_coreg.subtractOldPet.empty();
  }

  g_coreg.fixedPane = 0;
  g_coreg.movingPane = 1;
  g_coreg.subtractDisplayPane = 2;
  g_coreg.compareMode = true;
  g_coreg.linkActive = true;
  g_coreg.subtract = true;
  g_coreg.subtractRange = 1.0;
  g_coreg.subtractHud = false;
  // t71u: флаги фьюжна окон НЕ трогаем — окно разницы определяется
  // g_coreg.subtract + subtractDisplayPane (по номеру панели).
  g_syncMode = 1;

  // Разница: layer=-1 чтобы renderOne шёл в buildFusionFrame даже без PET overlay.
  g_panes[0].layer = 0;
  g_panes[1].layer = 0;
  g_panes[2].layer = -1;
  g_panes[2].ignoreFusionMap = true;

  const int saved = g_activePane;
  storePane(saved);
  g_activePane = 0;
  restorePaneView(0);
  activatePaneSeries(0);
  g_coreg.subtract = true;
  syncSlicesFromActive();
  if (g_layout >= 3) {
    g_panes[2].sliceIndex = g_panes[0].sliceIndex;
    g_panes[2].viewMode = g_panes[0].viewMode;
    g_panes[2].mprIndex = g_panes[0].mprIndex;
  }
  g_activePane = saved;
  restorePaneView(saved);
  activatePaneSeries(saved);

  g_coreg.compact = true;
  g_coreg.visible = true;
  g_coreg.pendingWorkflow = 0;
  {
    wchar_t buf[128];
    swprintf(buf, 128, L"● Вычитание · порог %d%%",
             static_cast<int>(std::lround(g_coreg.subtractThreshold * 100.0)));
    g_coreg.status = buf;
  }
  ++g_frameEpoch;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}


void runCompareWorkflow() {
  coregEnsureRecordsDistinct();
  if (g_coreg.fixedRecord < 0 || g_coreg.movingRecord < 0 ||
      g_coreg.fixedRecord == g_coreg.movingRecord) {
    g_coreg.status = L"Выберите две разные серии (Новое и Старое)";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  setLayout(1, 2);
  applySeriesToPane(g_coreg.fixedRecord, 0);
  applySeriesToPane(g_coreg.movingRecord, 1);
  // Сначала чисто; ПЭТ только по явной галке (не наследовать из Просмотра).
  clearPaneFusionSlot(0);
  clearPaneFusionSlot(1);
  // Если одна из выбранных серий — ПЭТ, а в исследовании есть анатомия (МРТ/КТ),
  // для корегистрации берём анатомическую основу и накладываем ПЭТ поверх.
  auto maybeSwapPetToAnatomy = [](int& rec) {
    if (rec < 0 || rec >= static_cast<int>(g_seriesPanel.records.size())) return;
    const auto& r = g_seriesPanel.records[static_cast<std::size_t>(rec)];
    if (r.modality == "PT") {
      const int anat = coregFindAnatomyForStudy(r.studyUid);
      if (anat >= 0 && anat != rec) {
        rec = anat;
        g_coreg.withPetFusion = true;
      }
    }
  };
  const int origFixed = g_coreg.fixedRecord;
  const int origMoving = g_coreg.movingRecord;
  maybeSwapPetToAnatomy(g_coreg.fixedRecord);
  maybeSwapPetToAnatomy(g_coreg.movingRecord);
  if (g_coreg.fixedRecord == g_coreg.movingRecord) {
    g_coreg.fixedRecord = origFixed;
    g_coreg.movingRecord = origMoving;
  } else {
    if (g_coreg.fixedRecord != origFixed) applySeriesToPane(g_coreg.fixedRecord, 0);
    if (g_coreg.movingRecord != origMoving) applySeriesToPane(g_coreg.movingRecord, 1);
  }
  if (g_coreg.withPetFusion) {
    const int petA = coregPetSibling(g_coreg.fixedRecord);
    const int petB = coregPetSibling(g_coreg.movingRecord);
    if (petA >= 0) fusePetOntoPane(petA, 0);
    if (petB >= 0) fusePetOntoPane(petB, 1);
    if (petA >= 0 && g_activePane != 0) activatePane(0);
  }
  g_coreg.compareMode = true;
  g_coreg.applyNeighbor = false;
  g_coreg.subtractDisplayPane = -1;
  g_state.fusionSubtract = false;
  g_coreg.subtract = false;
  g_coreg.pendingWorkflow = 1;
  g_coreg.busy = true;
  g_coreg.status = L"Идёт расчёт…";
  // Всегда считаем (не «тихо открыть панель»).
  if (!g_coreg.visible) g_coreg.visible = true;
  if (g_state.window) {
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);  // t68u: мгновенный отклик кнопки
  }
  runCoregistrationTool();
}

void runSubtractWorkflow() {
  coregEnsureRecordsDistinct();
  if (g_coreg.fixedRecord < 0 || g_coreg.movingRecord < 0 ||
      g_coreg.fixedRecord == g_coreg.movingRecord) {
    g_coreg.status = L"Выберите две разные серии (А = Новое, Б = Старое)";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  // Slot A/B могут быть ПЭТ — для rigid-регистрации берём анатомию того же study,
  // а исходные слоты запомним, чтобы finishSubtractWorkflow открыл правильные серии.
  const int slotA = g_coreg.fixedRecord;
  const int slotB = g_coreg.movingRecord;
  int regA = slotA;
  int regB = slotB;
  if (regA >= 0 && regA < static_cast<int>(g_seriesPanel.records.size()) &&
      g_seriesPanel.records[static_cast<std::size_t>(regA)].modality == "PT") {
    const int anat = coregFindAnatomyForStudy(
        g_seriesPanel.records[static_cast<std::size_t>(regA)].studyUid);
    if (anat >= 0) regA = anat;
  }
  if (regB >= 0 && regB < static_cast<int>(g_seriesPanel.records.size()) &&
      g_seriesPanel.records[static_cast<std::size_t>(regB)].modality == "PT") {
    const int anat = coregFindAnatomyForStudy(
        g_seriesPanel.records[static_cast<std::size_t>(regB)].studyUid);
    if (anat >= 0) regB = anat;
  }
  if (regA == regB) {
    // Оба слота указывают на одну и ту же анатомию (например, две ПЭТ-серии
    // одного исследования или анатомии нет) — регистрируем сами выбранные серии.
    regA = slotA;
    regB = slotB;
  }
  auto uidOf = [](int rec) -> std::string {
    if (rec < 0 || rec >= static_cast<int>(g_seriesPanel.records.size())) return {};
    return g_seriesPanel.records[static_cast<std::size_t>(rec)].uid;
  };
  const bool linkMatches = g_coreg.linkActive && g_coreg.linkParams.hasRigid() &&
                           !g_coreg.linkFixedUid.empty() &&
                           g_coreg.linkFixedUid == uidOf(regA) &&
                           g_coreg.linkMovingUid == uidOf(regB);
  if (linkMatches) {
    // Уже есть transform для этой же пары — сразу 1×3 вычитание (слоты = выбранные серии).
    g_coreg.subtractSlotA = slotA;
    g_coreg.subtractSlotB = slotB;
    g_coreg.fixedRecord = slotA;
    g_coreg.movingRecord = slotB;
    finishSubtractWorkflow();
    return;
  }
  // Сначала корегистрация анатомии; в finish вернём слоты A/B.
  g_coreg.subtractSlotA = slotA;
  g_coreg.subtractSlotB = slotB;
  g_coreg.fixedRecord = regA;
  g_coreg.movingRecord = regB;
  // pending: после coreg finishSubtractWorkflow откроет PET sibling по study.
  setLayout(1, 2);
  applySeriesToPane(regA, 0);
  applySeriesToPane(regB, 1);
  g_coreg.compareMode = true;
  g_coreg.applyNeighbor = false;
  g_coreg.pendingWorkflow = 2;
  g_coreg.busy = true;
  g_coreg.status = L"Идёт расчёт…";
  if (!g_coreg.visible) g_coreg.visible = true;
  if (g_state.window) {
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);  // t68u: мгновенный отклик кнопки
  }
  runCoregistrationTool();
}


void openCoregPanel() {
  // t64u/t65u: результаты коррегистрации — в отдельной модульной вкладке.
  if (g_uiMenu.visible) g_uiMenu.visible = false;
  openCoregWorkspace();
}

void closeCoregPanel() {
  closeCoregWorkspace();
}

void cycleCoregRecord(int& record, bool movingSlot) {
  const int n = static_cast<int>(g_seriesPanel.records.size());
  // Порядок: -1 (активная), затем 0..n-1, и для moving ещё -2 (фьюжн).
  std::vector<int> opts;
  opts.push_back(-1);
  for (int i = 0; i < n; ++i) opts.push_back(i);
  if (movingSlot) opts.push_back(-2);
  int at = 0;
  for (std::size_t i = 0; i < opts.size(); ++i) {
    if (opts[i] == record) { at = static_cast<int>(i); break; }
  }
  record = opts[static_cast<std::size_t>((at + 1) % static_cast<int>(opts.size()))];
}

bool sameModalityGuess(const pet::DicomSeries& a, const pet::DicomSeries& b) {
  return pet::shouldUseNccForSeries(a.modality, a.description, b.modality, b.description);
}

void runCoregistrationTool() {
  // Всегда считаем. Если панели нет — откроем её (не «тихий» no-op).
  if (!g_coreg.visible) {
    g_coreg.visible = true;
    g_coreg.compact = false;
  }
  if (g_coreg.fixedRecord < 0 || g_coreg.movingRecord < 0) {
    coregSmartAutoSelect();
  }
  if (g_coreg.fixedRecord >= 0 && g_coreg.fixedRecord == g_coreg.movingRecord) {
    g_coreg.busy = false;
    g_coreg.status = L"Нужны две РАЗНЫЕ серии — поправьте Новое/Старое";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  if (g_coregJob.running.load()) return;
  activatePaneSeries(g_activePane);
  std::string error;
  pet::DicomSeries fixedSeries;
  pet::DicomSeries movingSeries;
  beginLoadProgress(L"Корегистрация: загрузка объёмов…");
  if (g_state.window) UpdateWindow(g_state.window);
  if (!coregLoadRecordVolume(g_coreg.fixedRecord, g_coreg.fixedGrid, &fixedSeries, error)) {
    endLoadProgress();
    g_coreg.busy = false;
    if (g_state.quiet) {
      std::ofstream(std::filesystem::temp_directory_path() / "pv-coreg-fail.txt") << "fixed " << error;
      g_coreg.status = L"Ошибка эталона";
    }
    showWarning(g_state.window, error, L"Корегистрация");
    return;
  }
  if (!coregLoadRecordVolume(g_coreg.movingRecord, g_coreg.movingGrid,
                             g_coreg.movingRecord == -2 ? nullptr : &movingSeries, error)) {
    endLoadProgress();
    g_coreg.busy = false;
    if (g_state.quiet) {
      std::ofstream(std::filesystem::temp_directory_path() / "pv-coreg-fail.txt") << "moving " << error;
      g_coreg.status = L"Ошибка совмещаемой";
    }
    showWarning(g_state.window, error, L"Корегистрация");
    return;
  }
  const bool useNcc =
      g_coreg.metricMode == 1   ? true
      : g_coreg.metricMode == 2 ? false
                                : ((g_coreg.movingRecord != -2) &&
                                   sameModalityGuess(fixedSeries, movingSeries));
  const bool movingIsPet = g_coreg.movingRecord == -2 || movingSeries.modality == "PT";
  pet::FusionParams start = g_state.fusionParams;
  start.translateX = start.translateY = start.translateZ = 0.0;
  start.rotateXDeg = start.rotateYDeg = start.rotateZDeg = 0.0;

  g_coregJob.fixedRecord = g_coreg.fixedRecord;
  g_coregJob.movingRecord = g_coreg.movingRecord;
  g_coregJob.movingIsPet = movingIsPet;
  g_coregJob.useNcc = useNcc;
  g_coregJob.wantAligned = g_coreg.applyNeighbor && !g_coreg.compareMode && g_coreg.movingRecord != -2 && !movingIsPet;
  g_coregJob.fixedSeries = fixedSeries;
  g_coregJob.movingSeries = std::move(movingSeries);
  g_coregJob.params = start;
  g_coregJob.message.clear();
  g_coregJob.ok = false;
  g_coregJob.alignedReady = false;
  g_coregJob.percent.store(0);
  g_coregJob.lastPost = 0;
  g_coregJob.running.store(true);
  g_coreg.status = L"Расчёт…";
  g_coreg.subtract = g_state.fusionSubtract;
  updateLoadProgress(L"Корегистрация…", 0, 100);
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);

  const HWND window = g_state.window;
  std::thread worker([window, start, useNcc]() {
    pet::FusionParams params = start;
    std::string text;
    auto progressCb = [window](int percent, const std::string& stage) {
      g_coregJob.percent.store(percent);
      {
        std::lock_guard<std::mutex> lock(g_coregJob.mutex);
        g_coregJob.stage = stage;
      }
      const ULONGLONG now = GetTickCount64();
      if (now - g_coregJob.lastPost > 80) {
        g_coregJob.lastPost = now;
        if (window && IsWindow(window)) PostMessageW(window, kMsgCoregProgress, 0, 0);
      }
    };
    pet::CoregReport report{};
    const bool ok = pet::estimateRigidCoregistration(g_coreg.fixedGrid, g_coreg.movingGrid,
                                                     params, text, useNcc, progressCb, &report);
    bool alignedReady = false;
    if (ok && g_coregJob.wantAligned) {
      progressCb(99, "ресемпл в геометрию фиксированной");
      alignedReady =
          pet::resampleOntoRigid(g_coreg.movingGrid, g_coreg.fixedGrid, params, g_coreg.aligned);
    }
    {
      std::lock_guard<std::mutex> lock(g_coregJob.mutex);
      g_coregJob.ok = ok;
      g_coregJob.message = text;
      g_coregJob.params = params;
      g_coregJob.report = report;
      g_coregJob.alignedReady = alignedReady;
    }
    if (window && IsWindow(window)) PostMessageW(window, kMsgCoregDone, 0, 0);
  });
  worker.detach();
}

// Применение результата корегистрации (UI-поток, после kMsgCoregDone).
void applyCoregistrationOutcome() {
  bool ok = false;
  bool alignedReady = false;
  std::string text;
  pet::FusionParams params;
  pet::CoregReport report{};
  {
    std::lock_guard<std::mutex> lock(g_coregJob.mutex);
    ok = g_coregJob.ok;
    alignedReady = g_coregJob.alignedReady;
    text = g_coregJob.message;
    params = g_coregJob.params;
    report = g_coregJob.report;
  }
  g_coregJob.running.store(false);
  g_coreg.busy = false;
  g_coreg.chromePress = -1;

  if (!ok) {
    g_coreg.status = L"Ошибка";
    showWarning(g_state.window, text.empty() ? "корегистрация не удалась" : text,
                L"Корегистрация");
    return;
  }
  activatePaneSeries(g_activePane);
  g_coreg.lastReport = report;
  g_coreg.hasReport = true;
  g_coreg.status = widen(text);

  const int fixedRecord = g_coregJob.fixedRecord;
  const int movingRecord = g_coregJob.movingRecord;

  auto armLink = [&]() {
    g_coreg.linkActive = true;
    g_coreg.linkParams = params;
    g_coreg.linkFixedUid = g_coregJob.fixedSeries.seriesInstanceUid;
    g_coreg.linkMovingUid = g_coregJob.movingSeries.seriesInstanceUid;
    if (!g_coreg.fixedGrid.empty()) {
      pet::volumePointMm(g_coreg.fixedGrid, g_coreg.fixedGrid.width / 2,
                         g_coreg.fixedGrid.height / 2, g_coreg.fixedGrid.depth / 2,
                         g_coreg.linkCenter);
    }
    g_coreg.fixedPane = 0;
    g_coreg.movingPane = 1;
    g_syncMode = 1;
    // Сразу выставить срез окна 2 на ту же анатомию, что у окна 1 (через linkParams).
    const int savedActive = g_activePane;
    storePane(savedActive);
    g_activePane = g_coreg.fixedPane;
    restorePaneView(g_coreg.fixedPane);
    activatePaneSeries(g_coreg.fixedPane);
    syncSlicesFromActive();
    g_activePane = savedActive;
    restorePaneView(savedActive);
    activatePaneSeries(savedActive);
  };

  if (movingRecord == -2) {
    // Двигаемая — уже загруженный фьюжн этого окна: просто новые параметры.
    g_state.fusionParams = params;
    g_state.fusionVisible = true;
    g_coreg.status += L" · фьюжн обновлён";
  } else if (g_coreg.compareMode && !g_coregJob.movingIsPet) {
    // Сравнение двух исследований: каждое окно сохраняет свою анатомию и свой
    // фьюжн; связь — только через linkParams для синхронной прокрутки.
    // Не вызываем applySeriesToPane заново: он сбрасывает layer/фьюжн и убивает
    // T1+PET наложение, которое --fuse/--fuse2 уже положили в окна.
    if (g_layout < 2) setLayout(1, 2);
    auto paneNeedsSeries = [&](int pane, int record) {
      if (record < 0 || record >= static_cast<int>(g_seriesPanel.records.size())) return false;
      const std::string& want = g_seriesPanel.records[static_cast<std::size_t>(record)].uid;
      if (want.empty()) return true;
      if (pane == g_activeSeriesPane) return g_state.series.seriesInstanceUid != want;
      if (pane >= 0 && pane < kMaxPanes && g_paneSeries[pane].loaded)
        return g_paneSeries[pane].uid != want;
      return true;
    };
    if (fixedRecord >= 0 && paneNeedsSeries(0, fixedRecord)) applySeriesToPane(fixedRecord, 0);
    if (movingRecord >= 0 && paneNeedsSeries(1, movingRecord)) applySeriesToPane(movingRecord, 1);
    // Вернуть слой фьюжна, если ПЭТ всё ещё в слоте окна.
    for (int pi = 0; pi < g_layout && pi < kMaxPanes; ++pi) {
      const bool hasPet = (pi == g_activeSeriesPane) ? g_state.fusionLoaded
                                                     : g_paneFusion[pi].loaded;
      if (hasPet) {
        g_panes[pi].layer = -1;
        g_panes[pi].ignoreFusionMap = false;
      }
    }
    if (g_state.fusionLoaded || g_paneFusion[0].loaded || g_paneFusion[1].loaded) {
      g_state.fusionVisible = true;
      if (g_state.map == pet::ColourMap::Gray) g_state.map = pet::ColourMap::HotIron;
    }
    armLink();
    g_coreg.neighborReady = false;
    g_coreg.status += L" · окна связаны (сравнение)";
  } else {
    // Фиксированная серия открывается в активном окне, если её там ещё нет.
    if (fixedRecord >= 0) {
      const std::string& activeUid = g_state.series.seriesInstanceUid;
      const std::string& wantUid = g_coregJob.fixedSeries.seriesInstanceUid;
      if (wantUid.empty() || activeUid != wantUid) applySeriesToPane(fixedRecord, g_activePane);
    }
    if (g_coregJob.movingIsPet) {
      // ПЭТ — в слой фьюжна этого окна (без повторного чтения файлов).
      g_state.fusionSeries = std::move(g_coregJob.movingSeries);
      g_state.fusionVolume = std::move(g_coreg.movingGrid);
      g_state.fusionLoaded = true;
      g_state.fusionVisible = true;
      g_state.fusionSubtract = false;
      g_state.suv = pet::calibrateSuv(g_state.fusionSeries.pet);
      g_state.suvLbm =
          pet::calibrateSuv(g_state.fusionSeries.pet, pet::SuvNormalization::LeanBodyMass);
      g_state.suvMode = g_state.suv.available ? kSuvBw : kSuvRaw;
      if (g_state.map == pet::ColourMap::Gray) g_state.map = pet::ColourMap::HotIron;
      const int pane = g_activePane;
      g_panes[pane].layer = -1;
      g_panes[pane].ignoreFusionMap = false;
      g_state.fusionParams = params;
      g_coreg.status += L" · фьюжн в окне";
      g_seriesPanel.fusion = seriesPanelIndex(g_state.fusionSeries.seriesInstanceUid);
    } else if (alignedReady) {
      // Не ПЭТ: совмещённую двигаемую — в соседнее окно (ресемпл).
      if (g_layout < 2) setLayout(1, 2);
      g_coreg.neighborReady = true;
      g_coreg.alignedSliceCount = g_coreg.aligned.depth;
      g_coreg.fixedPane = 0;
      g_coreg.movingPane = 1;
      if (fixedRecord >= 0) applySeriesToPane(fixedRecord, 0);
      if (movingRecord >= 0) applySeriesToPane(movingRecord, 1);
      g_panes[1].layer = 0;
      g_panes[1].ignoreFusionMap = true;
      g_state.sliceCount = g_coreg.aligned.depth;
      g_state.volumeWidth = g_coreg.aligned.width;
      g_state.volumeHeight = g_coreg.aligned.height;
      g_state.volumeDepth = g_coreg.aligned.depth;
      g_panes[1].sliceIndex =
          std::clamp(g_panes[0].sliceIndex, 0, std::max(g_coreg.aligned.depth - 1, 0));
      g_syncMode = 1;
      armLink();  // даже после ресемпла link полезен для курсора
      g_coreg.status += L" · соседнее окно совмещено";
    } else {
      // Нет ресемпла — всё равно связываем окна transform'ом.
      if (g_layout < 2) setLayout(1, 2);
      if (fixedRecord >= 0) applySeriesToPane(fixedRecord, 0);
      if (movingRecord >= 0) applySeriesToPane(movingRecord, 1);
      armLink();
      g_coreg.status += L" · окна связаны";
    }
  }
  if (g_coreg.pendingWorkflow == 2) {
    // Вычитание: даже если двигаемая серия — ПЭТ (ветка фьюжна выше, armLink
    // там не вызывался), transform и центр поворота обязаны попасть в linkParams/
    // linkCenter, иначе карта разницы или синхрон окон считаются без совмещения.
    g_coreg.linkActive = true;
    g_coreg.linkParams = params;
    g_coreg.linkFixedUid = g_coregJob.fixedSeries.seriesInstanceUid;
    g_coreg.linkMovingUid = g_coregJob.movingSeries.seriesInstanceUid;
    if (!g_coreg.fixedGrid.empty()) {
      pet::volumePointMm(g_coreg.fixedGrid, g_coreg.fixedGrid.width / 2,
                         g_coreg.fixedGrid.height / 2, g_coreg.fixedGrid.depth / 2,
                         g_coreg.linkCenter);
    }
    g_coreg.fixedPane = 0;
    g_coreg.movingPane = 1;
    g_syncMode = 1;
  }
  ++g_frameEpoch;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_coreg.pendingWorkflow == 1) {
    finishCompareWorkflow();
  } else if (g_coreg.pendingWorkflow == 2) {
    finishSubtractWorkflow();
  } else if (g_coreg.compareMode) {
    g_coreg.compact = true;
  }
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void resetCoregistration() {
  g_state.fusionParams.translateX = g_state.fusionParams.translateY =
      g_state.fusionParams.translateZ = 0.0;
  g_state.fusionParams.rotateXDeg = g_state.fusionParams.rotateYDeg =
      g_state.fusionParams.rotateZDeg = 0.0;
  g_state.fusionSubtract = false;
  g_coreg.neighborReady = false;
  g_coreg.linkActive = false;
  g_coreg.linkParams = pet::FusionParams{};
  g_coreg.aligned = pet::ResampledVolume{};
  g_coreg.subtract = false;
  g_coreg.subtractDisplayPane = -1;
  g_coreg.pendingWorkflow = 0;
  g_coreg.compact = false;
  g_coreg.subtractPetsReady = false;
  g_coreg.subtractSlotA = -1;
  g_coreg.subtractSlotB = -1;
  g_coreg.linkFixedUid.clear();
  g_coreg.linkMovingUid.clear();
  g_coreg.hasReport = false;
  g_coreg.lastReport = pet::CoregReport{};
  g_coreg.revealActive = false;
  g_coreg.revealDragging = false;
  g_coreg.manualAlignMode = false;
  g_coreg.manualDragging = false;
  g_coreg.manualRotating = false;
  g_coreg.status = L"Сброшено";
  ++g_frameEpoch;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void toggleCoregSubtract() {
  g_coreg.uiMode = 1;
  if (!g_coreg.visible) openCoregPanel();
  else {
    g_coreg.compact = false;
    coregSmartAutoSelect();
  }
  runSubtractWorkflow();
}

// Варианты выпадающего списка серий: активная (-1), все записи списка серий
// (0..n-1), для двигаемой ещё текущий фьюжн (-2).
std::vector<int> coregDropdownOptions(bool movingSlot) {
  std::vector<int> options;
  const int n = static_cast<int>(g_seriesPanel.records.size());
  options.push_back(-1);
  for (int i = 0; i < n; ++i) options.push_back(i);
  if (movingSlot) options.push_back(-2);
  return options;
}

// Выпадающее меню выбора серии для фиксированной/двигаемой строки панели.
void showCoregRecordMenu(bool movingSlot) {
  if (!g_state.window) return;
  HMENU menu = CreatePopupMenu();
  if (!menu) return;
  const std::vector<int> options = coregDropdownOptions(movingSlot);
  const int current = movingSlot ? g_coreg.movingRecord : g_coreg.fixedRecord;
  for (std::size_t i = 0; i < options.size(); ++i) {
    const std::wstring label = coregRecordLabel(options[i]);
    const UINT flags = MF_STRING | (options[i] == current ? MF_CHECKED : 0);
    AppendMenuW(menu, flags, 1000 + static_cast<UINT>(i), label.c_str());
  }
  POINT point{0, 0};
  GetCursorPos(&point);
  SetForegroundWindow(g_state.window);
  const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, 0,
                                     g_state.window, nullptr);
  DestroyMenu(menu);
  if (command >= 1000) {
    const std::size_t index = static_cast<std::size_t>(command - 1000);
    if (index < options.size()) {
      if (movingSlot) {
        g_coreg.movingRecord = options[index];
      } else {
        g_coreg.fixedRecord = options[index];
      }
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
  }
}


void drawCoregSubtractLegend(HDC dc, int width, int height) {
  if (!g_coreg.subtract || g_coreg.subtractDisplayPane < 0) return;
  if (g_coreg.subtractDisplayPane >= g_layout) return;
  // Строго внутри окна разницы (paneRect уже учитывает sidebar/tabs/chrome).
  const RECT area = paneRect(g_coreg.subtractDisplayPane, width, height);
  const int boxW = std::clamp(g_coreg.subtractMap, 0, 3) == 0 ? 118 : 150;
  const int boxH = 44;
  const int left = area.left + 10;
  const int top = std::max(area.top + 10, area.bottom - boxH - 10);
  SetBkMode(dc, TRANSPARENT);
  // Фон легенды
  RECT box{left, top, left + boxW, top + boxH};
  HBRUSH bg = CreateSolidBrush(RGB(12, 16, 24));
  FillRect(dc, &box, bg);
  DeleteObject(bg);
  if (std::clamp(g_coreg.subtractMap, 0, 3) == 0) {
    // + Новое
    RECT sw1{left + 6, top + 8, left + 22, top + 20};
    HBRUSH rbr = CreateSolidBrush(RGB(230, 80, 30));
    FillRect(dc, &sw1, rbr);
    DeleteObject(rbr);
    SetTextColor(dc, RGB(230, 235, 245));
    TextOutW(dc, left + 28, top + 6, L"+ Новое", 7);
    // - Ушло
    RECT sw2{left + 6, top + 26, left + 22, top + 38};
    HBRUSH bbr = CreateSolidBrush(RGB(40, 140, 230));
    FillRect(dc, &sw2, bbr);
    DeleteObject(bbr);
    TextOutW(dc, left + 28, top + 24, L"- Ушло", 6);
  } else {
    // t74: карта по модулю |Δ| — легенда без знака.
    const wchar_t* name = g_coreg.subtractMap == 1   ? L"|Δ| серый"
                          : g_coreg.subtractMap == 2 ? L"|Δ| hot iron"
                                                     : L"|Δ| радуга";
    SetTextColor(dc, RGB(230, 235, 245));
    TextOutW(dc, left + 8, top + 15, name, std::wcslen(name));
    SetTextColor(dc, RGB(160, 175, 195));
    TextOutW(dc, left + 8, top + 29, L"светлее = больше", 16);
  }
  if (g_coreg.subtractHud) {
    wchar_t hud[128];
    swprintf(hud, 128, L"Δ шкала ×%.2f · порог %d%%", g_coreg.subtractRange,
             static_cast<int>(std::lround(g_coreg.subtractThreshold * 100.0)));
    RECT hb{area.left + 10, area.top + 10, area.left + 250, area.top + 32};
    HBRUSH hbg = CreateSolidBrush(RGB(12, 16, 24));
    FillRect(dc, &hb, hbg);
    DeleteObject(hbg);
    SetTextColor(dc, RGB(235, 240, 250));
    DrawTextW(dc, hud, -1, &hb, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
  if (g_coreg.manualAlignMode) {
    RECT mb{area.left + 10, area.top + (g_coreg.subtractHud ? 38 : 10),
            std::min(area.right - 10, area.left + 390),
            area.top + (g_coreg.subtractHud ? 60 : 32)};
    HBRUSH mbg = CreateSolidBrush(RGB(28, 52, 84));
    FillRect(dc, &mb, mbg);
    DeleteObject(mbg);
    SetTextColor(dc, RGB(235, 245, 255));
    DrawTextW(dc, L"✥ Двигать B: ЛКМ — сдвиг · Shift+ЛКМ / колесо — поворот", -1, &mb,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
  if (g_coreg.revealActive) {
    const int pw = area.right - area.left;
    const int ph = area.bottom - area.top;
    const int cx = area.left + static_cast<int>(std::lround(g_coreg.revealNormX * pw));
    const int cy = area.top + static_cast<int>(std::lround(g_coreg.revealNormY * ph));
    const int hw = static_cast<int>(std::lround(g_coreg.revealSizeFrac * 0.5 * pw));
    const int hh = static_cast<int>(std::lround(g_coreg.revealSizeFrac * 0.5 * ph));
    HPEN pen = CreatePen(PS_DOT, 1, RGB(110, 210, 255));
    HGDIOBJ oldP = SelectObject(dc, pen);
    HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, cx - hw, cy - hh, cx + hw, cy + hh);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(pen);
  }
}

void drawCoregPanel(HDC dc, int width, int height) {
  ensureWorkspaceInit();
  const int coregIdx = findWorkspaceTab(L"coreg");
  const bool onCoreg = coregIdx >= 0 && g_activeTab == coregIdx;
  if (!onCoreg || !g_coreg.visible) {
    g_coreg.bounds = RECT{0, 0, 0, 0};
    g_coreg.tabCompareRect = g_coreg.tabSubtractRect = g_coreg.primaryRect = {};
    g_coreg.badgeReanchorRect = g_coreg.badgeSettingsRect = g_coreg.badgeResetRect = {};
    return;
  }

  auto button = [&](RECT& out, int id, int x, int y, int w, int h, const wchar_t* label, bool active) {
    out = RECT{x, y, x + w, y + h};
    const bool hover = (g_coreg.chromeHover == id);
    const bool press = (g_coreg.chromePress == id);
    COLORREF fill = active ? RGB(40, 110, 180) : RGB(36, 44, 58);
    COLORREF border = active ? RGB(90, 160, 220) : RGB(70, 90, 120);
    if (hover && !press) {
      fill = active ? RGB(52, 130, 205) : RGB(48, 60, 82);
      border = RGB(120, 185, 255);
    }
    if (press) {
      fill = RGB(28, 90, 160);
      border = RGB(160, 210, 255);
    }
    HBRUSH br = CreateSolidBrush(fill);
    FillRect(dc, &out, br);
    DeleteObject(br);
    HPEN pen = CreatePen(PS_SOLID, hover || press || active ? 2 : 1, border);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, out.left, out.top, out.right, out.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, press ? RGB(255, 255, 255) : RGB(220, 230, 245));
    RECT tr = out;
    DrawTextW(dc, label, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  };

  const int top0 = kPanelHeight + (g_tabs.size() > 1 ? kTabBarHeight : 0);
  const int barH = g_coreg.compact ? kCoregBarCompact : kCoregBarSetup;
  g_coreg.bounds = RECT{0, top0, width, top0 + barH};
  HBRUSH bg = CreateSolidBrush(ui_tokens::kSurfaceElevated);
  FillRect(dc, &g_coreg.bounds, bg);
  DeleteObject(bg);
  HPEN edge = CreatePen(PS_SOLID, 1, ui_tokens::kBorderHairline);
  HGDIOBJ oldPen = SelectObject(dc, edge);
  MoveToEx(dc, 0, top0 + barH - 1, nullptr);
  LineTo(dc, width, top0 + barH - 1);
  SelectObject(dc, oldPen);
  DeleteObject(edge);
  SetBkMode(dc, TRANSPARENT);

  auto coregTooltip = [&](int id) -> const wchar_t* {
    switch (id) {
      case 15: return L"Привязать по текущим срезам (обновить ΔZ по окнам 1 и 2)";
      case 8:  return L"Открыть настройки корегистрации и выбора серий";
      case 9:  return L"Сбросить корегистрацию и вычитание";
      case 13:
        return g_coreg.metricMode == 0
                   ? L"Метрика: Авто (NCC для одного контраста, NMI+∇ для разных) — нажмите для смены"
                   : (g_coreg.metricMode == 1
                          ? L"Метрика: NCC (один контраст) — нажмите для смены"
                          : L"Метрика: NMI+∇ (разные модальности/контрасты) — нажмите для смены");
      case 14: {
        const int m = std::clamp(g_coreg.subtractMode, 0, 2);
        return m == 0 ? L"Вычитание: Сырой (A − B) — нажмите для смены (Сырой / Норм / Окно)"
                      : (m == 1 ? L"Вычитание: Нормализованный (маска тела) — нажмите для смены"
                                : L"Вычитание: Оконный W(A) − W(B) — нажмите для смены");
      }
      case 16: return L"Толщина усреднения (slab): 1 / 3 / 5 срезов вдоль нормали";
      case 12: return L"Палитра карты вычитания: знак / серый / hot iron / радуга";
      case 5:  return L"Уменьшить порог шума карты вычитания (−5%)";
      case 6:  return L"Увеличить порог шума карты вычитания (+5%)";
      case 17: return L"Форточка (reveal window): проверка совмещения (ЛКМ — двигать, Shift+колесо — размер)";
      case 18: return L"Двигать B вручную в плоскости (ЛКМ — сдвиг, Shift+ЛКМ / колесо — поворот)";
      default: return nullptr;
    }
  };

  if (g_coreg.compact) {
    const int bh = barH - 8;
    const int by = top0 + 4;
    int rx = width - 8;
    rx -= 30; button(g_coreg.badgeResetRect, 9, rx, by, 30, bh, L"↺", false); rx -= 4;
    rx -= 30; button(g_coreg.badgeSettingsRect, 8, rx, by, 30, bh, L"⚙", false); rx -= 4;
    rx -= 30; button(g_coreg.badgeReanchorRect, 15, rx, by, 30, bh, L"⌖", false); rx -= 8;
    if (g_coreg.subtract) {
      rx -= 30; button(g_coreg.manualRect, 18, rx, by, 30, bh, L"✥", g_coreg.manualAlignMode); rx -= 4;
      rx -= 30; button(g_coreg.revealRect, 17, rx, by, 30, bh, L"◫", g_coreg.revealActive); rx -= 4;
      rx -= 26; button(g_coreg.thrPlusRect, 6, rx, by, 26, bh, L"+", false); rx -= 2;
      rx -= 26; button(g_coreg.thrMinusRect, 5, rx, by, 26, bh, L"−", false); rx -= 4;
      rx -= 30; button(g_coreg.mapRect, 12, rx, by, 30, bh, L"◐", false); rx -= 4;
      wchar_t slabLab[8];
      swprintf(slabLab, 8, L"%d×", g_coreg.subtractSlab);
      rx -= 32; button(g_coreg.slabRect, 16, rx, by, 32, bh, slabLab, g_coreg.subtractSlab > 1); rx -= 4;
      const wchar_t* smLab = g_coreg.subtractMode == 0 ? L"Δ" : (g_coreg.subtractMode == 1 ? L"N" : L"W");
      rx -= 30; button(g_coreg.subModeRect, 14, rx, by, 30, bh, smLab, g_coreg.subtractMode == 2); rx -= 6;
    } else {
      g_coreg.manualRect = g_coreg.revealRect = g_coreg.thrPlusRect = g_coreg.thrMinusRect = {};
      g_coreg.mapRect = g_coreg.slabRect = g_coreg.subModeRect = {};
    }
    const wchar_t* metLab = g_coreg.metricMode == 0 ? L"A" : (g_coreg.metricMode == 1 ? L"C" : L"M");
    rx -= 30; button(g_coreg.metricRect, 13, rx, by, 30, bh, metLab, g_coreg.metricMode != 0); rx -= 8;

    RECT textR{12, top0, std::max(60, rx), top0 + barH};
    const wchar_t* tip = g_coreg.chromePress < 0 ? coregTooltip(g_coreg.chromeHover) : nullptr;
    if (tip) {
      SetTextColor(dc, RGB(230, 240, 255));
      DrawTextW(dc, tip, -1, &textR,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else if (g_coreg.hasReport) {
      const int ovPct = static_cast<int>(std::lround(g_coreg.lastReport.overlapAfter * 100.0));
      COLORREF stCol = ovPct < 35 ? RGB(255, 110, 95)
                                  : (ovPct < 65 ? RGB(245, 195, 85) : RGB(120, 220, 160));
      SetTextColor(dc, stCol);
      wchar_t st[220];
      swprintf(st, 220, L"%ls %.3f→%.3f · перекрытие %d%%%ls · Δ %.1f/%.1f/%.1f мм",
               g_coreg.lastReport.usedNcc ? L"NCC" : L"NMI+∇",
               g_coreg.lastReport.scoreBefore, g_coreg.lastReport.scoreAfter, ovPct,
               ovPct < 65 ? L" ⚠" : L"", g_coreg.linkParams.translateX,
               g_coreg.linkParams.translateY, g_coreg.linkParams.translateZ);
      DrawTextW(dc, st, -1, &textR,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else {
      SetTextColor(dc, RGB(120, 220, 160));
      DrawTextW(dc, g_coreg.status.c_str(), -1, &textR,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    g_coreg.tabCompareRect = g_coreg.tabSubtractRect = g_coreg.primaryRect = {};
    g_coreg.fixedRow = g_coreg.movingRow = g_coreg.swapRect = g_coreg.fuseCheckRect = {};
    g_coreg.closeRect = {};
    return;
  }

  // Setup strip: mode | A | swap | B | options | run  — не перекрывает viewport.
  button(g_coreg.tabCompareRect, 1, 8, top0 + 6, 150, 26, L"Сравнение (2 окна)", g_coreg.uiMode == 0);
  button(g_coreg.tabSubtractRect, 2, 162, top0 + 6, 150, 26, L"Вычитание (А − Б)", g_coreg.uiMode == 1);

  {
    const wchar_t* la = g_coreg.uiMode == 0 ? L"Новое" : L"А";
    SetTextColor(dc, RGB(150, 170, 195));
    TextOutW(dc, 8, top0 + 40, la, std::wcslen(la));
  }
  g_coreg.fixedRow = RECT{50, top0 + 36, 280, top0 + 62};
  {
    HBRUSH br = CreateSolidBrush(RGB(32, 40, 54));
    FillRect(dc, &g_coreg.fixedRow, br);
    DeleteObject(br);
    SetTextColor(dc, RGB(230, 235, 245));
    RECT tr = g_coreg.fixedRow;
    InflateRect(&tr, -6, 0);
    const std::wstring lab = coregRecordLabel(g_coreg.fixedRecord);
    DrawTextW(dc, lab.c_str(), -1, &tr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }
  button(g_coreg.swapRect, 3, 286, top0 + 36, 32, 26, L"⇄", false);
  {
    const wchar_t* lb = g_coreg.uiMode == 0 ? L"Старое" : L"Б";
    SetTextColor(dc, RGB(150, 170, 195));
    TextOutW(dc, 324, top0 + 40, lb, std::wcslen(lb));
  }
  g_coreg.movingRow = RECT{380, top0 + 36, 620, top0 + 62};
  {
    HBRUSH br = CreateSolidBrush(RGB(32, 40, 54));
    FillRect(dc, &g_coreg.movingRow, br);
    DeleteObject(br);
    SetTextColor(dc, RGB(230, 235, 245));
    RECT tr = g_coreg.movingRow;
    InflateRect(&tr, -6, 0);
    const std::wstring lab = coregRecordLabel(g_coreg.movingRecord);
    DrawTextW(dc, lab.c_str(), -1, &tr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }

  {
    const wchar_t* metLab =
        g_coreg.metricMode == 0 ? L"Авто" : (g_coreg.metricMode == 1 ? L"NCC" : L"NMI");
    button(g_coreg.metricRect, 13, 322, top0 + 6, 54, 26, metLab, g_coreg.metricMode != 0);
  }

  if (g_coreg.uiMode == 0) {
    g_coreg.fuseCheckRect = RECT{630, top0 + 36, 790, top0 + 62};
    SetTextColor(dc, RGB(200, 215, 235));
    wchar_t fuseLab[64];
    swprintf(fuseLab, 64, L"%ls С ПЭТ-фьюжном", g_coreg.withPetFusion ? L"☑" : L"☐");
    TextOutW(dc, 636, top0 + 40, fuseLab, std::wcslen(fuseLab));
    g_coreg.thrMinusRect = g_coreg.thrPlusRect = g_coreg.mapRect = {};
    g_coreg.subModeRect = g_coreg.slabRect = g_coreg.revealRect = g_coreg.manualRect = {};
    button(g_coreg.primaryRect, 7, width - 220, top0 + 34, 208, 30,
           g_coreg.busy ? L"Идёт расчёт…" : L"Скоррегистрировать", true);
  } else {
    g_coreg.fuseCheckRect = {};
    int cx = 630;
    const wchar_t* smLab = g_coreg.subtractMode == 0 ? L"Δ" : (g_coreg.subtractMode == 1 ? L"N" : L"W");
    button(g_coreg.subModeRect, 14, cx, top0 + 36, 30, 26, smLab, g_coreg.subtractMode == 2); cx += 34;
    wchar_t slabLab[8];
    swprintf(slabLab, 8, L"%d×", g_coreg.subtractSlab);
    button(g_coreg.slabRect, 16, cx, top0 + 36, 34, 26, slabLab, g_coreg.subtractSlab > 1); cx += 38;
    button(g_coreg.mapRect, 12, cx, top0 + 36, 30, 26, L"◐", false); cx += 34;
    button(g_coreg.thrMinusRect, 5, cx, top0 + 36, 26, 26, L"−", false); cx += 28;
    button(g_coreg.thrPlusRect, 6, cx, top0 + 36, 26, 26, L"+", false); cx += 32;
    button(g_coreg.revealRect, 17, cx, top0 + 36, 30, 26, L"◫", g_coreg.revealActive); cx += 34;
    button(g_coreg.manualRect, 18, cx, top0 + 36, 30, 26, L"✥", g_coreg.manualAlignMode);
    button(g_coreg.primaryRect, 7, width - 220, top0 + 34, 208, 30,
           g_coreg.busy ? L"Идёт расчёт…" : L"Скоррегистрировать", true);
  }

  g_coreg.statusRect = RECT{8, top0 + 68, width - 12, top0 + barH - 4};
  const wchar_t* setupTip = g_coreg.chromePress < 0 ? coregTooltip(g_coreg.chromeHover) : nullptr;
  if (setupTip) {
    SetTextColor(dc, RGB(220, 235, 255));
    DrawTextW(dc, setupTip, -1, &g_coreg.statusRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  } else {
    SetTextColor(dc, RGB(140, 160, 185));
    DrawTextW(dc, g_coreg.status.c_str(), -1, &g_coreg.statusRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }
  g_coreg.closeRect = {};  // закрытие — крестик на вкладке
}

bool coregPanelHit(int x, int y) {
  return g_coreg.visible && x >= g_coreg.bounds.left && x < g_coreg.bounds.right &&
         y >= g_coreg.bounds.top && y < g_coreg.bounds.bottom;
}

int coregChromeHitId(int x, int y) {
  if (!coregPanelHit(x, y)) return -1;
  auto inside = [](const RECT& r, int x, int y) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  };
  if (g_coreg.compact) {
    if (inside(g_coreg.badgeReanchorRect, x, y)) return 15;
    if (inside(g_coreg.badgeSettingsRect, x, y)) return 8;
    if (inside(g_coreg.badgeResetRect, x, y)) return 9;
    if (inside(g_coreg.metricRect, x, y)) return 13;
    if (inside(g_coreg.subModeRect, x, y)) return 14;
    if (inside(g_coreg.slabRect, x, y)) return 16;
    if (inside(g_coreg.mapRect, x, y)) return 12;
    if (inside(g_coreg.thrMinusRect, x, y)) return 5;
    if (inside(g_coreg.thrPlusRect, x, y)) return 6;
    if (inside(g_coreg.revealRect, x, y)) return 17;
    if (inside(g_coreg.manualRect, x, y)) return 18;
    return -1;
  }
  if (inside(g_coreg.tabCompareRect, x, y)) return 1;
  if (inside(g_coreg.tabSubtractRect, x, y)) return 2;
  if (inside(g_coreg.swapRect, x, y)) return 3;
  if (inside(g_coreg.fuseCheckRect, x, y)) return 4;
  if (inside(g_coreg.thrMinusRect, x, y)) return 5;
  if (inside(g_coreg.thrPlusRect, x, y)) return 6;
  if (inside(g_coreg.mapRect, x, y)) return 12;
  if (inside(g_coreg.metricRect, x, y)) return 13;
  if (inside(g_coreg.subModeRect, x, y)) return 14;
  if (inside(g_coreg.slabRect, x, y)) return 16;
  if (inside(g_coreg.revealRect, x, y)) return 17;
  if (inside(g_coreg.manualRect, x, y)) return 18;
  if (inside(g_coreg.primaryRect, x, y)) return 7;
  if (inside(g_coreg.fixedRow, x, y)) return 10;
  if (inside(g_coreg.movingRow, x, y)) return 11;
  return -1;
}

// Снимок состояния «Просмотр» для проверки t69u: действия в модулях не должны
// менять ни один из этих полей после возврата на вкладку 0.
std::wstring liveViewIsolationFingerprint() {
  std::wstring s;
  auto add = [&](long long v) {
    s += std::to_wstring(v);
    s += L"|";
  };
  add(g_layout);
  add(g_layoutRows);
  add(g_layoutCols);
  add(g_activePane);
  add(g_syncMode);
  add(g_state.fusionSubtract ? 1 : 0);
  add(g_state.fusionVisible ? 1 : 0);
  add(g_seriesPanel.visible ? 1 : 0);
  add(static_cast<int>(g_state.map));
  add(g_state.suvMode);
  add(static_cast<long long>(g_annotations.size()));
  add(g_selectedAnnotation);
  for (int i = 0; i < kMaxPanes; ++i) {
    add(g_panes[i].viewMode);
    add(g_panes[i].mipMode ? 1 : 0);
    add(g_panes[i].sliceIndex);
    add(g_panes[i].mprIndex);
    add(static_cast<long long>(g_panes[i].panX * 1000));
    add(static_cast<long long>(g_panes[i].panY * 1000));
    add(static_cast<long long>(g_panes[i].zoom * 1000));
    add(g_panes[i].layer);
    add(g_panes[i].ignoreFusionMap ? 1 : 0);
    add(static_cast<int>(g_panes[i].map));
    const bool serLive = (g_activeSeriesPane == i);
    if (serLive) {
      s += widen(g_state.series.seriesInstanceUid);
      s += L"|";
      add(g_state.fusionLoaded ? 1 : 0);
      add(g_state.fusionVisible ? 1 : 0);
      add(g_state.fusionSubtract ? 1 : 0);
      add(static_cast<long long>(g_state.windowWidth));
      add(static_cast<long long>(g_state.windowLevel));
    } else {
      s += widen(g_paneSeries[i].uid);
      s += L"|";
      add(g_paneSeries[i].loaded ? 1 : 0);
      add(g_paneFusion[i].loaded ? 1 : 0);
      add(g_paneFusion[i].visible ? 1 : 0);
      add(g_paneFusion[i].subtract ? 1 : 0);
      add(static_cast<long long>(g_paneSeries[i].windowWidth));
      add(static_cast<long long>(g_paneSeries[i].windowLevel));
    }
  }
  for (const Annotation& a : g_annotations) {
    add(a.pane);
    add(a.tool);
    add(static_cast<long long>(a.x0));
    add(static_cast<long long>(a.y0));
    add(static_cast<long long>(a.x1));
    add(static_cast<long long>(a.y1));
  }
  return s;
}

// Выбраны ли уже две разные существующие серии: при переключении вкладок
// «Сравнение»/«Вычитание» выбор пользователя сбрасывать нельзя — авто-выбор
// мог подменить выбранную ПЭТ-пару двумя МР-сериями.
bool coregSelectionValid() {
  const int n = static_cast<int>(g_seriesPanel.records.size());
  return g_coreg.fixedRecord >= 0 && g_coreg.movingRecord >= 0 &&
         g_coreg.fixedRecord < n && g_coreg.movingRecord < n &&
         g_coreg.fixedRecord != g_coreg.movingRecord;
}
