#include "module_external.hpp"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Минимальный сборщик валидного stored-ZIP (без внешних утилит), чтобы тест
// работал одинаково на Linux и Windows.
void appendU16(std::vector<std::uint8_t>& b, std::uint16_t v) {
  b.push_back(static_cast<std::uint8_t>(v & 0xff));
  b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
}
void appendU32(std::vector<std::uint8_t>& b, std::uint32_t v) {
  b.push_back(static_cast<std::uint8_t>(v & 0xff));
  b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
  b.push_back(static_cast<std::uint8_t>((v >> 16) & 0xff));
  b.push_back(static_cast<std::uint8_t>((v >> 24) & 0xff));
}
std::uint32_t crc32(const std::string& data) {
  std::uint32_t crc = 0xffffffffu;
  for (unsigned char c : data) {
    crc ^= c;
    for (int k = 0; k < 8; ++k) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xedb88320u) : (crc >> 1);
    }
  }
  return ~crc;
}

void writeStoredZip(const fs::path& path,
                    const std::vector<std::pair<std::string, std::string>>& entries) {
  std::vector<std::uint8_t> out;
  struct Central {
    std::string name;
    std::uint32_t crc;
    std::uint32_t size;
    std::uint32_t offset;
  };
  std::vector<Central> central;
  for (const auto& [name, content] : entries) {
    const std::uint32_t off = static_cast<std::uint32_t>(out.size());
    const std::uint32_t c = crc32(content);
    const std::uint32_t sz = static_cast<std::uint32_t>(content.size());
    appendU32(out, 0x04034b50u);  // local file header
    appendU16(out, 20);           // version
    appendU16(out, 0);            // flags
    appendU16(out, 0);            // stored
    appendU16(out, 0);            // time
    appendU16(out, 0);            // date
    appendU32(out, c);
    appendU32(out, sz);
    appendU32(out, sz);
    appendU16(out, static_cast<std::uint16_t>(name.size()));
    appendU16(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    out.insert(out.end(), content.begin(), content.end());
    central.push_back(Central{name, c, sz, off});
  }
  const std::uint32_t cdStart = static_cast<std::uint32_t>(out.size());
  for (const auto& e : central) {
    appendU32(out, 0x02014b50u);
    appendU16(out, 20);
    appendU16(out, 20);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU32(out, e.crc);
    appendU32(out, e.size);
    appendU32(out, e.size);
    appendU16(out, static_cast<std::uint16_t>(e.name.size()));
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU32(out, 0);
    appendU32(out, e.offset);
    out.insert(out.end(), e.name.begin(), e.name.end());
  }
  const std::uint32_t cdSize = static_cast<std::uint32_t>(out.size()) - cdStart;
  appendU32(out, 0x06054b50u);
  appendU16(out, 0);
  appendU16(out, 0);
  appendU16(out, static_cast<std::uint16_t>(central.size()));
  appendU16(out, static_cast<std::uint16_t>(central.size()));
  appendU32(out, cdSize);
  appendU32(out, cdStart);
  appendU16(out, 0);

  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
}

void writeFile(const fs::path& p, const std::string& content) {
  fs::create_directories(p.parent_path());
  std::ofstream f(p, std::ios::binary);
  f << content;
}

void testExternalDiscovery() {
  const fs::path tmp = fs::temp_directory_path() / "pv_test_ext_discovery";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  const fs::path modDir = tmp / "modules";
  writeFile(modDir / "custom-vessel-quant" / "module.txt",
            "[module]\n"
            "id = custom-vessel-quant\n"
            "name = Vessel Quantifier\n"
            "command = python\n"
            "args = host_adapter.py --host-mode\n"
            "inputs = ct:dicom\n"
            "outputs = scalar, report\n"
            "requires = numpy, scipy\n");
  writeFile(modDir / "another-third-party" / "module.txt",
            "[module]\n"
            "id = another-third-party\n"
            "name = Third-Party Seg\n"
            "command = python\n"
            "args = run.py --host-mode\n"
            "inputs = t1:dicom|nifti\n"
            "outputs = mask\n");

  pet::ToolDirectory dir;
  const int found = pet::module_ext::discoverInstalledModules({modDir}, dir);
  assert(found == 2);
  assert(dir.tools.size() == 2);
  bool sawVessel = false, sawSeg = false;
  for (const auto& t : dir.tools) {
    if (t.id == "custom-vessel-quant") sawVessel = (t.name == "Vessel Quantifier");
    if (t.id == "another-third-party") sawSeg = (t.name == "Third-Party Seg");
  }
  assert(sawVessel && sawSeg);
  fs::remove_all(tmp, ec);
}

void testStageFromFolderAndWrappedZip() {
  const fs::path tmp = fs::temp_directory_path() / "pv_test_ext_stage";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  const fs::path modulesRoot = tmp / "modules";

  // 1) Install external module from a folder
  const fs::path folderSrc = tmp / "src_folder";
  writeFile(folderSrc / "module.txt",
            "[module]\n"
            "id = ext-folder-mod\n"
            "name = External Folder Module\n"
            "command = python\n"
            "args = host_adapter.py --host-mode\n"
            "inputs = ct:dicom\n"
            "outputs = scalar\n"
            "requires = numpy\n");
  writeFile(folderSrc / "host_adapter.py", "print('ok')\n");
  writeFile(folderSrc / "requirements.txt", "pydicom>=2.4\nSimpleITK>=2.3\n");

  std::string id, name, err;
  fs::path dest;
  assert(pet::module_ext::stageExternalModule(folderSrc, modulesRoot, id, name, dest, err));
  assert(id == "ext-folder-mod");
  assert(name == "External Folder Module");
  assert(fs::is_regular_file(dest / "module.txt"));
  assert(fs::is_regular_file(dest / "host_adapter.py"));

  // 2) Install external module from a GitHub-style single-wrapper-folder .zip
  const fs::path zipPath = tmp / "my-ext-mod-main.zip";
  writeStoredZip(zipPath, {
      {"my-ext-mod-main/module.txt",
       "[module]\n"
       "id = ext-zip-mod\n"
       "name = External Zip Module\n"
       "command = python\n"
       "args = adapter.py --host-mode\n"
       "inputs = pet:dicom\n"
       "outputs = overlay\n"
       "requires = nibabel\n"},
      {"my-ext-mod-main/adapter.py", "print('zip ok')\n"},
      {"my-ext-mod-main/pyproject.toml",
       "[project]\nname = \"ext-zip-mod\"\ndependencies = [\"scipy>=1.10\", \"matplotlib\"]\n"},
  });

  id.clear();
  name.clear();
  err.clear();
  dest.clear();
  assert(pet::module_ext::stageExternalModule(zipPath, modulesRoot, id, name, dest, err));
  assert(id == "ext-zip-mod");
  assert(name == "External Zip Module");
  assert(fs::is_regular_file(dest / "module.txt"));
  assert(fs::is_regular_file(dest / "adapter.py"));
  assert(fs::is_regular_file(dest / "pyproject.toml"));

  // 3) Nested aegleum-module/module.txt inside zip
  const fs::path nestedZip = tmp / "nested-mod-main.zip";
  writeStoredZip(nestedZip, {
      {"nested-mod-main/aegleum-module/module.txt",
       "[module]\n"
       "id = ext-nested-mod\n"
       "name = Nested External\n"
       "command = python\n"
       "args = run.py --host-mode\n"
       "inputs = ct:dicom\n"
       "outputs = scalar\n"},
      {"nested-mod-main/aegleum-module/run.py", "print('nested')\n"},
  });
  id.clear();
  name.clear();
  err.clear();
  dest.clear();
  assert(pet::module_ext::stageExternalModule(nestedZip, modulesRoot, id, name, dest, err));
  assert(id == "ext-nested-mod");
  assert(fs::is_regular_file(dest / "module.txt"));

  // Verify all 3 external modules are discovered together
  pet::ToolDirectory discovered;
  assert(pet::module_ext::discoverInstalledModules({modulesRoot}, discovered) == 3);
  assert(discovered.tools.size() == 3);

  fs::remove_all(tmp, ec);
}

void testUniversalDepsAndSourceDetection() {
  const fs::path tmp = fs::temp_directory_path() / "pv_test_ext_deps";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  // Module with requirements.txt, pyproject.toml, setup.py, and manifest requires
  writeFile(tmp / "requirements.txt", "pydicom>=2.4\nSimpleITK>=2.3\n-r extra.txt\n");
  writeFile(tmp / "extra.txt", "matplotlib>=3.7\n");
  writeFile(tmp / "pyproject.toml",
            "[project]\nname = \"demo\"\ndependencies = [\"scipy>=1.11\"]\n");
  writeFile(tmp / "setup.py",
            "from setuptools import setup\n"
            "setup(name='demo', install_requires=['nibabel>=5.0', 'pyyaml'])\n");
  const std::string manifest =
      "[module]\nid = demo\nrequires = TotalSegmentator, torch\n";

  assert(pet::module_ext::looksLikePythonModuleSource(tmp, "host_adapter.py"));
  const auto deps = pet::module_ext::collectModuleDepsFromDir(tmp, "", manifest, 3, 12);
  assert(pet::pyenv::containsName(deps, "pydicom"));
  assert(pet::pyenv::containsName(deps, "SimpleITK"));
  assert(pet::pyenv::containsName(deps, "matplotlib"));
  assert(pet::pyenv::containsName(deps, "scipy"));
  assert(pet::pyenv::containsName(deps, "nibabel"));
  assert(pet::pyenv::containsName(deps, "pyyaml"));
  assert(pet::pyenv::containsName(deps, "TotalSegmentator"));
  assert(pet::pyenv::containsName(deps, "torch"));

  // External module with only a single .py script (no requirements.txt) still detected
  const fs::path pyOnly = tmp / "py_only";
  writeFile(pyOnly / "my_tool.py", "print('hi')\n");
  assert(pet::module_ext::looksLikePythonModuleSource(pyOnly, "my_tool.py"));

  // Empty folder is NOT Python module source
  const fs::path emptyDir = tmp / "empty";
  fs::create_directories(emptyDir);
  assert(!pet::module_ext::looksLikePythonModuleSource(emptyDir, "host_adapter.py"));

  // Invalid module IDs rejected
  assert(!pet::module_ext::isValidModuleId(""));
  assert(!pet::module_ext::isValidModuleId(".hidden"));
  assert(!pet::module_ext::isValidModuleId("../escape"));
  assert(!pet::module_ext::isValidModuleId("a/b"));
  assert(pet::module_ext::isValidModuleId("sample-module"));
  assert(pet::module_ext::isValidModuleId("my_custom_module_2"));

  fs::remove_all(tmp, ec);
}

}  // namespace

int main() {
  testExternalDiscovery();
  testStageFromFolderAndWrappedZip();
  testUniversalDepsAndSourceDetection();
  std::cout << "module_external_test: OK\n";
  return 0;
}
