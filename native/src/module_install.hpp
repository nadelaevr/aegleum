#pragma once
// Установка модулей рядом с exe: папка или ZIP → modules/<id>/.
// Пользователь не правит module.txt руками: установщик читает манифест
// module.txt модуля, находит или создаёт .venv и ставит зависимости.

#include "tool_host.hpp"
// Встроенные модули — только для персональной сборки: -DAEGLEUM_BUNDLE_MODULES=ON
// (CMake) или --with-modules (scripts/build-native-*.sh). Базовая сборка
// (по умолчанию) — чистый просмотрщик без вшитых манифестов и адаптеров:
// список модулей берётся только из установленных пользователем modules/<id>/.
#ifndef AEGLEUM_BUNDLE_MODULES
#define AEGLEUM_BUNDLE_MODULES 0
#endif
#if AEGLEUM_BUNDLE_MODULES
#include "embedded_module_kits.hpp"
#else
namespace embedded_modules {
struct EmbeddedFile {
  const char* name;
  const char* content;
};
inline const std::string& toolsTxt() {
  static const std::string text;
  return text;
}
inline std::vector<EmbeddedFile> packageFiles(const std::string&) { return {}; }
inline std::vector<EmbeddedFile> kitFiles(const std::string&) { return {}; }
}  // namespace embedded_modules
#endif
#include "zip_extract.hpp"
#include "module_gpu_deps.hpp"
#include "module_pyenv.hpp"
#include "module_external.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <cctype>
#include <string>
#include <algorithm>
#include <functional>
#include <vector>
#ifndef _WIN32
#include <glib.h>
#include <unistd.h>
#endif

namespace module_install {
namespace fs = std::filesystem;

inline std::wstring exeDirW() {
  wchar_t path[32768] = {0};
  GetModuleFileNameW(nullptr, path, 32768);
  std::wstring full(path);
  const auto slash = full.find_last_of(L"\\/");
  return slash == std::wstring::npos ? L"." : full.substr(0, slash);
}

inline std::string narrowUtf8(const std::wstring& text) {
#ifdef _WIN32
  if (text.empty()) return {};
  const int count = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (count <= 1) return {};
  std::string out(static_cast<std::size_t>(count - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), count, nullptr, nullptr);
  return out;
#else
  return linuxUtf8(text);
#endif
}

inline std::wstring widenUtf8(const std::string& text) {
#ifdef _WIN32
  if (text.empty()) return {};
  const int count = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (count <= 1) return {};
  std::wstring out(static_cast<std::size_t>(count - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), count);
  return out;
#else
  return linuxWide(text);
#endif
}

inline std::string pathUtf8(const fs::path& path) {
#ifdef _WIN32
  return narrowUtf8(path.native());
#else
  return path.native();
#endif
}

inline bool writeTextFile(const fs::path& path, const std::string& text, std::string& error) {
  std::error_code code;
  fs::create_directories(path.parent_path(), code);
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    error = "не удалось записать " + pathUtf8(path);
    return false;
  }
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  return true;
}

inline bool readTextFilePath(const fs::path& path, std::string& text) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  text = ss.str();
  return !text.empty() || in.good();
}

// --- папка модулей ---------------------------------------------------------
// По умолчанию modules\ рядом с exe. Выбранная пользователем папка хранится
// в постоянных настройках пользователя — %LOCALAPPDATA%\pet-viewer\modules-dir.txt
// (UTF-8, одна строка с путём), поэтому обновление или перенос
// pet-viewer-native.exe в другую папку не теряет установленные модули.
// Порядок: PET_VIEWER_MODULES_DIR → настройки пользователя → старый
// modules-dir.txt рядом с exe (переносится в настройки) → modules\ рядом с exe.
inline std::wstring trimWidePath(std::wstring text) {
  const auto space = [](wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'"';
  };
  while (!text.empty() && space(text.front())) text.erase(text.begin());
  while (!text.empty() && space(text.back())) text.pop_back();
  return text;
}

inline fs::path defaultModulesDir() {
  const auto exe = nativePath(exeDirW());
#ifndef _WIN32
  // Установленный в /usr/bin вьюер не может писать рядом с собой.
  if (::access(exe.c_str(), W_OK) != 0) return fs::path(g_get_user_data_dir()) / "pet-viewer" / "modules";
#endif
  return exe / "modules";
}

inline std::wstring envWideEarly(const wchar_t* name) {
  wchar_t buf[32768] = {0};
  const DWORD len = GetEnvironmentVariableW(name, buf, 32768);
  return (len > 0 && len < 32768) ? std::wstring(buf) : std::wstring();
}

// Папка постоянных настроек вьюера: %LOCALAPPDATA%\pet-viewer (там же
// адаптеры модулей держат tool-results для не-ASCII путей).
inline fs::path userSettingsDir() {
#ifdef _WIN32
  std::wstring base = envWideEarly(L"LOCALAPPDATA");
  if (base.empty()) base = envWideEarly(L"APPDATA");
  if (base.empty()) return nativePath(exeDirW());
  return fs::path(base) / "pet-viewer";
#else
  return fs::path(g_get_user_config_dir()) / "pet-viewer";
#endif
}

inline fs::path userModulesDirPointer() { return userSettingsDir() / "modules-dir.txt"; }
inline fs::path exeModulesDirPointer() { return nativePath(exeDirW()) / "modules-dir.txt"; }

// Читает путь (UTF-8, допускается BOM) из файла-указателя.
inline bool readModulesDirPointer(const fs::path& pointer, fs::path& dir) {
  std::string text;
  if (!readTextFilePath(pointer, text)) return false;
  const std::size_t nl = text.find_first_of("\r\n");
  if (nl != std::string::npos) text.resize(nl);
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  const std::wstring value = trimWidePath(widenUtf8(text));
  if (value.empty()) return false;
  dir = nativePath(value);
  if (dir.is_relative()) dir = nativePath(exeDirW()) / dir;
  dir = dir.lexically_normal();
  return true;
}

inline bool writeModulesDirPointer(const fs::path& pointer, const fs::path& dir, std::string& error) {
  return writeTextFile(pointer, pathUtf8(dir) + "\n", error);
}

