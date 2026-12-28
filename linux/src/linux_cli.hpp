#pragma once

// The Linux command line predates the shared viewer. Keep the batch switches
// and headless CPU check usable on machines without a display server.
inline void linuxDemoVolume() {
  loadDemo();
  auto& series = g_state.series;
  const auto layout = pet::layoutFor({pet::Modality::CT, pet::Plane::Axial, 0});
  constexpr int stride = 4;
  series.width = g_state.volumeWidth = layout.width / stride;
  series.height = g_state.volumeHeight = layout.height / stride;
  series.columnSpacing = stride * layout.spacingX;
  series.pixelSpacing = stride * layout.spacingY;
  series.sliceSpacing = stride * std::abs(
      pet::layoutFor({pet::Modality::CT, pet::Plane::Axial, 1}).originZ - layout.originZ);
  series.description = "Synthetic CT";
  series.seriesInstanceUid = "demo:ct";
  series.modality = "CT";
  g_state.sliceCount = g_state.volumeDepth = pet::sliceCount(pet::Plane::Axial) / stride;
  g_state.sliceIndex = g_state.sliceCount / 2;
  g_state.synthetic = false;
  g_state.memoryVolume = true;
  auto& data = g_state.volumeVoxels;
  data.reserve(series.width * series.height * g_state.sliceCount);
  for (int z = 0; z < g_state.sliceCount; ++z) {
    series.slices.push_back({"demo:ct", z * series.sliceSpacing, z + 1});
    const auto& slice = syntheticSlice(z * stride);
    for (int y = 0; y < series.height; ++y)
      for (int x = 0; x < series.width; ++x)
        data.push_back(slice[(y * layout.width + x) * stride]);
  }
  preparePanesForSeries();
}

inline bool linuxHeadless(const std::wstring& input, const std::wstring& fusion,
                          const std::string& prefix, std::string& error) {
  pet::VolumeGrid grid;
  if (input.empty()) {
    linuxDemoVolume();
    grid = ctGeometry();
    grid.voxels = std::move(g_state.volumeVoxels);
  } else if (pathLooksLikeNiftiW(input)) {
    if (!coregLoadNiftiPath(narrow(input), grid, nullptr, error)) return false;
  } else {
    pet::DicomSeries series;
    if (!pet::scanDicom(narrow(input), series, error) ||
        !pet::buildVolumeGrid(series, grid, error)) return false;
  }
  if (grid.empty()) { error = "empty volume"; return false; }
  const auto save = [&](const char* name, int w, int h, const std::vector<std::uint8_t>& data,
                        bool color) {
    const std::string path = prefix + name;
    std::ofstream out(path, std::ios::binary);
    out << (color ? "P6\n" : "P5\n") << w << ' ' << h << "\n255\n";
    out.write(reinterpret_cast<const char*>(data.data()), data.size());
    if (!out.flush()) error = "cannot write " + path;
    return static_cast<bool>(out);
  };
  const auto window = pet::computeAutoWindow(grid.voxels.data(), grid.voxels.size());
  const double width = std::max(1., double(window.high) - window.low);
  const auto gray = [&](int v) {
    return static_cast<std::uint8_t>(std::clamp((v - window.low) * 255. / width, 0., 255.));
  };
  std::vector<std::uint8_t> pixels;
  for (int y = 0; y < grid.height; ++y)
    for (int x = 0; x < grid.width; ++x) pixels.push_back(gray(grid.at(x, y, grid.depth / 2)));
  if (!save("-slice.pgm", grid.width, grid.height, pixels, false)) return false;
  pixels.clear();
  for (int z = grid.depth - 1; z >= 0; --z)
    for (int x = 0; x < grid.width; ++x) pixels.push_back(gray(grid.at(x, grid.height / 2, z)));
  if (!save("-mpr.pgm", grid.width, grid.depth, pixels, false)) return false;
  pet::VrParams vr;
  vr.width = vr.height = 128;
  vr.windowWidth = width;
  vr.windowLevel = window.low + width / 2;
  const pet::VolumeGeometry geometry{grid.width, grid.height, grid.depth, grid.spacingX,
                                      grid.spacingY, grid.spacingZ};
  if (!pet::renderVr(grid.voxels.data(), geometry, vr, pixels, error) ||
      !save("-vr.ppm", vr.width, vr.height, pixels, true)) return false;
  if (!fusion.empty()) {
    pet::FusionPlane plane;
    plane.sliceIndex = grid.depth / 2;
    if (!loadFusionSeries(fusion, error) ||
        !pet::makeFusionPlane(grid.voxels.data(), grid.size(), grid, g_state.fusionVolume,
                              plane, {}, width, vr.windowLevel, pixels, error) ||
        !save("-fusion.ppm", grid.width, grid.height, pixels, true)) return false;
  }
  std::printf("selftest ok: %dx%dx%d\n", grid.width, grid.height, grid.depth);
  return true;
}

