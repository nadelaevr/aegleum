#pragma once
// Панель «Инструменты»: внешние Python-модули, установленные пользователем
// как безголовые сайдкары вьюера. Веб-интерфейсы не встраиваются —
// см. docs/integration.md: exe остаётся нативным, без веб-движка.
//
// Манифест: packaging/tools.txt и/или modules/<id>/module.txt рядом с exe.
// «Установить модуль…» копирует/линкует папку или ZIP в modules/<id>/.
// Параметры (param = …) и входы (inputs = pet, t1, …) показываются под
// списком. Клик по входу листает подходящие серии из панели серий.
// Изменение параметра не требует перезапуска вьюера: инструмент уже
// запускали и сейчас ничего не считает — пересчитываем через 350 мс после
// последнего изменения. Во время работы модуля изменение не перезапускает
// его после завершения.
// Тела включаются в main.cpp после объявления AppState, поэтому доступны
// g_state, widen/narrow, g_cursor3d и состояния остальных панелей.

#include "tool_host.hpp"
#include "module_install.hpp"
#include "module_panel_icons.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <initializer_list>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

inline bool toolsMrsInstalled();

inline pet::ToolHost g_toolHost;
inline std::mutex g_toolsMutex;
inline std::string g_toolsStatus;
inline std::atomic<double> g_toolsProgress{0.0};
inline std::atomic<bool> g_toolsPolling{false};
constexpr UINT kMsgModuleInstallDone = WM_APP + 220;
inline std::atomic<bool> g_toolsInstalling{false};
inline std::mutex g_toolsInstallMutex;
inline std::string g_toolsInstallMessage;
inline module_install::InstallOutcome g_toolsInstallOutcome;
inline bool g_toolsInstallOk = false;

// Задание модуля идёт: от toolsRunAsync до того, как поток опроса один раз
// увидел конечное состояние (done/failed/cancelled). Пока флаг стоит,
// повторный запуск невозможен — ни кнопкой, ни живым пересчётом.
inline std::atomic<bool> g_toolsJobActive{false};
inline std::atomic<unsigned long long> g_toolsJobSerial{0};
// Защита от «залипшего» клика/автоповтора: после запуска и после завершения
// задания повторный запуск той же кнопкой игнорируется короткое время.
inline constexpr int kToolsRelaunchDebounceMs = 1200;
inline std::mutex g_toolsLaunchMutex;
inline std::chrono::steady_clock::time_point g_toolsLaunchGuardUntil{};

inline bool toolsJobBusy() { return g_toolsJobActive.load() || g_toolHost.running(); }

inline void toolsArmLaunchGuard() {
  std::lock_guard<std::mutex> lock(g_toolsLaunchMutex);
  g_toolsLaunchGuardUntil = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(kToolsRelaunchDebounceMs);
}

inline bool toolsLaunchGuardActive() {
  std::lock_guard<std::mutex> lock(g_toolsLaunchMutex);
  return std::chrono::steady_clock::now() < g_toolsLaunchGuardUntil;
}

// Результаты для протокола: что вернул инструмент в этом сеансе.
inline std::mutex g_toolsResultsMutex;
inline std::vector<std::wstring> g_toolsResults;
inline std::string g_toolsLastRunId;  // инструмент уже запускали → живой пересчёт
inline std::vector<std::pair<double, double>> g_toolsCurve;
inline std::wstring g_toolsCurveLabel;

inline std::string toolsStatus() {
  std::lock_guard<std::mutex> lock(g_toolsMutex);
  return g_toolsStatus;
}
inline void setToolsStatus(const std::string& text) {
  {
    std::lock_guard<std::mutex> lock(g_toolsMutex);
    g_toolsStatus = text;
  }
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

inline void toolsAddResult(const std::wstring& line) {
  std::lock_guard<std::mutex> lock(g_toolsResultsMutex);
  g_toolsResults.push_back(line);
  if (g_toolsResults.size() > 24) g_toolsResults.erase(g_toolsResults.begin());
}
inline std::vector<std::wstring> toolsResults() {
  std::lock_guard<std::mutex> lock(g_toolsResultsMutex);
  return g_toolsResults;
}

// Путь в UTF-8 для JSON-запроса Python-модулю. path::string() на Windows
// (mingw/libstdc++) переводит широкий путь в ANSI (CP1251): кириллица вроде
// «Загрузки» превращалась в байты CP1251, которые при переводе командной
// строки UTF-8 -> UTF-16 становились U+FFFD, и модуль писал результаты в
// D:\Пользователь\<U+FFFD…>\tool-results. Кроме того, SimpleITK/nifti на
// Windows не пишет NIfTI в пути с не-ASCII символами.
inline std::string toolsPathUtf8(const std::filesystem::path& path) {
#ifdef _WIN32
  return module_install::narrowUtf8(path.wstring());
#else
  return path.string();
#endif
}

// Обратно: std::string с путём внутри вьюера хранится в UTF-8, а
// std::filesystem::path(std::string) на Windows считает её ANSI.
inline std::filesystem::path toolsPathFromUtf8(const std::string& text) {
#ifdef _WIN32
  return std::filesystem::path(module_install::widenUtf8(text));
#else
  return std::filesystem::path(text);
#endif
}

namespace tools_detail {

inline std::string lowerAscii(std::string text) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

inline bool readTextFile(const std::wstring& path, std::string& text) {
  FILE* file = _wfopen(path.c_str(), L"rb");
  if (!file) return false;
  char buffer[4096];
  std::size_t got = 0;
  text.clear();
  while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) text.append(buffer, got);
  std::fclose(file);
  return !text.empty();
}

inline std::wstring exeFolder() {
  wchar_t module[32768] = {0};
  GetModuleFileNameW(nullptr, module, 32768);
  std::wstring folder(module);
  const std::size_t slash = folder.find_last_of(L"\\/");
  if (slash != std::wstring::npos) folder.resize(slash);
  return folder;
}

inline const pet::ToolManifest* selectedTool() {
  if (g_toolsPanel.selected < 0 ||
      g_toolsPanel.selected >= static_cast<int>(g_toolsPanel.tools.size())) {
    return nullptr;
  }
  return &g_toolsPanel.tools[static_cast<std::size_t>(g_toolsPanel.selected)];
}

inline std::size_t maxParams() {
  const pet::ToolManifest* tool = selectedTool();
  return tool == nullptr ? 0 : tool->params.size();
}

inline std::size_t maxInputs() {
  const pet::ToolManifest* tool = selectedTool();
  return tool == nullptr ? 0 : tool->inputs.size();
}

inline std::string seriesFolderOf(const pet::SeriesRecord& record) {
  if (record.firstPath.empty()) return {};
  std::error_code code;
  const std::filesystem::path path = toolsPathFromUtf8(record.firstPath);
  if (std::filesystem::is_directory(path, code)) return toolsPathUtf8(path);
  return toolsPathUtf8(path.parent_path());
}

inline bool roleMatches(const std::string& role, const pet::SeriesRecord& record) {
  const std::string mod = lowerAscii(record.modality);
  const std::string desc = lowerAscii(record.description);
  if (role == "pet") return mod == "pt" || mod == "nm";
  if (role == "ct") return mod == "ct";
  if (role == "t1") {
    if (mod != "mr") return false;
    return desc.find("t1") != std::string::npos || desc.find("mprage") != std::string::npos ||
           desc.find("spgr") != std::string::npos || desc.find("bravo") != std::string::npos ||
           desc.find("fspgr") != std::string::npos;
  }
  if (role == "t2") {
    if (mod != "mr") return false;
    return desc.find("t2") != std::string::npos || desc.find("flair") != std::string::npos ||
           desc.find("cube") != std::string::npos;
  }
  if (role == "pdff") {
    return desc.find("pdff") != std::string::npos || desc.find("proton density fat") != std::string::npos ||
           desc.find("fatfrac") != std::string::npos || desc.find("fat frac") != std::string::npos ||
           (desc.find("fat") != std::string::npos && desc.find("fraction") != std::string::npos);
  }
  if (role == "dynamic4d") {
    if (!(mod == "pt" || mod == "nm" || mod == "mr")) return false;
    return desc.find("dyn") != std::string::npos || desc.find("dynamic") != std::string::npos ||
           desc.find("4d") != std::string::npos;
  }
  return false;
}

inline bool roleSoftMatch(const std::string& role, const pet::SeriesRecord& record) {
  if (roleMatches(role, record)) return true;
  const std::string mod = lowerAscii(record.modality);
  if (role == "t1" || role == "t2") return mod == "mr";
  if (role == "pet" || role == "dynamic4d") return mod == "pt" || mod == "nm";
  if (role == "ct") return mod == "ct";
  return false;
}

inline std::string roleLabel(const std::string& role) {
  if (role == "pet") return "ПЭТ";
  if (role == "t1") return "T1";
  if (role == "t2") return "T2";
  if (role == "pdff") return "PDFF";
  if (role == "ct") return "КТ";
  if (role == "dynamic4d") return "4D";
  return role;
}

}  // namespace tools_detail


inline std::string toolsCurrentRequestStudyFallback() {
  if (g_state.series.slices.empty()) return {};
  return toolsPathUtf8(
      toolsPathFromUtf8(g_state.series.slices.front().path).parent_path());
}
inline std::string toolsCurrentRequestFusionFallback() {
  if (!g_state.fusionLoaded || g_state.fusionSeries.slices.empty()) return {};
  return toolsPathUtf8(
      toolsPathFromUtf8(g_state.fusionSeries.slices.front().path).parent_path());
}

inline bool toolsIsDynamicPetRecord(const pet::SeriesRecord& rec) {
  std::string mod = rec.modality;
  for (char& ch : mod) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (mod != "pt" && mod != "nm") return false;
  std::string desc = rec.description;
  for (char& ch : desc) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  if (desc.find("dyn") != std::string::npos || desc.find("4d") != std::string::npos ||
      desc.find("frame") != std::string::npos) {
    return true;
  }
  return rec.sliceCount >= 200;
}

inline std::vector<int> toolsMultiCandidates(const std::string& role) {
  std::vector<int> out;
  for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
    if (tools_detail::roleSoftMatch(role, g_seriesPanel.records[i])) {
      out.push_back(static_cast<int>(i));
    }
  }
  if (out.empty()) {
    for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
      out.push_back(static_cast<int>(i));
    }
  }
  return out;
}

inline int toolsT1Score(const pet::SeriesRecord& rec);

inline void toolsAutoBindInputs() {
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  g_toolsPanel.inputSeries.clear();
  g_toolsPanel.inputSeriesMulti.clear();
  g_toolsPanel.expandedMultiInput = -1;
  g_toolsPanel.multiCheckHits.clear();
  if (tool == nullptr) return;
  g_toolsPanel.inputSeries.assign(tool->inputs.size(), -1);
  g_toolsPanel.inputSeriesMulti.resize(tool->inputs.size());
  std::vector<bool> used(g_seriesPanel.records.size(), false);

  // Сначала автоподбор для multi-ролей (например pet+ в DynPET: все динамические ПЭТ-серии).
  for (std::size_t i = 0; i < tool->inputs.size(); ++i) {
    if (!tool->inputs[i].multi) continue;
    const std::string& role = tool->inputs[i].role;
    const std::vector<int> cands = toolsMultiCandidates(role);
    std::vector<int> picked;
    if (role == "pet" || role == "dynamic4d") {
      for (int idx : cands) {
        if (toolsIsDynamicPetRecord(g_seriesPanel.records[static_cast<std::size_t>(idx)])) {
          picked.push_back(idx);
        }
      }
    }
    if (picked.empty() && !cands.empty()) {
      // Если явных Dynamic-серий нет, берём открытую ПЭТ-серию или первую подходящую.
      int openIdx = -1;
      for (int idx : cands) {
        if (!g_state.series.seriesInstanceUid.empty() &&
            g_seriesPanel.records[static_cast<std::size_t>(idx)].uid == g_state.series.seriesInstanceUid) {
          openIdx = idx;
          break;
        }
      }
      picked.push_back(openIdx >= 0 ? openIdx : cands.front());
    }
    g_toolsPanel.inputSeriesMulti[i] = picked;
    if (!picked.empty()) {
      g_toolsPanel.inputSeries[i] = picked.front();
      for (int idx : picked) {
        if (idx >= 0 && idx < static_cast<int>(used.size())) used[static_cast<std::size_t>(idx)] = true;
      }
    }
    if (cands.size() > 1 && g_toolsPanel.expandedMultiInput < 0) {
      g_toolsPanel.expandedMultiInput = static_cast<int>(i);
    }
  }

  const bool paradigmModule = !tool->paradigmOptions.empty();
  if (paradigmModule) {
    // T1: лучшая анатомическая серия по описанию и числу срезов, а не первая MR.
    for (std::size_t inputIndex = 0; inputIndex < tool->inputs.size(); ++inputIndex) {
      const std::string& role = tool->inputs[inputIndex].role;
      if (tool->inputs[inputIndex].multi) continue;
      if (!(role == "t1" || role == "anatomy" || role == "anat")) continue;
      if (g_toolsPanel.inputSeries[inputIndex] >= 0) continue;
      int best = -1, bestScore = -1;
      for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
        const int sc = toolsT1Score(g_seriesPanel.records[i]);
        if (sc > bestScore) { bestScore = sc; best = static_cast<int>(i); }
      }
      if (best >= 0 && bestScore >= 0) {
        g_toolsPanel.inputSeries[inputIndex] = best;
        used[static_cast<std::size_t>(best)] = true;
      }
    }
  }

  auto tryBind = [&](std::size_t inputIndex, bool soft) {
    if (tool->inputs[inputIndex].multi) return;
    if (g_toolsPanel.inputSeries[inputIndex] >= 0) return;
    const std::string& role = tool->inputs[inputIndex].role;
    for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
      if (used[i]) continue;
      const bool ok = soft ? tools_detail::roleSoftMatch(role, g_seriesPanel.records[i])
                           : tools_detail::roleMatches(role, g_seriesPanel.records[i]);
      if (!ok) continue;
      g_toolsPanel.inputSeries[inputIndex] = static_cast<int>(i);
      used[i] = true;
      return;
    }
  };

  for (std::size_t i = 0; i < tool->inputs.size(); ++i) tryBind(i, false);
  for (std::size_t i = 0; i < tool->inputs.size(); ++i) tryBind(i, true);

  // Запас: открытая серия и фьюжн, если роль ещё пуста.
  auto bindPath = [&](std::size_t inputIndex, const std::string& folder, const std::string& uid) {
    if (g_toolsPanel.inputSeries[inputIndex] >= 0 || folder.empty()) return;
    for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
      if (!uid.empty() && g_seriesPanel.records[i].uid == uid) {
        g_toolsPanel.inputSeries[inputIndex] = static_cast<int>(i);
        if (tool->inputs[inputIndex].multi) g_toolsPanel.inputSeriesMulti[inputIndex] = {static_cast<int>(i)};
        return;
      }
      if (tools_detail::seriesFolderOf(g_seriesPanel.records[i]) == folder) {
        g_toolsPanel.inputSeries[inputIndex] = static_cast<int>(i);
        if (tool->inputs[inputIndex].multi) g_toolsPanel.inputSeriesMulti[inputIndex] = {static_cast<int>(i)};
        return;
      }
    }
  };
  for (std::size_t i = 0; i < tool->inputs.size(); ++i) {
    const std::string& role = tool->inputs[i].role;
    if (role == "pet" || role == "dynamic4d") {
      if (g_state.series.modality == "PT" || g_state.series.modality == "NM") {
        bindPath(i, toolsCurrentRequestStudyFallback(), g_state.series.seriesInstanceUid);
      }
    } else if (role == "t1" || role == "t2" || role == "ct" || role == "pdff") {
      if (g_state.fusionLoaded) {
        bindPath(i, toolsCurrentRequestFusionFallback(), g_state.fusionSeries.seriesInstanceUid);
      }
    }
  }
}

