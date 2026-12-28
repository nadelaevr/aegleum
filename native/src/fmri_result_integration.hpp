#pragma once
// Интеграция нативной панели фМРТ с вкладкой результатов модуля.
// Включается в module_result_tab.hpp после определения dynPetJumpCursorToLps.

inline void fmriSyncOverlays(ModuleResultTab& tab) {
  auto& fv = tab.fmriView;
  if (!fv.loaded) return;
  const pet::NiftiVolume* ref = fv.engine.reference();
  if (!ref) return;
  auto copyGeom = [&](MapOverlayState& ms) {
    ms.loaded = true;
    ms.volume.dim[0] = ref->dim[0];
    ms.volume.dim[1] = ref->dim[1];
    ms.volume.dim[2] = ref->dim[2];
    ms.volume.frames = 1;
    for (int a = 0; a < 3; ++a) {
      ms.volume.spacing[a] = ref->spacing[a];
      ms.volume.origin[a] = ref->origin[a];
      for (int c = 0; c < 3; ++c) ms.volume.direction[a][c] = ref->direction[a][c];
    }
  };
  const std::size_t n = ref->voxelCount();
  tab.maps.clear();
  tab.masks.clear();
  if (fv.multi) {
    for (std::size_t i = 0; i < fv.engine.view.contrasts.size(); ++i) {
      if (i < fv.multiOn.size() && !fv.multiOn[i]) continue;
      const auto& c = fv.engine.view.contrasts[i];
      pet::fmri::Thresholds thr = static_cast<int>(i) == fv.active ? fv.thr : (i < fv.thrByContrast.size() ? fv.thrByContrast[i] : c.defaults);
      pet::fmri::Evaluation ev = fv.engine.evaluate(static_cast<int>(i), thr);
      if (!ev.ok) continue;
      MapOverlayState ms;
      copyGeom(ms);
      ms.label = c.title;
      ms.threshold = 0.5;
      const COLORREF col = fmri_ui::parseHexColor(c.color);
      const std::uint32_t rgb = (static_cast<std::uint32_t>(GetRValue(col)) << 16) |
                                (static_cast<std::uint32_t>(GetGValue(col)) << 8) | GetBValue(col);
      ms.contourBgra = 0xFF000000u | rgb;
      ms.fillBgra = 0xB0000000u | rgb;
      ms.volume.values.assign(n, 0.0f);
      for (std::size_t v = 0; v < n && v < ev.binary.size(); ++v) ms.volume.values[v] = ev.binary[v] ? 1.0f : 0.0f;
      ms.volume.minValue = 0.0f;
      ms.volume.maxValue = 1.0f;
      ms.bbox = pet::computeOverlayBBox(ms.volume, 0.5);
      ms.visible = true;
      tab.masks.push_back(std::move(ms));
    }
    tab.showMasks = !tab.masks.empty();
    tab.showMap = false;
    tab.maskFill = true;
    tab.maskOpacity = 0.85;
  } else {
    if (!fv.evalValid || fv.evalContrast != fv.active) fmri_ui::fmriRecompute(fv);
    if (fv.eval.ok) {
      MapOverlayState m;
      copyGeom(m);
      m.volume.values = fv.eval.overlayZ.values;
      m.volume.minValue = fv.eval.overlayZ.minValue;
      m.volume.maxValue = fv.eval.overlayZ.maxValue;
      m.label = fv.engine.view.contrasts[static_cast<std::size_t>(fv.active)].title + " · z";
      m.palette = pet::MapPalette::Hot;
      m.threshold = fv.eval.floor;
      m.defaultThreshold = m.threshold;
      m.upper = 0.0;
      m.opacity = 0.85;
      m.bbox = pet::computeOverlayBBox(m.volume, m.threshold);
      m.visible = true;
      tab.maps.push_back(std::move(m));
    }
    tab.activeMapIndex = 0;
    tab.showMap = !tab.maps.empty();
    tab.showMasks = false;
  }
  tab.rawMasks.clear();
  tab.activeMasks.clear();
  ++tab.editRevision;
  g_state.sliceDirty = true;
  g_allPanesDirty = true;
}

inline void fmriRefreshHoverFromMouse(ModuleResultTab& tab);

