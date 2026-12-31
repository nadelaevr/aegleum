// viewer_3d_render.hpp — extracted from native/src/main.cpp (Sprint Phase 2 modular refactor).
// 3D / VR / MIP ray tracing, Cinematic quality tiers and the precomputed 3D light volume.
//
// Included verbatim, in the original order, from native/src/main.cpp. It relies on the
// declarations that precede the #include there (same translation unit), so it is not a
// standalone header. Keep the include position unchanged.
#pragma once

// Трассировка луча на видеокарте: mode 0 — MIP, mode 1 — объёмный рендер.
// --- GPU 3D reconstruction workspace (T-14 / t74-t76) -------------------
constexpr int kVol3dBarH = 34;  // t79u: одна компактная строка иконок
struct Vol3dPanel {
  bool visible = false;
  static constexpr int kCinematicTargetSpp = 512;
  int mode = 2;            // 0 MIP, 1 VR, 2 PET inverted MIP, 3 Cinematic
  int vrPreset = 0;        // 0 кости .. 5 мозг
  int cinematicSpp = 0;
  std::uint64_t cinematicStateHash = 0;
  std::uint32_t cinematicFrameSeed = 0;
  int cinematicQuality = 1;  // 0 Low, 1 Medium (default), 2 High
  bool cinematicQualityLoaded = false;
  std::uint64_t lightVolumeHash = 0;
  bool lightVolumeValid = false;
  double lightVolumeMs = 0.0;
  RECT qualityRect{};
  int mipMap = 1;          // colour map for regular MIP
  int petPreset = 0;       // 0 стандарт (p99.5), 1 контраст (p98), 2 мягкий (p99.9)
  bool autoSpin = false;
  bool clipEnabled = false;
  float clipMin[3] = {0.f, 0.f, 0.f};
  float clipMax[3] = {1.f, 1.f, 1.f};
  bool interacting = false;  // coarse quality while dragging
  bool scissorActive = false;
  bool scissorKeepInside = false;
  bool lassoActive = false;
  bool lassoKeepInside = false;
  std::vector<POINT> lassoScreenPts;
  pet::VrCutMask cutMask;
  int cutMaskVolW = 0, cutMaskVolH = 0, cutMaskVolD = 0;
  double navStartMipZoom = 1.0;
  int chromeHover = -1;
  int chromePress = -1;
  RECT bounds{};
  RECT modePetRect{};
  RECT modeMipRect{};
  RECT modeVrRect{};
  RECT modeCinRect{};
  RECT presetRect{};
  RECT rotateRect{};
  RECT frontRect{};
  RECT sideRect{};
  RECT topRect{};
  RECT spinRect{};
  RECT clipRect{};
  RECT scissorRect{};
  RECT cutUndoRect{};
  RECT cutRedoRect{};
  RECT cutResetRect{};
  RECT ctTableRect{};
  RECT ctBoneRect{};
  RECT skullStripRect{};
  RECT resetRect{};
  RECT statusRect{};
  std::wstring status;
  std::wstring viewIsolationAtOpen;
};
Vol3dPanel g_vol3d;

bool uploadVol3dCutMask(std::string& error) {
  if (!g_vol3d.cutMask.active()) return true;
  const int mw = g_vol3d.cutMask.maskW;
  const int mh = g_vol3d.cutMask.maskH;
  const int md = g_vol3d.cutMask.maskD;
  if (mw <= 0 || mh <= 0 || md <= 0) return false;
#ifdef _WIN32
  if (g_state.cutMaskView) { g_state.cutMaskView->Release(); g_state.cutMaskView = nullptr; }
  if (g_state.cutMaskTexture) { g_state.cutMaskTexture->Release(); g_state.cutMaskTexture = nullptr; }
  D3D11_TEXTURE3D_DESC desc{};
  desc.Width = static_cast<UINT>(mw);
  desc.Height = static_cast<UINT>(mh);
  desc.Depth = static_cast<UINT>(md);
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R8_UNORM;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init{};
  init.pSysMem = g_vol3d.cutMask.data.data();
  init.SysMemPitch = static_cast<UINT>(mw);
  init.SysMemSlicePitch = static_cast<UINT>(mw * mh);
  if (FAILED(g_state.device->CreateTexture3D(&desc, &init, &g_state.cutMaskTexture))) {
    error = "CreateTexture3D cutMask failed";
    return false;
  }
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.cutMaskTexture, nullptr,
                                                      &g_state.cutMaskView))) {
    g_state.cutMaskTexture->Release();
    g_state.cutMaskTexture = nullptr;
    error = "CreateSRV cutMask failed";
    return false;
  }
  return true;
#else
  return glrender::uploadCutMask(g_state.cutMaskTexture, mw, mh, md,
                                 g_vol3d.cutMask.data.data(), error);