inline void toolsLoadManifests() {
  ToolsPanel& panel = g_toolsPanel;
  panel.tools.clear();
  const std::wstring folder = tools_detail::exeFolder();
  std::string text;
  pet::ToolDirectory directory;
  std::string error;
  int fromFile = 0;
#if AEGLEUM_BUNDLE_MODULES
  // Персональная сборка со встроенными модулями: список известных модулей из
  // tools.txt рядом с программой или из вшитого манифеста.
  const std::vector<std::wstring> candidates = {
      folder + L"/packaging/tools.txt", folder + L"/tools.txt",
      L"packaging/tools.txt"};
  for (const std::wstring& candidate : candidates) {
    if (tools_detail::readTextFile(candidate, text)) break;
  }
  if (text.empty()) text = embedded_modules::toolsTxt();
  if (!text.empty() && pet::loadToolDirectory(text, directory, error)) {
    panel.tools = directory.tools;
    fromFile = static_cast<int>(panel.tools.size());
  } else {
    // Манифеста нет — список модулей пуст, пока пользователь не установит модуль.
    setToolsStatus(text.empty() ? "манифест не найден" : "манифест не прочитан: " + error);
  }
#else
  // Базовая сборка: никаких предустановленных модулей. Ниже подхватываются
  // только модули, которые пользователь сам установил в папку модулей.
  (void)text;
  (void)directory;
  (void)error;
#endif

  // modules/<id>/module.txt (рядом с exe и в выбранной папке модулей, например
  // на диске D:) перекрывает tools.txt по id; выбранная папка — последней.
  int fromModules = 0;
  std::error_code code;
  std::vector<std::filesystem::path> moduleRoots;
  moduleRoots.push_back(nativePath(folder) / "modules");
  {
    const std::filesystem::path custom = module_install::modulesDir();
    const auto normalized = [](const std::filesystem::path& path) {
      std::error_code c;
      const auto canonical = std::filesystem::weakly_canonical(path, c);
      return c ? path.lexically_normal() : canonical;
    };
    if (normalized(custom) != normalized(moduleRoots.front())) moduleRoots.push_back(custom);
  }
  {
    pet::ToolDirectory merged;
    for (const pet::ToolManifest& tool : panel.tools) merged.tools.push_back(tool);
    fromModules = pet::module_ext::discoverInstalledModules(moduleRoots, merged);
    panel.tools = merged.tools;
  }

  // Относительный workdir из tools.txt — от папки exe, не от cwd.
  for (pet::ToolManifest& tool : panel.tools) {
    if (tool.workdir.empty()) continue;
    std::error_code resolveCode;
    const std::filesystem::path wd = std::filesystem::u8path(tool.workdir);
    if (wd.is_absolute()) {
      tool.workdir = module_install::narrowUtf8(widePath(wd));
      continue;
    }
    tool.workdir = module_install::narrowUtf8(widePath((nativePath(folder) / wd).lexically_normal()));
  }
  // python/py → .venv модуля, если установщик его прописал через origin/workdir.
  for (pet::ToolManifest& tool : panel.tools) {
    if (tool.command != "python" && tool.command != "python3" && tool.command != "py") continue;
    std::filesystem::path work = tool.workdir.empty()
        ? nativePath(folder) / "modules" / tool.id
        : std::filesystem::path(tool.workdir);
    const std::filesystem::path py = module_install::findPythonIn(work);
    if (!py.empty()) {
      tool.command = module_install::narrowUtf8(widePath(py));
    }
    if (tool.source.empty() || tool.source == "origin.txt") {
      std::error_code code;
      // origin.txt может лежать и на уровень выше workdir (packaged ZIP:
      // workdir = modules/<id>/src, origin.txt = modules/<id>/origin.txt).
      const auto origin = module_install::findModuleOriginFile(tool, work);
      if (!origin.empty()) {
        tool.source = "origin.txt";
      } else if (tool.source == "origin.txt" && module_install::looksLikeModuleCodeDir(work)) {
        // Старая установка без origin.txt, но workdir сам содержит код модуля.
        tool.source = ".";
      }
    }
  }
  if (fromFile > 0 || fromModules > 0) {
    setToolsStatus("инструментов: " + std::to_string(panel.tools.size()) +
                   (fromModules > 0 ? (" · модулей: " + std::to_string(fromModules)) : ""));
  }
#if !AEGLEUM_BUNDLE_MODULES
  if (panel.tools.empty()) {
    setToolsStatus("модули не установлены — нажмите «Установить модуль…»");
  }
#endif
  panel.selected = 0;
  panel.hover = -1;
  panel.selectedParam = 0;
  panel.visibleParams = 0;
  panel.paramTotal = 0;
  panel.paramScroll = 0;
  panel.visibleInputs = 0;
  panel.draggingParamScroll = false;
  toolsAutoBindInputs();
}

inline bool toolsSelectModuleById(const std::string& moduleId) {
  if (moduleId.empty()) return false;
  if (g_toolsPanel.tools.empty()) toolsLoadManifests();
  for (std::size_t i = 0; i < g_toolsPanel.tools.size(); ++i) {
    if (g_toolsPanel.tools[i].id == moduleId) {
      g_toolsPanel.selected = static_cast<int>(i);
      g_toolsPanel.selectedParam = 0;
      g_toolsPanel.paramScroll = 0;
      toolsAutoBindInputs();
      setToolsStatus(g_toolsPanel.tools[i].id + " · открыт сохранённый результат");
      return true;
    }
  }
  setToolsStatus("модуль " + moduleId + " не установлен — просмотр результата");
  return false;
}

inline bool toolsRecomputeModuleReport(const std::string& toolId,
                                       const std::string& outDir,
                                       const std::vector<std::string>& extraArgs,
                                       std::string& error) {
  if (toolId.empty() || outDir.empty()) {
    error = "не задан модуль или папка результатов";
    return false;
  }
  if (g_toolsPanel.tools.empty()) toolsLoadManifests();
  const pet::ToolManifest* found = nullptr;
  for (const pet::ToolManifest& t : g_toolsPanel.tools) {
    if (t.id == toolId) {
      found = &t;
      break;
    }
  }
  if (!found) {
    error = "модуль " + toolId + " не найден";
    return false;
  }
  std::vector<std::string> cmd;
  cmd.push_back(found->command);
  bool foundScript = false;
  for (const std::string& a : found->args) {
    cmd.push_back(a);
    if (a.size() >= 3 && a.rfind(".py") == a.size() - 3) {
      foundScript = true;
      break;
    }
  }
  if (!foundScript) {
    error = "модуль не использует Python-адаптер";
    return false;
  }
  cmd.push_back("--recompute");
  cmd.push_back(outDir);
  for (const std::string& a : extraArgs) cmd.push_back(a);

  const std::filesystem::path workDir =
      found->workdir.empty() ? std::filesystem::path{} : toolsPathFromUtf8(found->workdir);
  int exitCode = -1;
  std::string combinedOut;
  if (!module_install::runCaptured(cmd, workDir, 180000, exitCode, combinedOut, error)) {
    return false;
  }
  if (exitCode != 0) {
    std::string detail = combinedOut;
    while (!detail.empty() &&
           (detail.back() == '\n' || detail.back() == '\r' || detail.back() == ' ')) {
      detail.pop_back();
    }
    if (detail.size() > 240) detail = detail.substr(detail.size() - 240);
    error = detail.empty() ? ("код выхода " + std::to_string(exitCode)) : detail;
    return false;
  }
  return true;
}

inline void toggleToolsPanel() {
  if (!g_toolsPanel.visible && g_toolsPanel.tools.empty()) toolsLoadManifests();
  if (!g_toolsPanel.visible) toolsAutoBindInputs();
  g_toolsPanel.visible = !g_toolsPanel.visible;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}


// ───────────── Таблица «серия → парадигма» (модули с paradigm_options) ─────────────
inline bool toolsUsesParadigmTable() {
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  return tool != nullptr && !tool->paradigmOptions.empty();
}

inline int toolsPanelWidthPx() { return toolsUsesParadigmTable() ? 392 : kToolsPanelWidth; }

inline std::string toolsLowerUtf8(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  // Кириллица UTF-8: D0 90..D0 AF / D0 81 → строчные.
  for (std::size_t i = 0; i + 1 < s.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(s[i]);
    const unsigned char b = static_cast<unsigned char>(s[i + 1]);
    if (a == 0xD0 && b >= 0x90 && b <= 0x9F) { s[i + 1] = static_cast<char>(b + 0x20); ++i; }
    else if (a == 0xD0 && b >= 0xA0 && b <= 0xAF) { s[i] = static_cast<char>(0xD1); s[i + 1] = static_cast<char>(b - 0x20); ++i; }
    else if (a == 0xD0 && b == 0x81) { s[i + 1] = static_cast<char>(0xB1); ++i; }
  }
  return s;
}

inline bool toolsContainsAny(const std::string& hay, std::initializer_list<const char*> needles) {
  for (const char* n : needles) if (hay.find(n) != std::string::npos) return true;
  return false;
}

inline bool toolsIsWordChar(unsigned char c) { return std::isalnum(c) != 0; }

// Эвристика определения парадигмы фМРТ по имени серии, приведённая к id каталога.
inline std::string toolsGuessParadigm(const std::string& description) {
  const std::string n = toolsLowerUtf8(description);
  auto hasWord = [&](const char* w) {
    const std::string word = w;
    std::size_t pos = 0;
    while ((pos = n.find(word, pos)) != std::string::npos) {
      const bool leftOk = pos == 0 || !toolsIsWordChar(static_cast<unsigned char>(n[pos - 1]));
      const std::size_t end = pos + word.size();
      const bool rightOk = end >= n.size() || !toolsIsWordChar(static_cast<unsigned char>(n[end]));
      if (leftOk && rightOk) return true;
      pos = end;
    }
    return false;
  };
  if (n.find("rest") != std::string::npos || hasWord("rs") || n.find("покой") != std::string::npos ||
      hasWord("рс")) {
    return "rest";
  }
  if (toolsContainsAny(n, {"verb", "brok", "broc", "брок"})) return "verbs_12x25";
  if (toolsContainsAny(n, {"wernick", "верник"})) return "words_12x25";
  if (toolsContainsAny(n, {"phonem", "фонем"})) return "phonemes";
  if (toolsContainsAny(n, {"visual", "checker", "зрит"})) return "visual";
  if (toolsContainsAny(n, {"hand", "foot", "motor", "lips", "tongue", "кист", "стоп", "рук", "ног", "губ", "язык"})) {
    auto sidePrefix = [&](char c) {
      for (std::size_t i = 0; i < n.size(); ++i) {
        if (n[i] != c) continue;
        if (i > 0 && std::isalpha(static_cast<unsigned char>(n[i - 1]))) continue;
        const std::string tail = n.substr(i + 1, 4);
        if (tail.rfind("m", 0) == 0 || tail.rfind("hand", 0) == 0 || tail.rfind("foot", 0) == 0) return true;
      }
      return false;
    };
    const bool left = sidePrefix('l') || n.find("left") != std::string::npos || n.find("лев") != std::string::npos ||
                      n.rfind("lmhand", 0) == 0 || n.rfind("lmfoot", 0) == 0;
    const bool right = sidePrefix('r') || n.find("right") != std::string::npos || n.find("прав") != std::string::npos ||
                       n.rfind("rmhand", 0) == 0 || n.rfind("rmfoot", 0) == 0;
    if (toolsContainsAny(n, {"hand", "кист", "рук"})) return left ? "lmhand" : right ? "rmhand" : "hand";
    if (toolsContainsAny(n, {"foot", "feet", "стоп", "ног"})) return left ? "lmfoot" : right ? "rmfoot" : "foot";
    if (toolsContainsAny(n, {"lips", "tongue", "губ", "язык"})) return "lips";
    return "hand";
  }
  return "";
}

inline bool toolsLooksLikeAnatomy(const pet::SeriesRecord& rec) {
  const std::string d = toolsLowerUtf8(rec.description);
  return toolsContainsAny(d, {"fspgr", "mprage", "spgr", "bravo", "t1", "anat", "localizer", "scout", "survey",
                              "loc ", "3-pl", "calibration", "asset"});
}

inline bool toolsLooksLikeBold(const pet::SeriesRecord& rec) {
  const std::string d = toolsLowerUtf8(rec.description);
  if (toolsContainsAny(d, {"bold", "fmri", "фмрт", "epi"})) return true;
  return !toolsGuessParadigm(rec.description).empty();
}

// Кандидаты BOLD: МР-серии без явной анатомии/локалайзеров; если таких нет — все серии.
inline bool toolsFmriKeyword(const pet::SeriesRecord& rec) {
  const std::string d = toolsLowerUtf8(rec.description);
  return toolsLooksLikeBold(rec) ||
         toolsContainsAny(d, {"bold", "fmri", "epi", "wernicke", "broca", "brok", "motor", "hand", "foot",
                              "lips", "tongue", "verb", "phon", "visual", "rest", "rsfmri", "task",
                              "paradigm", "глагол", "верник", "брок", "мотор"});
}

// Оценка серии как анатомической T1 для фМРТ. < 0 — не подходит.
inline int toolsT1Score(const pet::SeriesRecord& rec) {
  std::string mod = rec.modality;
  for (char& c : mod) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (!mod.empty() && mod != "MR") return -1;
  const std::string d = toolsLowerUtf8(rec.description);
  if (toolsContainsAny(d, {"localizer", "scout", "survey", "loc ", "3-pl"})) return -1;
  int score = 0;
  if (toolsContainsAny(d, {"fspgr", "mprage", "mp-rage", "spgr", "bravo", "tfe", "anat"})) score += 600;
  if (d.find("t1") != std::string::npos) score += 500;
  if (toolsContainsAny(d, {"sag", "ax ", "3d"})) score += 80;
  const int n = rec.sliceCount;
  if (n >= 40 && n <= 400) score += 200;
  else if (n > 0 && n < 40) score += 20;
  if (n > 500) score -= 1000;
  if (toolsFmriKeyword(rec)) score -= 1000;
  return score;
}

inline bool toolsBoldCandidateScore(const pet::SeriesRecord& rec) {
  return toolsFmriKeyword(rec) || rec.sliceCount > 400;
}

inline std::vector<int> toolsParadigmCandidates(const std::string& role) {
  (void)role;
  // Все серии исследования: пользователь сам отмечает, какие из них BOLD.
  std::vector<int> out;
  for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) out.push_back(static_cast<int>(i));
  return out;
}

inline int toolsSelectedT1Index() {
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  if (!tool) return -1;
  for (std::size_t i = 0; i < tool->inputs.size() && i < g_toolsPanel.inputSeries.size(); ++i) {
    const std::string& role = tool->inputs[i].role;
    if (!tool->inputs[i].multi && (role == "t1" || role == "anatomy" || role == "anat")) {
      return g_toolsPanel.inputSeries[i];
    }
  }
  return -1;
}

inline ToolsPanel::ParadigmRowState& toolsParadigmRowFor(int seriesIndex) {
  const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(seriesIndex)];
  const std::string uid = !rec.uid.empty() ? rec.uid : ("idx:" + std::to_string(seriesIndex) + ":" + rec.description);
  for (auto& row : g_toolsPanel.paradigmRows) {
    if (row.uid == uid) return row;
  }
  ToolsPanel::ParadigmRowState row;
  row.uid = uid;
  const std::string guess = toolsGuessParadigm(rec.description);
  row.paradigm = guess.empty() ? "auto" : guess;
  // Отмечаем серии, похожие на BOLD/парадигму; прочие МР-серии оставляем снятыми.
  // BOLD: ключевые слова парадигмы/EPI или длинная 4D-серия; анатомия и выбранная T1 сняты.
  const bool boldLike = toolsLooksLikeBold(rec) || rec.sliceCount > 400;
  row.checked = boldLike && !(toolsLooksLikeAnatomy(rec) && !toolsLooksLikeBold(rec)) &&
                seriesIndex != toolsSelectedT1Index();
  row.autoT1 = seriesIndex == toolsSelectedT1Index();
  g_toolsPanel.paradigmRows.push_back(row);
  return g_toolsPanel.paradigmRows.back();
}

inline std::string toolsForwardSlashes(std::string s) {
  for (char& c : s) if (c == '\\') c = '/';
  return s;
}

inline std::string toolsJsonEscapeLocal(const std::string& s) {
  std::string out;
  for (unsigned char c : s) {
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
    else out.push_back(static_cast<char>(c));
  }
  return out;
}