inline void fmriUpdateProbe(ModuleResultTab& tab) {
  auto& fv = tab.fmriView;
  if (!fv.loaded) return;
  fmriRefreshHoverFromMouse(tab);
  if (fv.hoverValid) {
    fv.probe = fv.engine.probeLps(fv.active, fv.hoverLps, fv.evalValid ? &fv.eval : nullptr);
  } else if (g_cursor3d.visible) {
    fv.probe = fv.engine.probeLps(fv.active, g_cursor3d.mm, fv.evalValid ? &fv.eval : nullptr);
  } else {
    fv.probe = pet::fmri::Probe{};
  }
}

// Экранная точка → LPS через сетку референсной z-карты.
inline bool fmriScreenToLps(ModuleResultTab& tab, int pane, int x, int y, int width, int height, double lps[3]) {
  const pet::NiftiVolume* ref = tab.fmriView.engine.reference();
  if (!ref) return false;
  const PlaneView view = planeViewOf(pane, width, height);
  if (x < view.area.left || x >= view.area.right || y < view.area.top || y >= view.area.bottom) return false;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0) return false;
  const pet::OverlayViewTransform vt = makeOverlayViewTransform(view);
  double idx[3];
  pet::detail::screenToNiftiIndex(ct, *ref, vt, static_cast<double>(x), static_cast<double>(y), idx);
  for (int q = 0; q < 3; ++q) {
    if (idx[q] < -0.5 || idx[q] > ref->dim[q] - 0.5) return false;
  }
  pet::fmri::voxelToLps(*ref, idx, lps);
  return true;
}

inline void fmriRefreshHoverFromMouse(ModuleResultTab& tab) {
  auto& fv = tab.fmriView;
  if (!fv.loaded || !fv.hoverMouseKnown) return;
  const int x = fv.hoverMouseX;
  const int y = fv.hoverMouseY;
  const int width = fv.hoverMouseW;
  const int height = fv.hoverMouseH;
  if (width <= 0 || height <= 0) return;
  const RECT& rc = tab.reportArea;
  if (rc.right > rc.left && x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom) {
    fv.hoverValid = false;
    return;
  }
  const int pane = paneAt(x, y);
  double lps[3];
  const bool overSlice = pane >= 0 && fmriScreenToLps(tab, pane, x, y, width, height, lps);
  fv.hoverValid = overSlice;
  if (overSlice) {
    for (int k = 0; k < 3; ++k) fv.hoverLps[k] = lps[k];
  }
}

// Атлас рисуется ДО карт активации (под ними).
inline void fmriDrawAtlasUnderlay(HDC dc, ModuleResultTab& tab, int width, int height) {
  auto& fv = tab.fmriView;
  if (!fv.loaded || fv.atlasMode == pet::fmri::AtlasMode::None) return;
  if (!g_state.overlayBits || g_state.overlayWidth <= 0 || g_state.overlayHeight <= 0) return;
  const pet::NiftiVolume* ref = fv.engine.reference();
  if (!ref || !fv.engine.hasAtlas(fv.atlasMode)) return;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return;
  const std::vector<std::uint32_t>& colors = fv.engine.atlasColorVolume(fv.atlasMode, fv.atlasStyle);
  if (colors.empty()) return;
  GdiFlush();
  const int deviceScale = overlayDeviceScale();
  auto* pixels = static_cast<std::uint32_t*>(g_state.overlayBits);
  const int fbW = g_state.overlayWidth * deviceScale;
  const int fbH = g_state.overlayHeight * deviceScale;
  const std::size_t nx = static_cast<std::size_t>(ref->dim[0]);
  const std::size_t ny = static_cast<std::size_t>(ref->dim[1]);
  const double op = std::clamp(fv.atlasOpacity, 0.15, 0.90);
  const std::uint32_t alpha = static_cast<std::uint32_t>(std::lround(op * 255.0));
  for (int pane = 0; pane < g_layout; ++pane) {
    const PlaneView view = planeViewOf(pane, width, height);
    if (view.viewMode < 0 || view.viewMode > 3) continue;
    const pet::OverlayViewTransform vt = makeOverlayDeviceTransform(view, deviceScale);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (!pet::detail::computeClippedImageRect(vt, fbW, fbH, x0, y0, x1, y1)) continue;
    double base[3], px[3], py[3];
    const double ox = static_cast<double>(x0) + 0.5;
    const double oy = static_cast<double>(y0) + 0.5;
    pet::detail::screenToNiftiIndex(ct, *ref, vt, ox, oy, base);
    pet::detail::screenToNiftiIndex(ct, *ref, vt, ox + 1.0, oy, px);
    pet::detail::screenToNiftiIndex(ct, *ref, vt, ox, oy + 1.0, py);
    const double dx[3] = {px[0] - base[0], px[1] - base[1], px[2] - base[2]};
    const double dy[3] = {py[0] - base[0], py[1] - base[1], py[2] - base[2]};
    for (int syi = y0; syi < y1; ++syi) {
      const double row = static_cast<double>(syi - y0);
      double idx[3] = {base[0] + dy[0] * row, base[1] + dy[1] * row, base[2] + dy[2] * row};
      for (int sxi = x0; sxi < x1; ++sxi) {
        bool ok = true;
        int s[3];
        for (int q = 0; q < 3; ++q) {
          if (idx[q] < -0.5 || idx[q] > ref->dim[q] - 0.5) ok = false;
          s[q] = std::clamp(static_cast<int>(std::llround(idx[q])), 0, ref->dim[q] - 1);
          idx[q] += dx[q];
        }
        if (!ok) continue;
        const std::size_t v = static_cast<std::size_t>(s[2]) * nx * ny + static_cast<std::size_t>(s[1]) * nx +
                              static_cast<std::size_t>(s[0]);
        if (v >= colors.size()) continue;
        const std::uint32_t rgb = colors[v];
        if (rgb == 0) continue;
        pixels[static_cast<std::size_t>(syi) * static_cast<std::size_t>(fbW) + static_cast<std::size_t>(sxi)] =
            (alpha << 24) | rgb;
      }
    }
  }
}