inline bool samePath(const fs::path& a, const fs::path& b) {
  std::error_code c1, c2;
  const auto ca = fs::weakly_canonical(a, c1);
  const auto cb = fs::weakly_canonical(b, c2);
#ifdef _WIN32
  const std::wstring wa = (c1 ? a.lexically_normal() : ca).wstring();
  const std::wstring wb = (c2 ? b.lexically_normal() : cb).wstring();
  return CompareStringOrdinal(wa.c_str(), -1, wb.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
  return (c1 ? a.lexically_normal() : ca) == (c2 ? b.lexically_normal() : cb);
#endif
}

// Есть ли в папке хотя бы один модуль (<папка>/<id>/module.txt).
inline bool modulesDirHasModules(const fs::path& dir) {
  std::error_code code;
  if (!fs::is_directory(dir, code)) return false;
  for (const auto& entry : fs::directory_iterator(dir, code)) {
    if (entry.is_directory(code) && fs::is_regular_file(entry.path() / "module.txt", code)) return true;
  }
  return false;
}

inline fs::path modulesDir() {
  const std::wstring envValue = trimWidePath(envWideEarly(L"PET_VIEWER_MODULES_DIR"));
  if (!envValue.empty()) {
    fs::path dir = nativePath(envValue);
    if (dir.is_relative()) dir = nativePath(exeDirW()) / dir;
    return dir;
  }
  std::error_code code;
  fs::path saved;
  if (readModulesDirPointer(userModulesDirPointer(), saved)) {
    // Сохранённая папка пропала (диск отключён, папку переименовали) —
    // не падаем, работаем рядом с программой; настройка не стирается.
    if (fs::is_directory(saved, code)) return saved;
    return defaultModulesDir();
  }
  // Совместимость: modules-dir.txt рядом с exe (прежние сборки). Если он
  // указывает на существующую папку — переносим выбор в настройки пользователя.
  fs::path legacy;
  if (readModulesDirPointer(exeModulesDirPointer(), legacy) && fs::is_directory(legacy, code)) {
    std::string ignored;
    writeModulesDirPointer(userModulesDirPointer(), legacy, ignored);
    return legacy;
  }
  return defaultModulesDir();
}

// Запоминает текущую папку модулей в настройках пользователя, если там ещё
// ничего не сохранено (например, после установки модуля рядом с exe), чтобы
// следующая сборка exe из другой папки нашла эти модули.
inline void rememberModulesDirIfUnset() {
  fs::path saved;
  if (readModulesDirPointer(userModulesDirPointer(), saved)) return;
  const fs::path active = modulesDir();
  std::error_code code;
  if (!fs::is_directory(active, code)) return;
  std::string ignored;
  writeModulesDirPointer(userModulesDirPointer(), active.lexically_normal(), ignored);
}

// Пустая строка — вернуться к modules\ рядом с exe.
inline bool setModulesDir(const std::wstring& dirW, std::string& message) {
  const std::wstring trimmed = trimWidePath(dirW);
  const fs::path pointer = userModulesDirPointer();
  const fs::path legacyPointer = exeModulesDirPointer();
  std::error_code code;
  fs::path dir = trimmed.empty() ? defaultModulesDir() : nativePath(trimmed);
  if (dir.is_relative()) dir = nativePath(exeDirW()) / dir;
  dir = dir.lexically_normal();
  // Пользователь мог выбрать родительскую папку (например, «Загрузки»,
  // где модули лежат в «Загрузки\modules») — берём вложенную modules.
  if (!modulesDirHasModules(dir) && modulesDirHasModules(dir / "modules")) dir = dir / "modules";
  const bool isDefault = samePath(dir, defaultModulesDir());
  if (!isDefault || !trimmed.empty()) {
    fs::create_directories(dir, code);
    if (code && !fs::is_directory(dir, code)) {
      message = "не удалось создать " + pathUtf8(dir) + ": " + code.message();
      return false;
    }
  }
  std::string error;
  if (!writeModulesDirPointer(pointer, dir, error)) {
    // Настройки пользователя недоступны — хотя бы рядом с программой.
    if (!writeModulesDirPointer(legacyPointer, dir, error)) {
      message = error;
      return false;
    }
  } else {
    fs::remove(legacyPointer, code);
  }
  message = "папка модулей: " + pathUtf8(dir) +
            (isDefault ? " (рядом с программой)" : "") + " — запомнена для следующих запусков";
  return true;
}

inline bool looksLikeZip(const fs::path& path) {
  const auto ext = path.extension();
  return ext == ".zip" || ext == ".ZIP";
}

inline fs::path unwrapNestedRoot(const fs::path& root) {
  return pet::module_ext::unwrapNestedRoot(root);
}

struct DetectedModule {
  std::string id;
  std::string name;
  std::string kind;  // "packaged": модуль описан своим module.txt
  fs::path sourceRoot;    // где лежат скрипты алгоритма
  fs::path manifestPath;  // путь к module.txt, если модуль packaged
  fs::path python;        // .venv python, может быть пустым
  std::vector<std::string> inputs;
  std::string requirement;
  std::string adapterName = "host_adapter.py";
};

inline fs::path findPythonIn(const fs::path& root, int depth = 0) {
  std::error_code code;
#ifdef _WIN32
  const fs::path candidates[] = {
      root / ".venv" / "Scripts" / "python.exe",
      root / "venv" / "Scripts" / "python.exe",
      root / "env" / "Scripts" / "python.exe",
      root / ".venv" / "bin" / "python",
      root / "venv" / "bin" / "python",
  };
  for (const fs::path& p : candidates) {
    if (fs::is_regular_file(p, code)) return p;
  }
#else
  for (const char* dir : {".venv", "venv", "env"}) {
    for (const char* name : {"python", "python3"}) {
      const auto p = root / dir / "bin" / name;
      if (fs::is_regular_file(p, code) && ::access(p.c_str(), X_OK) == 0) return p;
    }
  }
#endif
  // Установщик пишет origin.txt со ссылкой на исходный репозиторий с .venv —
  // не копируем гигабайты, но Python ищем там же.
  if (depth >= 2) return {};
  const fs::path origin = root / "origin.txt";
  if (fs::is_regular_file(origin, code)) {
    std::string line;
    if (readTextFilePath(origin, line)) {
      while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
      if (!line.empty()) {
        const fs::path via = findPythonIn(root / fs::u8path(line), depth + 1);
        if (!via.empty()) return via;
      }
    }
  }
  return {};
}

inline bool detectPackaged(const fs::path& root, DetectedModule& out) {
  std::error_code code;
  const fs::path manifestRoot = pet::module_ext::locateManifestRoot(root);
  if (manifestRoot.empty()) return false;
  const fs::path manifestFile = manifestRoot / "module.txt";
  std::string text;
  if (!readTextFilePath(manifestFile, text)) return false;
  pet::ToolDirectory dir;
  std::string error;
  if (!pet::loadToolDirectory(text, dir, error) || dir.tools.empty()) return false;
  const pet::ToolManifest& tool = dir.tools.front();
  out.id = tool.id;
  out.name = tool.name.empty() ? tool.id : tool.name;
  out.kind = "packaged";
  out.manifestPath = manifestFile;
  // Если module.txt лежит в подпапке (например, aegleum-module/module.txt),
  // а код/requirements.txt — в корне репозитория, корнем кода оставляем root.
  const bool rootHasCode =
      manifestRoot != root &&
      (fs::is_regular_file(root / "requirements.txt", code) ||
       fs::is_regular_file(root / "pyproject.toml", code) ||
       fs::is_regular_file(root / "setup.py", code));
  out.sourceRoot = rootHasCode ? root : manifestRoot;
  out.python = findPythonIn(out.sourceRoot);
  if (out.python.empty() && manifestRoot != out.sourceRoot) out.python = findPythonIn(manifestRoot);
  if (tool.command.find("python") == std::string::npos && fs::exists(tool.command, code)) {
    out.python = tool.command;
  }
  for (const pet::ToolInputRole& role : tool.inputs) {
    out.inputs.push_back(role.required ? role.role : role.role + "?");
  }
  out.requirement = tool.deps;
  if (!tool.args.empty()) out.adapterName = tool.args.front();
  return true;
}

inline bool detectModule(const fs::path& rawRoot, DetectedModule& out, std::string& error) {
  const fs::path root = unwrapNestedRoot(rawRoot);
  if (detectPackaged(root, out)) return true;
  std::error_code code;
  if (fs::exists(root / "native" / "src" / "main.cpp", code) && fs::is_directory(root / "core", code)) {
    error = "это архив самой программы pet-viewer, а не модуля. Укажите папку модуля или ZIP его репозитория.";
    return false;
  }
  error = "не удалось распознать модуль в " + pathUtf8(root) +
          ". Нужен module.txt единого формата (см. docs/module-package.md).";
  return false;
}

inline std::string defaultManifest(const DetectedModule& mod, const fs::path& python,
                                   const std::string& sourceValue) {
  std::ostringstream ss;
  ss << "# Сгенерировано установщиком pet-viewer. Править вручную не нужно.\n";
  ss << "[module]\n";
  ss << "id = " << mod.id << "\n";
  ss << "name = " << mod.name << "\n";
  if (!python.empty()) {
    ss << "command = " << pathUtf8(python) << "\n";
  } else {
    ss << "command = python\n";
  }
  ss << "args = " << mod.adapterName << " --host-mode\n";
  if (!mod.inputs.empty()) {
    ss << "inputs = ";
    for (std::size_t i = 0; i < mod.inputs.size(); ++i) {
      if (i) ss << ", ";
      ss << mod.inputs[i];
    }
    ss << "\n";
  }
  if (!mod.requirement.empty()) ss << "requires = " << mod.requirement << "\n";
  if (!sourceValue.empty()) ss << "source = " << sourceValue << "\n";
  return ss.str();
}

inline bool copyFileTo(const fs::path& from, const fs::path& to, std::string& error) {
  std::error_code code;
  fs::create_directories(to.parent_path(), code);
  fs::copy_file(from, to, fs::copy_options::overwrite_existing, code);
  if (code) {
    error = "копирование " + pathUtf8(from) + " → " + pathUtf8(to) + ": " + code.message();
    return false;
  }
  return true;
}

inline fs::path findKitAdapter(const std::wstring& exeFolder, const std::string& kind,
                               const std::string& adapterName) {
  std::error_code code;
  const fs::path exe = nativePath(exeFolder);
  const fs::path candidates[] = {
      exe / "packaging" / "module-kits" / kind / adapterName,
      exe / "module-kits" / kind / adapterName,
      exe / "modules" / kind / adapterName,
      modulesDir() / kind / adapterName,
  };
  for (const fs::path& p : candidates) {
    if (fs::is_regular_file(p, code)) return p;
  }
  return {};
}

inline bool embeddedPackageFile(const std::string& id, const std::string& name,
                                std::string& out) {
  for (const auto& file : embedded_modules::packageFiles(id)) {
    if (name == file.name) {
      out = file.content;
      return true;
    }
  }
  return false;
}

inline bool embeddedKitFile(const std::string& kind, const std::string& name, std::string& out) {
  for (const auto& file : embedded_modules::kitFiles(kind)) {
    if (name == file.name) {
      out = file.content;
      return true;
    }
  }
  return false;
}

inline std::string rewriteMachineFields(const std::string& original, const fs::path& python,
                                        const std::string& sourceValue,
                                        const std::string& workdirValue = {}) {
  std::ostringstream ss;
  std::istringstream in(original);
  std::string line;
  bool wroteCommand = false;
  bool wroteSource = false;
  bool wroteWorkdir = false;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto eq = line.find('=');
    std::string key = eq == std::string::npos ? std::string() : line.substr(0, eq);
    while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (key == "command") {
      if (!python.empty()) ss << "command = " << pathUtf8(python) << "\n";
      else ss << line << "\n";
      wroteCommand = true;
    } else if (key == "source") {
      if (!sourceValue.empty()) ss << "source = " << sourceValue << "\n";
      else ss << line << "\n";
      wroteSource = true;
    } else if (key == "workdir" && !workdirValue.empty()) {
      ss << "workdir = " << workdirValue << "\n";
      wroteWorkdir = true;
    } else {
      ss << line << "\n";
    }
  }
  if (!wroteCommand && !python.empty()) ss << "command = " << pathUtf8(python) << "\n";
  if (!wroteSource && !sourceValue.empty()) ss << "source = " << sourceValue << "\n";
  if (!wroteWorkdir && !workdirValue.empty()) ss << "workdir = " << workdirValue << "\n";
  return ss.str();
}