inline std::string toolsSeriesAssignmentsJson() {
  if (!toolsUsesParadigmTable()) return {};
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  int boldInput = -1;
  for (std::size_t i = 0; i < tool->inputs.size(); ++i) {
    if (tool->inputs[i].multi) { boldInput = static_cast<int>(i); break; }
  }
  if (boldInput < 0) return {};
  const std::vector<int> cands = toolsParadigmCandidates(tool->inputs[static_cast<std::size_t>(boldInput)].role);
  std::string out = "[";
  bool first = true;
  for (int idx : cands) {
    const auto& row = toolsParadigmRowFor(idx);
    if (!row.checked || row.paradigm == "skip") continue;
    const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(idx)];
    if (!first) out += ",";
    first = false;
    out += "{\"uid\":\"" + toolsJsonEscapeLocal(rec.uid) + "\",\"path\":\"" +
           toolsJsonEscapeLocal(toolsForwardSlashes(tools_detail::seriesFolderOf(rec))) + "\",\"description\":\"" +
           toolsJsonEscapeLocal(rec.description) + "\",\"paradigm\":\"" + toolsJsonEscapeLocal(row.paradigm) + "\"}";
  }
  out += "]";
  return first ? std::string() : out;
}


inline void toolsPanelGeometry(int width, int height) {
  ToolsPanel& panel = g_toolsPanel;
  // Верх контента, а не только тулбар: когда открыты вкладки («Просмотр | 3D»)
  // или шапка модуля, панель должна начинаться под ними, а не поверх.
  const int top = contentTopY() + 6;
  const int left = std::max(2, width - toolsPanelWidthPx() - 6);
  // Входы: до 6 ролей на экране. Параметры больше НЕ обрезаем жёстким
  // лимитом 12 — прокручиваем весь список модуля.
  std::size_t inputCount = std::min<std::size_t>(6, tools_detail::maxInputs());
  const int paramTotalAll = static_cast<int>(tools_detail::maxParams());
  const int curveH = g_toolsCurve.empty() ? 0 : 96;
  constexpr int kToolsStatusHeight = 66;
  const int kFooterChrome = 30 + 28 + 8 + 4 + kToolsStatusHeight + 6 + (toolsMrsInstalled() ? 0 : 28);
  const int maxHeight = std::max(80, height - top - 6);
  panel.bounds = RECT{left, top, width - 6, std::min(height - 6, top + maxHeight)};
  const RECT& box = panel.bounds;
  const int boxH = box.bottom - box.top;

  const auto blockInputs = [&](std::size_t count) {
    return count > 0 ? static_cast<int>(18 + count * kToolsParamRowHeight) : 0;
  };
  int rows = std::min(8, (boxH - 40 - blockInputs(inputCount) - 18 - kFooterChrome - curveH) /
                             kToolsRowHeight);
  rows = std::max(1, rows);
  rows = std::min(rows, std::max(1, static_cast<int>(g_toolsPanel.tools.size())));
  while (rows > 1 &&
         (40 + rows * kToolsRowHeight + blockInputs(inputCount) + 18 + kFooterChrome + curveH) > boxH) {
    --rows;
  }
  while (inputCount > 0 &&
         (40 + rows * kToolsRowHeight + blockInputs(inputCount) + 18 + kFooterChrome + curveH) > boxH) {
    --inputCount;
  }
  panel.visibleRows = rows;
  for (int i = 0; i < 8; ++i) {
    panel.rows[i] = i < panel.visibleRows
        ? RECT{box.left + 10, box.top + 34 + i * kToolsRowHeight,
               box.right - 10, box.top + 34 + (i + 1) * kToolsRowHeight}
        : RECT{0, 0, 0, 0};
  }
  int cursor = box.top + 40 + panel.visibleRows * kToolsRowHeight;
  panel.inputsHeader = RECT{0, 0, 0, 0};
  panel.visibleInputs = static_cast<int>(inputCount);
  panel.multiCheckHits.clear();
  panel.paradigmHits.clear();
  panel.paradigmViewport = RECT{0, 0, 0, 0};
  panel.paradigmScrollBar = RECT{0, 0, 0, 0};
  panel.paradigmScrollThumb = RECT{0, 0, 0, 0};
  panel.paradigmTotal = 0;
  panel.paradigmShown = 0;
  for (int i = 0; i < 6; ++i) panel.inputRows[i] = RECT{0, 0, 0, 0};
  if (inputCount > 0) {
    panel.inputsHeader = RECT{box.left + 10, cursor, box.right - 10, cursor + 18};
    cursor += 18;
    const pet::ToolManifest* selTool = tools_detail::selectedTool();
    for (std::size_t i = 0; i < inputCount; ++i) {
      panel.inputRows[i] = RECT{box.left + 10, cursor, box.right - 10,
                                cursor + kToolsParamRowHeight};
      cursor += kToolsParamRowHeight;
      if (selTool != nullptr && i < selTool->inputs.size() && selTool->inputs[i].multi &&
          !selTool->paradigmOptions.empty()) {
        // Таблица «серия → парадигма»: прокручиваемый список всех BOLD-серий.
        const std::vector<int> cands = toolsParadigmCandidates(selTool->inputs[i].role);
        constexpr int kRowH = 22;
        const int total = static_cast<int>(cands.size());
        const int room = std::max(kRowH, static_cast<int>(box.bottom - kFooterChrome - curveH - 4) - cursor - 18 - 3 * kToolsParamRowHeight);
        const int shown = std::max(1, std::min(total, std::min(10, room / kRowH)));
        panel.paradigmScroll = std::clamp(panel.paradigmScroll, 0, std::max(0, total - shown));
        panel.paradigmViewport = RECT{box.left + 10, cursor, box.right - 10, cursor + shown * kRowH};
        panel.paradigmTotal = total;
        panel.paradigmShown = shown;
        const bool inputsNeedScroll = total > shown && shown > 0;
        constexpr int kInputsScrollW = 10;
        const int inputsRight = inputsNeedScroll ? (box.right - 10 - kInputsScrollW - 2) : (box.right - 14);
        for (int ci = 0; ci < shown; ++ci) {
          const int at = panel.paradigmScroll + ci;
          if (at >= total) break;
          ToolsPanel::ParadigmHit hit;
          hit.row = RECT{box.left + 14, cursor, inputsRight, cursor + kRowH};
          hit.check = RECT{hit.row.left, cursor, hit.row.left + 20, cursor + kRowH};
          const int pw = std::min(150, static_cast<int>(hit.row.right - hit.row.left) / 2);
          hit.paradigm = RECT{hit.row.right - pw, cursor + 2, hit.row.right - 2, cursor + kRowH - 2};
          hit.inputIndex = static_cast<int>(i);
          hit.seriesIndex = cands[static_cast<std::size_t>(at)];
          panel.paradigmHits.push_back(hit);
          cursor += kRowH;
        }
        if (inputsNeedScroll) {
          panel.paradigmScrollBar = RECT{inputsRight + 2, panel.paradigmViewport.top, box.right - 10,
                                         panel.paradigmViewport.bottom};
          const int trackH = static_cast<int>(panel.paradigmScrollBar.bottom - panel.paradigmScrollBar.top);
          const int thumbH = std::max(16, trackH * shown / std::max(1, total));
          const int travel = std::max(0, trackH - thumbH);
          const int maxIn = std::max(0, total - shown);
          const int thumbY = panel.paradigmScrollBar.top +
                             (maxIn > 0 ? travel * panel.paradigmScroll / maxIn : 0);
          panel.paradigmScrollThumb = RECT{panel.paradigmScrollBar.left, thumbY,
                                           panel.paradigmScrollBar.right, thumbY + thumbH};
        }
        if (shown > 0) cursor += 3;
      } else if (selTool != nullptr && i < selTool->inputs.size() && selTool->inputs[i].multi &&
          panel.expandedMultiInput == static_cast<int>(i)) {
        const std::vector<int> cands = toolsMultiCandidates(selTool->inputs[i].role);
        const int maxChecks = std::min<int>(static_cast<int>(cands.size()), 6);
        constexpr int kCheckH = 20;
        for (int ci = 0; ci < maxChecks; ++ci) {
          ToolsPanel::MultiCheckHit hit;
          hit.rect = RECT{box.left + 18, cursor, box.right - 10, cursor + kCheckH};
          hit.inputIndex = static_cast<int>(i);
          hit.seriesIndex = cands[static_cast<std::size_t>(ci)];
          panel.multiCheckHits.push_back(hit);
          cursor += kCheckH;
        }
        if (maxChecks > 0) cursor += 3;
      }
    }
  }

  const int footerH = kFooterChrome + curveH;
  const int footerTop = box.bottom - footerH;
  panel.paramsHeader = RECT{0, 0, 0, 0};
  panel.paramsViewport = RECT{0, 0, 0, 0};
  panel.paramScrollBar = RECT{0, 0, 0, 0};
  panel.paramScrollThumb = RECT{0, 0, 0, 0};
  panel.paramTotal = paramTotalAll;
  for (int i = 0; i < ToolsPanel::kMaxVisibleParams; ++i) panel.paramRows[i] = RECT{0, 0, 0, 0};

  int paramsBodyTop = cursor;
  if (paramTotalAll > 0) {
    panel.paramsHeader = RECT{box.left + 10, cursor, box.right - 10, cursor + 18};
    paramsBodyTop = cursor + 18;
  }
  const int paramsBodyBottom = std::max(paramsBodyTop, footerTop - 4);
  const int paramsAvailH = std::max(0, paramsBodyBottom - paramsBodyTop);
  int visible = 0;
  if (paramTotalAll > 0 && paramsAvailH >= kToolsParamRowHeight) {
    visible = std::min({paramTotalAll, paramsAvailH / kToolsParamRowHeight,
                        ToolsPanel::kMaxVisibleParams});
  }
  panel.visibleParams = visible;
  const int maxScroll = std::max(0, paramTotalAll - visible);
  // Не подтягиваем список к selectedParam на каждой раскладке: иначе колесо
  // и ползунок сразу откатываются к выбранной строке.
  panel.paramScroll = std::clamp(panel.paramScroll, 0, maxScroll);

  const bool needScroll = paramTotalAll > visible && visible > 0;
  constexpr int kScrollW = 10;
  const int rowRight = needScroll ? (box.right - 10 - kScrollW - 2) : (box.right - 10);
  if (visible > 0) {
    panel.paramsViewport = RECT{box.left + 10, paramsBodyTop, box.right - 10,
                                paramsBodyTop + visible * kToolsParamRowHeight};
    for (int i = 0; i < visible; ++i) {
      const int y = paramsBodyTop + i * kToolsParamRowHeight;
      panel.paramRows[i] = RECT{box.left + 10, y, rowRight, y + kToolsParamRowHeight};
    }
    if (needScroll) {
      panel.paramScrollBar = RECT{rowRight + 2, paramsBodyTop, box.right - 10,
                                  paramsBodyTop + visible * kToolsParamRowHeight};
      const int trackH = static_cast<int>(panel.paramScrollBar.bottom - panel.paramScrollBar.top);
      const int thumbH = std::max(14, trackH * visible / std::max(1, paramTotalAll));
      const int travel = std::max(0, trackH - thumbH);
      const int thumbY = panel.paramScrollBar.top +
                         (maxScroll > 0 ? travel * panel.paramScroll / maxScroll : 0);
      panel.paramScrollThumb = RECT{panel.paramScrollBar.left, thumbY,
                                    panel.paramScrollBar.right, thumbY + thumbH};
    }
  }

  const int buttonsTop = footerTop;
  const int buttonWidth = (box.right - box.left - 30) / 2;
  panel.runRect = RECT{box.left + 10, buttonsTop, box.left + 10 + buttonWidth, buttonsTop + 28};
  panel.cancelRect = RECT{box.left + 20 + buttonWidth, buttonsTop, box.right - 10, buttonsTop + 28};
  panel.mrsRect = RECT{0, 0, 0, 0};
  int installTop = buttonsTop + 32;
  if (!toolsMrsInstalled()) {
    panel.mrsRect = RECT{box.left + 10, buttonsTop + 32, box.right - 10, buttonsTop + 56};
    installTop = buttonsTop + 60;
  }
  panel.installRect = RECT{box.left + 10, installTop, box.right - 10, installTop + 24};
  panel.progressRect = RECT{box.left + 10, installTop + 28, box.right - 10, installTop + 36};
  if (curveH > 0) {
    panel.curveRect = RECT{box.left + 10, installTop + 40, box.right - 10, installTop + 40 + curveH - 4};
  } else {
    panel.curveRect = RECT{0, 0, 0, 0};
  }
  panel.closeRect = RECT{box.right - 26, box.top + 4, box.right - 4, box.top + 26};
  panel.modulesDirRect = RECT{box.right - 50, box.top + 4, box.right - 28, box.top + 26};
  panel.openResultRect = RECT{box.right - 74, box.top + 4, box.right - 52, box.top + 26};
  panel.installZipRect = RECT{box.right - 98, box.top + 4, box.right - 76, box.top + 26};
  panel.installFolderRect = RECT{box.right - 122, box.top + 4, box.right - 100, box.top + 26};
  const pet::ToolManifest* selTool = tools_detail::selectedTool();
  if (selTool != nullptr && module_install::isModuleInstalledInDir(selTool->id)) {
    panel.uninstallRect = RECT{box.right - 146, box.top + 4, box.right - 124, box.top + 26};
  } else {
    panel.uninstallRect = RECT{0, 0, 0, 0};
  }
  const int maxListOffset = std::max(0, static_cast<int>(panel.tools.size()) - panel.visibleRows);
  panel.listOffset = std::clamp(panel.listOffset, 0, maxListOffset);
}