inline void fmriAfterLoad(ModuleResultTab& tab) {
  auto& fv = tab.fmriView;
  if (!fv.loaded) return;
  if (!fv.engine.view.anatomySeriesUid.empty()) tab.preferredSeriesUid = fv.engine.view.anatomySeriesUid;
  fmri_ui::fmriRecompute(fv);
  fmriSyncOverlays(tab);
  tab.hasReportContent = true;
  tab.showReportPanel = true;
}

// Если серия T1 не найдена среди открытых — открыть сохранённую анатомию NIfTI.
inline bool fmriOpenAnatomyIfNeeded(ModuleResultTab& tab, bool loadedPreferred) {
  auto& fv = tab.fmriView;
  if (!fv.loaded || loadedPreferred) return loadedPreferred;
  const std::string uid = fv.engine.view.anatomySeriesUid;
  if (!uid.empty() && g_state.series.seriesInstanceUid == uid) return true;
  std::error_code ec;
  std::string path = fv.engine.view.anatomyPath;
  if (path.empty() || !std::filesystem::is_regular_file(pet::bundleUtf8ToPath(path), ec)) {
    path = fv.engine.view.anatomySourcePath;
  }
  if (path.empty()) return false;
  const std::filesystem::path p = pet::bundleUtf8ToPath(path);
  if (std::filesystem::is_regular_file(p, ec) && pet::isNiftiPath(path)) {
    if (openNiftiAsSeries(widePath(p), true)) {
      if (!uid.empty()) g_state.series.seriesInstanceUid = uid;
      return true;
    }
  } else if (std::filesystem::is_directory(p, ec) || std::filesystem::is_regular_file(p, ec)) {
    openSeries(widePath(p), true, {}, uid);
    return uid.empty() || g_state.series.seriesInstanceUid == uid;
  }
  return false;
}

inline void fmriFocusPeak(ModuleResultTab& tab) {
  auto& fv = tab.fmriView;
  if (!fv.loaded) return;
  g_tool = kToolCursor3d;
  if (fv.eval.ok && fv.eval.hasPeak) {
    dynPetJumpCursorToLps(fv.eval.peakLps);
  } else if (!fv.engine.view.contrasts[static_cast<std::size_t>(fv.active)].savedClusters.empty()) {
    dynPetJumpCursorToLps(fv.engine.view.contrasts[static_cast<std::size_t>(fv.active)].savedClusters[0].peakLps);
  }
  fmriUpdateProbe(tab);
}