inline bool extractZip(const fs::path& zip, const fs::path& dest, std::string& error) {
  std::error_code code;
  fs::remove_all(dest, code);
  fs::create_directories(dest, code);
  // Свой ZIP-ридер (core/src/zip_extract.cpp): не зависим от tar.exe в PATH.
  const int count = pet::extractZip(pathUtf8(zip), pathUtf8(dest), error);
  if (count < 0) {
    if (error.empty()) error = "не удалось распаковать ZIP";
    return false;
  }
  return true;
}

inline std::wstring envWide(const wchar_t* name) {
  wchar_t buf[32768] = {0};
  const DWORD len = GetEnvironmentVariableW(name, buf, 32768);
  return (len > 0 && len < 32768) ? std::wstring(buf) : std::wstring();
}

// --- автоустановка CuPy в .venv модуля --------------------------------------
// Запускает команду и забирает stdout+stderr. timeoutMs=0 → без лимита
// (для pip install). CREATE_NO_WINDOW, чтобы не мелькало консольное окно.
inline bool runCaptured(const std::vector<std::string>& args, const fs::path& workDir,
                        DWORD timeoutMs, int& exitCode, std::string& combinedOut,
                        std::string& error) {
#ifndef _WIN32
  return pet::runModuleCommand(args, workDir.native(), timeoutMs, exitCode, combinedOut, error);
#else
  pet::ToolManifest command;
  command.command = args.front();
  command.args.assign(args.begin() + 1, args.end());
  const auto commandLine = widenUtf8(pet::buildToolCommandLine(command, {}));
  exitCode = -1;
  combinedOut.clear();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE outRead = nullptr;
  HANDLE outWrite = nullptr;
  if (!CreatePipe(&outRead, &outWrite, &sa, 0)) {
    error = "CreatePipe failed";
    return false;
  }
  SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = outWrite;
  si.hStdError = outWrite;
  PROCESS_INFORMATION pi{};
  std::wstring mutableCmd = commandLine;
  std::vector<wchar_t> cmdBuf(mutableCmd.begin(), mutableCmd.end());
  cmdBuf.push_back(L'\0');
  const wchar_t* cwd = workDir.empty() ? nullptr : workDir.c_str();
  const BOOL ok = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, cwd, &si, &pi);
  CloseHandle(outWrite);
  if (!ok) {
    CloseHandle(outRead);
    error = "CreateProcessW failed for: " + narrowUtf8(commandLine);
    return false;
  }

  std::string collected;
  char buffer[4096];
  DWORD got = 0;
  for (;;) {
    const BOOL readOk = ReadFile(outRead, buffer, sizeof(buffer), &got, nullptr);
    if (!readOk || got == 0) break;
    collected.append(buffer, buffer + got);
    if (collected.size() > 512 * 1024) break;  // не раздуваем лог установщика
  }
  CloseHandle(outRead);

  const DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs == 0 ? INFINITE : timeoutMs);
  if (wait == WAIT_TIMEOUT) {
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    error = "таймаут команды: " + narrowUtf8(commandLine);
    combinedOut = collected;
    return false;
  }
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  exitCode = static_cast<int>(code);
  combinedOut = collected;
  return true;
#endif
}

inline std::string lastNonEmptyLine(const std::string& text) {
  std::string last;
  std::istringstream iss(text);
  std::string line;
  while (std::getline(iss, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
      line.pop_back();
    }
    if (!line.empty()) last = line;
  }
  return last;
}

// --- авто-setup .venv + зависимости модуля ----------------------------------

#ifdef _WIN32
inline std::wstring lookPathW(const wchar_t* name) {
  wchar_t buf[32768] = {0};
  const DWORD n = SearchPathW(nullptr, name, nullptr, 32768, buf, nullptr);
  return n > 0 && n < 32768 ? std::wstring(buf) : std::wstring();
}
#endif

inline bool isRealPython3(const fs::path& candidate) {
  if (candidate.empty()) return false;
  int exitCode = -1;
  std::string out;
  std::string error;
  if (!runCaptured({pathUtf8(candidate), "-c", pet::pyenv::pythonProbeCode()},
                   {}, 20000, exitCode, out, error)) return false;
  // Windows Store stub: часто exit!=0 или нет PYOK / путь WindowsApps.
  if (out.find("WindowsApps") != std::string::npos) return false;
  return pet::pyenv::pythonProbeOk(out, exitCode);
}

// Версия интерпретатора из того же probe: "PYOK 3 12 /path".
inline bool probePythonVersion(const fs::path& python, int& major, int& minor) {
  major = 0;
  minor = 0;
  if (python.empty()) return false;
  int exitCode = -1;
  std::string out;
  std::string error;
  if (!runCaptured({pathUtf8(python), "-c", pet::pyenv::pythonProbeCode()}, {}, 20000, exitCode,
                   out, error)) {
    return false;
  }
  const auto pos = out.find("PYOK ");
  if (pos == std::string::npos) return false;
  int values[2] = {0, 0};
  std::size_t i = pos + 5;
  for (int k = 0; k < 2; ++k) {
    while (i < out.size() && std::isspace(static_cast<unsigned char>(out[i]))) ++i;
    int value = 0;
    bool any = false;
    while (i < out.size() && std::isdigit(static_cast<unsigned char>(out[i]))) {
      value = value * 10 + (out[i] - '0');
      ++i;
      any = true;
    }
    if (!any) return false;
    values[k] = value;
  }
  major = values[0];
  minor = values[1];
  return major >= 3;
}

// Системные интерпретаторы Python 3, которые стоит примерить: версионные имена
// в PATH и типичных каталогах (панель может стартовать без ~/.local/bin), py -
// лаунчер и каталоги python.org на Windows.
inline std::vector<fs::path> systemPythonCandidates() {
  std::vector<fs::path> out;
  auto addUnique = [&](const fs::path& candidate) {
    if (candidate.empty()) return;
    if (pathUtf8(candidate).find("WindowsApps") != std::string::npos) return;
    for (const fs::path& existing : out) {
      if (existing == candidate) return;
    }
    out.push_back(candidate);
  };
#ifdef _WIN32
  for (int minor = 14; minor >= 8; --minor) {
    int exitCode = -1;
    std::string outText;
    std::string error;
    if (!runCaptured({"py", "-3." + std::to_string(minor), "-c", pet::pyenv::pythonProbeCode()},
                     {}, 20000, exitCode, outText, error)) {
      continue;
    }
    const auto pos = outText.find("PYOK ");
    if (pos == std::string::npos) continue;
    const auto nl = outText.find('\n', pos);
    std::string line = outText.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    const auto sep = line.rfind(' ');
    if (sep == std::string::npos || sep + 1 >= line.size()) continue;
    addUnique(fs::u8path(line.substr(sep + 1)));
  }
  for (const wchar_t* name : {L"python.exe", L"python3.exe", L"python", L"python3"}) {
    const std::wstring found = lookPathW(name);
    if (!found.empty()) addUnique(fs::path(found));
  }
  auto scanPythonDirs = [&](const fs::path& base, const std::string& prefix) {
    std::error_code code;
    if (!fs::is_directory(base, code)) return;
    for (const auto& entry : fs::directory_iterator(base, code)) {
      if (!entry.is_directory(code)) continue;
      if (!prefix.empty()) {
        std::string name = entry.path().filename().string();
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (name.rfind(prefix, 0) != 0) continue;
      }
      const fs::path py = entry.path() / L"python.exe";
      if (fs::is_regular_file(py, code)) addUnique(py);
    }
  };
  const std::wstring local = envWide(L"LOCALAPPDATA");
  if (!local.empty()) {
    scanPythonDirs(fs::path(local) / L"Programs" / L"Python", "");
    addUnique(fs::path(local) / L"miniconda3" / L"python.exe");
    addUnique(fs::path(local) / L"anaconda3" / L"python.exe");
  }
  const std::wstring progFiles = envWide(L"ProgramFiles");
  if (!progFiles.empty()) scanPythonDirs(fs::path(progFiles), "python");
  scanPythonDirs(fs::path(L"C:\\"), "python");
  const std::wstring userProfile = envWide(L"USERPROFILE");
  if (!userProfile.empty()) {
    addUnique(fs::path(userProfile) / L"miniconda3" / L"python.exe");
    addUnique(fs::path(userProfile) / L"anaconda3" / L"python.exe");
  }
#else
  for (const char* name : {"python3.12", "python3.11", "python3.13", "python3.10", "python3.9",
                           "python3.8", "python3.14", "python3", "python"}) {
    gchar* found = g_find_program_in_path(name);
    if (found) {
      addUnique(fs::path(found));
      g_free(found);
    }
    const gchar* home = g_get_home_dir();
    if (home && *home) addUnique(fs::path(home) / ".local" / "bin" / name);
    addUnique(fs::path("/usr/local/bin") / name);
    addUnique(fs::path("/usr/bin") / name);
  }
#endif
  return out;
}