inline void drawToolsPanel(HDC dc, int width, int height) {
  if (!g_toolsPanel.visible) return;
  toolsPanelGeometry(width, height);
  const RECT& box = g_toolsPanel.bounds;
  ui_tokens::drawRoundedBox(dc, box, 8, ui_tokens::kSurfaceElevated,
                            ui_tokens::kBorderHairline, 1);

  SetTextColor(dc, ui_tokens::kTextPrimary);
  TextOutW(dc, box.left + 12, box.top + 10, L"Модули", 6);
  ui_tokens::drawRoundedBox(dc, g_toolsPanel.closeRect, 5, ui_tokens::kSurfacePill,
                            ui_tokens::kBorderSubtle, 1);
  SetTextColor(dc, ui_tokens::kTextSecondary);
  RECT closeTr = g_toolsPanel.closeRect;
  DrawTextW(dc, L"×", -1, &closeTr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  // Кнопки шапки панели «Модули» — в том же стиле, что кнопки-иконки
  // верхней панели: сглаженные иконки Lucide (маски прозрачности), скруглённая
  // подложка при наведении и «утопленный» вид при нажатии.
  const auto drawChromeBg = [&](const RECT& r, bool hover, bool pressed) {
    if (!hover && !pressed) return;
    const int inset = pressed ? 1 : 0;
    RECT rr{r.left + inset, r.top + inset, r.right - inset + 1, r.bottom - inset + 1};
    ui_tokens::drawRoundedBox(dc, rr, 6,
                              pressed ? ui_tokens::kSurfacePress : ui_tokens::kSurfaceHover,
                              pressed ? ui_tokens::kAccent : ui_tokens::kBorderHover, 1);
  };
  const auto drawModuleIcon = [&](const RECT& r, int icon, COLORREF colour) {
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    const int left = cx - kModulePanelIconSize / 2;
    const int top = cy - kModulePanelIconSize / 2;
    const int red = GetRValue(colour);
    const int green = GetGValue(colour);
    const int blue = GetBValue(colour);
    const std::uint8_t* mask = kModulePanelIconMasks[icon];
    for (int y = 0; y < kModulePanelIconSize; ++y) {
      for (int x = 0; x < kModulePanelIconSize; ++x) {
        const int alpha = mask[y * kModulePanelIconSize + x];
        if (alpha < 16) continue;
        const COLORREF background = GetPixel(dc, left + x, top + y);
        if (background == CLR_INVALID) continue;
        const int rest = 255 - alpha;
        SetPixelV(dc, left + x, top + y,
                  RGB((red * alpha + GetRValue(background) * rest + 127) / 255,
                      (green * alpha + GetGValue(background) * rest + 127) / 255,
                      (blue * alpha + GetBValue(background) * rest + 127) / 255));
      }
    }
  };
  const auto drawChromeIcon = [&](const RECT& r, int icon, bool hover, bool pressed,
                                  COLORREF normal) {
    if (r.right <= r.left) return;
    drawChromeBg(r, hover, pressed);
    drawModuleIcon(r, icon, (hover || pressed) ? RGB(255, 255, 255) : normal);
  };
  // 1 — папка, 2 — ZIP, 3 — удалить (см. ToolsPanel::chromePress).
  drawChromeIcon(g_toolsPanel.installFolderRect, kModuleIconInstallFolder,
                 g_toolsPanel.installFolderHover, g_toolsPanel.chromePress == 1,
                 ui_tokens::kIconResting);
  drawChromeIcon(g_toolsPanel.installZipRect, kModuleIconInstallZip,
                 g_toolsPanel.installZipHover, g_toolsPanel.chromePress == 2,
                 ui_tokens::kIconResting);
  drawChromeIcon(g_toolsPanel.uninstallRect, kModuleIconUninstall,
                 g_toolsPanel.uninstallHover, g_toolsPanel.chromePress == 3,
                 ui_tokens::kIconResting);
  {
    // Папка модулей: иконка Lucide из верхней панели, та же подложка.
    const RECT& fr = g_toolsPanel.modulesDirRect;
    const bool pressed = g_toolsPanel.chromePress == 5;
    drawChromeBg(fr, g_toolsPanel.modulesDirHover, pressed);
    drawIcon(dc, fr, kActionOpen,
             (g_toolsPanel.modulesDirHover || pressed) ? ui_tokens::kIconHover : ui_tokens::kIconResting);
  }
  {
    // Открыть сохранённый результат модуля (документ со стрелкой).
    const RECT& rr = g_toolsPanel.openResultRect;
    const bool hover = g_toolsPanel.openResultHover;
    const bool pressed = g_toolsPanel.chromePress == 4;
    drawChromeBg(rr, hover, pressed);
    const COLORREF col = (hover || pressed) ? RGB(255, 255, 255) : RGB(176, 196, 224);
    const int cx = (rr.left + rr.right) / 2;
    const int cy = (rr.top + rr.bottom) / 2;
    HPEN p = CreatePen(PS_SOLID, 2, col);
    HGDIOBJ op = SelectObject(dc, p);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    MoveToEx(dc, cx - 6, cy - 7, nullptr);
    LineTo(dc, cx + 2, cy - 7);
    LineTo(dc, cx + 6, cy - 3);
    LineTo(dc, cx + 6, cy + 7);
    LineTo(dc, cx - 6, cy + 7);
    LineTo(dc, cx - 6, cy - 7);
    MoveToEx(dc, cx, cy + 4, nullptr);
    LineTo(dc, cx, cy - 2);
    MoveToEx(dc, cx - 3, cy + 1, nullptr);
    LineTo(dc, cx, cy - 2);
    LineTo(dc, cx + 3, cy + 1);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(p);
  }
  const auto clippedText = [&](const std::wstring& text, const RECT& rect, COLORREF colour,
                               UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
    RECT bounds = rect;
    SetTextColor(dc, colour);
    DrawTextW(dc, text.c_str(), -1, &bounds, flags);
  };
  const auto fillRect = [&](RECT r, COLORREF colour) {
    HBRUSH brush = CreateSolidBrush(colour);
    HGDIOBJ prev = SelectObject(dc, brush);
    HGDIOBJ prevPen = SelectObject(dc, GetStockObject(NULL_PEN));
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, prevPen);
    SelectObject(dc, prev);
    DeleteObject(brush);
  };
  for (int i = 0; i < g_toolsPanel.visibleRows; ++i) {
    const int idx = g_toolsPanel.listOffset + i;
    if (idx < 0 || idx >= static_cast<int>(g_toolsPanel.tools.size())) break;
    const RECT& row = g_toolsPanel.rows[i];
    const bool selected = idx == g_toolsPanel.selected;
    if (selected || idx == g_toolsPanel.hover) {
      ui_tokens::drawRoundedBox(dc, row, 6,
                              selected ? ui_tokens::kAccentActiveFill : ui_tokens::kSurfaceCard,
                              selected ? ui_tokens::kAccent : ui_tokens::kBorderSubtle, 1);
    }
    const pet::ToolManifest& tool = g_toolsPanel.tools[static_cast<std::size_t>(idx)];
    clippedText(widen(tool.name),
                RECT{row.left + 6, row.top + 2, row.right - 6, row.top + 20},
                RGB(210, 218, 232));
    const std::string second =
        tool.deps.empty() ? tool.command : tool.command + "  " + tool.deps;
    clippedText(widen(second), RECT{row.left + 6, row.top + 20, row.right - 6, row.bottom - 2},
                RGB(140, 156, 180));
  }

  if (g_toolsPanel.tools.empty()) {
    // Пустое состояние базовой сборки: модулей нет, пока пользователь их не установит.
    const RECT area{box.left + 10, box.top + 34, box.right - 10, box.top + 34 + 3 * kToolsRowHeight};
    const int cx = (area.left + area.right) / 2;
    const int iconTop = area.top + 14;
    RECT iconRect{cx - 12, iconTop, cx + 12, iconTop + 24};
    drawModuleIcon(iconRect, kModuleIconEmpty, RGB(110, 124, 146));
    RECT line1{area.left + 6, iconTop + 32, area.right - 6, iconTop + 52};
    clippedText(L"Модули не установлены", line1, RGB(196, 206, 222),
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT line2{area.left + 6, iconTop + 52, area.right - 6, iconTop + 90};
    clippedText(L"Установите модуль кнопкой внизу или иконками в шапке панели", line2,
                RGB(140, 156, 180), DT_CENTER | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL);
  }

  if (g_toolsPanel.visibleInputs > 0 && tools_detail::selectedTool() != nullptr) {
    clippedText(L"Входы", g_toolsPanel.inputsHeader, RGB(150, 170, 200));
    const pet::ToolManifest& tool = *tools_detail::selectedTool();
    for (int i = 0; i < g_toolsPanel.visibleInputs && i < static_cast<int>(tool.inputs.size());
         ++i) {
      const RECT& row = g_toolsPanel.inputRows[i];
      const pet::ToolInputRole& input = tool.inputs[static_cast<std::size_t>(i)];
      fillRect(row, input.multi ? RGB(38, 54, 74) : RGB(36, 48, 64));
      std::string label = tools_detail::roleLabel(input.role) + (input.required ? "" : "?");
      std::string value = "—";
      if (input.multi && !tool.paradigmOptions.empty()) {
        // Сводка реально отмеченных BOLD-серий из таблицы ниже.
        std::vector<std::string> names;
        for (int idx : toolsParadigmCandidates(input.role)) {
          const auto& row = toolsParadigmRowFor(idx);
          if (!row.checked || row.paradigm == "skip") continue;
          const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(idx)];
          names.push_back(rec.description.empty() ? rec.modality : rec.description);
        }
        if (names.empty()) value = "(не выбрано)";
        else {
          value = "[" + std::to_string(names.size()) + "] ";
          for (std::size_t si = 0; si < names.size(); ++si) {
            if (si) value += ", ";
            value += names[si];
          }
        }
      } else if (input.multi && i < static_cast<int>(g_toolsPanel.inputSeriesMulti.size())) {
        const auto& sel = g_toolsPanel.inputSeriesMulti[static_cast<std::size_t>(i)];
        label += (g_toolsPanel.expandedMultiInput == i) ? " ▾" : " ▸";
        if (!sel.empty()) {
          value = "[" + std::to_string(sel.size()) + "] ";
          for (std::size_t si = 0; si < sel.size(); ++si) {
            const int idx = sel[si];
            if (idx < 0 || idx >= static_cast<int>(g_seriesPanel.records.size())) continue;
            const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(idx)];
            if (si > 0) value += ", ";
            value += rec.description.empty() ? rec.modality : rec.description;
          }
        }
      } else if (i < static_cast<int>(g_toolsPanel.inputSeries.size())) {
        const int index = g_toolsPanel.inputSeries[static_cast<std::size_t>(i)];
        if (index >= 0 && index < static_cast<int>(g_seriesPanel.records.size())) {
          const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(index)];
          value = rec.description.empty() ? rec.modality : rec.description;
          if (value.empty()) value = rec.uid;
        }
      }
      clippedText(widen(label), RECT{row.left + 4, row.top, row.left + 58, row.bottom},
                  RGB(196, 208, 226));
      clippedText(widen(value), RECT{row.left + 60, row.top, row.right - 4, row.bottom},
                  RGB(255, 214, 96));
    }
    for (const auto& ch : g_toolsPanel.multiCheckHits) {
      if (ch.seriesIndex < 0 || ch.seriesIndex >= static_cast<int>(g_seriesPanel.records.size())) continue;
      bool checked = false;
      if (ch.inputIndex >= 0 && ch.inputIndex < static_cast<int>(g_toolsPanel.inputSeriesMulti.size())) {
        const auto& sel = g_toolsPanel.inputSeriesMulti[static_cast<std::size_t>(ch.inputIndex)];
        checked = std::find(sel.begin(), sel.end(), ch.seriesIndex) != sel.end();
      }
      fillRect(ch.rect, checked ? RGB(30, 50, 72) : RGB(24, 32, 44));
      const RECT boxR{ch.rect.left + 4, ch.rect.top + 4, ch.rect.left + 16, ch.rect.top + 16};
      fillRect(boxR, checked ? RGB(56, 189, 248) : RGB(44, 54, 70));
      if (checked) {
        clippedText(L"✓", boxR, RGB(12, 18, 28), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      }
      const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(ch.seriesIndex)];
      std::string d = rec.description.empty() ? rec.modality : rec.description;
      if (rec.sliceCount > 0) d += " (" + std::to_string(rec.sliceCount) + ")";
      clippedText(widen(d), RECT{ch.rect.left + 20, ch.rect.top, ch.rect.right - 4, ch.rect.bottom},
                  checked ? RGB(230, 242, 255) : RGB(150, 166, 188));
    }
    const pet::ToolManifest* paraTool = tools_detail::selectedTool();
    for (const auto& ph : g_toolsPanel.paradigmHits) {
      if (ph.seriesIndex < 0 || ph.seriesIndex >= static_cast<int>(g_seriesPanel.records.size())) continue;
      const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(ph.seriesIndex)];
      const auto& row = toolsParadigmRowFor(ph.seriesIndex);
      const bool checked = row.checked && row.paradigm != "skip";
      fillRect(ph.row, checked ? RGB(30, 50, 72) : RGB(24, 32, 44));
      const RECT boxR{ph.row.left + 4, ph.row.top + 5, ph.row.left + 16, ph.row.top + 17};
      fillRect(boxR, checked ? RGB(56, 189, 248) : RGB(44, 54, 70));
      if (checked) clippedText(L"✓", boxR, RGB(12, 18, 28), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      std::string d = rec.description.empty() ? rec.modality : rec.description;
      if (rec.sliceCount > 0) d += " (" + std::to_string(rec.sliceCount) + ")";
      clippedText(widen(d), RECT{ph.row.left + 20, ph.row.top, ph.paradigm.left - 4, ph.row.bottom},
                  checked ? RGB(230, 242, 255) : RGB(150, 166, 188));
      fillRect(ph.paradigm, checked ? RGB(48, 60, 80) : RGB(36, 44, 58));
      const std::string pl = paraTool ? pet::paradigmLabel(*paraTool, row.paradigm) : row.paradigm;
      clippedText(widen(pl) + L" ▾", ph.paradigm, checked ? RGB(255, 214, 96) : RGB(150, 160, 180),
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    if (g_toolsPanel.paradigmScrollBar.right > g_toolsPanel.paradigmScrollBar.left) {
      fillRect(g_toolsPanel.paradigmScrollBar, RGB(24, 28, 36));
      fillRect(g_toolsPanel.paradigmScrollThumb,
               g_toolsPanel.draggingParadigmScroll ? RGB(120, 160, 220) : RGB(72, 92, 120));
    }
  }

  if (g_toolsPanel.visibleParams > 0 && tools_detail::selectedTool() != nullptr) {
    const pet::ToolManifest& tool = *tools_detail::selectedTool();
    std::wstring paramsTitle = L"Параметры";
    if (g_toolsPanel.paramTotal > g_toolsPanel.visibleParams) {
      paramsTitle += L"  (" + std::to_wstring(g_toolsPanel.paramScroll + 1) + L"–" +
                     std::to_wstring(g_toolsPanel.paramScroll + g_toolsPanel.visibleParams) +
                     L"/" + std::to_wstring(g_toolsPanel.paramTotal) + L")";
    }
    clippedText(paramsTitle, g_toolsPanel.paramsHeader, RGB(150, 170, 200));
    for (int i = 0; i < g_toolsPanel.visibleParams; ++i) {
      const int paramIndex = g_toolsPanel.paramScroll + i;
      if (paramIndex < 0 || paramIndex >= static_cast<int>(tool.params.size())) break;
      const RECT& row = g_toolsPanel.paramRows[i];
      const pet::ToolParam& param = tool.params[static_cast<std::size_t>(paramIndex)];
      if (paramIndex == g_toolsPanel.selectedParam) fillRect(row, RGB(40, 56, 78));
      const int valueW = toolsUsesParadigmTable() ? 118 : 70;
      clippedText(widen(param.label), RECT{row.left + 4, row.top, row.right - valueW - 6, row.bottom},
                  RGB(196, 208, 226));
      const RECT valueBox{row.right - valueW - 2, row.top + 1, row.right - 2, row.bottom - 1};
      fillRect(valueBox, RGB(48, 60, 80));
      const UINT valueAlign = param.type == pet::ToolParamType::Choice
                                  ? (DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS)
                                  : (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      clippedText(widen(param.display()),
                  RECT{valueBox.left + 4, valueBox.top, valueBox.right - 3, valueBox.bottom},
                  RGB(255, 214, 96), valueAlign);
    }
    if (g_toolsPanel.paramScrollBar.right > g_toolsPanel.paramScrollBar.left) {
      fillRect(g_toolsPanel.paramScrollBar, RGB(24, 28, 36));
      fillRect(g_toolsPanel.paramScrollThumb,
               g_toolsPanel.draggingParamScroll ? RGB(120, 160, 220) : RGB(72, 92, 120));
    }
  }

  const auto button = [&](const RECT& r, const wchar_t* text, COLORREF fillCol,
                          COLORREF borderCol, COLORREF fgCol) {
    ui_tokens::drawRoundedBox(dc, r, 6, fillCol, borderCol, 1);
    SetTextColor(dc, fgCol);
    RECT centered{r.left, r.top, r.right, r.bottom};
    DrawTextW(dc, text, -1, &centered, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  };
  if (toolsJobBusy()) {
    button(g_toolsPanel.runRect, L"Выполняется…", ui_tokens::kSurfacePill,
           ui_tokens::kBorderSubtle, ui_tokens::kTextMuted);
  } else {
    button(g_toolsPanel.runRect, L"Запустить",
           g_toolsPanel.chromePress == 8 ? ui_tokens::kAccentPressFill : ui_tokens::kAccentActiveFill,
           ui_tokens::kAccent, ui_tokens::kAccentBright);
  }
  button(g_toolsPanel.cancelRect, L"Отмена",
         g_toolsPanel.chromePress == 9 ? ui_tokens::kSurfacePress : ui_tokens::kRoseFill,
         ui_tokens::kRoseRing, ui_tokens::kTintModules);
  button(g_toolsPanel.installRect, L"Установить модуль…",
         g_toolsPanel.chromePress == 7 ? ui_tokens::kSurfacePress
         : g_toolsPanel.installHover   ? ui_tokens::kSurfaceHover
                                       : ui_tokens::kSurfacePill,
         g_toolsPanel.installHover ? ui_tokens::kAccent : ui_tokens::kBorderHairline,
         ui_tokens::kTextPrimary);
  if (g_toolsPanel.mrsRect.right > g_toolsPanel.mrsRect.left) {
    button(g_toolsPanel.mrsRect, L"MR Spectroscopy · GitHub",
           g_toolsPanel.chromePress == 10 ? ui_tokens::kSurfacePress : ui_tokens::kEmeraldFill,
           ui_tokens::kEmeraldRing, ui_tokens::kTintMeasure);
  }

  if (g_toolsPanel.tipX >= 0 && tools_detail::selectedTool() != nullptr) {
    const pet::ToolManifest& tipTool = *tools_detail::selectedTool();
    for (int i = 0; i < g_toolsPanel.visibleParams; ++i) {
      const RECT& row = g_toolsPanel.paramRows[i];
      const int valueW = toolsUsesParadigmTable() ? 118 : 70;
      const RECT valueBox{row.right - valueW - 2, row.top + 1, row.right - 2, row.bottom - 1};
      POINT hp{g_toolsPanel.tipX, g_toolsPanel.tipY};
      if (PtInRect(&valueBox, hp) == FALSE) continue;
      const int paramIndex = g_toolsPanel.paramScroll + i;
      if (paramIndex < 0 || paramIndex >= static_cast<int>(tipTool.params.size())) break;
      const std::wstring tip = widen(tipTool.params[static_cast<std::size_t>(paramIndex)].display());
      const int tw = static_cast<int>(tip.size()) * 7 + 16;
      RECT tr{std::max<int>(g_toolsPanel.bounds.left + 4, valueBox.right - tw), valueBox.bottom + 2,
              valueBox.right, valueBox.bottom + 22};
      fillRect(tr, RGB(14, 18, 26));
      clippedText(tip, RECT{tr.left + 6, tr.top, tr.right - 4, tr.bottom}, RGB(236, 242, 250));
      break;
    }
  }

  const RECT& bar = g_toolsPanel.progressRect;
  fillRect(bar, RGB(48, 56, 68));
  const double value = g_toolsProgress.load();
  if (value > 0.0) {
    RECT filled = bar;
    filled.right = bar.left + static_cast<int>((bar.right - bar.left) * std::min(1.0, value));
    fillRect(filled, RGB(80, 190, 140));
  }
  // График кривой (DynPET TAC / module curve).
  if (!g_toolsCurve.empty() && g_toolsPanel.curveRect.right > g_toolsPanel.curveRect.left) {
    const RECT& cr = g_toolsPanel.curveRect;
    fillRect(cr, RGB(22, 26, 34));
    HPEN axisPen = CreatePen(PS_SOLID, 1, RGB(70, 84, 104));
    HGDIOBJ oldP = SelectObject(dc, axisPen);
    MoveToEx(dc, cr.left + 4, cr.bottom - 4, nullptr);
    LineTo(dc, cr.right - 4, cr.bottom - 4);
    MoveToEx(dc, cr.left + 4, cr.top + 4, nullptr);
    LineTo(dc, cr.left + 4, cr.bottom - 4);
    double xmin = g_toolsCurve.front().first, xmax = g_toolsCurve.front().first;
    double ymin = g_toolsCurve.front().second, ymax = g_toolsCurve.front().second;
    for (const auto& pt : g_toolsCurve) {
      xmin = std::min(xmin, pt.first); xmax = std::max(xmax, pt.first);
      ymin = std::min(ymin, pt.second); ymax = std::max(ymax, pt.second);
    }
    if (!(xmax > xmin)) { xmin -= 0.5; xmax += 0.5; }
    if (!(ymax > ymin)) { ymin -= 0.5; ymax += 0.5; }
    const int plotL = cr.left + 8, plotR = cr.right - 6;
    const int plotT = cr.top + 16, plotB = cr.bottom - 8;
    const int plotW = std::max(1, plotR - plotL);
    const int plotH = std::max(1, plotB - plotT);
    HPEN curvePen = CreatePen(PS_SOLID, 2, RGB(96, 200, 255));
    SelectObject(dc, curvePen);
    bool started = false;
    for (const auto& pt : g_toolsCurve) {
      const double nx = (pt.first - xmin) / (xmax - xmin);
      const double ny = (pt.second - ymin) / (ymax - ymin);
      const int x = plotL + static_cast<int>(nx * plotW);
      const int y = plotB - static_cast<int>(ny * plotH);
      if (!started) { MoveToEx(dc, x, y, nullptr); started = true; }
      else LineTo(dc, x, y);
    }
    SelectObject(dc, oldP);
    DeleteObject(curvePen);
    DeleteObject(axisPen);
    SetTextColor(dc, RGB(160, 190, 220));
    RECT label{cr.left + 8, cr.top + 2, cr.right - 4, cr.top + 16};
    std::wstring title = g_toolsCurveLabel.empty() ? L"кривая" : g_toolsCurveLabel;
    title += L" (";
    title += std::to_wstring(g_toolsCurve.size());
    title += L")";
    DrawTextW(dc, title.c_str(), -1, &label, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  }

  std::wstring status = widen(toolsStatus());
  if (g_mapOverlay.loaded) {
    const std::wstring mapLine = mapStatus();
    if (!mapLine.empty()) status = mapLine + L" · " + status;
  }
  SetTextColor(dc, RGB(176, 190, 210));
  LONG statusTop = bar.bottom + 4;
  if (!g_toolsCurve.empty() && g_toolsPanel.curveRect.bottom > g_toolsPanel.curveRect.top) {
    statusTop = g_toolsPanel.curveRect.bottom + 2;
  }
  RECT statusRect{box.left + 10, statusTop, box.right - 10, box.bottom - 6};
  statusRect.bottom = std::min<LONG>(statusRect.bottom, static_cast<LONG>(box.bottom - 4));
  DrawTextW(dc, status.c_str(), -1, &statusRect,
            DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS | DT_NOPREFIX);

  // Подсказка под иконками шапки панели «Модули».
  if (g_toolsPanel.modulesDirHover || g_toolsPanel.openResultHover ||
      g_toolsPanel.installFolderHover || g_toolsPanel.installZipHover ||
      g_toolsPanel.uninstallHover) {
    RECT fr = g_toolsPanel.modulesDirRect;
    std::wstring tip;
    if (g_toolsPanel.installFolderHover) {
      fr = g_toolsPanel.installFolderRect;
      tip = L"Установить внешний модуль из папки…";
    } else if (g_toolsPanel.installZipHover) {
      fr = g_toolsPanel.installZipRect;
      tip = L"Установить внешний модуль из архива (.zip)…";
    } else if (g_toolsPanel.uninstallHover) {
      fr = g_toolsPanel.uninstallRect;
      tip = L"Удалить установленный модуль";
    } else if (g_toolsPanel.openResultHover) {
      fr = g_toolsPanel.openResultRect;
      tip = L"Открыть сохранённый результат модуля…";
    } else {
      fr = g_toolsPanel.modulesDirRect;
      tip = L"Выбрать папку модулей…  ·  сейчас: " + widePath(module_install::modulesDir());
    }
    SIZE sz{};
    GetTextExtentPoint32W(dc, tip.c_str(), static_cast<int>(tip.size()), &sz);
    const int tw = std::min<int>(sz.cx + 16, std::max(60, width - 8));
    const int th = 22;
    int tl = fr.right - tw;
    tl = std::clamp(tl, 4, std::max(4, width - tw - 4));
    const int tt = fr.bottom + 4;
    RECT tipRect{tl, tt, tl + tw, tt + th};
    HBRUSH tb = CreateSolidBrush(RGB(14, 18, 26));
    HPEN tp = CreatePen(PS_SOLID, 1, RGB(90, 120, 165));
    HGDIOBJ ob = SelectObject(dc, tb);
    HGDIOBJ op = SelectObject(dc, tp);
    RoundRect(dc, tipRect.left, tipRect.top, tipRect.right, tipRect.bottom, 6, 6);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(tb);
    DeleteObject(tp);
    RECT textRect{tipRect.left + 8, tipRect.top, tipRect.right - 6, tipRect.bottom};
    SetTextColor(dc, RGB(236, 242, 250));
    DrawTextW(dc, tip.c_str(), -1, &textRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
  }
}

// Выбор папки модулей (иконка папки в шапке «Инструменты»).
inline void toolsChooseModulesDirUi() {
  BROWSEINFOW info{};
  info.hwndOwner = g_state.window;
#ifdef _WIN32
  info.lpszTitle = L"Папка модулей (например, D:\\Modules). Выбор запоминается для всех запусков вьюера.";
#else
  info.lpszTitle = L"Папка модулей (например, ~/Загрузки/modules). Выбор запоминается для всех запусков вьюера.";
#endif
  info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST item = SHBrowseForFolderW(&info);
  std::wstring folderPath;
  if (item != nullptr) {
    wchar_t folderBuffer[MAX_PATH] = {0};
    if (SHGetPathFromIDListW(item, folderBuffer)) folderPath = folderBuffer;
    ILFree(item);
  }
  if (folderPath.empty()) return;
  std::string message;
  const bool ok = module_install::setModulesDir(folderPath, message);
  if (ok) {
    const int keepSelected =
        (g_toolsPanel.selected >= 0 && g_toolsPanel.selected < static_cast<int>(g_toolsPanel.tools.size()))
            ? g_toolsPanel.selected : 0;
    const std::string keepId = g_toolsPanel.tools.empty()
        ? std::string()
        : g_toolsPanel.tools[static_cast<std::size_t>(keepSelected)].id;
    toolsLoadManifests();
    for (std::size_t i = 0; i < g_toolsPanel.tools.size(); ++i) {
      if (g_toolsPanel.tools[i].id == keepId) {
        g_toolsPanel.selected = static_cast<int>(i);
        break;
      }
    }
    if (g_toolsPanel.selected >= static_cast<int>(g_toolsPanel.tools.size())) g_toolsPanel.selected = 0;
    toolsAutoBindInputs();
  }
  setToolsStatus(ok ? message : ("папка модулей не изменена: " + message));
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

inline pet::ToolRequest toolsCurrentRequest() {
  pet::ToolRequest request;
  if (!g_state.series.slices.empty()) {
    request.study = toolsPathUtf8(
        toolsPathFromUtf8(g_state.series.slices.front().path).parent_path());
  }
  if (g_state.fusionLoaded && !g_state.fusionSeries.slices.empty()) {
    request.fusion = toolsPathUtf8(
        toolsPathFromUtf8(g_state.fusionSeries.slices.front().path).parent_path());
  }
  // Корень списка серий — папка исследования, которую открыл пользователь.
  // Некоторым модулям нужен именно он: их пайплайн сам находит все
  // серии исследования (T2 и FatFrac) внутри.
  request.root = g_seriesPanel.root;
  request.seriesUid = g_state.series.seriesInstanceUid;
  for (int i = 0; i < 3; ++i) request.centreMm[i] = g_cursor3d.mm[i];
  request.radiusMm = g_threshold.valid ? g_threshold.sizeMm[0] * 0.5 : 0.0;
  request.threshold = g_threshold.valid ? g_threshold.threshold : 0.0;
  if (const pet::ToolManifest* tool = tools_detail::selectedTool()) {
    request.params = tool->params;
    if (g_toolsPanel.inputSeries.size() != tool->inputs.size()) {
      toolsAutoBindInputs();
    }
    for (std::size_t i = 0; i < tool->inputs.size(); ++i) {
      if (tool->inputs[i].multi && !tool->paradigmOptions.empty()) {
        for (int index : toolsParadigmCandidates(tool->inputs[i].role)) {
          const auto& row = toolsParadigmRowFor(index);
          if (!row.checked || row.paradigm == "skip") continue;
          const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(index)];
          pet::ToolSeriesRef ref;
          ref.role = tool->inputs[i].role;
          ref.folder = tools_detail::seriesFolderOf(rec);
          ref.uid = rec.uid;
          ref.modality = rec.modality;
          ref.description = rec.description;
          if (!ref.folder.empty()) request.series.push_back(ref);
        }
        continue;
      }
      if (tool->inputs[i].multi && i < g_toolsPanel.inputSeriesMulti.size() &&
          !g_toolsPanel.inputSeriesMulti[i].empty()) {
        for (int index : g_toolsPanel.inputSeriesMulti[i]) {
          if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) continue;
          const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(index)];
          pet::ToolSeriesRef ref;
          ref.role = tool->inputs[i].role;
          ref.folder = tools_detail::seriesFolderOf(rec);
          ref.uid = rec.uid;
          ref.modality = rec.modality;
          ref.description = rec.description;
          if (!ref.folder.empty()) request.series.push_back(ref);
        }
        continue;
      }
      pet::ToolSeriesRef ref;
      ref.role = tool->inputs[i].role;
      if (i < g_toolsPanel.inputSeries.size()) {
        const int index = g_toolsPanel.inputSeries[i];
        if (index >= 0 && index < static_cast<int>(g_seriesPanel.records.size())) {
          const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(index)];
          ref.folder = tools_detail::seriesFolderOf(rec);
          ref.uid = rec.uid;
          ref.modality = rec.modality;
          ref.description = rec.description;
        }
      }
      // Совместимость: если роль pet/t1 пуста, подставить study/fusion.
      if (ref.folder.empty()) {
        if (ref.role == "pet" || ref.role == "dynamic4d") ref.folder = request.study;
        else if ((ref.role == "t1" || ref.role == "t2" || ref.role == "ct" || ref.role == "pdff") &&
                 !request.fusion.empty()) {
          ref.folder = request.fusion;
        }
      }
      request.series.push_back(ref);
    }
  }
  wchar_t module[32768] = {0};
  GetModuleFileNameW(nullptr, module, 32768);
  const auto exe = nativePath(module);
  // Строго дополнительное поле study_series: не меняет series/study/fusion для остальных модулей.
  {
    std::string activeStudyUid;
    for (const auto& rec : g_seriesPanel.records) {
      if (!request.seriesUid.empty() && rec.uid == request.seriesUid && !rec.studyUid.empty()) {
        activeStudyUid = rec.studyUid;
        break;
      }
    }
    for (const auto& rec : g_seriesPanel.records) {
      if (!activeStudyUid.empty() && !rec.studyUid.empty() && rec.studyUid != activeStudyUid) {
        continue;
      }
      pet::ToolStudySeriesEntry e;
      e.seriesUid = rec.uid;
      e.studyUid = rec.studyUid;
      e.seriesNumber = rec.seriesNumber;
      e.description = rec.description;
      e.modality = rec.modality;
      e.folder = tools_detail::seriesFolderOf(rec);
      e.firstPath = rec.firstPath;
      e.sliceCount = rec.sliceCount;
      request.studySeries.push_back(std::move(e));
    }
  }
  request.seriesAssignmentsJson = toolsSeriesAssignmentsJson();
  request.output = toolsPathUtf8(exe.parent_path() / "tool-results");
  return request;
}

// Абсолютный путь к результату: сайдкар вправе вернуть путь относительно
// своей папки (workdir), а вьюер должен найти файл.
inline std::string toolsResolvePath(const std::string& path) {
  std::error_code code;
  if (toolsPathFromUtf8(path).is_absolute()) return path;
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  if (tool != nullptr && !tool->workdir.empty()) {
    const std::filesystem::path candidate =
        toolsPathFromUtf8(tool->workdir) / toolsPathFromUtf8(path);
    if (std::filesystem::exists(candidate, code)) return toolsPathUtf8(candidate);
  }
  wchar_t module[32768] = {0};
  GetModuleFileNameW(nullptr, module, 32768);
  const std::filesystem::path folder = nativePath(module).parent_path();
  const std::filesystem::path candidate = folder / toolsPathFromUtf8(path);
  if (std::filesystem::exists(candidate, code)) return toolsPathUtf8(candidate);
  return path;
}

inline void toolsPollAsync() {
  if (g_toolsPolling.exchange(true)) return;
  std::thread([]() {
    // Последняя содержательная причина сбоя: сообщение error-события адаптера
    // либо последняя строка журнала/traceback (раньше всё перекрывалось
    // безликим «задание упало (код N)»).
    std::string failureReason;
    std::string lastLogLine;
    for (;;) {
      const pet::ToolJobSnapshot snapshot = g_toolHost.poll();
      for (const pet::ToolEvent& event : snapshot.events) {
        if (event.type == pet::ToolEventType::Progress) {
          g_toolsProgress.store(event.value);
          if (!event.message.empty()) setToolsStatus(event.message);
        } else if (event.type == pet::ToolEventType::Result) {
          const std::string shown = event.label.empty() ? event.path : event.label;
          setToolsStatus("результат: " + shown);
          std::wstring line = widen("result: " + event.kind + " " + shown);
          toolsAddResult(line);
          if ((event.kind == "overlay" || event.kind == "map") && pet::isNiftiPath(event.path)) {
            std::string error;
            if (moduleStageOverlay(toolsResolvePath(event.path), event.label, error,
                                   event.palette, event.hasVmin, event.vmin,
                                   event.hasVmax, event.vmax)) {
              setToolsStatus("карта готова: " + (event.label.empty() ? event.path : event.label));
            } else {
              setToolsStatus("карта не прочитана: " + error);
            }
          } else if (event.kind == "mask" && pet::isNiftiPath(event.path)) {
            std::string error;
            if (moduleStageMask(toolsResolvePath(event.path), event.label, error)) {
              setToolsStatus("маска готова: " + (event.label.empty() ? event.path : event.label));
            } else {
              setToolsStatus("маска не прочитана: " + error);
            }
          } else if (event.kind == "scalar") {
            moduleStageScalar(event.label.empty() ? "value" : event.label, event.value, event.unit);
            wchar_t buf[128];
            swprintf(buf, 128, L"scalar: %ls = %.6g %ls", widen(event.label.empty() ? "value" : event.label).c_str(),
                     event.value, widen(event.unit).c_str());
            toolsAddResult(buf);
          } else if (event.kind == "table" && !event.path.empty()) {
            const std::string resolved = toolsResolvePath(event.path);
            moduleStageTable(resolved, event.label);
            std::string text;
            if (tools_detail::readTextFile(widen(resolved), text)) {
              std::size_t lines = 0;
              std::size_t pos = 0;
              while (pos < text.size() && lines < 8) {
                const std::size_t nl = text.find('\n', pos);
                const std::string row = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
                if (!row.empty() && row.back() == '\r') { /* trim */ }
                toolsAddResult(widen("table: " + row));
                if (nl == std::string::npos) break;
                pos = nl + 1;
                ++lines;
              }
              setToolsStatus("таблица: " + (event.label.empty() ? resolved : event.label));
            } else {
              setToolsStatus("таблица не прочитана: " + resolved);
            }
          } else if (event.kind == "mrs_view" && !event.path.empty()) {
            const std::string resolved = toolsResolvePath(event.path);
            if (moduleStageMrsView(resolved, event.label)) {
              toolsAddResult(widen("mrs_view: " + resolved));
              setToolsStatus("спектр готов: " + (event.label.empty() ? resolved : event.label));
            } else {
              setToolsStatus("mrs_view не прочитан: " + resolved);
            }
          } else if (event.kind == "fmri_view" && !event.path.empty()) {
            const std::string resolved = toolsResolvePath(event.path);
            if (moduleStageFmriView(resolved, event.label)) {
              toolsAddResult(widen("fmri_view: " + resolved));
              setToolsStatus("результат фМРТ готов: " + (event.label.empty() ? resolved : event.label));
            } else {
              setToolsStatus("fmri_view не прочитан: " + resolved);
            }
          } else if (event.kind == "report" && !event.path.empty() && modulePendingHasFmriView()) {
            const std::string resolved = toolsResolvePath(event.path);
            moduleStageReport(resolved, event.label);
            toolsAddResult(widen("report: " + resolved));
            setToolsStatus("отчёт готов: " + (event.label.empty() ? resolved : event.label));
          } else if (event.kind == "dynpet_view" && !event.path.empty()) {
            const std::string resolved = toolsResolvePath(event.path);
            if (moduleStageDynPetView(resolved, event.label)) {
              toolsAddResult(widen("dynpet_view: " + resolved));
              setToolsStatus("кинетика DynPET готова: " + (event.label.empty() ? resolved : event.label));
            } else {
              setToolsStatus("dynpet_view не прочитан: " + resolved);
            }
          } else if (event.kind == "report" && !event.path.empty()) {
            const std::string resolved = toolsResolvePath(event.path);
            moduleStageReport(resolved, event.label);
            toolsAddResult(widen("report: " + resolved));
            if (!modulePendingHasMrsView() && !modulePendingHasDynPetView()) {
              ShellExecuteW(nullptr, L"open", widen(resolved).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
              setToolsStatus("отчёт открыт: " + (event.label.empty() ? resolved : event.label));
            } else {
              setToolsStatus("отчёт готов: " + (event.label.empty() ? resolved : event.label));
            }
          } else if (event.kind == "curve" && !event.path.empty()) {
            const std::string resolved = toolsResolvePath(event.path);
            moduleStageCurve(resolved, event.label);
            std::string text;
            g_toolsCurve.clear();
            g_toolsCurveLabel = widen(event.label.empty() ? resolved : event.label);
            if (tools_detail::readTextFile(widen(resolved), text)) {
              std::size_t pos = 0;
              while (pos < text.size() && g_toolsCurve.size() < 2048) {
                const std::size_t nl = text.find('\n', pos);
                std::string row = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
                if (!row.empty() && row[0] != '#') {
                  for (char& c : row) if (c == ';') c = ',';
                  const std::size_t comma = row.find(',');
                  if (comma != std::string::npos) {
                    try {
                      const double x = std::stod(row.substr(0, comma));
                      const double y = std::stod(row.substr(comma + 1));
                      g_toolsCurve.emplace_back(x, y);
                    } catch (...) {}
                  }
                }
                if (nl == std::string::npos) break;
                pos = nl + 1;
              }
              toolsAddResult(widen("curve: " + std::to_string(g_toolsCurve.size()) + " точек"));
              setToolsStatus("кривая: " + std::to_string(g_toolsCurve.size()) + " точек");
            } else {
              setToolsStatus("кривая не прочитана: " + resolved);
            }
          }
        } else if (event.type == pet::ToolEventType::Error) {
          if (!event.message.empty()) failureReason = event.message;
          setToolsStatus("ошибка: " + event.message);
          toolsAddResult(widen("error: " + event.message));
        } else if (event.type == pet::ToolEventType::Hello) {
          setToolsStatus(event.tool + " " + event.version + ": запущен");
        } else if (event.type == pet::ToolEventType::Log && !event.message.empty()) {
          std::string trimmed = event.message;
          while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
          // Traceback заканчивается строкой исключения — её и запоминаем.
          if (!trimmed.empty() && trimmed.rfind("Traceback", 0) != 0) lastLogLine = trimmed;
          toolsAddResult(widen("log: " + event.message));
        }
      }
      if (snapshot.state != "running") {
        // Конечное состояние обрабатывается один раз: поток опроса выходит,
        // а задание переводится в «свободно» ровно здесь.
        if (snapshot.state == "done") {
          g_toolsProgress.store(1.0);
          setToolsStatus("готово — открыта вкладка результатов");
          moduleCommitPendingToUi();
        } else if (snapshot.state == "failed") {
          std::string reason = !failureReason.empty() ? failureReason : lastLogLine;
          if (reason.size() > 220) reason = reason.substr(0, 217) + "...";
          std::string status = "задание упало (код " + std::to_string(snapshot.code) + ")";
          if (!reason.empty()) status += ": " + reason;
          setToolsStatus(status);
        }
        toolsArmLaunchGuard();
        g_toolsJobActive.store(false);
        if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    g_toolsPolling.store(false);
  }).detach();
}


inline void toolsStartInstallPathAsync(const std::wstring& path) {
  if (path.empty()) {
    setToolsStatus("установка отменена");
    return;
  }
  if (g_toolsInstalling.exchange(true)) {
    setToolsStatus("установка модуля уже идёт");
    return;
  }
  setToolsStatus("установка модуля и настройка .venv…");
  const HWND window = g_state.window;
  std::thread([path, window]() {
    auto progress = [window](const std::string& status) {
      setToolsStatus(status);
      if (window) InvalidateRect(window, nullptr, FALSE);
    };
    std::string message;
    module_install::InstallOutcome outcome;
    const bool ok = module_install::installFromPath(path, message, &outcome, progress);
    {
      std::lock_guard<std::mutex> lock(g_toolsInstallMutex);
      g_toolsInstallOk = ok;
      g_toolsInstallMessage = message;
      g_toolsInstallOutcome = outcome;
    }
    if (window && IsWindow(window)) PostMessageW(window, kMsgModuleInstallDone, 0, 0);
    else g_toolsInstalling.store(false);
  }).detach();
}

inline void toolsInstallFromFolderUi() {
  BROWSEINFOW info{};
  info.hwndOwner = g_state.window;
  info.lpszTitle = L"Установить модуль из папки (папка модуля с module.txt или репозиторий)";
  info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST item = SHBrowseForFolderW(&info);
  std::wstring path;
  if (item != nullptr) {
    wchar_t folder[MAX_PATH] = {0};
    if (SHGetPathFromIDListW(item, folder)) path = folder;
    ILFree(item);
  }
  toolsStartInstallPathAsync(path);
}

inline void toolsInstallFromZipUi() {
  const std::wstring path = openModuleArchiveDialog(g_state.window);
  toolsStartInstallPathAsync(path);
}

inline void toolsUninstallSelectedUi() {
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  if (!tool || !module_install::isModuleInstalledInDir(tool->id)) return;
  const std::wstring prompt =
      L"Удалить установленный модуль «" + widen(tool->name) + L"» (" + widen(tool->id) +
      L") из папки модулей?\n\nПапка: " +
      widePath(module_install::modulesDir() / std::filesystem::u8path(tool->id));
  if (MessageBoxW(g_state.window, prompt.c_str(), L"Удаление модуля",
                  MB_YESNO | MB_ICONQUESTION) != IDYES) {
    return;
  }
  std::string message;
  const bool ok = module_install::uninstallModule(tool->id, message);
  toolsLoadManifests();
  setToolsStatus(message);
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  if (!ok) {
    MessageBoxW(g_state.window, widen(message).c_str(), L"Ошибка удаления", MB_OK | MB_ICONERROR);
  }
}


// Выбор источника установки и ввод ссылки на публичный репозиторий GitHub.
inline int toolsAskInstallSource() {
#ifndef _WIN32
  GtkWidget* dlg = gtk_dialog_new_with_buttons(
      i18n::trU8("Установка модуля"), g_state.window && GTK_IS_WINDOW(g_state.window) ? GTK_WINDOW(g_state.window) : nullptr,
      GTK_DIALOG_MODAL, i18n::trU8("Отмена"), IDCANCEL, "ZIP", 1003, i18n::trU8("Папка"), 1002,
      "GitHub", 1001, nullptr);
  GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
  GtkWidget* label = gtk_label_new("Откуда установить модуль?");
  gtk_widget_set_margin_start(label, 16);
  gtk_widget_set_margin_end(label, 16);
  gtk_widget_set_margin_top(label, 12);
  gtk_widget_set_margin_bottom(label, 12);
  gtk_container_add(GTK_CONTAINER(content), label);
  gtk_widget_show_all(dlg);
  const int response = gtk_dialog_run(GTK_DIALOG(dlg));
  gtk_widget_destroy(dlg);
  return response;
#else
  struct ChoiceState { int answer = IDCANCEL; bool done = false; };
  ChoiceState st;
  static bool registered = false;
  auto proc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
    auto* s = reinterpret_cast<ChoiceState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    if (s && (msg == WM_COMMAND || msg == WM_CLOSE)) {
      if (msg == WM_CLOSE) s->answer = IDCANCEL;
      else s->answer = LOWORD(wp);
      s->done = true;
      DestroyWindow(hwnd);
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  };
  HINSTANCE inst = GetModuleHandleW(nullptr);
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"AegleumInstallSource";
    RegisterClassExW(&wc);
    registered = true;
  }
  const int w = 460, h = 170;
  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"AegleumInstallSource", L"Установка модуля",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
                             w, h, g_state.window, nullptr, inst, &st);
  if (!dlg) return IDCANCEL;
  CreateWindowExW(0, L"STATIC", L"Откуда установить модуль?",
                  WS_CHILD | WS_VISIBLE, 18, 18, 410, 24, dlg, nullptr, inst, nullptr);
  auto addBtn = [&](const wchar_t* text, int id, int x, int bw) {
    CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                    x, 70, bw, 30, dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, nullptr);
  };
  addBtn(L"GitHub", 1001, 18, 100);
  addBtn(L"Папка", 1002, 126, 100);
  addBtn(L"ZIP", 1003, 234, 80);
  addBtn(L"Отмена", IDCANCEL, 322, 110);
  if (g_state.window) EnableWindow(g_state.window, FALSE);
  ShowWindow(dlg, SW_SHOW);
  MSG msg{};
  while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
  }
  if (g_state.window) { EnableWindow(g_state.window, TRUE); SetForegroundWindow(g_state.window); }
  return st.answer;
#endif
}