#endif
}

void vol3dEnsureCutMaskForVolume() {
  if (g_vol3d.cutMaskVolW == g_state.volumeWidth &&
      g_vol3d.cutMaskVolH == g_state.volumeHeight &&
      g_vol3d.cutMaskVolD == g_state.volumeDepth) {
    return;
  }
  g_vol3d.cutMask.resetForVolume(g_state.volumeWidth, g_state.volumeHeight, g_state.volumeDepth);
  g_vol3d.cutMaskVolW = g_state.volumeWidth;
  g_vol3d.cutMaskVolH = g_state.volumeHeight;
  g_vol3d.cutMaskVolD = g_state.volumeDepth;
}

bool vol3dIsMrLikeModality() {
  const std::string& mod = g_state.series.modality;
  return mod != "CT" && mod != "PT";
}

bool vol3dApplyMrSkullStrip(bool enable) {
  if (!ensureVolume()) return false;
  vol3dEnsureCutMaskForVolume();
  if (enable) {
    if (!g_vol3d.cutMask.hasBaseMask()) {
      const pet::DicomSeries& series = g_state.series;
      const double sx = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
      const double sy = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
      const double sz = sliceSpacingMm();
      auto res = pet::mrSkullStrip(
          g_state.volumeVoxels.data(),
          g_state.volumeWidth, g_state.volumeHeight, g_state.volumeDepth,
          sx, sy, sz,
          g_vol3d.cutMask.maskW, g_vol3d.cutMask.maskH, g_vol3d.cutMask.maskD);
      if (!res.ok) return false;
      g_vol3d.cutMask.setBaseMask(std::move(res.mask), true);
    } else {
      g_vol3d.cutMask.setBaseMaskActive(true);
    }
  } else {
    g_vol3d.cutMask.setBaseMaskActive(false);
  }
  std::string err;
  uploadVol3dCutMask(err);
  g_vol3d.lightVolumeValid = false;
  g_vol3d.lightVolumeHash = 0;
  g_vol3d.cinematicSpp = 0;
  g_vol3d.cinematicStateHash = 0;
  g_state.sliceDirty = true;
  return true;
}