// Интерпретатор под требование к версии (spec — как requires-python:
// ">=3.10,<3.13"; пусто — любая). Среди подходящих выбираем максимально
// «колёсный»: 3.12 → 3.11 → 3.13 → 3.10 … (pythonWheelScore). Поэтому если в
// системе есть только 3.14 и есть 3.11/3.12 — возьмём его, а не системный по
// умолчанию: под numpy/scipy/antspyx колёса для 3.14 могут ещё не выйти.
inline fs::path findSystemPythonFor(const std::string& spec) {
  struct Candidate {
    fs::path path;
    int major = 0;
    int minor = 0;
  };
  std::vector<Candidate> found;
  for (const fs::path& candidate : systemPythonCandidates()) {
    std::error_code code;
    if (!fs::is_regular_file(candidate, code)) continue;
    int major = 0, minor = 0;
    if (!probePythonVersion(candidate, major, minor)) continue;
    if (!spec.empty() && !pet::pyenv::pythonVersionMatches(major, minor, spec)) continue;
    bool duplicate = false;
    for (const Candidate& c : found) {
      if (c.path == candidate) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) found.push_back(Candidate{candidate, major, minor});
  }
  const Candidate* best = nullptr;
  for (const Candidate& c : found) {
    if (!best) {
      best = &c;
      continue;
    }
    const int score = pet::pyenv::pythonWheelScore(c.major, c.minor);
    const int bestScore = pet::pyenv::pythonWheelScore(best->major, best->minor);
    if (score > bestScore || (score == bestScore &&
                              pet::pyenv::comparePythonVersion(c.major, c.minor, best->major,
                                                               best->minor) < 0)) {
      best = &c;
    }
  }
  return best ? best->path : fs::path();
}

inline fs::path findSystemPython() { return findSystemPythonFor(""); }

inline std::string pipPackageName(const std::string& logical) {
  const std::string n = pet::pyenv::normalizeDistName(logical);
  if (n == "ants") return "antspyx";
  if (n == "totalsegmentator") return "TotalSegmentator";
  if (n == "simpleitk") return "SimpleITK";
  if (n == "pil") return "Pillow";
  if (n == "cv2") return "opencv-python";
  if (n == "sklearn") return "scikit-learn";
  if (n == "yaml") return "PyYAML";
  return logical;
}

inline std::vector<std::string> collectModulePipDeps(const fs::path& sourceRoot,
                                                     const std::string& requirementField,
                                                     const std::string& manifestText,
                                                     int pythonMajor = -1, int pythonMinor = 0) {
  return pet::module_ext::collectModuleDepsFromDir(
      sourceRoot, requirementField, manifestText, pythonMajor, pythonMinor);
}

inline std::vector<std::string> missingPythonPackages(const fs::path& python,
                                                      const fs::path& workDir,
                                                      const std::vector<std::string>& names,
                                                      std::string& error) {
  if (names.empty()) return {};
  const fs::path script = workDir / ".pet-viewer-deps-check.py";
  std::string writeErr;
  if (!writeTextFile(script, pet::pyenv::missingCheckCode(), writeErr)) {
    error = writeErr;
    return names;
  }
  std::vector<std::string> cmd{pathUtf8(python), pathUtf8(script)};
  cmd.insert(cmd.end(), names.begin(), names.end());
  int exitCode = -1;
  std::string out;
  const bool ok = runCaptured(cmd, workDir, 120000, exitCode, out, error);
  std::error_code rm;
  fs::remove(script, rm);
  if (!ok) return names;
  if (out.find("CHECK_DONE") == std::string::npos && exitCode != 0) return names;
  return pet::pyenv::parseMissingReport(out);
}

inline bool createVenvAt(const fs::path& systemPython, const fs::path& venvDir,
                         std::string& error, std::string& out) {
  std::error_code code;
  fs::create_directories(venvDir.parent_path(), code);
  int exitCode = -1;
  const bool ran = runCaptured({pathUtf8(systemPython), "-m", "venv", pathUtf8(venvDir)},
                               {}, 180000, exitCode, out, error);
#ifdef _WIN32
  // Иногда ensurepip внутри venv падает (Wine/урезанный Python), но python.exe
  // уже лежит в Scripts/ — этого достаточно, pip добьём отдельно.
  const fs::path createdPyWin = venvDir / "Scripts" / "python.exe";
  const fs::path createdPyUnix = venvDir / "bin" / "python";
  const bool havePy = fs::is_regular_file(createdPyWin, code) ||
                      fs::is_regular_file(createdPyUnix, code);
  if ((!ran || exitCode != 0) && !havePy) {
    if (error.empty()) {
      const std::string last = lastNonEmptyLine(out);
      error = last.empty() ? ("venv код " + std::to_string(exitCode)) : last;
    }
    return false;
  }
  const fs::path vpy = fs::is_regular_file(createdPyWin, code) ? createdPyWin : createdPyUnix;
  // Пробуем доставить pip в свежий venv.
  int pipCode = -1;
  std::string pipOut;
  std::string pipErr;
  runCaptured({pathUtf8(vpy), "-m", "ensurepip", "--upgrade"}, venvDir,
              180000, pipCode, pipOut, pipErr);
  runCaptured({pathUtf8(vpy), "-m", "pip", "--version"}, venvDir,
              30000, pipCode, pipOut, pipErr);
  if (pipCode != 0) {
    // Копируем/ставим pip из системного интерпретатора.
    runCaptured({pathUtf8(systemPython), "-m", "pip", "install", "--upgrade", "pip", "-t",
                 pathUtf8(venvDir / "Lib" / "site-packages")},
                {}, 10 * 60 * 1000, pipCode, pipOut, pipErr);
  }
#else
  if (!ran || exitCode != 0) {
    if (error.empty()) error = lastNonEmptyLine(out);
    error += " — проверьте, что установлены python3-venv и pip";
    return false;
  }
#endif
  return true;
}

struct EnvSetupResult {
  fs::path python;
  std::string note;
  bool createdVenv = false;
  bool installedDeps = false;
};