inline std::wstring toolsPromptGitHubUrl(const wchar_t* preset) {
#ifndef _WIN32
  GtkWidget* dlg = gtk_dialog_new_with_buttons(
      i18n::trU8("Установить модуль из GitHub"),
      g_state.window && GTK_IS_WINDOW(g_state.window) ? GTK_WINDOW(g_state.window) : nullptr,
      GTK_DIALOG_MODAL, i18n::trU8("Отмена"), GTK_RESPONSE_CANCEL, i18n::trU8("Установить"), GTK_RESPONSE_ACCEPT, nullptr);
  gtk_window_set_default_size(GTK_WINDOW(dlg), 560, 140);
  GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
  GtkWidget* label = gtk_label_new("Публичный репозиторий GitHub (https://github.com/owner/repo или owner/repo) либо прямая ссылка на ZIP:");
  gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
  gtk_widget_set_margin_start(label, 12);
  gtk_widget_set_margin_end(label, 12);
  gtk_widget_set_margin_top(label, 10);
  gtk_container_add(GTK_CONTAINER(content), label);
  GtkWidget* entry = gtk_entry_new();
  gtk_entry_set_text(GTK_ENTRY(entry), narrow(preset ? preset : L"").c_str());
  gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
  gtk_widget_set_margin_start(entry, 12);
  gtk_widget_set_margin_end(entry, 12);
  gtk_widget_set_margin_bottom(entry, 12);
  gtk_container_add(GTK_CONTAINER(content), entry);
  gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
  gtk_widget_show_all(dlg);
  std::wstring result;
  if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
    result = widen(gtk_entry_get_text(GTK_ENTRY(entry)));
  }
  gtk_widget_destroy(dlg);
  return result;