void vol3dInvalidateAfterCutMaskChange() {
  std::string err;
  uploadVol3dCutMask(err);
  g_vol3d.lightVolumeValid = false;
  g_vol3d.lightVolumeHash = 0;
  g_vol3d.cinematicSpp = 0;
  g_vol3d.cinematicStateHash = 0;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

bool vol3dIsCtModality() {
  return g_state.series.modality == "CT";
}

void vol3dApplyCtTableRemoval() {
  if (!ensureVolume()) return;
  vol3dEnsureCutMaskForVolume();
  const pet::DicomSeries& series = g_state.series;
  const double sx = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  const double sy = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  const double sz = sliceSpacingMm();
  const pet::CtSculptResult res = pet::removeCtTable(
      g_state.volumeVoxels.data(),
      g_state.volumeWidth, g_state.volumeHeight, g_state.volumeDepth,
      sx, sy, sz, g_vol3d.cutMask);
  if (res.ok && res.removedVoxels > 0) {
    g_vol3d.status = L"Стол удалён";
    vol3dInvalidateAfterCutMaskChange();
  } else {
    g_vol3d.status = L"Стол не обнаружен";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  }
}

void vol3dApplyCtBoneRemoval() {
  if (!ensureVolume()) return;
  vol3dEnsureCutMaskForVolume();
  const pet::DicomSeries& series = g_state.series;
  const double sx = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  const double sy = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  const double sz = sliceSpacingMm();
  const pet::CtSculptResult res = pet::removeCtBone(
      g_state.volumeVoxels.data(),
      g_state.volumeWidth, g_state.volumeHeight, g_state.volumeDepth,
      sx, sy, sz, g_vol3d.cutMask);
  if (res.ok && res.removedVoxels > 0) {
    g_vol3d.status = L"Кости удалены";
    vol3dInvalidateAfterCutMaskChange();
  } else {
    g_vol3d.status = L"Кости не обнаружены";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  }
}

void vol3dUndoCut() {
  if (!g_vol3d.cutMask.undo()) return;
  g_vol3d.status = !g_vol3d.cutMask.hasMaskEdits
                       ? L"Объём восстановлен"
                       : (L"Отменена обрезка · шагов: " + std::to_wstring(g_vol3d.cutMask.undoDepth()));
  vol3dInvalidateAfterCutMaskChange();
}

void vol3dRedoCut() {
  if (!g_vol3d.cutMask.redo()) return;
  g_vol3d.status = L"Повторена обрезка · шагов: " + std::to_wstring(g_vol3d.cutMask.undoDepth());
  vol3dInvalidateAfterCutMaskChange();
}

void vol3dClearCuts() {
  if (!g_vol3d.cutMask.clearAll()) return;
  g_vol3d.status = L"Весь объём восстановлен";
  vol3dInvalidateAfterCutMaskChange();
}

void vol3dApplyLassoCut(HWND window);
void openVol3dWorkspace();
void closeVol3dWorkspace();
void drawVol3dPanel(HDC dc, int width, int height);
bool handleVol3dPanelClick(int x, int y);
void showCinematicQualityMenu();
bool vol3dPanelHit(int x, int y);
int vol3dChromeHitId(int x, int y);
void vol3dApplySmartDefaults();
void vol3dSyncProjectionState();

bool dispatchTrace(int mode, std::string& error) {
#ifdef _WIN32
  if (!g_state.traceShader || !g_state.traceParams) {
#else
  if (!g_state.traceShader) {
#endif
    error = g_state.traceError.empty() ? "compute shader is not available" : g_state.traceError;
    return false;
  }
  if (!ensureVolume()) {
    error = g_state.error;
    return false;
  }
  const pet::DicomSeries& series = g_state.series;
  // Dynamic viewport-matched resolution for crisp zoomed-in 3D VR (up to 1024px idle, 512px drag).
  int outWidth = std::clamp(g_state.volumeWidth, 64, 512);
  int outHeight = std::clamp(g_state.volumeHeight, 64, 512);
  if (g_vol3d.visible) {
    int vw = 768, vh = 768;
    if (g_state.window) {
      RECT cr{};
      GetClientRect(g_state.window, &cr);
      const int cw = std::max<int>(cr.right - cr.left, 256);
      const int ch = std::max<int>(cr.bottom - cr.top - 48, 256);
      vw = cw;
      vh = ch;
    }
    const int maxDim = g_vol3d.interacting ? 512 : 1024;
    const int curMax = std::max(vw, vh);
    if (curMax > maxDim) {
      vw = std::max(256, vw * maxDim / curMax);
      vh = std::max(256, vh * maxDim / curMax);
    }
    outWidth = std::clamp((vw + 7) & ~7, 256, maxDim);
    outHeight = std::clamp((vh + 7) & ~7, 256, maxDim);
  }
  if (!ensureTraceTargets(outWidth, outHeight)) {
    error = "trace target allocation failed";
    return false;
  }

  pet_shader::TraceVolume volume;
  volume.width = g_state.volumeWidth;
  volume.height = g_state.volumeHeight;
  volume.depth = g_state.volumeDepth;
  volume.spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  volume.spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  volume.spacingZ = sliceSpacingMm();
  for (int i = 0; i < 3; ++i) {
    volume.rowDirection[i] = series.rowDirection[i];
    volume.columnDirection[i] = series.columnDirection[i];
    volume.normalDirection[i] = series.normalDirection[i];
  }

  pet_shader::TraceView view;
  view.yawDegrees = g_state.mipYaw;
  view.pitchDegrees = g_state.mipPitch;
  view.zoom = g_state.mipZoom;
  view.width = outWidth;
  view.height = outHeight;
  view.windowWidth = g_state.windowWidth;
  view.windowLevel = g_state.windowLevel;
  view.opacity = (mode == 1) ? g_state.vrOpacity : 0.85;
  view.gamma = (mode == 2) ? 1.0 : 1.4;
  view.mode = mode;  // 0 MIP, 1 VR, 2 PET inverted
  view.hotIron = g_state.map != pet::ColourMap::Gray;
  view.colourMap = static_cast<int>(g_state.map);
  view.vrPreset = g_vol3d.vrPreset;
  // t77u: во вкладке «3D» всегда полный объём (не 12 мм slab как у классического MIP).
  view.slabMm = (g_vol3d.visible || mode != 0) ? 0.0 : g_state.mipSlabMm;
  view.slabOffsetMm = mode == 0 ? g_state.mipSlabOffsetMm : 0.0;
  vol3dEnsureCutMaskForVolume();
  view.clipEnabled = g_vol3d.visible && g_vol3d.clipEnabled;
  view.cutMaskEnabled = g_vol3d.visible && g_vol3d.cutMask.active();
  view.clipMin[0] = g_vol3d.clipMin[0];
  view.clipMin[1] = g_vol3d.clipMin[1];
  view.clipMin[2] = g_vol3d.clipMin[2];
  view.clipMax[0] = g_vol3d.clipMax[0];
  view.clipMax[1] = g_vol3d.clipMax[1];
  view.clipMax[2] = g_vol3d.clipMax[2];
  view.quality = (g_vol3d.visible && g_vol3d.interacting) ? 0.65f : 1.0f;
  view.jitterSeed = static_cast<float>((g_frameEpoch * 17 + outWidth) & 1023);

  pet_shader::TraceParams params{};
  if (!pet_shader::buildTraceParams(volume, view, params)) {
    error = "bad trace camera";
    return false;
  }
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.traceParams, 0, nullptr, &params, 0, 0);
  g_state.context->CSSetShader(g_state.traceShader, nullptr, 0);
  g_state.context->CSSetConstantBuffers(0, 1, &g_state.traceParams);
  ID3D11ShaderResourceView* srvs[2] = {
      g_state.volumeView, view.cutMaskEnabled ? g_state.cutMaskView : nullptr};
  g_state.context->CSSetShaderResources(0, 2, srvs);
  g_state.context->CSSetSamplers(0, 1, &g_state.sampler);
  g_state.context->CSSetUnorderedAccessViews(0, 1, &g_state.traceUav, nullptr);
  g_state.context->Dispatch(static_cast<UINT>((outWidth + 7) / 8),
                            static_cast<UINT>((outHeight + 7) / 8), 1);
  // UAV и SRV обязательно отвязать: иначе текстуру нельзя читать как ресурс,
  // а следующий вызов не сможет в неё писать.
  ID3D11UnorderedAccessView* noUav = nullptr;
  g_state.context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
  ID3D11ShaderResourceView* noViews[2] = {nullptr, nullptr};
  g_state.context->CSSetShaderResources(0, 2, noViews);
  g_state.context->CSSetShader(nullptr, nullptr, 0);
#else
  static_assert(sizeof(params) == 11 * 16);
  if (!g_state.dispatch(g_state.traceShader, params, g_state.traceTexture, GL_RGBA32F,
                        outWidth, outHeight, error)) return false;
#endif
  g_state.traceDisplay = true;
  return true;
}

// --- Cinematic quality tiers + precomputed 3D light volume ------------------
struct CinematicQualityTier {
  int lightN;         // light volume resolution N^3
  int interactiveDim; // max render dimension while rotating
  int staticDim;      // max render dimension for the static path tracer
  int targetSpp;      // static accumulation target
};

const CinematicQualityTier& cinematicTier(int q) {
  static const CinematicQualityTier kTiers[3] = {
      {96, 512, 768, 128}, {128, 768, 1024, 512}, {160, 1024, 1280, 1024}};
  return kTiers[std::clamp(q, 0, 2)];
}

const wchar_t* cinematicQualityName(int q) {
  return q <= 0 ? L"Низкое" : (q == 1 ? L"Среднее" : L"Высокое");
}

std::filesystem::path cinematicSettingsDir() {
#ifdef _WIN32
  wchar_t buf[32768] = {0};
  DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768);
  if (len == 0 || len >= 32768) len = GetEnvironmentVariableW(L"APPDATA", buf, 32768);
  if (len > 0 && len < 32768) return std::filesystem::path(buf) / L"pet-viewer";
  return std::filesystem::current_path();
#else
  return std::filesystem::path(g_get_user_config_dir()) / "pet-viewer";
#endif
}