inline std::string fmriBuildProtocol(ModuleResultTab& tab) {
  auto& fv = tab.fmriView;
  fmri_ui::fmriStoreThr(fv);
  std::vector<pet::fmri::ReportContrast> items;
  std::vector<pet::fmri::Evaluation> evals;
  evals.reserve(fv.engine.view.contrasts.size());
  for (std::size_t i = 0; i < fv.engine.view.contrasts.size(); ++i) {
    pet::fmri::Thresholds thr = i < fv.thrByContrast.size() ? fv.thrByContrast[i] : fv.engine.view.contrasts[i].defaults;
    if (static_cast<int>(i) == fv.active) thr = fv.thr;
    evals.push_back(fv.engine.evaluate(static_cast<int>(i), thr));
  }
  for (std::size_t i = 0; i < fv.engine.view.contrasts.size(); ++i) {
    pet::fmri::ReportContrast rc;
    rc.contrast = &fv.engine.view.contrasts[i];
    rc.thr = i < fv.thrByContrast.size() ? fv.thrByContrast[i] : fv.engine.view.contrasts[i].defaults;
    if (static_cast<int>(i) == fv.active) rc.thr = fv.thr;
    rc.eval = &evals[i];
    items.push_back(rc);
  }
  return pet::fmri::generateFmriClinicalReport(items, fv.engine.hasAtlas(pet::fmri::AtlasMode::Aal),
                                              fv.engine.hasAtlas(pet::fmri::AtlasMode::Ba));
}

inline bool fmriDragSlider(ModuleResultTab& tab, int x) {
  auto& fv = tab.fmriView;
  if (fv.dragSlider == 0) return false;
  const RECT& tr = fv.dragSlider == 1 ? fv.thrSlider : fv.clusterSlider;
  const double f = static_cast<double>(x - (tr.left + 6)) / std::max<long>(1, tr.right - tr.left - 12);
  if (fmri_ui::fmriSetSliderFraction(fv, fv.dragSlider, f)) {
    fmri_ui::fmriRecompute(fv);
    fmriSyncOverlays(tab);
    fmriUpdateProbe(tab);
  }
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

inline bool fmriHandlePanelClick(ModuleResultTab& tab, int x, int y) {
  auto& fv = tab.fmriView;
  for (const auto& h : fv.hits) {
    if (x < h.rect.left || x >= h.rect.right || y < h.rect.top || y >= h.rect.bottom) continue;
    bool recompute = false;
    bool sync = false;
    switch (h.kind) {
      case 1:
        if (h.index != fv.active) {
          fmri_ui::fmriSelectContrast(fv, h.index);
          fv.selectedCluster = -1;
          fv.clusterScroll = 0;
          recompute = true;
        }
        break;
      case 2:
        fv.multi = !fv.multi;
        sync = true;
        break;
      case 3:
        if (h.index != fv.active) fmri_ui::fmriSelectContrast(fv, h.index);
        if (static_cast<std::size_t>(h.index) < fv.multiOn.size()) fv.multiOn[static_cast<std::size_t>(h.index)] ^= 1;
        recompute = true;
        break;
      case 10:
        if (h.index >= 0 && h.index < static_cast<int>(fv.eval.clusters.size())) {
          fv.selectedCluster = h.index;
          dynPetJumpCursorToLps(fv.eval.clusters[static_cast<std::size_t>(h.index)].peakLps);
          fv.hoverValid = false;
        }
        break;
      case 30: {
        const char* hs[5] = {"both", "contra", "ipsi", "left", "right"};
        fv.thr.hemi = hs[std::clamp(h.index, 0, 4)];
        recompute = true;
        break;
      }
      case 72:
      case 74: {
        const RECT& tr = h.kind == 72 ? fv.thrSlider : fv.clusterSlider;
        const double f = static_cast<double>(x - (tr.left + 6)) / std::max<long>(1, tr.right - tr.left - 12);
        recompute = fmri_ui::fmriSetSliderFraction(fv, h.kind == 72 ? 1 : 2, f);
        fv.dragSlider = h.kind == 72 ? 1 : 2;
        if (g_state.window) SetCapture(g_state.window);
        break;
      }
      case 80: {
        const std::string text = fmriBuildProtocol(tab);
        mrs_ui::copyUtf8ToClipboard(g_state.window, text);
        fv.copiedUntil = GetTickCount64() + 2000;
        fv.statusLine = L"Текст для протокола скопирован";
        break;
      }
      case 32: {
        std::string dir, err;
        if (fv.engine.saveMaps(fv.active, fv.eval, fv.saveTag, dir, err)) fv.statusLine = L"Сохранено: " + widen(dir);
        else fv.statusLine = L"Ошибка сохранения: " + widen(err);
        break;
      }
      default:
        recompute = fmri_ui::fmriApplyHit(fv, h);
        sync = !recompute;
        break;
    }
    if (recompute) {
      fmri_ui::fmriStoreThr(fv);
      fmri_ui::fmriRecompute(fv);
      sync = true;
    }
    if (sync) fmriSyncOverlays(tab);
    fmriUpdateProbe(tab);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  return true;
}