// Создаёт .venv при необходимости и ставит недостающие зависимости.
// progress — статус для UI (может быть пустым). Ошибки pip не роняют установку
// модуля целиком: возвращаем python (если есть) и подробный note.
inline EnvSetupResult ensurePythonEnvForModule(
    DetectedModule& detected, fs::path python, const std::string& manifestText,
    const std::function<void(const std::string&)>& progress) {
  EnvSetupResult result;
  result.python = python;
  auto say = [&](const std::string& s) {
    if (progress) progress(s);
  };

  // Требование к версии Python: поле python = … манифеста, иначе requires-python
  // из pyproject.toml. Пусто — выбираем просто самый «колёсный» из системных.
  std::string pythonSpec = pet::pyenv::pythonSpecFromManifest(manifestText);
  std::error_code code;
  if (pythonSpec.empty()) {
    const fs::path pyprojectPath = detected.sourceRoot / "pyproject.toml";
    std::string pyprojectText;
    if (fs::is_regular_file(pyprojectPath, code) && readTextFilePath(pyprojectPath, pyprojectText)) {
      pythonSpec = pet::pyenv::requiresPythonFromPyproject(pyprojectText);
    }
  }

  if (result.python.empty()) {
    const bool looksLikeCode =
        pet::module_ext::looksLikePythonModuleSource(detected.sourceRoot, detected.adapterName);
    if (!looksLikeCode) {
      result.note =
          "Python: .venv не создавался — в указанной папке нет кода алгоритма "
          "(только пакет/адаптер). Укажите папку скачанного репозитория модуля "
          "или установленной программы с .venv.";
      return result;
    }
    say("Создание .venv…");
    const fs::path systemPy = findSystemPythonFor(pythonSpec);
    if (systemPy.empty()) {
      result.note =
          "Python: системный Python 3 не найден — не удалось создать .venv. "
#ifdef _WIN32
          "Установите Python 3 с python.org (галочка «Add to PATH») и снова "
#else
          "Установите Python 3 с поддержкой venv и снова "
#endif
          "нажмите «Установить модуль…».";
      return result;
    }
    const fs::path venvDir = detected.sourceRoot / ".venv";
    std::string error;
    std::string out;
    if (!createVenvAt(systemPy, venvDir, error, out)) {
      result.note = "Python: не удалось создать .venv (" + error + ").";
      return result;
    }
    result.python = findPythonIn(detected.sourceRoot);
    result.createdVenv = true;
    if (result.python.empty()) {
      result.note = "Python: .venv создан, но интерпретатор внутри не найден.";
      return result;
    }
    int createdMajor = 0, createdMinor = 0;
    probePythonVersion(result.python, createdMajor, createdMinor);
    result.note = "Python: создано окружение " + pathUtf8(venvDir) + " (из " +
                  pathUtf8(systemPy) + ", Python " + std::to_string(createdMajor) + "." +
                  std::to_string(createdMinor) + ").";
  } else {
    result.note = "Python: использую существующее окружение " +
                  pathUtf8(result.python) + ".";
  }

  int pyMajor = 0, pyMinor = 0;
  bool pyVersionKnown = probePythonVersion(result.python, pyMajor, pyMinor);
  say("Проверка зависимостей…");
  std::vector<std::string> deps = collectModulePipDeps(
      detected.sourceRoot, detected.requirement, manifestText,
      pyVersionKnown ? pyMajor : -1, pyVersionKnown ? pyMinor : 0);
  std::string error;
  std::vector<std::string> missing = missingPythonPackages(result.python, detected.sourceRoot, deps, error);

  // Слишком новый Python (3.14+): готовых колёс numpy/scipy/antspyx под него
  // может не быть, и pip уходит собирать исходники (обычно безуспешно). Если
  // пакетов не хватает, а в системе есть более совместимый интерпретатор —
  // пересобираем .venv на нём. Существующее окружение модуля не трогаем, если
  // оно лежит не в <исходник>/.venv (например, .venv установленной программы).
  if (!missing.empty() && !deps.empty() && pyVersionKnown) {
    const bool tooNew = pyMajor == 3 && pyMinor >= 14;
    const bool specMismatch = !pythonSpec.empty() &&
                              !pet::pyenv::pythonVersionMatches(pyMajor, pyMinor, pythonSpec);
    if (tooNew || specMismatch) {
      const fs::path alt = findSystemPythonFor(pythonSpec);
      int altMajor = 0, altMinor = 0;
      if (!alt.empty() && alt != result.python && probePythonVersion(alt, altMajor, altMinor) &&
          pet::pyenv::pythonWheelScore(altMajor, altMinor) >
              pet::pyenv::pythonWheelScore(pyMajor, pyMinor)) {
        const fs::path venvDir = detected.sourceRoot / ".venv";
        const fs::path rel = result.python.lexically_relative(venvDir);
        const bool insideVenv = !rel.empty() && *rel.begin() != "..";
        if (insideVenv) {
          say("Пересоздание .venv на Python " + std::to_string(altMajor) + "." +
              std::to_string(altMinor) + "…");
          std::error_code removeCode;
          fs::remove_all(venvDir, removeCode);
          std::string createError, createOut;
          if (createVenvAt(alt, venvDir, createError, createOut)) {
            const fs::path newPython = findPythonIn(detected.sourceRoot);
            if (!newPython.empty()) {
              result.python = newPython;
              result.createdVenv = true;
              result.note = "Python: " + std::to_string(pyMajor) + "." + std::to_string(pyMinor) +
                            " не подходит для готовых колёс — .venv пересоздано на " +
                            pathUtf8(alt) + " (Python " + std::to_string(altMajor) + "." +
                            std::to_string(altMinor) + ").";
              pyMajor = altMajor;
              pyMinor = altMinor;
              deps = collectModulePipDeps(detected.sourceRoot, detected.requirement, manifestText,
                                          pyMajor, pyMinor);
              missing = missingPythonPackages(result.python, detected.sourceRoot, deps, error);
            }
          }
        }
      }
    }
  }

  if (missing.empty() && !result.createdVenv) {
    result.note += "\nЗависимости: все уже установлены — pip не вызывался.";
    return result;
  }
  if (missing.empty() && result.createdVenv && deps.empty()) {
    result.note += "\nЗависимости: список пуст (нет requirements.txt / requires).";
    return result;
  }

  say("Установка зависимостей…");
  const auto py = pathUtf8(result.python);
  const auto& work = detected.sourceRoot;
  int exitCode = -1;
  std::string out;
  // Обновляем pip в новом/старом venv — иначе старые колёса могут не найтись.
  runCaptured({py, "-m", "pip", "install", "--upgrade", "pip", "setuptools", "wheel"}, work,
              10 * 60 * 1000, exitCode, out, error);

  const bool hasReq = fs::is_regular_file(detected.sourceRoot / "requirements.txt", code);
  const bool hasPyproject = fs::is_regular_file(detected.sourceRoot / "pyproject.toml", code);
  const bool hasSetup = fs::is_regular_file(detected.sourceRoot / "setup.py", code) ||
                        fs::is_regular_file(detected.sourceRoot / "setup.cfg", code);

  bool pipFailed = false;
  std::string pipDetail;
  if (hasReq) {
    out.clear();
    error.clear();
    const bool ok = runCaptured(
        {py, "-m", "pip", "install", "-r", pathUtf8(work / "requirements.txt")},
        work, 60 * 60 * 1000, exitCode, out, error);
    if (!ok || exitCode != 0) {
      pipFailed = true;
      pipDetail = error.empty() ? lastNonEmptyLine(out) : error;
    } else {
      result.installedDeps = true;
    }
  } else if (hasPyproject || hasSetup) {
    out.clear();
    error.clear();
    const bool ok =
        runCaptured({py, "-m", "pip", "install", "-e", "."}, work, 60 * 60 * 1000, exitCode, out, error);
    if (!ok || exitCode != 0) {
      pipFailed = true;
      pipDetail = error.empty() ? lastNonEmptyLine(out) : error;
    } else {
      result.installedDeps = true;
    }
  }

  // Доставляем то, что всё ещё числится в requires / осталось MISSING.
  missing = missingPythonPackages(result.python, detected.sourceRoot, deps, error);
  if (!missing.empty()) {
    std::vector<std::string> pipCmd{py, "-m", "pip", "install"};
    for (const std::string& n : missing) pipCmd.push_back(pipPackageName(n));
    out.clear();
    error.clear();
    const bool ok = runCaptured(pipCmd, work, 60 * 60 * 1000, exitCode, out, error);
    if (!ok || exitCode != 0) {
      pipFailed = true;
      if (pipDetail.empty()) pipDetail = error.empty() ? lastNonEmptyLine(out) : error;
    } else {
      result.installedDeps = true;
    }
    missing = missingPythonPackages(result.python, detected.sourceRoot, deps, error);
  }

  if (missing.empty() && !pipFailed) {
    result.note += result.installedDeps
                       ? "\nЗависимости: установлены и проверены."
                       : "\nЗависимости: уже были на месте.";
  } else if (missing.empty() && pipFailed) {
    result.note +=
        "\nЗависимости: pip сообщал об ошибке (" + pipDetail +
        "), но повторная проверка не нашла MISSING — модуль, возможно, готов.";
  } else {
    std::ostringstream miss;
    for (std::size_t i = 0; i < missing.size(); ++i) {
      if (i) miss << ", ";
      miss << missing[i];
    }
    result.note += "\nЗависимости: не удалось поставить: " + miss.str();
    if (!pipDetail.empty()) result.note += " (" + pipDetail + ")";
    result.note +=
        ". Модуль установлен; доставьте пакеты вручную в .venv или повторите установку при сети.";
  }
  return result;
}

// Ставит cupy-cuda* в .venv модуля при наличии NVIDIA. Ошибки pip / отсутствие
// GPU не роняют установку модуля — только добавляют понятную строку в отчёт.
inline std::string ensureCupyForModule(const DetectedModule& detected, const fs::path& python,
                                       const std::string& manifestText) {
  const std::string kindKey = detected.kind == "packaged" ? detected.id : detected.kind;
  if (!pet::gpu_deps::moduleWantsCupy(kindKey, detected.requirement, manifestText) &&
      !pet::gpu_deps::moduleWantsCupy(detected.id, detected.requirement, manifestText)) {
    return {};
  }
  if (python.empty()) {
    return "CuPy: пропущено — нет .venv/Python у модуля; после создания окружения "
           "переустановите модуль или выполните: python -m pip install cupy-cuda12x";
  }

  int exitCode = -1;
  std::string out;
  std::string error;
  // nvidia-smi в PATH (драйвер NVIDIA). На CPU/AMD его нет — это нормально.
  const bool smiOk = runCaptured({"nvidia-smi"}, {}, 15000, exitCode, out, error);
  bool hasNvidia = smiOk && pet::gpu_deps::nvidiaSmiLooksPresent(out, exitCode);
  auto cudaMajor = pet::gpu_deps::parseCudaMajorFromNvidiaSmi(out);
#ifdef _WIN32
  if (!hasNvidia) {
    // Иногда nvidia-smi нет в PATH, но есть в System32.
    out.clear();
    error.clear();
    exitCode = -1;
    const bool smi2 = runCaptured({"C:\\Windows\\System32\\nvidia-smi.exe"}, {}, 15000,
                                  exitCode, out, error);
    if (smi2 && pet::gpu_deps::nvidiaSmiLooksPresent(out, exitCode)) {
      hasNvidia = true;
      cudaMajor = pet::gpu_deps::parseCudaMajorFromNvidiaSmi(out);
    }
  }
#endif
  const std::string package = pet::gpu_deps::chooseCupyPipPackage(hasNvidia, cudaMajor);
  if (package.empty()) {
    if (!hasNvidia) {
      return "CuPy: NVIDIA GPU не обнаружена (nvidia-smi недоступен) — шаг установки "
             "CuPy пропущен; модуль будет работать на CPU. На машине с NVIDIA GPU "
             "переустановите модуль — CuPy поставится сам.";
    }
    return "CuPy: NVIDIA есть, но версия CUDA слишком старая для готовых колёс "
           "cupy-cuda11x/12x — шаг пропущен.";
  }

  // Уже стоит и работает?
  const auto py = pathUtf8(python);
  const std::vector<std::string> probeCmd{py, "-c", pet::gpu_deps::cupyProbeCode()};
  out.clear();
  error.clear();
  if (runCaptured(probeCmd, {}, 120000, exitCode, out, error) &&
      pet::gpu_deps::cupyProbeSucceeded(out, exitCode)) {
    std::ostringstream note;
    note << "CuPy: уже доступен в .venv (пакет для CUDA "
         << (cudaMajor ? std::to_string(*cudaMajor) : std::string("12?"))
         << ", колесо " << package << ").";
    return note.str();
  }

  std::ostringstream log;
  log << "CuPy: ставлю " << package << " в .venv модуля";
  if (cudaMajor) log << " (CUDA " << *cudaMajor << " по nvidia-smi)";
  else log << " (CUDA major не распарсен — беру ветку 12x)";
  log << "…";

  const std::vector<std::string> pipCmd{py, "-m", "pip", "install", "--upgrade", package};
  out.clear();
  error.clear();
  // pip может качать сотни МБ — до 15 минут.
  const bool pipOk = runCaptured(pipCmd, python.parent_path().parent_path(),
                                 15 * 60 * 1000, exitCode, out, error);
  if (!pipOk || exitCode != 0) {
    std::string detail = error.empty() ? std::string() : error;
    if (detail.empty()) {
      const std::string last = lastNonEmptyLine(out);
      detail = last.empty() ? ("код " + std::to_string(exitCode)) : last;
    }
    log << "\nCuPy: не удалось установить " << package << " (" << detail
        << "). Модуль установлен, но GPU-пермутации потребуют ручного "
           "python -m pip install " << package << " в .venv.";
    return log.str();
  }

  out.clear();
  error.clear();
  if (runCaptured(probeCmd, {}, 180000, exitCode, out, error) &&
      pet::gpu_deps::cupyProbeSucceeded(out, exitCode)) {
    log << "\nCuPy: " << package << " установлен и проверен (import cupy OK).";
    return log.str();
  }
  log << "\nCuPy: pip завершился, но import cupy не прошёл"
      << (error.empty() ? "" : (" (" + error + ")"))
      << ". Проверьте драйвер NVIDIA / CUDA Toolkit; модуль при этом установлен.";
  return log.str();
}

