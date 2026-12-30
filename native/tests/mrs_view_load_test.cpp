#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "drawing.hpp"
cairo_t* linuxPaintContext(HWND) { return nullptr; }
#endif

#include "ui_tokens.hpp"
#include "mrs_view_panel.hpp"
#include "dynpet_view_panel.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

static std::string utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

int main(int argc, char** argv) {
  // Optional: verify an actual module output file.
  if (argc > 1) {
    std::string path = argv[1];
    mrs_ui::MrsViewState actual;
    if (!mrs_ui::loadMrsViewJson(path, actual)) {
      std::cerr << "cannot load " << path << "\n";
      return 1;
    }
    std::size_t spectra = 0, points = 0;
    for (const auto& v : actual.voxels)
      for (const auto& s : v.spectra) {
        ++spectra;
        points += s.ppm.size();
      }
    std::cout << "voxels=" << actual.voxels.size() << " spectra=" << spectra
              << " points=" << points << "\n";
    return spectra > 0 && points > 0 ? 0 : 1;
  }

  const fs::path base = fs::temp_directory_path() /
      ("aegleum-mrs-test-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  int failures = 0;
  auto expect = [&](bool ok, const char* what) {
    if (!ok) {
      std::cerr << "FAIL: " << what << "\n";
      ++failures;
    }
  };
  const char* mrs =
      R"({"schema":"aegleum.mrs_view.v1","protocol_text":"MRS protocol","voxels":[{"id":1,"label":"V1","spectra":[{"te_ms":35,"ppm":[4.0,3.0,2.0],"corr":[0.1,1.0,0.6],"fit":[0.1,0.9,0.6],"ratios":{"NAA/Cr":1.4,"Cho/NAA":0.5}}]}]})";
  const std::u8string unicodeDir = u8"Загрузки-鬼";
  for (const fs::path& name : {fs::path("downloads"), fs::path(unicodeDir)}) {
    const fs::path dir = base / name / "tool-results" / "mrs-analysis";
    fs::create_directories(dir);
    const fs::path mrsFile = dir / "mrs_view.json";
    {
      std::ofstream out(mrsFile, std::ios::binary);
      out << mrs;
    }
    mrs_ui::MrsViewState st;
    expect(mrs_ui::loadMrsViewJson(utf8(mrsFile), st), "MRS view loads");
    expect(st.loaded && st.voxels.size() == 1 && st.voxels[0].spectra.size() == 1,
           "MRS voxel and spectrum loaded");
    if (st.loaded && !st.voxels[0].spectra.empty()) {
      const auto& sp = st.voxels[0].spectra[0];
      expect(sp.ppm.size() == 3 && sp.corr.size() == 3 && sp.corr[1] == 1.0f,
             "MRS spectrum samples loaded");
      expect(sp.naaCr == 1.4, "MRS metabolite ratio loaded");
    }
    expect(st.jsonPath == utf8(mrsFile), "original UTF-8 path preserved");

    const fs::path dynFile = dir / "dynpet_view.json";
    {
      std::ofstream out(dynFile, std::ios::binary);
      out << R"({"mode":"dynamic"})";
    }
    dynpet_ui::DynPetViewState dyn;
    expect(dynpet_ui::loadDynPetViewJson(utf8(dynFile), dyn) && dyn.loaded,
           "dynamic view loads");

    mrs_ui::MrsViewState missing;
    expect(!mrs_ui::loadMrsViewJson(utf8(dir / "missing.json"), missing),
           "missing MRS file rejected");
    {
      std::ofstream out(mrsFile, std::ios::binary | std::ios::trunc);
      out << "{invalid";
    }
    mrs_ui::MrsViewState invalid;
    expect(!mrs_ui::loadMrsViewJson(utf8(mrsFile), invalid),
           "invalid MRS JSON rejected");
  }
  std::error_code ec;
  fs::remove_all(base, ec);
  if (failures) return 1;
  std::cout << "mrs_view_load_test passed\n";
  return 0;
}