std::filesystem::path cinematicQualityFile() {
  return cinematicSettingsDir() / "cinematic-quality.txt";
}

void loadCinematicQuality() {
  if (g_vol3d.cinematicQualityLoaded) return;
  g_vol3d.cinematicQualityLoaded = true;
  std::ifstream in(cinematicQualityFile());
  int q = 1;
  if (in && (in >> q)) g_vol3d.cinematicQuality = std::clamp(q, 0, 2);
}

void setCinematicQuality(int q) {
  loadCinematicQuality();
  q = std::clamp(q, 0, 2);
  g_vol3d.cinematicQuality = q;
  g_vol3d.cinematicSpp = 0;
  g_vol3d.cinematicStateHash = 0;
  g_vol3d.lightVolumeValid = false;
  std::error_code ec;
  std::filesystem::create_directories(cinematicSettingsDir(), ec);
  std::ofstream out(cinematicQualityFile(), std::ios::trunc);
  if (out) out << q << "\n";
  g_vol3d.status = std::wstring(L"Качество Cinematic: ") + cinematicQualityName(q);
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

// Studio rig of the static Cinematic pass frozen at the default view
// (yaw 25, pitch 15), in volume mm axes. Volume-fixed, so rotating the camera
// never invalidates the light volume and interactive/static lighting match.
void cinematicStudioRig(float key[3], float fill[3]) {
  const pet::DicomSeries& series = g_state.series;
  constexpr double kPi = 3.14159265358979323846;
  const double yaw = 25.0 * kPi / 180.0;
  const double pitch = 15.0 * kPi / 180.0;
  pet_shader::Vec3 fwdP = pet_shader::normalise(
      {std::cos(pitch) * std::sin(yaw), std::cos(pitch) * std::cos(yaw), std::sin(pitch)});
  pet_shader::Vec3 rightP = pet_shader::normalise(pet_shader::cross(fwdP, {0.0, 0.0, 1.0}));
  if (pet_shader::length(rightP) < 0.5) {
    rightP = pet_shader::normalise(pet_shader::cross(fwdP, {1.0, 0.0, 0.0}));
  }
  const pet_shader::Vec3 upP = pet_shader::normalise(pet_shader::cross(rightP, fwdP));
  const pet_shader::Vec3 rowDir{series.rowDirection[0], series.rowDirection[1], series.rowDirection[2]};
  const pet_shader::Vec3 colDir{series.columnDirection[0], series.columnDirection[1],
                                series.columnDirection[2]};
  const pet_shader::Vec3 nrmDir{series.normalDirection[0], series.normalDirection[1],
                                series.normalDirection[2]};
  auto toVol = [&](const pet_shader::Vec3& v) {
    return pet_shader::Vec3{pet_shader::dot(v, rowDir), pet_shader::dot(v, colDir),
                            pet_shader::dot(v, nrmDir)};
  };
  const pet_shader::Vec3 fwd = toVol(fwdP);
  const pet_shader::Vec3 right = toVol(rightP);
  const pet_shader::Vec3 up = toVol(upP);
  const pet_shader::Vec3 keyV = pet_shader::normalise(pet_shader::add(
      pet_shader::add(pet_shader::scale(right, -0.46), pet_shader::scale(up, 0.60)),
      pet_shader::scale(fwd, -0.65)));
  const pet_shader::Vec3 fillV = pet_shader::normalise(pet_shader::add(
      pet_shader::add(pet_shader::scale(right, 0.76), pet_shader::scale(up, 0.36)),
      pet_shader::scale(fwd, 0.54)));
  key[0] = static_cast<float>(keyV.x);
  key[1] = static_cast<float>(keyV.y);
  key[2] = static_cast<float>(keyV.z);
  fill[0] = static_cast<float>(fillV.x);
  fill[1] = static_cast<float>(fillV.y);
  fill[2] = static_cast<float>(fillV.z);
}

void applyCinematicRig(pet_shader::TraceParams& params) {
  float key[3], fill[3];
  cinematicStudioRig(key, fill);
  params.light[0] = key[0];
  params.light[1] = key[1];
  params.light[2] = key[2];
  params.light[3] = fill[0];
  params.window[2] = fill[1];
  params.window[3] = fill[2];
}

std::uint64_t computeLightVolumeHash() {
  std::uint64_t h = 14695981039346656037ULL;
  auto mixU64 = [&](std::uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
  };
  auto mixF32 = [&](float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    mixU64(bits);
  };
  mixU64(static_cast<std::uint64_t>(g_state.volumeWidth));
  mixU64(static_cast<std::uint64_t>(g_state.volumeHeight));
  mixU64(static_cast<std::uint64_t>(g_state.volumeDepth));
  mixU64(static_cast<std::uint64_t>(g_state.sliceCount));
  mixU64(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(g_state.volumeVoxels.data())));
  mixU64(static_cast<std::uint64_t>(g_state.volumeVoxels.size()));
  for (char c : g_state.series.seriesInstanceUid) mixU64(static_cast<unsigned char>(c));
  mixF32(static_cast<float>(g_state.series.columnSpacing));
  mixF32(static_cast<float>(g_state.series.pixelSpacing));
  mixF32(static_cast<float>(sliceSpacingMm()));
  mixU64(static_cast<std::uint64_t>(g_vol3d.vrPreset));
  mixU64(g_vol3d.clipEnabled ? 1ULL : 0ULL);
  mixU64(g_vol3d.cutMask.active() ? (1ULL + g_vol3d.cutMask.revision) : 0ULL);
  mixU64(static_cast<std::uint64_t>(g_vol3d.cinematicQuality));
  mixF32(g_state.windowWidth);
  mixF32(g_state.windowLevel);
  mixF32(static_cast<float>(g_state.vrOpacity));
  for (int i = 0; i < 3; ++i) {
    mixF32(g_vol3d.clipMin[i]);
    mixF32(g_vol3d.clipMax[i]);
  }
  return h;
}

