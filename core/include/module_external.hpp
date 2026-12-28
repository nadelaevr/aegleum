#pragma once

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "module_pyenv.hpp"
#include "tool_host.hpp"
#include "zip_extract.hpp"

namespace pet::module_ext {

namespace fs = std::filesystem;

inline std::string pathUtf8(const fs::path& p) {
  const auto u8 = p.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline bool readTextFile(const fs::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

inline bool isValidModuleId(const std::string& id) {
  if (id.empty() || id.front() == '.') return false;
  if (id.find("..") != std::string::npos) return false;
  return id.find_first_of("/\\:") == std::string::npos;
}

// Снимает одиночную папку-обёртку (как GitHub ZIP: my-module-main/...),
// пока не дойдёт до корня с module.txt, скриптом адаптера или несколькими каталогами.
inline fs::path unwrapNestedRoot(const fs::path& root) {
  std::error_code code;
  if (!fs::is_directory(root, code)) return root;
  if (fs::exists(root / "module.txt", code) || fs::exists(root / "run_pipeline.py", code) || fs::exists(root / "host_adapter.py", code) ||
      fs::exists(root / "make_maps.py", code) || fs::exists(root / "requirements.txt", code) ||
      fs::exists(root / "pyproject.toml", code) || fs::exists(root / "setup.py", code)) {
    return root;
  }
  std::vector<fs::path> kids;
  bool hasRegularFile = false;
  for (const auto& entry : fs::directory_iterator(root, code)) {
    const std::string kid = entry.path().filename().string();
    if (kid.empty() || kid[0] == '.') continue;
    if (kid == "__MACOSX") continue;
    if (entry.is_directory(code)) {
      kids.push_back(entry.path());
    } else if (entry.is_regular_file(code)) {
      hasRegularFile = true;
    }
  }
  if (!hasRegularFile && kids.size() == 1) return unwrapNestedRoot(kids.front());
  return root;
}

// Ищет module.txt в корне модуля или стандартных подпапках (module/, aegleum-module/, packaging/).
inline fs::path locateManifestRoot(const fs::path& unwrappedRoot) {
  std::error_code code;
  if (!fs::is_directory(unwrappedRoot, code)) return {};
  const fs::path candidates[] = {
      unwrappedRoot,
      unwrappedRoot / "module",
      unwrappedRoot / "aegleum-module",
      unwrappedRoot / "packaging",
  };
  for (const fs::path& dir : candidates) {
    if (fs::is_regular_file(dir / "module.txt", code)) return dir;
  }
  return {};
}

// Есть ли в папке Python-код или описание зависимостей, под которые нужно создать .venv.
// Одинаково работает на Windows и Linux для встроенных и любых внешних модулей.
inline bool looksLikePythonModuleSource(const fs::path& sourceRoot,
                                        const std::string& adapterName = "host_adapter.py") {
  std::error_code code;
  if (!fs::is_directory(sourceRoot, code)) return false;
  if (!adapterName.empty() && adapterName.front() != '-' &&
      fs::is_regular_file(sourceRoot / adapterName, code)) {
    return true;
  }
  if (fs::exists(sourceRoot / "run_pipeline.py", code) ||
      fs::exists(sourceRoot / "make_maps.py", code) ||
      fs::is_regular_file(sourceRoot / "requirements.txt", code) ||
      fs::is_regular_file(sourceRoot / "pyproject.toml", code) ||
      fs::is_regular_file(sourceRoot / "setup.py", code) ||
      fs::is_regular_file(sourceRoot / "setup.cfg", code)) {
    return true;
  }
  // Внешний модуль с любым .py файлом в корне
  for (const auto& entry : fs::directory_iterator(sourceRoot, code)) {
    if (entry.is_regular_file(code) && entry.path().extension() == ".py") return true;
  }
  return false;
}

// Собирает зависимости из requirements.txt (+ -r includes), pyproject.toml, setup.py и requires манифеста.
inline std::vector<std::string> collectModuleDepsFromDir(const fs::path& sourceRoot,
                                                         const std::string& requirementField,
                                                         const std::string& manifestText,
                                                         int pythonMajor = -1,
                                                         int pythonMinor = 0) {
  std::vector<std::string> deps;
  std::error_code code;
  const fs::path reqPath = sourceRoot / "requirements.txt";
  if (fs::is_regular_file(reqPath, code)) {
    std::string text;
    if (readTextFile(reqPath, text)) {
      pet::pyenv::appendUnique(
          deps, pet::pyenv::parseRequirementsTxt(text, pythonMajor, pythonMinor));
      for (const std::string& inc : pet::pyenv::parseRequirementIncludes(text)) {
        const fs::path nested = sourceRoot / inc;
        std::string nestedText;
        if (fs::is_regular_file(nested, code) && readTextFile(nested, nestedText)) {
          pet::pyenv::appendUnique(
              deps, pet::pyenv::parseRequirementsTxt(nestedText, pythonMajor, pythonMinor));
        }
      }
    }
  }
  const fs::path pyproject = sourceRoot / "pyproject.toml";
  if (fs::is_regular_file(pyproject, code)) {
    std::string text;
    if (readTextFile(pyproject, text)) {
      pet::pyenv::appendUnique(deps, pet::pyenv::parsePyprojectDeps(text));
    }
  }
  const fs::path setupPy = sourceRoot / "setup.py";
  if (fs::is_regular_file(setupPy, code)) {
    std::string text;
    if (readTextFile(setupPy, text)) {
      pet::pyenv::appendUnique(deps, pet::pyenv::parseSetupPyDeps(text));
    }
  }
  std::string reqField = requirementField;
  if (reqField.empty()) reqField = pet::pyenv::requiresFieldFromManifest(manifestText);
  pet::pyenv::appendUnique(deps, pet::pyenv::parseRequiresField(reqField));
  return deps;
}

// Загружает ВСЕ валидные модули (<dir>/<id>/module.txt) из перечисленных корней,
// включая любые внешние модули с произвольным id.
inline int discoverInstalledModules(const std::vector<fs::path>& moduleRoots,
                                    pet::ToolDirectory& merged) {
  int count = 0;
  std::error_code code;
  for (const fs::path& modulesDir : moduleRoots) {
    if (!fs::is_directory(modulesDir, code)) continue;
    for (const auto& entry : fs::directory_iterator(modulesDir, code)) {
      if (!entry.is_directory(code)) continue;
      const std::string fname = entry.path().filename().string();
      if (!fname.empty() && fname.front() == '.') continue;
      const fs::path manifest = entry.path() / "module.txt";
      if (!fs::is_regular_file(manifest, code)) continue;
      std::string moduleText;
      if (!readTextFile(manifest, moduleText)) continue;
      pet::ToolDirectory one;
      std::string moduleError;
      if (!pet::loadToolDirectory(moduleText, one, moduleError) || one.tools.empty()) continue;
      pet::ToolManifest tool = one.tools.front();
      if (tool.id.empty()) tool.id = fname;
      if (tool.workdir.empty()) tool.workdir = pathUtf8(entry.path());
      if (merged.upsert(tool, moduleError)) ++count;
    }
  }
  return count;
}

// Распаковывает ZIP-архив и снимает одиночную папку-обёртку.
inline bool extractZipAndUnwrap(const fs::path& zipPath, const fs::path& tempExtractDir,
                                fs::path& outUnwrapped, std::string& error) {
  std::error_code code;
  fs::remove_all(tempExtractDir, code);
  code.clear();
  fs::create_directories(tempExtractDir, code);
  if (code) {
    error = "не удалось создать временную папку: " + code.message();
    return false;
  }
  const int files = pet::extractZip(pathUtf8(zipPath), pathUtf8(tempExtractDir), error);
  if (files <= 0) {
    if (error.empty()) error = "архив пуст или не является ZIP";
    fs::remove_all(tempExtractDir, code);
    return false;
  }
  outUnwrapped = unwrapNestedRoot(tempExtractDir);
  return true;
}

// Устанавливает внешний модуль (с module.txt) из папки или ZIP в modulesRoot/<id>/.
// Для ZIP содержимое переносится в modulesRoot/<id>/ целиком; для папки копируется
// без тяжёлых .venv/.git (или сохраняется ссылка, если source == dest).
inline bool stageExternalModule(const fs::path& inputPath, const fs::path& modulesRoot,
                                std::string& outId, std::string& outName, fs::path& outDest,
                                std::string& error) {
  std::error_code code;
  if (!fs::exists(inputPath, code)) {
    error = "путь не найден: " + pathUtf8(inputPath);
    return false;
  }
  fs::path tempExtract;
  fs::path work = inputPath;
  bool fromZip = false;
  const auto ext = inputPath.extension();
  if (fs::is_regular_file(inputPath, code) && (ext == ".zip" || ext == ".ZIP")) {
    fromZip = true;
    tempExtract = modulesRoot / ".tmp-ext-extract";
    if (!extractZipAndUnwrap(inputPath, tempExtract, work, error)) return false;
  } else if (fs::is_regular_file(inputPath, code) && inputPath.filename() == "module.txt") {
    work = inputPath.parent_path();
  } else if (!fs::is_directory(inputPath, code)) {
    error = "нужна папка модуля, module.txt или ZIP-архив";
    return false;
  }

  work = unwrapNestedRoot(work);
  const fs::path manifestRoot = locateManifestRoot(work);
  if (manifestRoot.empty()) {
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    error = "в указанном источнике не найден module.txt";
    return false;
  }

  std::string manifestText;
  if (!readTextFile(manifestRoot / "module.txt", manifestText)) {
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    error = "не удалось прочитать module.txt";
    return false;
  }
  pet::ToolDirectory dir;
  std::string parseErr;
  if (!pet::loadToolDirectory(manifestText, dir, parseErr) || dir.tools.empty()) {
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    error = "ошибка разбора module.txt: " + parseErr;
    return false;
  }
  const pet::ToolManifest& tool = dir.tools.front();
  if (!isValidModuleId(tool.id)) {
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    error = "недопустимый id модуля в module.txt: " + tool.id;
    return false;
  }

  fs::create_directories(modulesRoot, code);
  const fs::path dest = modulesRoot / fs::u8path(tool.id);
  const bool sameDir = fs::exists(dest, code) && fs::equivalent(manifestRoot, dest, code);
  if (!sameDir) {
    fs::remove_all(dest, code);
    code.clear();
    if (fromZip) {
      fs::rename(manifestRoot, dest, code);
      if (code) {
        code.clear();
        fs::copy(manifestRoot, dest,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, code);
      }
    } else {
      fs::copy(manifestRoot, dest,
               fs::copy_options::recursive | fs::copy_options::overwrite_existing, code);
    }
    if (code) {
      if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
      error = "не удалось скопировать модуль в " + pathUtf8(dest) + ": " + code.message();
      return false;
    }
  }
  if (!tempExtract.empty()) fs::remove_all(tempExtract, code);

  outId = tool.id;
  outName = tool.name.empty() ? tool.id : tool.name;
  outDest = dest;
  return true;
}

}  // namespace pet::module_ext