struct InstallOutcome {
  std::string id;
  std::string name;
  std::string kind;
  bool hasPython = false;
};

// Установить модуль из папки или ZIP. Пишет modules/<id>/ в папке модулей.
inline bool installFromPath(const std::wstring& pathW, std::string& message,
                            InstallOutcome* outcome = nullptr,
                            const std::function<void(const std::string&)>& progress = {}) {
  if (outcome) *outcome = InstallOutcome{};
  std::error_code code;
  // origin.txt и команда запуска должны оставаться валидными при смене cwd.
  const fs::path path = fs::absolute(nativePath(pathW), code);
  if (code || !fs::exists(path, code)) {
    message = "путь не найден: " + narrowUtf8(pathW);
    return false;
  }
  fs::path work = path;
  fs::path tempExtract;
  bool fromZip = false;
  if (fs::is_regular_file(path, code) && looksLikeZip(path)) {
    fromZip = true;
    tempExtract = modulesDir() / ".tmp-extract";
    std::string error;
    if (!extractZip(path, tempExtract, error)) {
      message = error;
      return false;
    }
    work = unwrapNestedRoot(tempExtract);
  } else if (fs::is_regular_file(path, code) && path.filename() == "module.txt") {
    work = path.parent_path();
  } else if (!fs::is_directory(path, code)) {
    message = "нужна папка модуля или ZIP";
    return false;
  }

  DetectedModule detected;
  std::string error;
  if (!detectModule(work, detected, error)) {
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    message = error;
    return false;
  }

  if (!pet::module_ext::isValidModuleId(detected.id)) {
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    message = "недопустимый id модуля";
    return false;
  }
  const fs::path dest = modulesDir() / fs::u8path(detected.id);
  fs::create_directories(dest, code);
  if (code) {
    message = "не удалось создать " + pathUtf8(dest) + ": " + code.message();
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    return false;
  }

  // Читаем исходный module.txt (если packaged) до перемещения файлов.
  std::string original;
  if (detected.kind == "packaged") {
    const fs::path mp = detected.manifestPath.empty() ? (detected.sourceRoot / "module.txt")
                                                      : detected.manifestPath;
    if (!readTextFilePath(mp, original)) original.clear();
  }
  if (original.empty() && !embeddedPackageFile(detected.id, "module.txt", original)) {
    original.clear();
  }

  // Ищем существующий .venv рядом с исходниками; если его нет — ниже
  // ensurePythonEnvForModule автоматически создаст .venv и поставит зависимости.
  fs::path python = detected.python;
  if (python.empty()) python = findPythonIn(detected.sourceRoot);

  // ZIP распаковываем в modules/<id>/src насовсем: раньше origin.txt указывал
  // на временную папку, которую тут же удаляли, и модуль становился битым.
  if (fromZip) {
    const std::string srcText = pathUtf8(detected.sourceRoot);
    const std::string tempText = pathUtf8(tempExtract);
    const bool insideTemp = srcText.rfind(tempText, 0) == 0;
    if (insideTemp) {
      const fs::path srcDest = dest / "src";
      const fs::path oldRoot = detected.sourceRoot;
      fs::remove_all(srcDest, code);
      code.clear();
      fs::rename(detected.sourceRoot, srcDest, code);
      if (code) {
        code.clear();
        fs::copy(detected.sourceRoot, srcDest,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, code);
      }
      if (code) {
        message = "не удалось сохранить исходники модуля в " + pathUtf8(srcDest) + ": " + code.message();
        if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
        return false;
      }
      detected.sourceRoot = srcDest;
      if (!python.empty()) {
        std::error_code relCode;
        const fs::path rel = python.lexically_relative(oldRoot);
        if (!rel.empty() && *rel.begin() != "..") {
          const fs::path moved = srcDest / rel;
          if (fs::is_regular_file(moved, relCode)) python = moved;
        }
      }
      if (python.empty()) python = findPythonIn(srcDest);
    }
  }
  if (python.empty()) python = findPythonIn(dest);

  // Адаптер: для внешних packaged-модулей с флагами вроде "-m mypkg" отдельный
  // файл-адаптер не нужен. Иначе ищем в sourceRoot, module-kits рядом с exe или вшитый.
  const bool adapterIsFlag = !detected.adapterName.empty() && detected.adapterName.front() == '-';
  std::string workdirOverride;
  if (!adapterIsFlag) {
    fs::path adapterSrc = detected.sourceRoot / detected.adapterName;
    if (!fs::is_regular_file(adapterSrc, code) && !detected.manifestPath.empty()) {
      adapterSrc = detected.manifestPath.parent_path() / detected.adapterName;
    }
    const std::string kitKey = detected.kind == "packaged" ? detected.id : detected.kind;
    const bool adapterInSource = fs::is_regular_file(adapterSrc, code);
    if (!adapterInSource) {
      adapterSrc = findKitAdapter(exeDirW(), kitKey, detected.adapterName);
    }
    if (!fs::is_regular_file(adapterSrc, code)) {
      adapterSrc = findKitAdapter(exeDirW(), detected.id, "host_adapter.py");
    }
    if (fs::is_regular_file(adapterSrc, code)) {
      if (detected.kind == "packaged" && adapterInSource &&
          !fs::equivalent(detected.sourceRoot, dest, code)) {
        // Внешний модуль со своим адаптером и локальными импортами: запускаем
        // напрямую в его sourceRoot, чтобы импорты соседних .py всегда работали.
        workdirOverride = pathUtf8(detected.sourceRoot);
      } else {
        const fs::path adapterDest = dest / fs::path(adapterSrc).filename();
        std::error_code sameCode;
        const bool sameFile = fs::exists(adapterDest, sameCode) &&
                              fs::equivalent(adapterSrc, adapterDest, sameCode);
        if (!sameFile && !copyFileTo(adapterSrc, adapterDest, error)) {
          message = error;
          if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
          return false;
        }
      }
    } else {
      std::string embeddedAdapter;
      const bool haveEmbedded = embeddedKitFile(kitKey, detected.adapterName, embeddedAdapter) ||
                                embeddedKitFile(detected.id, "host_adapter.py", embeddedAdapter) ||
                                embeddedPackageFile(detected.id, "host_adapter.py", embeddedAdapter);
      if (!haveEmbedded) {
        message = "нет адаптера " + detected.adapterName + " для модуля " + detected.id +
                  ". Убедитесь, что скрипт из args лежит в папке модуля.";
        if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
        return false;
      }
      if (!writeTextFile(dest / detected.adapterName, embeddedAdapter, error)) {
        message = error;
        if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
        return false;
      }
    }
  } else if (detected.kind == "packaged" && !fs::equivalent(detected.sourceRoot, dest, code)) {
    workdirOverride = pathUtf8(detected.sourceRoot);
  }

  // Если исходник уже и есть готовый packaged внутри dest-кандидата с кодом —
  // не копируем гигабайты .venv: пишем origin.txt со ссылкой.
  const bool sourceIsDest = fs::equivalent(detected.sourceRoot, dest, code);
  // Packaged-модуль со своим адаптером запускается прямо в sourceRoot
  // (workdir = modules/<id>/src для ZIP). source в манифесте считается от
  // workdir, поэтому origin.txt, лежащий в modules/<id>/, там не найти —
  // пишем source = . (сам workdir и есть код модуля). origin.txt в
  // modules/<id>/ оставляем для справки.
  bool workdirIsSourceRoot = false;
  if (!workdirOverride.empty()) {
    std::error_code eqCode;
    const fs::path wd = fs::u8path(workdirOverride);
    workdirIsSourceRoot = fs::equivalent(wd, detected.sourceRoot, eqCode) ||
                          wd.lexically_normal() == detected.sourceRoot.lexically_normal();
  }
  std::string sourceValue;
  if (!sourceIsDest) {
    if (!writeTextFile(dest / "origin.txt", pathUtf8(detected.sourceRoot) + "\n", error)) {
      message = error;
      if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
      return false;
    }
    sourceValue = workdirIsSourceRoot ? "." : "origin.txt";
  } else {
    sourceValue = ".";
  }

  // Авто-setup: создать .venv при необходимости и доставить недостающие
  // зависимости (requirements.txt / pyproject.toml / setup.py / requires).
  // Если всё уже стоит — pip не вызывается. Делается до записи module.txt,
  // чтобы command указывал на найденный/созданный python.
  std::string manifestHint = original;
  const EnvSetupResult envSetup =
      ensurePythonEnvForModule(detected, python, manifestHint, progress);
  python = envSetup.python;

  std::string manifest;
  if (original.empty()) {
    manifest = defaultManifest(detected, python, sourceValue);
  } else {
    manifest = rewriteMachineFields(original, python, sourceValue, workdirOverride);
  }
  if (!writeTextFile(dest / "module.txt", manifest, error)) {
    message = error;
    if (!tempExtract.empty()) fs::remove_all(tempExtract, code);
    return false;
  }

  // README коротко
  writeTextFile(dest / "README.txt",
                "Модуль " + detected.name + " установлен автоматически.\n"
                "Код алгоритма: " + pathUtf8(detected.sourceRoot) + "\n"
                "Python: " + (python.empty() ? std::string("(не найден)") : pathUtf8(python)) + "\n",
                error);

  if (!tempExtract.empty()) fs::remove_all(tempExtract, code);

  if (outcome) {
    outcome->id = detected.id;
    outcome->name = detected.name;
    outcome->kind = detected.kind;
    outcome->hasPython = !python.empty();
  }

  std::ostringstream ok;
  ok << "Модуль «" << detected.name << "» установлен: " << pathUtf8(dest);
  if (python.empty()) {
    ok << "\n\nНе удалось автоматически создать .venv — на компьютере не найден системный Python 3. "
#ifdef _WIN32
          "Установите Python 3 с python.org (с галочкой «Add to PATH») и повторите установку модуля — "
#else
          "Установите Python 3 с поддержкой python3-venv и повторите установку модуля — "
#endif
          "окружение .venv и зависимости поставятся автоматически.";
  } else {
    ok << ". Python: " << pathUtf8(python);
  }
  if (!envSetup.note.empty()) ok << "\n" << envSetup.note;
  // Автоустановка CuPy для модулей, которые объявляют cupy в манифесте.
  // Делается после записи module.txt, для любого источника: вшитый кит, папка, ZIP.
  if (progress) progress("Установка CuPy…");
  const std::string cupyNote = ensureCupyForModule(detected, python, manifest);
  if (!cupyNote.empty()) {
    ok << "\n" << cupyNote;
    std::string logError;
    writeTextFile(dest / "cupy-install.log", cupyNote + "\n", logError);
  }

  // Модуль поставлен в активную папку — запоминаем её в настройках
  // пользователя, чтобы обновление exe в другой папке её не потеряло.
  rememberModulesDirIfUnset();
  message = ok.str();
  return true;
}