bool ensureLightVolumeTexture(int n) {
#ifdef _WIN32
  if (g_state.lightVolumeView && g_state.lightVolumeUav && g_state.lightVolumeSize == n) return true;
  releaseCom(g_state.lightVolumeUav);
  releaseCom(g_state.lightVolumeView);
  releaseCom(g_state.lightVolumeTexture);
  g_state.lightVolumeSize = 0;
  D3D11_TEXTURE3D_DESC desc{};
  desc.Width = static_cast<UINT>(n);
  desc.Height = static_cast<UINT>(n);
  desc.Depth = static_cast<UINT>(n);
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
  if (FAILED(g_state.device->CreateTexture3D(&desc, nullptr, &g_state.lightVolumeTexture))) return false;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.lightVolumeTexture, nullptr,
                                                     &g_state.lightVolumeView))) return false;
  if (FAILED(g_state.device->CreateUnorderedAccessView(g_state.lightVolumeTexture, nullptr,
                                                      &g_state.lightVolumeUav))) return false;
  g_state.lightVolumeSize = n;
  return true;
#else
  std::string err;
  return g_state.ensureLightVolume(n, err);
#endif
}

// Recomputes the light volume only when its hash changed (never on camera motion).
bool updateCinematicLightVolume(const pet_shader::TraceParams& base, bool cutMaskEnabled) {
  loadCinematicQuality();
  const int n = cinematicTier(g_vol3d.cinematicQuality).lightN;
  const std::uint64_t hash = computeLightVolumeHash();
  if (g_vol3d.lightVolumeValid && hash == g_vol3d.lightVolumeHash && g_state.lightVolumeSize == n) {
#ifdef _WIN32
    if (g_state.lightVolumeView) return true;
#else
    if (g_state.lightVolumeTexture) return true;
#endif
  }
#ifdef _WIN32
  if (!g_state.lightVolumeShader || !g_state.traceParams) return false;
#else
  if (!g_state.lightVolumeShader) return false;
#endif
  if (!ensureLightVolumeTexture(n)) return false;
  pet_shader::TraceParams params = base;
  params.dims[3] = static_cast<float>(n);
  params.extra[3] = static_cast<float>(std::clamp(g_vol3d.cinematicQuality, 0, 2));
  applyCinematicRig(params);
  const auto t0 = std::chrono::steady_clock::now();
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.traceParams, 0, nullptr, &params, 0, 0);
  g_state.context->CSSetShader(g_state.lightVolumeShader, nullptr, 0);
  g_state.context->CSSetConstantBuffers(0, 1, &g_state.traceParams);
  ID3D11ShaderResourceView* srvs[2] = {g_state.volumeView,
                                       cutMaskEnabled ? g_state.cutMaskView : nullptr};
  g_state.context->CSSetShaderResources(0, 2, srvs);
  g_state.context->CSSetSamplers(0, 1, &g_state.sampler);
  ID3D11UnorderedAccessView* uavs[1] = {g_state.lightVolumeUav};
  g_state.context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
  const UINT groups = static_cast<UINT>((n + 3) / 4);
  g_state.context->Dispatch(groups, groups, groups);
  ID3D11UnorderedAccessView* noUav[1] = {nullptr};
  g_state.context->CSSetUnorderedAccessViews(0, 1, noUav, nullptr);
  ID3D11ShaderResourceView* noSrv[2] = {nullptr, nullptr};
  g_state.context->CSSetShaderResources(0, 2, noSrv);
  g_state.context->CSSetShader(nullptr, nullptr, 0);