#else
  struct PromptState { bool done = false; bool ok = false; HWND edit = nullptr; std::wstring text; };
  PromptState st;
  static bool registered = false;
  auto proc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
    auto* s = reinterpret_cast<PromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    if (s && msg == WM_COMMAND) {
      const int id = LOWORD(wp);
      if (id == IDOK) {
        wchar_t buf[1024] = {0};
        GetWindowTextW(s->edit, buf, 1024);
        s->text = buf;
        s->ok = true;
        s->done = true;
        DestroyWindow(hwnd);
        return 0;
      }
      if (id == IDCANCEL) { s->done = true; DestroyWindow(hwnd); return 0; }
    }
    if (s && msg == WM_CLOSE) { s->done = true; DestroyWindow(hwnd); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
  };
  HINSTANCE inst = GetModuleHandleW(nullptr);
  if (!registered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"AegleumGitHubPrompt";
    RegisterClassExW(&wc);
    registered = true;
  }
  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"AegleumGitHubPrompt", L"Установить модуль из GitHub",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
                             620, 190, g_state.window, nullptr, inst, &st);
  if (!dlg) return {};
  CreateWindowExW(0, L"STATIC",
                  L"Публичный репозиторий GitHub (https://github.com/owner/repo или owner/repo) либо прямая ссылка на ZIP:",
                  WS_CHILD | WS_VISIBLE, 16, 14, 570, 40, dlg, nullptr, inst, nullptr);
  st.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", preset ? preset : L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                            16, 60, 570, 26, dlg, nullptr, inst, nullptr);
  CreateWindowExW(0, L"BUTTON", L"Установить", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                  330, 104, 120, 30, dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), inst, nullptr);
  CreateWindowExW(0, L"BUTTON", L"Отмена", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                  462, 104, 120, 30, dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), inst, nullptr);
  if (g_state.window) EnableWindow(g_state.window, FALSE);
  ShowWindow(dlg, SW_SHOW);
  if (st.edit) SetFocus(st.edit);
  MSG msg{};
  while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
  }
  if (g_state.window) { EnableWindow(g_state.window, TRUE); SetForegroundWindow(g_state.window); }
  return st.ok ? st.text : std::wstring();
#endif
}