inline std::string listInstalled() {
  std::ostringstream ss;
  const fs::path root = modulesDir();
  ss << "папка модулей: " << pathUtf8(root) << "\n";
  std::error_code code;
  if (!fs::is_directory(root, code)) {
    ss << "  (папки модулей нет)\n";
    return ss.str();
  }
  for (const auto& entry : fs::directory_iterator(root, code)) {
    if (!entry.is_directory(code)) continue;
    const std::string fname = entry.path().filename().string();
    if (!fname.empty() && fname[0] == '.') continue;
    const fs::path manifest = entry.path() / "module.txt";
    ss << "  - " << entry.path().filename().string();
    if (fs::exists(manifest, code)) {
      std::string text;
      pet::ToolDirectory dir;
      std::string err;
      if (readTextFilePath(manifest, text) && pet::loadToolDirectory(text, dir, err) &&
          !dir.tools.empty()) {
        ss << " · " << dir.tools.front().name;
        if (!dir.tools.front().command.empty()) ss << " · cmd=" << dir.tools.front().command;
      }
    } else {
      ss << " · нет module.txt";
    }
    ss << "\n";
  }
  return ss.str();
}

// Похоже ли, что в папке лежит код модуля (адаптер, точка входа, пакет).
inline bool looksLikeModuleCodeDir(const fs::path& dir) {
  std::error_code code;
  if (dir.empty() || !fs::is_directory(dir, code)) return false;
  if (fs::is_regular_file(dir / "host_adapter.py", code) || fs::is_regular_file(dir / "module.txt", code) ||
      fs::is_regular_file(dir / "requirements.txt", code)) {
    return true;
  }
  // Любой *.py в корне тоже считаем кодом модуля.
  for (const auto& entry : fs::directory_iterator(dir, code)) {
    if (entry.is_regular_file(code) && entry.path().extension() == ".py") return true;
  }
  return false;
}

// Найти origin.txt для модуля. Раньше установщик packaged ZIP писал
// origin.txt в modules/<id>/, а workdir — в modules/<id>/src, поэтому
// origin.txt может лежать на уровень выше workdir.
// Порядок: work/origin.txt → modules/<id>/origin.txt → work/../origin.txt.
inline fs::path findModuleOriginFile(const pet::ToolManifest& tool, const fs::path& work) {
  std::error_code code;
  std::vector<fs::path> candidates = {work / "origin.txt"};
  if (!tool.id.empty()) candidates.push_back(modulesDir() / fs::u8path(tool.id) / "origin.txt");
  if (!work.parent_path().empty()) candidates.push_back(work.parent_path() / "origin.txt");
  for (const fs::path& c : candidates) {
    if (fs::is_regular_file(c, code)) return c;
  }
  return {};
}

// Прочитать путь из origin.txt (относительно папки самого origin.txt, если не абсолютный).
inline bool readModuleOriginTarget(const fs::path& originFile, fs::path& target) {
  std::string line;
  if (originFile.empty() || !readTextFilePath(originFile, line)) return false;
  // BOM
  if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
      static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
    line.erase(0, 3);
  }
  const auto nl = line.find_first_of("\r\n");
  if (nl != std::string::npos) line.resize(nl);
  while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
  std::size_t b = 0;
  while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
  line.erase(0, b);
  if (line.size() >= 2 && line.front() == '"' && line.back() == '"') line = line.substr(1, line.size() - 2);
  if (line.empty()) return false;
  fs::path p = fs::u8path(line);
  target = p.is_absolute() ? p : (originFile.parent_path() / p);
  return true;
}

// Разрешить source модуля в папку с кодом. Возвращает пустой путь, если
// source == "origin.txt", origin.txt нигде не найден (или указывает в никуда)
// и сам workdir не похож на код модуля.
inline fs::path resolveModuleSource(const pet::ToolManifest& tool, const fs::path& work,
                                    bool* unresolvedOrigin = nullptr,
                                    bool preferSrcSubdir = false) {
  std::error_code code;
  if (unresolvedOrigin) *unresolvedOrigin = false;
  std::string source = tool.source;
  if (source.empty() || source == "origin.txt" || source == ".") {
    const bool originInWork = fs::is_regular_file(work / "origin.txt", code);
    if (source == "origin.txt" || originInWork) {
      fs::path target;
      const fs::path originFile = findModuleOriginFile(tool, work);
      if (readModuleOriginTarget(originFile, target) && fs::exists(target, code)) return target;
      // origin.txt нет или он битый: если workdir сам содержит код — используем его.
      if (source == "origin.txt" && !looksLikeModuleCodeDir(work)) {
        if (unresolvedOrigin) *unresolvedOrigin = true;
        return work / "origin.txt";
      }
      source.clear();
    }
    if (source.empty() || source == ".") {
      if (preferSrcSubdir && fs::is_directory(work / "src", code)) return work / "src";
      return work;
    }
  }
  const fs::path p = fs::u8path(source);
  return p.is_absolute() ? p : (work / p);
}

inline bool moduleReady(const pet::ToolManifest& tool, std::string& reason) {
  std::error_code code;
  if (tool.command.empty()) {
    reason = "в манифесте нет command";
    return false;
  }
  // python/py — ищем .venv у модуля
  const bool genericPython =
      tool.command == "python" || tool.command == "python3" || tool.command == "py";
  const auto work = tool.workdir.empty() ? modulesDir() / fs::u8path(tool.id) : fs::u8path(tool.workdir);
  if (!genericPython) {
    const auto command = work / fs::u8path(tool.command);
    if (!fs::is_regular_file(command, code)) {
      reason = "Python модуля не найден: " + tool.command;
      return false;
    }
  } else {
    if (findPythonIn(work).empty()) {
      reason = "нет Python (.venv) — установите модуль из папки или ZIP для автоматической настройки .venv";
      return false;
    }
  }
  // source
  bool unresolvedOrigin = false;
  const fs::path src = resolveModuleSource(tool, work, &unresolvedOrigin);
  if (unresolvedOrigin) {
    reason = "код модуля не найден: origin.txt — нажмите «Установить модуль…» и укажите папку модуля или ZIP";
    return false;
  }
  if (!src.empty()) {
    const bool ok = fs::exists(src, code);
    if (!ok) {
      reason = "код модуля не найден: " + pathUtf8(src) + " — нажмите «Установить модуль…» и укажите папку модуля или ZIP";
      return false;
    }
  }
  return true;
}