#else
  std::string err;
  if (!g_state.dispatchLightVolume(params, n, cutMaskEnabled && g_state.cutMaskTexture, err)) {
    return false;
  }
  glFinish();
#endif
  g_vol3d.lightVolumeMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  g_vol3d.lightVolumeHash = hash;
  g_vol3d.lightVolumeValid = true;
  return true;
}

std::uint64_t computeCinematicHash(int outWidth, int outHeight) {
  std::uint64_t h = 14695981039346656037ULL;
  auto mixU64 = [&](std::uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
  };
  auto mixF32 = [&](float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    mixU64(bits);
  };
  mixU64(static_cast<std::uint64_t>(outWidth));
  mixU64(static_cast<std::uint64_t>(outHeight));
  mixU64(static_cast<std::uint64_t>(g_state.volumeWidth));
  mixU64(static_cast<std::uint64_t>(g_state.volumeHeight));
  mixU64(static_cast<std::uint64_t>(g_state.volumeDepth));
  mixU64(static_cast<std::uint64_t>(g_state.sliceCount));
  mixU64(static_cast<std::uint64_t>(g_vol3d.vrPreset));
  mixU64(g_vol3d.clipEnabled ? 1ULL : 0ULL);
  mixU64(g_vol3d.cutMask.active() ? (1ULL + g_vol3d.cutMask.revision) : 0ULL);
  mixU64(g_vol3d.interacting ? 1ULL : 0ULL);
  mixF32(static_cast<float>(g_state.mipYaw));
  mixF32(static_cast<float>(g_state.mipPitch));
  mixF32(static_cast<float>(g_state.mipZoom));
  mixF32(g_state.windowWidth);
  mixF32(g_state.windowLevel);
  mixF32(static_cast<float>(g_state.vrOpacity));
  for (int i = 0; i < 3; ++i) {
    mixF32(g_vol3d.clipMin[i]);
    mixF32(g_vol3d.clipMax[i]);
  }
  return h;
}