inline void toolsStartInstallGitHubAsync(const std::wstring& specW) {
  if (specW.empty()) {
    setToolsStatus("установка отменена");
    return;
  }
  if (g_toolsInstalling.exchange(true)) {
    setToolsStatus("установка модуля уже идёт");
    return;
  }
  setToolsStatus("скачивание модуля с GitHub…");
  const HWND window = g_state.window;
  const std::string spec = narrow(specW);
  std::thread([spec, window]() {
    auto progress = [window](const std::string& status) {
      setToolsStatus(status);
      if (window) InvalidateRect(window, nullptr, FALSE);
    };
    std::string message;
    module_install::InstallOutcome outcome;
    const bool ok = module_install::installFromGitHub(spec, message, &outcome, progress);
    {
      std::lock_guard<std::mutex> lock(g_toolsInstallMutex);
      g_toolsInstallOk = ok;
      g_toolsInstallMessage = message;
      g_toolsInstallOutcome = outcome;
    }
    if (window && IsWindow(window)) PostMessageW(window, kMsgModuleInstallDone, 0, 0);
    else g_toolsInstalling.store(false);
  }).detach();
}

inline void toolsInstallFromGitHubUi(const wchar_t* preset) {
  const std::wstring spec = toolsPromptGitHubUrl(preset);
  if (spec.empty()) {
    setToolsStatus("установка отменена");
    return;
  }
  toolsStartInstallGitHubAsync(spec);
}

inline bool toolsMrsInstalled() {
  if (module_install::isModuleInstalledInDir("mrs-analysis")) return true;
  for (const auto& tool : g_toolsPanel.tools) {
    if (tool.id == "mrs-analysis" || tool.id == "mrs") return true;
  }
  return false;
}

inline void toolsInstallUi() {
  const int source = toolsAskInstallSource();
  if (source == 1001) { toolsInstallFromGitHubUi(L"nadelaevr/mrs-analysis"); return; }
  if (source == 1002) { toolsInstallFromFolderUi(); return; }
  if (source == 1003) { toolsInstallFromZipUi(); return; }
  if (source == IDCANCEL || source < 0) { setToolsStatus("установка отменена"); return; }
  const std::wstring prompt =
      L"Откуда установить модуль (встроенный или внешний)?\n\n"
      L"• «Да» — из папки (распакованный репозиторий или папка внешнего модуля с module.txt).\n"
      L"• «Нет» — из ZIP-архива (или выбрать module.txt).\n"
      L"• «Отмена» — выйти.\n\n"
      L"Окружение .venv и все зависимости (requirements.txt / pyproject.toml / setup.py / requires) "
      L"создаются и устанавливаются автоматически для каждого модуля.\n"
      L"Папка установки: " + widePath(module_install::modulesDir()) +
      L" (изменить можно иконкой папки в шапке).";
  const int answer = MessageBoxW(
      g_state.window, prompt.c_str(),
      L"Установка модуля", MB_YESNOCANCEL | MB_ICONQUESTION);
  if (answer == IDCANCEL || answer == 0) {
    setToolsStatus("установка отменена");
    return;
  }
  if (answer == IDYES) {
    toolsInstallFromFolderUi();
  } else {
    toolsInstallFromZipUi();
  }
}

inline void toolsOnInstallDone() {
  bool ok = false;
  std::string message;
  module_install::InstallOutcome outcome;
  {
    std::lock_guard<std::mutex> lock(g_toolsInstallMutex);
    ok = g_toolsInstallOk;
    message = g_toolsInstallMessage;
    outcome = g_toolsInstallOutcome;
  }
  g_toolsInstalling.store(false);
  if (ok) {
    toolsLoadManifests();
    for (std::size_t i = 0; i < g_toolsPanel.tools.size(); ++i) {
      if (g_toolsPanel.tools[i].id == outcome.id) {
        g_toolsPanel.selected = static_cast<int>(i);
        if (g_toolsPanel.selected < g_toolsPanel.listOffset) {
          g_toolsPanel.listOffset = g_toolsPanel.selected;
        } else if (g_toolsPanel.visibleRows > 0 &&
                   g_toolsPanel.selected >= g_toolsPanel.listOffset + g_toolsPanel.visibleRows) {
          g_toolsPanel.listOffset = g_toolsPanel.selected - g_toolsPanel.visibleRows + 1;
        }
        break;
      }
    }
    toolsAutoBindInputs();
  }
  setToolsStatus(ok ? message : ("модуль не установлен: " + message));
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  std::wstring text = widen(message);
  if (ok && outcome.hasPython) {
    text += L"\n\nМодуль выбран в списке. Проверьте входные серии и параметры и нажмите «Запустить».";
    MessageBoxW(g_state.window, text.c_str(), L"Модуль установлен", MB_OK | MB_ICONINFORMATION);
  } else if (ok) {
    MessageBoxW(g_state.window, text.c_str(), L"Модуль установлен — требуется Python 3",
                MB_OK | MB_ICONWARNING);
  } else {
    MessageBoxW(g_state.window, text.c_str(), L"Модуль не установлен", MB_OK | MB_ICONERROR);
  }
}

// manual = клик по «Запустить». Автоматический живой пересчёт (manual=false)
// не подчиняется debounce: он сам отложен на 350 мс после изменения параметра.
inline void toolsRunAsync(bool manual = true) {
  const int index = g_toolsPanel.selected;
  if (index < 0 || index >= static_cast<int>(g_toolsPanel.tools.size())) return;
  if (toolsJobBusy()) {
    setToolsStatus("предыдущий инструмент ещё работает");
    return;
  }
  if (manual && toolsLaunchGuardActive()) {
    // Двойной клик, повторный клик сразу после завершения или автоповтор.
    setToolsStatus("модуль только что запускался или завершился — повторный запуск через мгновение");
    return;
  }
  pet::ToolManifest tool = g_toolsPanel.tools[static_cast<std::size_t>(index)];
  // Подставить .venv, если в манифесте ещё generic python.
  if (tool.command == "python" || tool.command == "python3" || tool.command == "py") {
    std::filesystem::path work = tool.workdir.empty()
        ? nativePath(tools_detail::exeFolder()) / "modules" / tool.id
        : std::filesystem::u8path(tool.workdir);
    const auto py = module_install::findPythonIn(work);
    if (!py.empty()) tool.command = module_install::narrowUtf8(widePath(py));
  }
  std::string readyReason;
  if (!module_install::moduleReady(tool, readyReason)) {
    // Если исходный код модуля на месте, но .venv отсутствует — автоматически
    // создаём .venv и ставим зависимости в фоне вместо ошибки.
    if (module_install::canAutoSetupVenvForTool(tool)) {
      if (g_toolsInstalling.exchange(true)) {
        setToolsStatus("настройка окружения модуля уже идёт…");
        return;
      }
      setToolsStatus("автонастройка .venv и зависимостей для " + tool.name + "…");
      const HWND window = g_state.window;
      std::thread([tool, window]() {
        auto progress = [window](const std::string& status) {
          setToolsStatus(status);
          if (window) InvalidateRect(window, nullptr, FALSE);
        };
        std::string setupMsg;
        const bool ok = module_install::ensureVenvForInstalledTool(tool, setupMsg, progress);
        module_install::InstallOutcome outcome;
        outcome.id = tool.id;
        outcome.name = tool.name;
        outcome.kind = "packaged";
        outcome.hasPython = ok;
        {
          std::lock_guard<std::mutex> lock(g_toolsInstallMutex);
          g_toolsInstallOk = ok;
          g_toolsInstallMessage = setupMsg;
          g_toolsInstallOutcome = outcome;
        }
        if (window && IsWindow(window)) PostMessageW(window, kMsgModuleInstallDone, 0, 0);
        else g_toolsInstalling.store(false);
      }).detach();
      return;
    }
    setToolsStatus("модуль не готов: " + readyReason);
    return;
  }
  // Обязательные роли должны быть заполнены.
  const pet::ToolRequest probeReq = toolsCurrentRequest();
  for (std::size_t i = 0; i < tool.inputs.size(); ++i) {
    if (!tool.inputs[i].required) continue;
    bool ok = false;
    if (tool.inputs[i].multi && i < g_toolsPanel.inputSeriesMulti.size()) {
      ok = !g_toolsPanel.inputSeriesMulti[i].empty();
    } else if (i < g_toolsPanel.inputSeries.size()) {
      const int seriesIndex = g_toolsPanel.inputSeries[i];
      ok = seriesIndex >= 0 && seriesIndex < static_cast<int>(g_seriesPanel.records.size());
    }
    if (!ok) {
      for (const auto& sr : probeReq.series) {
        if (sr.role == tool.inputs[i].role && !sr.folder.empty()) { ok = true; break; }
      }
    }
    if (!ok) {
      setToolsStatus("нужна серия для роли " + tool.inputs[i].role);
      return;
    }
  }
  const pet::ToolRequest req = probeReq;
  std::string preferredUid = req.seriesUid;
  // Предпочитаем подложку PDFF, если она есть, а для модуля со входом t1 — нативный T1,
  // для dynpet — анатомию (T1/MR, иначе КТ).
  if (tool.id == "dynpet") {
    std::string anatUid;
    for (const auto& s : req.series) {
      if (!s.uid.empty() && (s.role == "t1" || s.role == "mr")) { anatUid = s.uid; break; }
    }
    if (anatUid.empty()) {
      for (const auto& s : req.series) {
        if (!s.uid.empty() && s.role == "ct") { anatUid = s.uid; break; }
      }
    }
    if (!anatUid.empty()) preferredUid = anatUid;
  } else {
    for (const auto& s : req.series) {
      if (!s.uid.empty() && (s.role == "pdff" || (s.role == "t1" && std::any_of(tool.inputs.begin(), tool.inputs.end(),
                                            [](const pet::ToolInputRole& in) { return in.role == "t1"; })))) {
        preferredUid = s.uid;
        break;
      }
    }
  }
  if (preferredUid.empty()) {
    for (const auto& s : req.series) {
      if (!s.uid.empty()) { preferredUid = s.uid; break; }
    }
  }
  moduleBeginRun(tool.id, widen(tool.name), preferredUid);

  g_toolsJobActive.store(true);
  g_toolsJobSerial.fetch_add(1);
  toolsArmLaunchGuard();
  std::vector<std::string> extra = {"--request", pet::toolRequestJson(req)};
  if (!tool.source.empty()) {
    extra.push_back("--source");
    extra.push_back(tool.source);
  }
  g_toolsProgress.store(0.0);
  std::string error;
  if (!g_toolHost.start(tool, extra, error)) {
    g_toolsJobActive.store(false);
    setToolsStatus("не удалось запустить: " + error);
    return;
  }
  g_toolsLastRunId = tool.id;
  setToolsStatus(tool.name + ": запущен");
  toolsPollAsync();
}

inline void toolsCancelAsync() {
  if (g_toolHost.cancel()) {
    g_toolsProgress.store(0.0);
    setToolsStatus("отменено");
  } else {
    setToolsStatus("нечего отменять");
  }
}

// --- живые параметры -------------------------------------------------------
inline bool g_toolsRerunPending = false;
inline std::chrono::steady_clock::time_point g_toolsRerunDue;

inline unsigned long long g_toolsRerunSerial = 0;

inline void toolsParamsChanged(const std::string& what) {
  if (const pet::ToolManifest* tool = tools_detail::selectedTool()) {
    if (g_toolsLastRunId == tool->id) {
      // Пока модуль считает, изменение параметра НЕ ставится в очередь на
      // перезапуск: раньше отложенный пересчёт, если 350 мс истекали уже
      // после конца задания, сам запускал модуль заново сразу после
      // завершения (полная сегментация ещё раз, риск нехватки памяти).
      if (toolsJobBusy()) {
        g_toolsRerunPending = false;
        setToolsStatus(what + " — применится при следующем «Запустить»");
        return;
      }
      // Модуль может отключить автопересчёт (autorun = false): параметры применяются к уже
      // готовым маскам или требуют полной сегментации TotalSegmentator.
      // Автоматический полный перезапуск после завершения здесь не нужен и
      // опасен по памяти — пересчёт только по явному «Запустить».
      if (!tool->autorun) {
        g_toolsRerunPending = false;
        setToolsStatus(what + " — нажмите «Запустить» для пересчёта");
        return;
      }
      g_toolsRerunPending = true;
      g_toolsRerunSerial = g_toolsJobSerial.load();
      g_toolsRerunDue = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
      setToolsStatus("пересчёт: " + what);
      return;
    }
    setToolsStatus(what + " — нажмите «Запустить»");
  }
}

inline void toolsTickLive() {
  if (!g_toolsRerunPending) return;
  if (std::chrono::steady_clock::now() < g_toolsRerunDue) return;
  g_toolsRerunPending = false;
  if (toolsJobBusy()) return;
  // Пересчёт относится только к тому заданию, после которого меняли параметр.
  if (g_toolsRerunSerial != g_toolsJobSerial.load()) return;
  toolsRunAsync(false);
}

inline bool toolsAdjustParam(int paramIndex, int steps) {
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  if (tool == nullptr) return false;
  if (paramIndex < 0 || paramIndex >= static_cast<int>(tool->params.size())) return false;
  pet::ToolParam& param = g_toolsPanel.tools[static_cast<std::size_t>(g_toolsPanel.selected)]
                              .params[static_cast<std::size_t>(paramIndex)];
  param.adjust(steps);
  g_toolsPanel.selectedParam = paramIndex;
  toolsParamsChanged(param.label + ": " + param.display());
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

inline bool toolsCycleInput(int inputIndex, int steps) {
  const pet::ToolManifest* tool = tools_detail::selectedTool();
  if (tool == nullptr) return false;
  if (inputIndex < 0 || inputIndex >= static_cast<int>(tool->inputs.size())) return false;
  if (g_toolsPanel.inputSeries.size() != tool->inputs.size()) toolsAutoBindInputs();
  if (tool->inputs[static_cast<std::size_t>(inputIndex)].multi && !tool->paradigmOptions.empty()) {
    setToolsStatus("BOLD-серии отмечаются галочками в таблице «серия → парадигма» ниже");
    return true;
  }
  if (tool->inputs[static_cast<std::size_t>(inputIndex)].multi) {
    g_toolsPanel.expandedMultiInput = (g_toolsPanel.expandedMultiInput == inputIndex) ? -1 : inputIndex;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (g_seriesPanel.records.empty()) {
    setToolsStatus("нет серий для роли " + tool->inputs[static_cast<std::size_t>(inputIndex)].role);
    return true;
  }
  const std::string& role = tool->inputs[static_cast<std::size_t>(inputIndex)].role;
  std::vector<int> candidates;
  for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
    if (tools_detail::roleSoftMatch(role, g_seriesPanel.records[i])) {
      candidates.push_back(static_cast<int>(i));
    }
  }
  if (candidates.empty()) {
    for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
      candidates.push_back(static_cast<int>(i));
    }
  }
  int current = g_toolsPanel.inputSeries[static_cast<std::size_t>(inputIndex)];
  int pos = 0;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    if (candidates[i] == current) pos = static_cast<int>(i);
  }
  const int count = static_cast<int>(candidates.size());
  pos = ((pos + steps) % count + count) % count;
  g_toolsPanel.inputSeries[static_cast<std::size_t>(inputIndex)] = candidates[static_cast<std::size_t>(pos)];
  if (!tool->paradigmOptions.empty()) {
    const int t1 = toolsSelectedT1Index();
    for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
      auto& row = toolsParadigmRowFor(static_cast<int>(i));
      if (static_cast<int>(i) == t1) {
        if (row.checked) { row.checked = false; row.autoT1 = true; }
      } else if (row.autoT1) {
        row.autoT1 = false;
        const auto& r = g_seriesPanel.records[i];
        row.checked = (toolsLooksLikeBold(r) || r.sliceCount > 400) &&
                      !(toolsLooksLikeAnatomy(r) && !toolsLooksLikeBold(r));
      }
    }
  }
  const pet::SeriesRecord& rec =
      g_seriesPanel.records[static_cast<std::size_t>(candidates[static_cast<std::size_t>(pos)])];
  setToolsStatus(tools_detail::roleLabel(role) + ": " +
                 (rec.description.empty() ? rec.modality : rec.description));
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

inline int toolsScrollFromThumbDrag(int dragStart, int deltaY, int travel, int maxScroll) {
  if (travel <= 0 || maxScroll <= 0) return std::clamp(dragStart, 0, std::max(0, maxScroll));
  return std::clamp(dragStart + static_cast<int>(std::lround(static_cast<double>(deltaY) * maxScroll / travel)),
                    0, maxScroll);
}