struct LinuxOptions {
  int width = 1280, height = 800;
  bool sized = false, pacs = false, invert = false, printScale = false, synthetic = false;
  std::wstring fusion;
  std::filesystem::path shots;

  int parse(std::vector<std::wstring>& args) {
    // Shared diagnostic commands have their own option syntax (notably --fuse).
    if (args.size() > 1 && (args[1] == L"--shot" || args[1] == L"--gputest" ||
                            args[1] == L"--selftest")) return -1;
    std::vector<std::wstring> remaining{args.front()};
    std::string prefix;
    for (std::size_t i = 1; i < args.size(); ++i) {
      const auto& arg = args[i];
      if (arg == L"--synthetic") synthetic = true;
      else if (arg == L"--open-pacs") pacs = true;
      else if (arg == L"--invert") invert = true;
      else if (arg == L"--print-scale") printScale = true;
      else if (arg == L"--version" || arg == L"-v") {
        std::puts("Aegleum 1.1.7");
        return 0;
      } else if (arg == L"--help" || arg == L"-h") {
        std::puts("Aegleum 1.1.7 — Native PET/CT & MRI DICOM Viewer\n"
                  "Usage: aegleum [DICOM | ZIP | NIfTI | --synthetic] [--fuse PET] [--open-pacs]\n"
                  "  [--invert] [--size WxH] [--scale N] [--shot-all DIR] [--selftest PREFIX]\n"
                  "  --shot SERIES FILE.bmp [--view N] | --gputest SERIES [--fuse PET]\n"
                  "  --install-module PATH | --set-modules-dir DIR | --list-modules | --version");
        return 0;
      } else if (arg == L"--fuse" || arg == L"--size" || arg == L"--shot-all" ||
                 arg == L"--selftest" || arg == L"--scale" || arg.starts_with(L"--scale=")) {
        if (!arg.starts_with(L"--scale=") && ++i >= args.size()) return 2;
        const auto& value = args[i];
        if (value.empty()) return 2;
        if (arg == L"--fuse") fusion = value;
        else if (arg == L"--shot-all") shots = nativePath(value);
        else if (arg == L"--selftest") prefix = narrow(value);
        else if (arg == L"--size") {
          if (std::swscanf(value.c_str(), L"%dx%d", &width, &height) != 2 ||
              width <= 0 || height <= 0) return 2;
          sized = true;
        } else {
          const double scale = g_ascii_strtod(narrow(arg == L"--scale" ? value : arg.substr(8)).c_str(), nullptr);
          if (!(scale >= 0.75 && scale <= 4.0)) return 2;
          g_setenv("GDK_SCALE", std::to_string(std::lround(scale)).c_str(), TRUE);
        }
      } else remaining.push_back(arg);
    }
    args.swap(remaining);
    if (prefix.empty()) return -1;
    std::string error;
    if (linuxHeadless(args.size() > 1 ? args[1] : L"", fusion, prefix, error)) return 0;
    std::fprintf(stderr, "selftest: %s\n", error.c_str());
    return 2;
  }
};

inline bool linuxShots(HWND window, const std::filesystem::path& dir) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) return false;
  const auto save = [&](const char* name) {
    RECT client{};
    GetClientRect(window, &client);
    render(window);
    ByteImage image;
    return renderFrameToImage(window, client.right, client.bottom, image) &&
        pet::writePngRgba((dir / name).string(), image.width, image.height, image.pixels.data());
  };
  if (!save("winparity-view.png")) return false;
  openUiMenu(1);
  if (!save("winparity-menu.png")) return false;
  g_uiMenu.visible = false;
  openVol3dWorkspace();
  g_vol3d.mode = 2;
  vol3dSyncProjectionState();
  if (!save("winparity-3d-pet.png")) return false;
  g_vol3d.mode = 1;
  vol3dSyncProjectionState();
  if (!save("winparity-3d-vr.png")) return false;
  pacs_dialog::open(nullptr);
  auto* dialog = pacs_dialog::g.window;
  if (!dialog) return false;
  while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
  auto* pixbuf = gtk_offscreen_window_get_type() && gtk_widget_get_mapped(dialog)
      ? gdk_pixbuf_get_from_window(gtk_widget_get_window(dialog), 0, 0,
          gtk_widget_get_allocated_width(dialog), gtk_widget_get_allocated_height(dialog)) : nullptr;
  const bool ok = pixbuf && gdk_pixbuf_save(pixbuf, (dir / "winparity-pacs.png").c_str(),
                                             "png", nullptr, nullptr);
  if (pixbuf) g_object_unref(pixbuf);
  gtk_widget_destroy(dialog);
  return ok;
}