bool dispatchCinematic(std::string& error) {
#ifdef _WIN32
  if (!g_state.cinematicShader || !g_state.traceParams) {
#else
  if (!g_state.cinematicShader) {
#endif
    error = g_state.cinematicError.empty() ? "cinematic compute shader is not available"
                                           : g_state.cinematicError;
    return false;
  }
  if (!ensureVolume()) {
    error = g_state.error;
    return false;
  }
  const pet::DicomSeries& series = g_state.series;
  loadCinematicQuality();
  const CinematicQualityTier& tier = cinematicTier(g_vol3d.cinematicQuality);
  int outWidth = std::clamp(g_state.volumeWidth, 64, 512);
  int outHeight = std::clamp(g_state.volumeHeight, 64, 512);
  if (g_vol3d.visible) {
    int vw = 768, vh = 768;
    if (g_state.window) {
      RECT cr{};
      GetClientRect(g_state.window, &cr);
      vw = std::max<int>(cr.right - cr.left, 256);
      vh = std::max<int>(cr.bottom - cr.top - 48, 256);
    }
    const int maxDim = g_vol3d.interacting ? tier.interactiveDim : tier.staticDim;
    const int curMax = std::max(vw, vh);
    if (curMax > maxDim) {
      vw = std::max(256, vw * maxDim / curMax);
      vh = std::max(256, vh * maxDim / curMax);
    }
    outWidth = std::clamp((vw + 7) & ~7, 256, maxDim);
    outHeight = std::clamp((vh + 7) & ~7, 256, maxDim);
  }
  if (!ensureTraceTargets(outWidth, outHeight)) {
    error = "cinematic target allocation failed";
    return false;
  }
#ifdef _WIN32
  if (!g_state.cinematicAccumUav) {
    error = "cinematic accumulation buffer unavailable";
    return false;
  }
#endif

  const std::uint64_t stateHash = computeCinematicHash(outWidth, outHeight);
  if (stateHash != g_vol3d.cinematicStateHash) {
    g_vol3d.cinematicSpp = 0;
    g_vol3d.cinematicStateHash = stateHash;
  }
  const int q = std::clamp(g_vol3d.cinematicQuality, 0, 2);
  const int batchSpp = q <= 0 ? 2 : ((g_vol3d.cinematicSpp < 16) ? 4 : 8);
  const int sppThisPass =
      g_vol3d.interacting ? 1 : std::min(batchSpp, tier.targetSpp - g_vol3d.cinematicSpp);
  if (sppThisPass <= 0) {
    g_state.traceDisplay = true;
    return true;
  }

  pet_shader::TraceVolume volume;
  volume.width = g_state.volumeWidth;
  volume.height = g_state.volumeHeight;
  volume.depth = g_state.volumeDepth;
  volume.spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  volume.spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  volume.spacingZ = sliceSpacingMm();
  for (int i = 0; i < 3; ++i) {
    volume.rowDirection[i] = series.rowDirection[i];
    volume.columnDirection[i] = series.columnDirection[i];
    volume.normalDirection[i] = series.normalDirection[i];
  }

  pet_shader::TraceView view;
  view.yawDegrees = g_state.mipYaw;
  view.pitchDegrees = g_state.mipPitch;
  view.zoom = g_state.mipZoom;
  view.width = outWidth;
  view.height = outHeight;
  view.windowWidth = g_state.windowWidth;
  view.windowLevel = g_state.windowLevel;
  view.opacity = g_state.vrOpacity;
  view.gamma = 1.4;
  view.mode = 3;
  view.vrPreset = g_vol3d.vrPreset;
  vol3dEnsureCutMaskForVolume();
  view.clipEnabled = g_vol3d.visible && g_vol3d.clipEnabled;
  view.cutMaskEnabled = g_vol3d.visible && g_vol3d.cutMask.active();
  view.clipMin[0] = g_vol3d.clipMin[0];
  view.clipMin[1] = g_vol3d.clipMin[1];
  view.clipMin[2] = g_vol3d.clipMin[2];
  view.clipMax[0] = g_vol3d.clipMax[0];
  view.clipMax[1] = g_vol3d.clipMax[1];
  view.clipMax[2] = g_vol3d.clipMax[2];
  view.quality = 1.0f;

  pet_shader::TraceParams params{};
  if (!pet_shader::buildTraceParams(volume, view, params)) {
    error = "bad cinematic camera";
    return false;
  }
  params.extra[1] = static_cast<float>(g_vol3d.cinematicSpp);
  params.extra[2] = static_cast<float>(sppThisPass);
  params.extra[3] = static_cast<float>(++g_vol3d.cinematicFrameSeed & 0xFFFFu);
  applyCinematicRig(params);
  // Interactive rotation: deterministic light-volume pass (extra.y = -1) when the cache is ready.
  const bool interactiveLight =
      g_vol3d.interacting && updateCinematicLightVolume(params, view.cutMaskEnabled);
  if (interactiveLight) params.extra[1] = -1.0f;

#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.traceParams, 0, nullptr, &params, 0, 0);
  g_state.context->CSSetShader(g_state.cinematicShader, nullptr, 0);
  g_state.context->CSSetConstantBuffers(0, 1, &g_state.traceParams);
  ID3D11ShaderResourceView* srvs[3] = {
      g_state.volumeView, view.cutMaskEnabled ? g_state.cutMaskView : nullptr,
      interactiveLight ? g_state.lightVolumeView : nullptr};
  g_state.context->CSSetShaderResources(0, 3, srvs);
  g_state.context->CSSetSamplers(0, 1, &g_state.sampler);
  ID3D11UnorderedAccessView* uavs[2] = {g_state.traceUav, g_state.cinematicAccumUav};
  g_state.context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
  g_state.context->Dispatch(static_cast<UINT>((outWidth + 7) / 8),
                            static_cast<UINT>((outHeight + 7) / 8), 1);
  const int newSpp = g_vol3d.interacting
                         ? 1
                         : std::min(tier.targetSpp,
                                    g_vol3d.cinematicSpp + sppThisPass);
  if (!g_vol3d.interacting && newSpp >= 16 && g_state.cinematicDenoiseShader) {
    g_state.context->CSSetShader(g_state.cinematicDenoiseShader, nullptr, 0);
    g_state.context->Dispatch(static_cast<UINT>((outWidth + 7) / 8),
                              static_cast<UINT>((outHeight + 7) / 8), 1);
  }
  ID3D11UnorderedAccessView* noUavs[2] = {nullptr, nullptr};
  g_state.context->CSSetUnorderedAccessViews(0, 2, noUavs, nullptr);
  ID3D11ShaderResourceView* noViews[3] = {nullptr, nullptr, nullptr};
  g_state.context->CSSetShaderResources(0, 3, noViews);
  g_state.context->CSSetShader(nullptr, nullptr, 0);
#else
  static_assert(sizeof(params) == 11 * 16);
  if (!g_state.dispatchCinematic(g_state.cinematicShader, params, g_state.traceTexture,
                                 g_state.cinematicAccumTexture, outWidth, outHeight, error)) {
    return false;
  }
  const int newSpp = g_vol3d.interacting
                         ? 1
                         : std::min(tier.targetSpp,
                                    g_vol3d.cinematicSpp + sppThisPass);
  if (!g_vol3d.interacting && newSpp >= 16 && g_state.cinematicDenoiseShader) {
    g_state.dispatchCinematicDenoise(g_state.cinematicDenoiseShader, params, g_state.traceTexture,
                                     g_state.cinematicAccumTexture, outWidth, outHeight, error);
  }
#endif
  g_vol3d.cinematicSpp = newSpp;
  g_state.traceDisplay = true;
  return true;
}

// Объёмный рендер на процессоре: запасной путь, если compute-шейдер не
// собрался. Заметно медленнее, но картинку даёт.
bool buildVrFrame(std::vector<std::uint8_t>& rgb, int& width, int& height,
                  std::string& error) {
  if (!ensureVolume()) {
    error = g_state.error;
    return false;
  }
  const pet::DicomSeries& series = g_state.series;
  pet::VrParams params;
  params.yawDegrees = g_state.mipYaw;
  params.pitchDegrees = g_state.mipPitch;
  params.zoom = g_state.mipZoom;
  params.opacity = g_state.vrOpacity;
  params.width = std::clamp(g_state.volumeWidth, 64, 384);
  params.height = std::clamp(g_state.volumeHeight, 64, 384);
  params.windowWidth = g_state.windowWidth;
  params.windowLevel = g_state.windowLevel;
  params.hotIron = g_state.map != pet::ColourMap::Gray;
  for (int i = 0; i < 3; ++i) {
    params.rowDirection[i] = series.rowDirection[i];
    params.columnDirection[i] = series.columnDirection[i];
    params.normalDirection[i] = series.normalDirection[i];
  }
  pet::VolumeGeometry geometry;
  geometry.width = g_state.volumeWidth;
  geometry.height = g_state.volumeHeight;
  geometry.depth = g_state.volumeDepth;
  geometry.spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  geometry.spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  geometry.spacingZ = sliceSpacingMm();
  if (!pet::renderVr(g_state.volumeVoxels.data(), geometry, params, rgb, error)) return false;
  width = params.width;
  height = params.height;
  return true;
}