inline fs::path resolveModuleSourceRoot(const pet::ToolManifest& tool) {
  const fs::path work =
      tool.workdir.empty() ? (modulesDir() / fs::u8path(tool.id)) : fs::u8path(tool.workdir);
  const fs::path src = resolveModuleSource(tool, work, nullptr, true);
  return src.empty() ? work : src;
}

inline bool canAutoSetupVenvForTool(const pet::ToolManifest& tool) {
  const fs::path src = resolveModuleSourceRoot(tool);
  const std::string adapter = tool.args.empty() ? "host_adapter.py" : tool.args.front();
  return pet::module_ext::looksLikePythonModuleSource(src, adapter);
}

// Автоматическая донастройка .venv + зависимостей для уже установленного модуля,
// если при запуске обнаружилось, что .venv отсутствует.
inline bool ensureVenvForInstalledTool(
    const pet::ToolManifest& tool, std::string& message,
    const std::function<void(const std::string&)>& progress = {}) {
  std::error_code code;
  const fs::path modDir = modulesDir() / fs::u8path(tool.id);
  const fs::path work = tool.workdir.empty() ? modDir : fs::u8path(tool.workdir);
  const fs::path src = resolveModuleSourceRoot(tool);

  DetectedModule detected;
  detected.id = tool.id;
  detected.name = tool.name.empty() ? tool.id : tool.name;
  detected.kind = "packaged";
  detected.sourceRoot = src;
  detected.requirement = tool.deps;
  detected.adapterName = tool.args.empty() ? "host_adapter.py" : tool.args.front();

  fs::path manifestPath = modDir / "module.txt";
  if (!fs::is_regular_file(manifestPath, code)) manifestPath = work / "module.txt";
  std::string manifestText;
  if (fs::is_regular_file(manifestPath, code)) readTextFilePath(manifestPath, manifestText);

  fs::path python = findPythonIn(src);
  if (python.empty()) python = findPythonIn(work);

  const EnvSetupResult envSetup =
      ensurePythonEnvForModule(detected, python, manifestText, progress);
  if (envSetup.python.empty()) {
    message = envSetup.note.empty() ? "не удалось создать .venv для модуля" : envSetup.note;
    return false;
  }

  // Обновляем command в module.txt, если файл существует и доступен на запись.
  if (!manifestText.empty() && fs::is_regular_file(manifestPath, code)) {
    const std::string updated = rewriteMachineFields(manifestText, envSetup.python, "");
    std::string writeErr;
    writeTextFile(manifestPath, updated, writeErr);
  }
  const std::string cupyNote = ensureCupyForModule(detected, envSetup.python, manifestText);
  message = envSetup.note + (cupyNote.empty() ? "" : ("\n" + cupyNote));
  return true;
}

inline bool isModuleInstalledInDir(const std::string& id) {
  if (!pet::module_ext::isValidModuleId(id)) return false;
  std::error_code code;
  const fs::path dir = modulesDir() / fs::u8path(id);
  return fs::is_directory(dir, code) && fs::is_regular_file(dir / "module.txt", code);
}

inline bool uninstallModule(const std::string& id, std::string& message) {
  if (!pet::module_ext::isValidModuleId(id)) {
    message = "недопустимый id модуля";
    return false;
  }
  std::error_code code;
  const fs::path dir = modulesDir() / fs::u8path(id);
  if (!fs::is_directory(dir, code)) {
    message = "модуль " + id + " не найден в " + pathUtf8(modulesDir());
    return false;
  }
  fs::remove_all(dir, code);
  if (code) {
    message = "не удалось удалить " + pathUtf8(dir) + ": " + code.message();
    return false;
  }
  message = "модуль «" + id + "» удалён из " + pathUtf8(modulesDir());
  return true;
}


// Скачать ZIP публичного репозитория GitHub (или прямую ссылку на ZIP) и
// установить его тем же путём, что и локальный архив. git не нужен: curl
// есть в Windows 10+ и обычно в Linux.
inline std::string trimAscii(std::string s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.erase(s.begin());
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n' || s.back() == '/')) s.pop_back();
  return s;
}

inline bool safeUrlChars(const std::string& s) {
  if (s.empty() || s.size() > 500) return false;
  for (unsigned char c : s) {
    if (c <= 32 || c == '"' || c == '\'' || c == '`' || c == '$' || c == ';' || c == '&' ||
        c == '|' || c == '<' || c == '>' || c == '\\' || c == '(' || c == ')') return false;
  }
  return true;
}

inline bool githubArchiveCandidates(const std::string& input, std::vector<std::string>& urls, std::string& error) {
  urls.clear();
  std::string s = trimAscii(input);
  if (s.rfind("http://", 0) == 0) s.replace(0, 7, "https://");
  if (s.rfind("github.com/", 0) == 0) s = "https://" + s;
  if (s.rfind("www.github.com/", 0) == 0) s = "https://github.com/" + s.substr(15);
  if (!safeUrlChars(s)) {
    error = "некорректная ссылка на репозиторий GitHub";
    return false;
  }
  const bool directZip = s.size() > 4 && (s.compare(s.size() - 4, 4, ".zip") == 0 || s.find(".zip?") != std::string::npos);
  if (directZip && s.rfind("https://", 0) == 0) {
    urls.push_back(s);
    return true;
  }
  std::string rest = s;
  if (rest.rfind("https://github.com/", 0) == 0) rest = rest.substr(19);
  else if (rest.find("://") != std::string::npos) {
    error = "некорректная ссылка на репозиторий GitHub";
    return false;
  }
  if (rest.size() > 4 && rest.compare(rest.size() - 4, 4, ".git") == 0) rest.resize(rest.size() - 4);
  std::vector<std::string> parts;
  std::string cur;
  for (char c : rest) {
    if (c == '/') { if (!cur.empty()) parts.push_back(cur); cur.clear(); }
    else cur.push_back(c);
  }
  if (!cur.empty()) parts.push_back(cur);
  if (parts.size() < 2) {
    error = "некорректная ссылка на репозиторий GitHub";
    return false;
  }
  const std::string owner = parts[0];
  const std::string repo = parts[1];
  std::string branch;
  if (parts.size() >= 4 && parts[2] == "tree") branch = parts[3];
  const std::string base = "https://github.com/" + owner + "/" + repo + "/archive/";
  if (!branch.empty()) {
    urls.push_back(base + "refs/heads/" + branch + ".zip");
    urls.push_back(base + branch + ".zip");
  } else {
    urls.push_back(base + "HEAD.zip");
    urls.push_back(base + "refs/heads/main.zip");
    urls.push_back(base + "refs/heads/master.zip");
  }
  return true;
}

inline bool downloadUrlToFile(const std::string& url, const fs::path& dest, std::string& error) {
  std::error_code code;
  fs::remove(dest, code);
  const std::string out = pathUtf8(dest);
#ifdef _WIN32
  std::wstring cmd = L"curl.exe -fsSL --retry 1 --max-time 180 -o \"" + dest.wstring() + L"\" \"" +
                     std::wstring(url.begin(), url.end()) + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    error = "не удалось скачать модуль с GitHub";
    return false;
  }
  WaitForSingleObject(pi.hProcess, 200000);
  DWORD exitCode = 1;
  GetExitCodeProcess(pi.hProcess, &exitCode);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exitCode != 0 || !fs::is_regular_file(dest, code) || fs::file_size(dest, code) < 4) {
    error = "не удалось скачать модуль с GitHub";
    return false;
  }
#else
  const std::string cmd = "curl -fsSL --retry 1 --max-time 180 -o \"" + out + "\" \"" + url + "\"";
  const int rc = std::system(cmd.c_str());
  if (rc != 0 || !fs::is_regular_file(dest, code) || fs::file_size(dest, code) < 4) {
    error = "не удалось скачать модуль с GitHub";
    return false;
  }
#endif
  return true;
}

inline bool installFromGitHub(const std::string& spec, std::string& message,
                              InstallOutcome* outcome = nullptr,
                              const std::function<void(const std::string&)>& progress = {}) {
  std::vector<std::string> urls;
  if (!githubArchiveCandidates(spec, urls, message)) return false;
  std::error_code code;
  fs::create_directories(modulesDir(), code);
  const fs::path zip = modulesDir() / ".tmp-github.zip";
  std::string last;
  bool got = false;
  for (const std::string& url : urls) {
    if (progress) progress("скачивание модуля с GitHub…");
    if (downloadUrlToFile(url, zip, last)) { got = true; break; }
  }
  if (!got) {
    message = last.empty() ? "не удалось скачать модуль с GitHub" : last;
    fs::remove(zip, code);
    return false;
  }
  const bool ok = installFromPath(zip.wstring(), message, outcome, progress);
  fs::remove(zip, code);
  return ok;
}

}  // namespace module_install