inline int toolsScrollFromTrackClick(int y, int trackTop, int trackH, int maxScroll) {
  if (maxScroll <= 0 || trackH <= 0) return 0;
  const double frac = std::clamp(static_cast<double>(y - trackTop) / static_cast<double>(trackH), 0.0, 1.0);
  return std::clamp(static_cast<int>(std::lround(frac * maxScroll)), 0, maxScroll);
}

inline bool toolsPanelParamScrollDrag(int mouseY) {
  if (!g_toolsPanel.visible || (!g_toolsPanel.draggingParamScroll && !g_toolsPanel.draggingParadigmScroll)) return false;
  if (g_toolsPanel.draggingParadigmScroll) {
    RECT client{};
    GetClientRect(g_state.window, &client);
    toolsPanelGeometry(client.right - client.left, client.bottom - client.top);
    const int trackH = static_cast<int>(g_toolsPanel.paradigmScrollBar.bottom - g_toolsPanel.paradigmScrollBar.top);
    const int thumbH = static_cast<int>(g_toolsPanel.paradigmScrollThumb.bottom - g_toolsPanel.paradigmScrollThumb.top);
    const int travel = std::max(0, trackH - thumbH);
    const int maxScroll = std::max(0, g_toolsPanel.paradigmTotal - g_toolsPanel.paradigmShown);
    const int next = toolsScrollFromThumbDrag(g_toolsPanel.paradigmScrollDragStart,
                                              mouseY - g_toolsPanel.paradigmScrollDragY, travel, maxScroll);
    if (next != g_toolsPanel.paradigmScroll) {
      g_toolsPanel.paradigmScroll = next;
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  RECT client{};
  GetClientRect(g_state.window, &client);
  toolsPanelGeometry(client.right - client.left, client.bottom - client.top);
  const int trackH = static_cast<int>(g_toolsPanel.paramScrollBar.bottom - g_toolsPanel.paramScrollBar.top);
  const int thumbH = static_cast<int>(g_toolsPanel.paramScrollThumb.bottom - g_toolsPanel.paramScrollThumb.top);
  const int travel = std::max(0, trackH - thumbH);
  const int maxScroll = std::max(0, g_toolsPanel.paramTotal - g_toolsPanel.visibleParams);
  if (travel <= 0 || maxScroll <= 0) return true;
  const int deltaY = mouseY - g_toolsPanel.paramScrollDragY;
  const int next = toolsScrollFromThumbDrag(g_toolsPanel.paramScrollDragStart, deltaY, travel, maxScroll);
  if (next != g_toolsPanel.paramScroll) {
    g_toolsPanel.paramScroll = next;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
  }
  return true;
}

inline bool toolsPanelWheel(int x, int y, int delta) {
  if (!g_toolsPanel.visible) return false;
  RECT client{};
  GetClientRect(g_state.window, &client);
  toolsPanelGeometry(client.right - client.left, client.bottom - client.top);
  POINT point{x, y};
  if (PtInRect(&g_toolsPanel.bounds, point) == FALSE) return false;
  const int scrollSteps = delta > 0 ? -1 : 1;
  const bool overInputs =
      (g_toolsPanel.paradigmViewport.bottom > g_toolsPanel.paradigmViewport.top &&
       PtInRect(&g_toolsPanel.paradigmViewport, point) != FALSE) ||
      (g_toolsPanel.paradigmScrollBar.right > g_toolsPanel.paradigmScrollBar.left &&
       PtInRect(&g_toolsPanel.paradigmScrollBar, point) != FALSE);
  const bool inputsOverflow = g_toolsPanel.paradigmTotal > g_toolsPanel.paradigmShown && g_toolsPanel.paradigmShown > 0;
  const bool paramsOverflow = g_toolsPanel.paramTotal > g_toolsPanel.visibleParams && g_toolsPanel.visibleParams > 0;
  auto scrollInputs = [&](int steps) {
    const int maxScroll = std::max(0, g_toolsPanel.paradigmTotal - g_toolsPanel.paradigmShown);
    const int next = std::clamp(g_toolsPanel.paradigmScroll + steps, 0, maxScroll);
    if (next != g_toolsPanel.paradigmScroll) {
      g_toolsPanel.paradigmScroll = next;
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
  };
  auto scrollParams = [&](int steps) {
    const int maxScroll = std::max(0, g_toolsPanel.paramTotal - g_toolsPanel.visibleParams);
    const int next = std::clamp(g_toolsPanel.paramScroll + steps, 0, maxScroll);
    if (next != g_toolsPanel.paramScroll) {
      g_toolsPanel.paramScroll = next;
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
  };
  if (overInputs && inputsOverflow) {
    scrollInputs(scrollSteps);
    return true;
  }
  for (int i = 0; i < g_toolsPanel.visibleInputs; ++i) {
    if (PtInRect(&g_toolsPanel.inputRows[i], point) == FALSE) continue;
    return toolsCycleInput(i, delta > 0 ? 1 : -1);
  }
  const bool overParams =
      (g_toolsPanel.paramsViewport.right > g_toolsPanel.paramsViewport.left &&
       PtInRect(&g_toolsPanel.paramsViewport, point) != FALSE) ||
      (g_toolsPanel.paramsHeader.right > g_toolsPanel.paramsHeader.left &&
       PtInRect(&g_toolsPanel.paramsHeader, point) != FALSE) ||
      (g_toolsPanel.paramScrollBar.right > g_toolsPanel.paramScrollBar.left &&
       PtInRect(&g_toolsPanel.paramScrollBar, point) != FALSE);
  if (overParams && paramsOverflow) {
    scrollParams(scrollSteps);
    return true;
  }
  if (overParams) {
    for (int i = 0; i < g_toolsPanel.visibleParams; ++i) {
      if (PtInRect(&g_toolsPanel.paramRows[i], point) == FALSE) continue;
      const int paramIndex = g_toolsPanel.paramScroll + i;
      g_toolsPanel.selectedParam = paramIndex;
      return toolsAdjustParam(paramIndex, delta > 0 ? 1 : -1);
    }
  }
  if (inputsOverflow != paramsOverflow) {
    if (inputsOverflow) scrollInputs(scrollSteps);
    else scrollParams(scrollSteps);
    return true;
  }
  if (inputsOverflow && paramsOverflow) {
    // Курсор в панели, но не над списком: крутим параметры, если они длиннее.
    scrollParams(scrollSteps);
    return true;
  }
  if (static_cast<int>(g_toolsPanel.tools.size()) > g_toolsPanel.visibleRows) {
    g_toolsPanel.listOffset =
        std::clamp(g_toolsPanel.listOffset + (delta > 0 ? -1 : 1), 0,
                   static_cast<int>(g_toolsPanel.tools.size()) - g_toolsPanel.visibleRows);
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  return true;
}

// Какая кнопка панели «Модули» под точкой (для отклика на нажатие); 0 — никакая.
inline int toolsPanelChromeHit(int x, int y) {
  if (!g_toolsPanel.visible) return 0;
  RECT client{};
  GetClientRect(g_state.window, &client);
  toolsPanelGeometry(client.right - client.left, client.bottom - client.top);
  const POINT point{x, y};
  const auto hit = [&](const RECT& r) {
    return r.right > r.left && PtInRect(&r, point) != FALSE;
  };
  if (hit(g_toolsPanel.installFolderRect)) return 1;
  if (hit(g_toolsPanel.installZipRect)) return 2;
  if (hit(g_toolsPanel.uninstallRect)) return 3;
  if (hit(g_toolsPanel.openResultRect)) return 4;
  if (hit(g_toolsPanel.modulesDirRect)) return 5;
  if (hit(g_toolsPanel.closeRect)) return 6;
  if (hit(g_toolsPanel.installRect)) return 7;
  if (hit(g_toolsPanel.runRect)) return 8;
  if (hit(g_toolsPanel.cancelRect)) return 9;
  return 0;
}

inline bool toolsPanelClick(int x, int y, bool right = false) {
  if (!g_toolsPanel.visible) return false;
  RECT client{};
  GetClientRect(g_state.window, &client);
  toolsPanelGeometry(client.right - client.left, client.bottom - client.top);
  POINT point{x, y};
  if (PtInRect(&g_toolsPanel.bounds, point) == FALSE) return false;
  if (!right && PtInRect(&g_toolsPanel.installFolderRect, point) != FALSE) {
    toolsInstallFromFolderUi();
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.installZipRect, point) != FALSE) {
    toolsInstallFromZipUi();
    return true;
  }
  if (!right && g_toolsPanel.uninstallRect.right > g_toolsPanel.uninstallRect.left &&
      PtInRect(&g_toolsPanel.uninstallRect, point) != FALSE) {
    toolsUninstallSelectedUi();
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.openResultRect, point) != FALSE) {
    openModuleResultDialogUi();
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.modulesDirRect, point) != FALSE) {
    toolsChooseModulesDirUi();
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.closeRect, point) != FALSE) {
    toggleToolsPanel();
    return true;
  }
  if (!right && g_toolsPanel.paradigmScrollBar.right > g_toolsPanel.paradigmScrollBar.left &&
      PtInRect(&g_toolsPanel.paradigmScrollBar, point) != FALSE) {
    const int maxScroll = std::max(0, g_toolsPanel.paradigmTotal - g_toolsPanel.paradigmShown);
    if (maxScroll > 0) {
      if (PtInRect(&g_toolsPanel.paradigmScrollThumb, point) != FALSE) {
        g_toolsPanel.draggingParadigmScroll = true;
        g_toolsPanel.paradigmScrollDragY = y;
        g_toolsPanel.paradigmScrollDragStart = g_toolsPanel.paradigmScroll;
        SetCapture(g_state.window);
      } else {
        const int trackH = std::max(1, static_cast<int>(g_toolsPanel.paradigmScrollBar.bottom - g_toolsPanel.paradigmScrollBar.top));
        g_toolsPanel.paradigmScroll = toolsScrollFromTrackClick(y, g_toolsPanel.paradigmScrollBar.top, trackH, maxScroll);
        InvalidateRect(g_state.window, nullptr, FALSE);
      }
    }
    return true;
  }
  for (const auto& ph : g_toolsPanel.paradigmHits) {
    if (PtInRect(&ph.row, point) == FALSE) continue;
    if (ph.seriesIndex < 0 || ph.seriesIndex >= static_cast<int>(g_seriesPanel.records.size())) return true;
    auto& row = toolsParadigmRowFor(ph.seriesIndex);
    const pet::ToolManifest* tool = tools_detail::selectedTool();
    if (tool == nullptr || tool->paradigmOptions.empty()) return true;
    if (!right && PtInRect(&ph.check, point) != FALSE) {
      row.checked = !row.checked;
      if (row.checked && row.paradigm == "skip") row.paradigm = "auto";
    } else {
      const auto& opts = tool->paradigmOptions;
      if (!right) {
        HMENU menu = CreatePopupMenu();
        for (std::size_t k = 0; k < opts.size(); ++k) {
          const UINT flags = MF_STRING | (opts[k] == row.paradigm ? MF_CHECKED : 0u);
          AppendMenuW(menu, flags, 1000 + k, widen(pet::paradigmLabel(*tool, opts[k])).c_str());
        }
        POINT sp{ph.paradigm.left, ph.paradigm.bottom};
        ClientToScreen(g_state.window, &sp);
        const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, sp.x, sp.y, 0,
                                       g_state.window, nullptr);
        DestroyMenu(menu);
        if (cmd >= 1000 && cmd < 1000 + static_cast<int>(opts.size())) {
          row.paradigm = opts[static_cast<std::size_t>(cmd - 1000)];
          row.userSet = true;
          row.checked = row.paradigm != "skip";
        }
      } else {
        int cur = 0;
        for (std::size_t k = 0; k < opts.size(); ++k) if (opts[k] == row.paradigm) cur = static_cast<int>(k);
        cur = (cur + 1) % static_cast<int>(opts.size());
        row.paradigm = opts[static_cast<std::size_t>(cur)];
        row.userSet = true;
        row.checked = row.paradigm != "skip";
      }
    }
    const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(ph.seriesIndex)];
    setToolsStatus((rec.description.empty() ? rec.modality : rec.description) + " → " +
                   pet::paradigmLabel(*tool, row.paradigm) + (row.checked ? "" : " (не считать)"));
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  for (const auto& ch : g_toolsPanel.multiCheckHits) {
    if (PtInRect(&ch.rect, point) == FALSE) continue;
    if (ch.inputIndex >= 0 && ch.inputIndex < static_cast<int>(g_toolsPanel.inputSeriesMulti.size())) {
      auto& sel = g_toolsPanel.inputSeriesMulti[static_cast<std::size_t>(ch.inputIndex)];
      auto it = std::find(sel.begin(), sel.end(), ch.seriesIndex);
      if (it != sel.end()) {
        if (sel.size() > 1) sel.erase(it);
      } else {
        sel.push_back(ch.seriesIndex);
        std::sort(sel.begin(), sel.end());
      }
      if (!sel.empty() && ch.inputIndex < static_cast<int>(g_toolsPanel.inputSeries.size())) {
        g_toolsPanel.inputSeries[static_cast<std::size_t>(ch.inputIndex)] = sel.front();
      }
      setToolsStatus("Выбрано серий: " + std::to_string(sel.size()));
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  for (int i = 0; i < g_toolsPanel.visibleInputs; ++i) {
    if (PtInRect(&g_toolsPanel.inputRows[i], point) == FALSE) continue;
    toolsCycleInput(i, right ? -1 : 1);
    return true;
  }
  if (!right && g_toolsPanel.paramScrollBar.right > g_toolsPanel.paramScrollBar.left &&
      PtInRect(&g_toolsPanel.paramScrollBar, point) != FALSE) {
    const int maxScroll = std::max(0, g_toolsPanel.paramTotal - g_toolsPanel.visibleParams);
    if (maxScroll > 0) {
      if (PtInRect(&g_toolsPanel.paramScrollThumb, point) != FALSE) {
        g_toolsPanel.draggingParamScroll = true;
        g_toolsPanel.paramScrollDragY = y;
        g_toolsPanel.paramScrollDragStart = g_toolsPanel.paramScroll;
        SetCapture(g_state.window);
      } else {
        const int trackH = std::max(1, static_cast<int>(g_toolsPanel.paramScrollBar.bottom - g_toolsPanel.paramScrollBar.top));
        const double frac = std::clamp(static_cast<double>(y - g_toolsPanel.paramScrollBar.top) /
                                           static_cast<double>(trackH),
                                       0.0, 1.0);
        g_toolsPanel.paramScroll = std::clamp(static_cast<int>(std::lround(frac * maxScroll)), 0, maxScroll);
        InvalidateRect(g_state.window, nullptr, FALSE);
      }
    }
    return true;
  }
  for (int i = 0; i < g_toolsPanel.visibleParams; ++i) {
    if (PtInRect(&g_toolsPanel.paramRows[i], point) == FALSE) continue;
    const int paramIndex = g_toolsPanel.paramScroll + i;
    g_toolsPanel.selectedParam = paramIndex;
    toolsAdjustParam(paramIndex, right ? -1 : 1);
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.runRect, point) != FALSE) {
    toolsRunAsync(true);
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.cancelRect, point) != FALSE) {
    toolsCancelAsync();
    return true;
  }
  if (!right && g_toolsPanel.mrsRect.right > g_toolsPanel.mrsRect.left &&
      PtInRect(&g_toolsPanel.mrsRect, point) != FALSE) {
    toolsStartInstallGitHubAsync(L"nadelaevr/mrs-analysis");
    return true;
  }
  if (!right && PtInRect(&g_toolsPanel.installRect, point) != FALSE) {
    toolsInstallUi();
    return true;
  }
  for (int i = 0; i < g_toolsPanel.visibleRows; ++i) {
    const int idx = g_toolsPanel.listOffset + i;
    if (idx < 0 || idx >= static_cast<int>(g_toolsPanel.tools.size())) break;
    if (PtInRect(&g_toolsPanel.rows[i], point) == FALSE) continue;
    g_toolsPanel.selected = idx;
    g_toolsPanel.selectedParam = 0;
    g_toolsPanel.paramScroll = 0;
    toolsAutoBindInputs();
    toolsPanelGeometry(client.right - client.left, client.bottom - client.top);
    const pet::ToolManifest& picked = g_toolsPanel.tools[static_cast<std::size_t>(idx)];
    setToolsStatus(picked.id + (picked.deps.empty() ? "" : " · " + picked.deps));
    return true;
  }
  return true;
}
