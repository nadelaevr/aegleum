#pragma once
// Отдельная вкладка результатов модуля (аналогично вкладкам «Коррегистрация»
// и «3D»): изолирует наложения карт/масок от основной вкладки «Просмотр»,
// даёт постобработку после сегментации (неразрушающая эрозия, 2D-кисть/ластик
// с Undo, живой пересчёт метрик и отчёта), компактную панель иконок и экспорт
// обновлённого отчёта в PDF.

#include "map_overlay.hpp"
#include "mask_postproc.hpp"
#include "module_result_bundle.hpp"
#include "simple_pdf.hpp"
#include "mrs_view_panel.hpp"
#include "dynpet_view_panel.hpp"
#include "dynpet_voxel_card.hpp"
#include "fmri_view_panel.hpp"

#ifdef _WIN32
#include <commdlg.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

constexpr int kModuleResultBarH = 38;
constexpr int kModuleReportWidth = 420;
constexpr UINT kMsgToolResultReady = WM_APP + 214;

enum ModuleMaskEditTool {
  kMaskToolNone = 0,
  kMaskToolBrush = 1,
  kMaskToolEraser = 2,
};

enum ModuleBarBtnId {
  kModBtnNone = -1,
  kModBtnMap = 0,
  kModBtnActiveMap,
  kModBtnSideBySide,
  kModBtnPalette,
  kModBtnThrLowIcon,
  kModBtnThrLowMinus,
  kModBtnThrLowVal,
  kModBtnThrLowPlus,
  kModBtnThrHighIcon,
  kModBtnThrHighMinus,
  kModBtnThrHighVal,
  kModBtnThrHighPlus,
  kModBtnMapOpacityIcon,
  kModBtnMapOpacitySlider,
  kModBtnMasks,
  kModBtnMaskOpacityIcon,
  kModBtnMaskOpacitySlider,
  kModBtnFill,
  kModBtnErodeIcon,
  kModBtnErodeMinus,
  kModBtnErodeVal,
  kModBtnErodePlus,
  kModBtnBrush,
  kModBtnEraser,
  kModBtnActiveMask,
  kModBtnRadiusMinus,
  kModBtnRadiusVal,
  kModBtnRadiusPlus,
  kModBtnUndo,
  kModBtnReport,
  kModBtnSaveBundle,
  kModBtnExportPdf,
  kModBtnOpenReport,
  kModBtnPanelExportPdf,
  kModBtnPanelOpenReport,
  kModBtnPane0Layer,
  kModBtnPane1Layer,
};

struct ModuleScalar {
  std::string label;
  double value = 0.0;
  std::string unit;
};

struct ModuleTable {
  std::string label;
  std::string path;
  std::vector<std::string> headers;
  std::vector<std::vector<std::string>> rows;
};

struct ModuleResultTab {
  std::wstring tabId;
  std::wstring title;
  std::string toolId;
  std::string preferredSeriesUid;
  std::string baseSeriesFolder;

  std::vector<MapOverlayState> maps;
  int activeMapIndex = 0;
  bool sideBySide = false;
  int paneMapIndex[2] = {0, 1};
  std::vector<MapOverlayState> masks;
  bool hasReportContent = false;

  // Постобработка и правка масок (параллельно masks[]).
  std::vector<std::vector<std::uint8_t>> rawMasks;
  std::vector<std::vector<std::uint8_t>> activeMasks;
  std::vector<pet::MaskLiveStats> liveMaskStats;
  std::vector<ModuleScalar> originalScalars;

  int erosionVoxels = 0;         // 0..8 вокселей (неразрушающая 2D-эрозия)
  bool postProcModified = false; // пользователь менял эрозию или правил маску
  bool masksManuallyEdited = false;
  double intensityScale = 1.0;
  double intensityOffset = 0.0;
  std::string intensityUnit;

  int editTool = kMaskToolNone;
  int activeMaskIndex = 0;
  int brushRadius = 4;           // 1..20 пикс. маски
  bool painting = false;
  int paintFixedAxis = 2;
  POINT lastPaintPos{0, 0};
  pet::MaskStrokeBuilder currentStroke;
  std::vector<pet::MaskUndoEntry> undoStack;  // до 30 штрихов
  int editRevision = 0;
  int reportSyncedRevision = 0;  // ревизия editRevision, с которой синхронизирован HTML-отчёт

  int hoverBtn = kModBtnNone;
  POINT cursorPos{0, 0};
  bool cursorInViewport = false;

  std::vector<ModuleScalar> scalars;
  std::vector<ModuleTable> tables;
  std::vector<std::pair<double, double>> curve;
  std::wstring curveLabel;
  std::string reportPath;
  std::string pdfPath;

  std::wstring patientName;
  std::wstring studyDate;
  std::wstring seriesDescription;

  bool showMap = true;
  bool showMasks = true;
  bool maskFill = true;
  double maskOpacity = 0.85;
  int draggingOpacityTarget = 0;  // 0 = нет, 1 = карта, 2 = маски
  bool showReportPanel = true;
  int reportScroll = 0;
  int reportMaxScroll = 0;
  int reportHoverX = -1;
  int reportHoverY = -1;
  struct ReportHoverRow {
    RECT rect{0, 0, 0, 0};
    std::wstring tip;
  };
  std::vector<ReportHoverRow> reportHoverRows;
  std::wstring statusMsg;

  RECT btnMap{};
  RECT btnActiveMap{};
  RECT btnSideBySide{};
  RECT btnPalette{};
  RECT paneLayerChip[2]{};
  RECT btnThrLowIcon{};
  RECT btnThrLowMinus{};
  RECT btnThrLowVal{};
  RECT btnThrLowPlus{};
  RECT btnThrHighIcon{};
  RECT btnThrHighMinus{};
  RECT btnThrHighVal{};
  RECT btnThrHighPlus{};
  RECT btnMapOpacityIcon{};
  RECT mapOpacitySlider{};
  RECT btnMasks{};
  RECT btnFill{};
  RECT btnMaskOpacityIcon{};
  RECT maskOpacitySlider{};
  RECT btnErodeIcon{};
  RECT btnErodeMinus{};
  RECT btnErodeVal{};
  RECT btnErodePlus{};
  RECT btnBrush{};
  RECT btnEraser{};
  RECT btnActiveMask{};
  RECT btnRadiusMinus{};
  RECT btnRadiusVal{};
  RECT btnRadiusPlus{};
  RECT btnUndo{};
  RECT btnSaveBundle{};
  RECT btnReport{};
  RECT btnOpenReport{};
  RECT btnExportPdf{};
  RECT panelExportPdf{};
  RECT panelOpenReport{};
  RECT reportArea{};
  mrs_ui::MrsViewState mrsView;
  dynpet_ui::DynPetViewState dynPetView;
  fmri_ui::FmriViewState fmriView;
};

inline std::map<std::wstring, ModuleResultTab> g_moduleResults;

inline bool isModuleResultTabId(const std::wstring& id) {
  return id.rfind(L"mod:", 0) == 0;
}

inline ModuleResultTab* activeModuleResultTab() {
  ensureWorkspaceInit();
  if (g_activeTab < 0 || g_activeTab >= static_cast<int>(g_tabs.size())) return nullptr;
  const std::wstring& id = g_tabs[static_cast<std::size_t>(g_activeTab)].id;
  if (!isModuleResultTabId(id)) return nullptr;
  auto it = g_moduleResults.find(id);
  if (it == g_moduleResults.end()) return nullptr;
  return &it->second;
}

inline bool isModuleResultTabActive() {
  return activeModuleResultTab() != nullptr;
}

inline int tabDefaultSecondaryMapIndex(const ModuleResultTab& tab, int primaryIdx) {
  const int n = static_cast<int>(tab.maps.size());
  if (n <= 1) return 0;
  // Предпочитаем слой «ПЭТ (обраб.)» (или любой слой с «ПЭТ» / «PET» в названии), иначе следующий.
  auto hasSub = [](const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
  };
  for (int i = 0; i < n; ++i) {
    if (i == primaryIdx) continue;
    const std::string& lbl = tab.maps[static_cast<std::size_t>(i)].label;
    if (hasSub(lbl, "обраб") || hasSub(lbl, "preproc")) return i;
  }
  for (int i = 0; i < n; ++i) {
    if (i == primaryIdx) continue;
    const std::string& lbl = tab.maps[static_cast<std::size_t>(i)].label;
    if (hasSub(lbl, "ПЭТ") || hasSub(lbl, "PET")) return i;
  }
  return (primaryIdx + 1) % n;
}

inline int tabMapIndexForPane(const ModuleResultTab& tab, int pane) {
  if (tab.maps.empty()) return -1;
  const int n = static_cast<int>(tab.maps.size());
  if (tab.sideBySide && g_layout == 2 && (pane == 0 || pane == 1)) {
    return std::clamp(tab.paneMapIndex[pane], 0, n - 1);
  }
  return std::clamp(tab.activeMapIndex, 0, n - 1);
}

inline MapOverlayState* tabMapForPane(ModuleResultTab& tab, int pane) {
  const int idx = tabMapIndexForPane(tab, pane);
  if (idx < 0 || idx >= static_cast<int>(tab.maps.size())) return nullptr;
  MapOverlayState& m = tab.maps[static_cast<std::size_t>(idx)];
  return m.loaded ? &m : nullptr;
}

inline const MapOverlayState* tabMapForPane(const ModuleResultTab& tab, int pane) {
  const int idx = tabMapIndexForPane(tab, pane);
  if (idx < 0 || idx >= static_cast<int>(tab.maps.size())) return nullptr;
  const MapOverlayState& m = tab.maps[static_cast<std::size_t>(idx)];
  return m.loaded ? &m : nullptr;
}

inline MapOverlayState* tabActiveMap(ModuleResultTab& tab) {
  const int pane = (tab.sideBySide && g_layout == 2 && g_activePane == 1) ? 1 : 0;
  return tabMapForPane(tab, pane);
}

inline const MapOverlayState* tabActiveMap(const ModuleResultTab& tab) {
  const int pane = (tab.sideBySide && g_layout == 2 && g_activePane == 1) ? 1 : 0;
  return tabMapForPane(tab, pane);
}

inline void syncModuleSideBySideView() {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab || !tab->sideBySide || g_layout != 2) return;
  const int src = (g_activePane == 1) ? 1 : 0;
  const int dst = 1 - src;
  storePane(src);
  g_panes[dst].viewMode = g_panes[src].viewMode;
  g_panes[dst].mipMode = g_panes[src].mipMode;
  g_panes[dst].sliceIndex = g_panes[src].sliceIndex;
  g_panes[dst].mprIndex = g_panes[src].mprIndex;
  g_panes[dst].panX = g_panes[src].panX;
  g_panes[dst].panY = g_panes[src].panY;
  g_panes[dst].zoom = g_panes[src].zoom;
  g_panes[dst].layer = -1;
  g_paneDirty[dst] = true;
}

inline void setModuleSideBySide(ModuleResultTab& tab, bool enable) {
  if (tab.maps.size() < 2) enable = false;
  tab.sideBySide = enable;
  if (enable) {
    const int primary = std::clamp(tab.activeMapIndex, 0, static_cast<int>(tab.maps.size()) - 1);
    tab.paneMapIndex[0] = primary;
    if (tab.paneMapIndex[1] < 0 || tab.paneMapIndex[1] >= static_cast<int>(tab.maps.size()) ||
        tab.paneMapIndex[1] == primary) {
      tab.paneMapIndex[1] = tabDefaultSecondaryMapIndex(tab, primary);
    }
    storePane(0);
    g_syncMode = 2;
    setLayout(1, 2);
    g_panes[0].layer = -1;
    g_panes[1] = g_panes[0];
    g_panes[1].layer = -1;
    // Вторая панель делит базовую серию с первой (через g_state при g_activeSeriesPane < 0).
    // Если серия привязана к слоту 0, переводим её в общую g_state.
    if (g_activeSeriesPane == 0 && g_paneSeries[0].loaded) {
      // Оставляем серию в g_state (она уже там, пока pane 0 активен) и чистим флаг слота 0.
      g_paneSeries[0].loaded = false;
      g_paneSeries[0].uid.clear();
      g_paneSeries[0].series = pet::DicomSeries{};
      g_paneSeries[0].volumeVoxels.clear();
      g_activeSeriesPane = -1;
    }
    g_activePane = 0;
    restorePaneView(0);
    tab.showMap = true;
    tab.statusMsg = L"Сравнение рядом: " + widen(tab.maps[static_cast<std::size_t>(tab.paneMapIndex[0])].label) +
                    L"  |  " + widen(tab.maps[static_cast<std::size_t>(tab.paneMapIndex[1])].label);
  } else {
    storePane(g_activePane);
    const int keepPane = (g_activePane == 1) ? 1 : 0;
    tab.activeMapIndex = std::clamp(tab.paneMapIndex[keepPane], 0,
                                    std::max(0, static_cast<int>(tab.maps.size()) - 1));
    if (keepPane != 0) g_panes[0] = g_panes[keepPane];
    g_activePane = 0;
    setLayout(1, 1);
    restorePaneView(0);
    tab.statusMsg = L"Одиночный просмотр";
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

inline MapOverlayState* activeModuleMapOverlay() {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return nullptr;
  return tabActiveMap(*tab);
}

inline int moduleActiveReportWidth(const ModuleResultTab* tab, int width) {
  if (tab && (tab->mrsView.loaded || tab->dynPetView.loaded || tab->fmriView.loaded)) {
    const int target = static_cast<int>(width * 0.45);
    const int maxW = std::max(560, width - 380);
    return std::clamp(target, 560, maxW);
  }
  return kModuleReportWidth;
}

inline bool moduleReportPanelEffectiveVisible(int width) {
  const ModuleResultTab* tab = activeModuleResultTab();
  if (!tab || !tab->showReportPanel) return false;
  return width >= kModuleReportWidth + 280;
}

inline int moduleReportPanelRightInset(int width) {
  const ModuleResultTab* tab = activeModuleResultTab();
  return moduleReportPanelEffectiveVisible(width) ? moduleActiveReportWidth(tab, width) : 0;
}

inline void removeModuleResultTabState(const std::wstring& id) {
  g_moduleResults.erase(id);
}

namespace module_tab_detail {

inline bool readUtf8File(const std::wstring& path, std::string& out) {
  out.clear();
  std::ifstream file(nativePath(path), std::ios::binary | std::ios::ate);
  const auto length = file.tellg();
  if (length <= 0 || length > 8 * 1024 * 1024) return false;
  out.resize(static_cast<std::size_t>(length));
  if (!file.seekg(0).read(out.data(), length)) {
    out.clear();
    return false;
  }
  if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
      static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF) {
    out.erase(0, 3);
  }
  return true;
}

inline std::vector<std::string> splitCsvLine(const std::string& line, char delim) {
  std::vector<std::string> cells;
  std::string cur;
  bool inQuotes = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (c == '"') {
      if (inQuotes && i + 1 < line.size() && line[i + 1] == '"') {
        cur.push_back('"');
        ++i;
      } else {
        inQuotes = !inQuotes;
      }
    } else if (c == delim && !inQuotes) {
      cells.push_back(cur);
      cur.clear();
    } else if (c != '\r') {
      cur.push_back(c);
    }
  }
  cells.push_back(cur);
  for (std::string& cell : cells) {
    while (!cell.empty() && (cell.front() == ' ' || cell.front() == '\t')) cell.erase(cell.begin());
    while (!cell.empty() && (cell.back() == ' ' || cell.back() == '\t')) cell.pop_back();
  }
  return cells;
}

inline bool parseCsvTable(const std::string& path, const std::string& label, ModuleTable& out) {
  out = ModuleTable{};
  out.path = path;
  if (!label.empty()) {
    out.label = label;
  } else {
    const auto fn = widePath(nativePath(widen(path)).filename());
    out.label = narrow(fn);
  }
  std::string text;
  if (!readUtf8File(widen(path), text) || text.empty()) return false;

  std::size_t pos = 0;
  std::string firstLine;
  while (pos < text.size()) {
    const std::size_t nl = text.find('\n', pos);
    std::string row = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
    pos = (nl == std::string::npos) ? text.size() : nl + 1;
    while (!row.empty() && (row.back() == '\r' || row.back() == ' ')) row.pop_back();
    if (!row.empty()) {
      firstLine = row;
      break;
    }
  }
  if (firstLine.empty()) return false;
  const std::size_t commas = static_cast<std::size_t>(std::count(firstLine.begin(), firstLine.end(), ','));
  const std::size_t semis = static_cast<std::size_t>(std::count(firstLine.begin(), firstLine.end(), ';'));
  const char delim = semis > commas ? ';' : ',';

  out.headers = splitCsvLine(firstLine, delim);
  while (pos < text.size() && out.rows.size() < 120) {
    const std::size_t nl = text.find('\n', pos);
    std::string row = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
    pos = (nl == std::string::npos) ? text.size() : nl + 1;
    while (!row.empty() && (row.back() == '\r' || row.back() == ' ')) row.pop_back();
    if (row.empty()) continue;
    out.rows.push_back(splitCsvLine(row, delim));
  }
  return !out.headers.empty();
}

inline bool parseCurveCsv(const std::string& path, std::vector<std::pair<double, double>>& pts) {
  pts.clear();
  std::string text;
  if (!readUtf8File(widen(path), text)) return false;
  std::size_t pos = 0;
  while (pos < text.size() && pts.size() < 2048) {
    const std::size_t nl = text.find('\n', pos);
    std::string row = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
    pos = (nl == std::string::npos) ? text.size() : nl + 1;
    if (!row.empty() && row[0] != '#') {
      for (char& c : row) if (c == ';') c = ',';
      const std::size_t comma = row.find(',');
      if (comma != std::string::npos) {
        try {
          pts.emplace_back(std::stod(row.substr(0, comma)), std::stod(row.substr(comma + 1)));
        } catch (...) {}
      }
    }
  }
  return !pts.empty();
}

inline bool endsWithNoCase(const std::string& s, const char* suffix) {
  const std::size_t n = std::strlen(suffix);
  if (s.size() < n) return false;
  for (std::size_t i = 0; i < n; ++i) {
    const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[s.size() - n + i])));
    const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(suffix[i])));
    if (a != b) return false;
  }
  return true;
}

inline COLORREF bgraToColorref(std::uint32_t bgra) {
  const int r = static_cast<int>((bgra >> 16) & 0xFF);
  const int g = static_cast<int>((bgra >> 8) & 0xFF);
  const int b = static_cast<int>(bgra & 0xFF);
  return RGB(r, g, b);
}

inline std::wstring formatScalarValue(double value, const std::string& unit) {
  wchar_t buf[128];
  if (std::fabs(value) >= 100.0) {
    swprintf(buf, 128, L"%.1f", value);
  } else if (std::fabs(value) >= 10.0) {
    swprintf(buf, 128, L"%.2f", value);
  } else {
    swprintf(buf, 128, L"%.3g", value);
  }
  std::wstring s(buf);
  if (!unit.empty()) {
    s += L" ";
    s += widen(unit);
  }
  return s;
}

inline std::string shortMaskName(const std::string& label, std::size_t idx) {
  if (label.empty()) return "Маска " + std::to_string(idx + 1);
  // Укорачиваем типовые длинные названия для компактных строк отчёта.
  if (label.find("левая") != std::string::npos || label.find("Левая") != std::string::npos) {
    return "Левая";
  }
  if (label.find("правая") != std::string::npos || label.find("Правая") != std::string::npos) {
    return "Правая";
  }
  return label;
}

#ifdef _WIN32
inline bool tryPrintHtmlViaEdge(const std::wstring& htmlPath, const std::wstring& pdfDest) {
  const wchar_t* candidates[] = {
      L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
      L"C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
      L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
      L"C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe",
  };
  std::wstring browser;
  for (const wchar_t* p : candidates) {
    if (GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES) {
      browser = p;
      break;
    }
  }
  if (browser.empty()) return false;

  std::wstring fileUrl = L"file:///";
  for (wchar_t c : htmlPath) {
    if (c == L'\\') fileUrl.push_back(L'/');
    else if (c == L' ') fileUrl += L"%20";
    else fileUrl.push_back(c);
  }

  std::wstring cmd = L"\"" + browser +
                     L"\" --headless --disable-gpu --no-pdf-header-footer \"--print-to-pdf=" +
                     pdfDest + L"\" \"" + fileUrl + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
  cmdBuf.push_back(L'\0');
  if (!CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &si, &pi)) {
    return false;
  }
  const DWORD wait = WaitForSingleObject(pi.hProcess, 15000);
  if (wait == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  WIN32_FILE_ATTRIBUTE_DATA data{};
  return GetFileAttributesExW(pdfDest.c_str(), GetFileExInfoStandard, &data) &&
         (data.nFileSizeHigh > 0 || data.nFileSizeLow > 256);
}

#endif

// Запасной и live-рендер структурированного отчёта в лист A4 (150 DPI, 1240×1754)
// через Win32 GDI с полной поддержкой кириллицы + упаковка в PDF 1.4.
inline bool renderFallbackReportPdf(const ModuleResultTab& tab, const std::wstring& pdfDest,
                                    std::string& error) {
  constexpr int kW = 1240;
  constexpr int kH = 1754;
  HDC memDc = CreateCompatibleDC(nullptr);
  if (!memDc) {
    error = "CreateCompatibleDC failed";
    return false;
  }
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = kW;
  bmi.bmiHeader.biHeight = -kH;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!bmp || !bits) {
    if (bmp) DeleteObject(bmp);
    DeleteDC(memDc);
    error = "CreateDIBSection failed";
    return false;
  }
  HGDIOBJ oldBmp = SelectObject(memDc, bmp);

  RECT full{0, 0, kW, kH};
  HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
  FillRect(memDc, &full, white);
  DeleteObject(white);

  HFONT fTitle = CreateFontW(-34, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fSec = CreateFontW(-24, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fBody = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fSmall = CreateFontW(-17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

  SetBkMode(memDc, TRANSPARENT);
  int y = 56;
  const int left = 64;
  const int right = kW - 64;

  HGDIOBJ oldFont = SelectObject(memDc, fTitle);
  SetTextColor(memDc, RGB(22, 38, 64));
  RECT rTitle{left, y, right, y + 48};
  DrawTextW(memDc, tab.title.c_str(), -1, &rTitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  y += 52;

  SelectObject(memDc, fBody);
  SetTextColor(memDc, RGB(80, 92, 110));
  std::wstring metaLine;
  if (!tab.patientName.empty()) metaLine += L"Пациент: " + tab.patientName + L"   ";
  if (!tab.studyDate.empty()) metaLine += L"Дата: " + tab.studyDate + L"   ";
  if (!tab.seriesDescription.empty()) metaLine += L"Серия: " + tab.seriesDescription;
  if (!metaLine.empty()) {
    RECT rMeta{left, y, right, y + 32};
    DrawTextW(memDc, metaLine.c_str(), -1, &rMeta, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += 34;
  }

  if (tab.postProcModified) {
    SetTextColor(memDc, RGB(34, 96, 184));
    std::wstring ppLine = L"Постобработка во вьюере: эрозия " + std::to_wstring(tab.erosionVoxels) + L" вокс.";
    if (tab.masksManuallyEdited) ppLine += L" · маски отредактированы вручную";
    RECT rPp{left, y, right, y + 30};
    DrawTextW(memDc, ppLine.c_str(), -1, &rPp, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    y += 34;
  }

  HBRUSH accent = CreateSolidBrush(RGB(44, 112, 210));
  RECT bar{left, y, right, y + 3};
  FillRect(memDc, &bar, accent);
  DeleteObject(accent);
  y += 24;

  if (!tab.scalars.empty()) {
    SelectObject(memDc, fSec);
    SetTextColor(memDc, RGB(28, 44, 72));
    RECT rs{left, y, right, y + 34};
    DrawTextW(memDc, tab.postProcModified ? L"Ключевые показатели (пересчитано)" : L"Ключевые показатели",
              -1, &rs, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    y += 42;

    SelectObject(memDc, fBody);
    for (std::size_t i = 0; i < tab.scalars.size() && y < kH - 120; ++i) {
      const ModuleScalar& sc = tab.scalars[i];
      RECT rowR{left, y, right, y + 34};
      if ((i & 1) == 0) {
        HBRUSH stripe = CreateSolidBrush(RGB(244, 247, 252));
        FillRect(memDc, &rowR, stripe);
        DeleteObject(stripe);
      }
      SetTextColor(memDc, RGB(45, 55, 72));
      RECT kR{left + 12, y, left + 720, y + 34};
      DrawTextW(memDc, widen(sc.label).c_str(), -1, &kR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      SetTextColor(memDc, RGB(18, 32, 56));
      RECT vR{left + 720, y, right - 12, y + 34};
      const std::wstring valStr = formatScalarValue(sc.value, sc.unit);
      DrawTextW(memDc, valStr.c_str(), -1, &vR, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      y += 36;
    }
    y += 18;
  }

  if (!tab.masks.empty() && y < kH - 140) {
    SelectObject(memDc, fSec);
    SetTextColor(memDc, RGB(28, 44, 72));
    RECT rs{left, y, right, y + 34};
    DrawTextW(memDc, L"Сегментированные области", -1, &rs, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    y += 42;
    SelectObject(memDc, fBody);
    for (std::size_t i = 0; i < tab.masks.size(); ++i) {
      if (y > kH - 100) break;
      const MapOverlayState& m = tab.masks[i];
      HBRUSH sw = CreateSolidBrush(bgraToColorref(m.contourBgra));
      RECT swR{left + 8, y + 8, left + 26, y + 26};
      FillRect(memDc, &swR, sw);
      DeleteObject(sw);
      SetTextColor(memDc, RGB(35, 45, 62));
      wchar_t line[320];
      if (i < tab.liveMaskStats.size() && tab.liveMaskStats[i].hasIntensity) {
        const pet::MaskLiveStats& st = tab.liveMaskStats[i];
        const std::wstring u = tab.intensityUnit.empty() ? L"" : (L" " + widen(tab.intensityUnit));
        swprintf(line, 320,
                 L"%ls — %.1f см³ (исх. %.1f см³) · медиана %.2f%ls · среднее %.2f ± %.2f%ls (%zu вокс.)",
                 widen(m.label).c_str(), st.activeVolumeCm3, st.rawVolumeCm3,
                 st.median, u.c_str(), st.mean, st.sd, u.c_str(), st.activeVoxels);
      } else {
        swprintf(line, 320, L"%ls — %.1f см³ (%zu вокселей)",
                 widen(m.label).c_str(), m.aboveCm3, m.above);
      }
      RECT tR{left + 40, y, right, y + 34};
      DrawTextW(memDc, line, -1, &tR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      y += 36;
    }
    y += 18;
  }

  for (const ModuleTable& tbl : tab.tables) {
    if (y > kH - 180) break;
    SelectObject(memDc, fSec);
    SetTextColor(memDc, RGB(28, 44, 72));
    RECT rs{left, y, right, y + 34};
    DrawTextW(memDc, widen(tbl.label).c_str(), -1, &rs, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += 40;

    const int cols = std::max(1, static_cast<int>(std::min<std::size_t>(tbl.headers.size(), 8)));
    const int colW = (right - left) / cols;

    RECT hdrR{left, y, right, y + 30};
    HBRUSH hdrB = CreateSolidBrush(RGB(228, 236, 248));
    FillRect(memDc, &hdrR, hdrB);
    DeleteObject(hdrB);
    SelectObject(memDc, fSmall);
    SetTextColor(memDc, RGB(22, 38, 64));
    for (int c = 0; c < cols; ++c) {
      RECT cell{left + c * colW + 6, y, left + (c + 1) * colW - 6, y + 30};
      DrawTextW(memDc, widen(tbl.headers[static_cast<std::size_t>(c)]).c_str(), -1, &cell,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    y += 32;

    SetTextColor(memDc, RGB(40, 48, 60));
    const std::size_t maxRows = std::min<std::size_t>(tbl.rows.size(), 28);
    for (std::size_t r = 0; r < maxRows && y < kH - 80; ++r) {
      if ((r & 1) == 1) {
        RECT rr{left, y, right, y + 26};
        HBRUSH rb = CreateSolidBrush(RGB(248, 250, 253));
        FillRect(memDc, &rr, rb);
        DeleteObject(rb);
      }
      const auto& row = tbl.rows[r];
      for (int c = 0; c < cols && static_cast<std::size_t>(c) < row.size(); ++c) {
        RECT cell{left + c * colW + 6, y, left + (c + 1) * colW - 6, y + 26};
        DrawTextW(memDc, widen(row[static_cast<std::size_t>(c)]).c_str(), -1, &cell,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      }
      y += 28;
    }
    y += 20;
  }

  SelectObject(memDc, oldFont);
  DeleteObject(fTitle);
  DeleteObject(fSec);
  DeleteObject(fBody);
  DeleteObject(fSmall);

  pet::PdfRgbPage page;
  page.width = kW;
  page.height = kH;
  page.rgb.resize(static_cast<std::size_t>(kW) * static_cast<std::size_t>(kH) * 3);
  const auto* src = static_cast<const std::uint8_t*>(bits);
  std::uint8_t* dst = page.rgb.data();
  const std::size_t pxCount = static_cast<std::size_t>(kW) * static_cast<std::size_t>(kH);
  for (std::size_t i = 0; i < pxCount; ++i) {
    dst[i * 3 + 0] = src[i * 4 + 2];  // R
    dst[i * 3 + 1] = src[i * 4 + 1];  // G
    dst[i * 3 + 2] = src[i * 4 + 0];  // B
  }

  SelectObject(memDc, oldBmp);
  DeleteObject(bmp);
  DeleteDC(memDc);

  std::vector<std::uint8_t> pdfBytes;
  if (!pet::buildRgbPagesPdf({page}, pdfBytes, error)) return false;

  std::ofstream out(nativePath(pdfDest), std::ios::binary);
  if (!out.write(reinterpret_cast<const char*>(pdfBytes.data()), pdfBytes.size()).flush()) {
    error = "ошибка записи PDF";
    return false;
  }
  return true;
}

// Векторные иконки 2 px GDI в стиле верхней панели main.cpp.
inline void drawModIcon(HDC dc, const RECT& r, int btnId, COLORREF colour,
                        bool filledMode = true, COLORREF swatchColor = RGB(48, 224, 180)) {
  const int cx = (r.left + r.right) / 2;
  const int cy = (r.top + r.bottom) / 2;
  HPEN pen = CreatePen(PS_SOLID, 2, colour);
  HGDIOBJ oldPen = SelectObject(dc, pen);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));

  switch (btnId) {
    case kModBtnMap: {
      // Тепловая карта (сетка 2×2 с заполненными активными ячейками).
      RoundRect(dc, cx - 8, cy - 8, cx + 9, cy + 9, 3, 3);
      MoveToEx(dc, cx, cy - 8, nullptr); LineTo(dc, cx, cy + 8);
      MoveToEx(dc, cx - 8, cy, nullptr); LineTo(dc, cx + 8, cy);
      HBRUSH b = CreateSolidBrush(colour);
      RECT c1{cx + 1, cy - 7, cx + 7, cy - 1};
      RECT c2{cx - 7, cy + 1, cx - 1, cy + 7};
      FillRect(dc, &c1, b);
      FillRect(dc, &c2, b);
      DeleteObject(b);
      break;
    }
    case kModBtnActiveMap: {
      // Переключатель карт (два смещённых слоя).
      RoundRect(dc, cx - 8, cy - 8, cx + 3, cy + 3, 3, 3);
      HBRUSH b = CreateSolidBrush(colour);
      RECT front{cx - 2, cy - 2, cx + 8, cy + 8};
      FillRect(dc, &front, b);
      DeleteObject(b);
      break;
    }
    case kModBtnSideBySide: {
      // Сравнение рядом: два синхронных окна (левое и правое).
      RoundRect(dc, cx - 9, cy - 7, cx + 10, cy + 8, 3, 3);
      MoveToEx(dc, cx, cy - 7, nullptr);
      LineTo(dc, cx, cy + 8);
      MoveToEx(dc, cx - 6, cy - 2, nullptr); LineTo(dc, cx - 3, cy - 2);
      MoveToEx(dc, cx - 6, cy + 2, nullptr); LineTo(dc, cx - 3, cy + 2);
      MoveToEx(dc, cx + 3, cy - 2, nullptr); LineTo(dc, cx + 7, cy - 2);
      MoveToEx(dc, cx + 3, cy + 2, nullptr); LineTo(dc, cx + 7, cy + 2);
      break;
    }
    case kModBtnPalette: {
      // Палитра: 3 вертикальных полосы цвета (индекс палитры передаётся через swatchColor).
      const auto pal = static_cast<pet::MapPalette>(
          static_cast<int>(swatchColor) % static_cast<int>(pet::MapPalette::Count));
      const double ts[3] = {0.15, 0.50, 0.88};
      for (int s = 0; s < 3; ++s) {
        const std::uint32_t bgra = pet::sampleMapPaletteBgra(pal, ts[s], 0);
        HBRUSH sb = CreateSolidBrush(RGB((bgra >> 16) & 0xFFu, (bgra >> 8) & 0xFFu, bgra & 0xFFu));
        RECT stripe{cx - 7 + s * 5, cy - 7, cx - 7 + (s + 1) * 5, cy + 8};
        FillRect(dc, &stripe, sb);
        DeleteObject(sb);
      }
      RoundRect(dc, cx - 8, cy - 8, cx + 9, cy + 9, 3, 3);
      break;
    }
    case kModBtnThrLowIcon: {
      // Нижний порог: горизонтальная линия снизу + стрелка вверх.
      MoveToEx(dc, cx - 7, cy + 6, nullptr); LineTo(dc, cx + 7, cy + 6);
      MoveToEx(dc, cx, cy + 3, nullptr); LineTo(dc, cx, cy - 7);
      MoveToEx(dc, cx - 4, cy - 3, nullptr); LineTo(dc, cx, cy - 7); LineTo(dc, cx + 4, cy - 3);
      break;
    }
    case kModBtnThrHighIcon: {
      // Верхний порог: горизонтальная линия сверху + стрелка вниз.
      MoveToEx(dc, cx - 7, cy - 6, nullptr); LineTo(dc, cx + 7, cy - 6);
      MoveToEx(dc, cx, cy - 3, nullptr); LineTo(dc, cx, cy + 7);
      MoveToEx(dc, cx - 4, cy + 3, nullptr); LineTo(dc, cx, cy + 7); LineTo(dc, cx + 4, cy + 3);
      break;
    }
    case kModBtnMapOpacityIcon:
    case kModBtnMaskOpacityIcon: {
      // Прозрачность: скруглённый квадрат 2×2 с чередующимися заполненными клетками (шахматка).
      RoundRect(dc, cx - 7, cy - 7, cx + 8, cy + 8, 3, 3);
      HBRUSH b = CreateSolidBrush(colour);
      RECT q1{cx - 6, cy - 6, cx, cy};
      RECT q2{cx, cy, cx + 7, cy + 7};
      FillRect(dc, &q1, b);
      FillRect(dc, &q2, b);
      DeleteObject(b);
      break;
    }
    case kModBtnMasks: {
      // Слой масок (два перекрывающихся контура областей).
      Ellipse(dc, cx - 9, cy - 6, cx + 3, cy + 6);
      Ellipse(dc, cx - 2, cy - 4, cx + 9, cy + 7);
      break;
    }
    case kModBtnFill: {
      // Заливка + контур vs только контур.
      RoundRect(dc, cx - 8, cy - 8, cx + 9, cy + 9, 4, 4);
      if (filledMode) {
        HBRUSH b = CreateSolidBrush(colour);
        RECT inner{cx - 4, cy - 4, cx + 5, cy + 5};
        FillRect(dc, &inner, b);
        DeleteObject(b);
      }
      break;
    }
    case kModBtnErodeIcon: {
      // Эрозия: внешний контур + стрелки внутрь.
      Rectangle(dc, cx - 4, cy - 4, cx + 5, cy + 5);
      // Левая -> центр
      MoveToEx(dc, cx - 10, cy, nullptr); LineTo(dc, cx - 6, cy);
      MoveToEx(dc, cx - 8, cy - 2, nullptr); LineTo(dc, cx - 6, cy); LineTo(dc, cx - 8, cy + 2);
      // Правая -> центр
      MoveToEx(dc, cx + 10, cy, nullptr); LineTo(dc, cx + 6, cy);
      MoveToEx(dc, cx + 8, cy - 2, nullptr); LineTo(dc, cx + 6, cy); LineTo(dc, cx + 8, cy + 2);
      // Верх -> центр
      MoveToEx(dc, cx, cy - 10, nullptr); LineTo(dc, cx, cy - 6);
      // Низ -> центр
      MoveToEx(dc, cx, cy + 10, nullptr); LineTo(dc, cx, cy + 6);
      break;
    }
    case kModBtnBrush: {
      // 2D-кисть: диагональная ручка + кончик.
      MoveToEx(dc, cx - 5, cy + 6, nullptr);
      LineTo(dc, cx + 6, cy - 7);
      MoveToEx(dc, cx - 2, cy + 7, nullptr);
      LineTo(dc, cx + 8, cy - 5);
      HBRUSH tip = CreateSolidBrush(colour);
      SelectObject(dc, tip);
      Ellipse(dc, cx - 9, cy + 3, cx - 2, cy + 9);
      SelectObject(dc, GetStockObject(NULL_BRUSH));
      DeleteObject(tip);
      break;
    }
    case kModBtnEraser: {
      // Ластик: наклонённый прямоугольник + базовая линия.
      POINT pts[5] = {
          {cx - 8, cy + 2}, {cx + 1, cy - 7}, {cx + 8, cy}, {cx - 1, cy + 7}, {cx - 8, cy + 2}};
      Polyline(dc, pts, 5);
      MoveToEx(dc, cx - 3, cy - 3, nullptr);
      LineTo(dc, cx + 3, cy + 3);
      MoveToEx(dc, cx - 8, cy + 7, nullptr);
      LineTo(dc, cx + 9, cy + 7);
      break;
    }
    case kModBtnActiveMask: {
      // Цветной кружок активной маски с тонким кольцом.
      HBRUSH sw = CreateSolidBrush(swatchColor);
      SelectObject(dc, sw);
      Ellipse(dc, cx - 7, cy - 7, cx + 8, cy + 8);
      SelectObject(dc, GetStockObject(NULL_BRUSH));
      DeleteObject(sw);
      break;
    }
    case kModBtnUndo: {
      // Изогнутая стрелка назад (Undo).
      MoveToEx(dc, cx - 7, cy - 2, nullptr);
      LineTo(dc, cx + 4, cy - 2);
      LineTo(dc, cx + 7, cy + 1);
      LineTo(dc, cx + 7, cy + 5);
      LineTo(dc, cx + 4, cy + 7);
      LineTo(dc, cx - 3, cy + 7);
      MoveToEx(dc, cx - 3, cy - 6, nullptr);
      LineTo(dc, cx - 8, cy - 2);
      LineTo(dc, cx - 3, cy + 2);
      break;
    }
    case kModBtnReport: {
      // Панель отчёта (окно с правой боковой колонкой).
      RoundRect(dc, cx - 8, cy - 7, cx + 9, cy + 8, 3, 3);
      MoveToEx(dc, cx + 2, cy - 7, nullptr);
      LineTo(dc, cx + 2, cy + 7);
      MoveToEx(dc, cx - 5, cy - 3, nullptr); LineTo(dc, cx - 1, cy - 3);
      MoveToEx(dc, cx - 5, cy + 1, nullptr); LineTo(dc, cx - 1, cy + 1);
      break;
    }
    case kModBtnSaveBundle: {
      // Дискета (Сохранить результат модуля): корпус со скошенным углом, шторка сверху, этикетка снизу.
      POINT body[6] = {
          {cx - 8, cy - 8}, {cx + 4, cy - 8}, {cx + 8, cy - 4},
          {cx + 8, cy + 8}, {cx - 8, cy + 8}, {cx - 8, cy - 8}};
      Polyline(dc, body, 6);
      Rectangle(dc, cx - 4, cy - 8, cx + 3, cy - 2);
      Rectangle(dc, cx - 5, cy + 1, cx + 6, cy + 8);
      break;
    }
    case kModBtnExportPdf:
    case kModBtnPanelExportPdf: {
      // Экспорт PDF: лист документа со стрелкой вниз.
      MoveToEx(dc, cx - 7, cy - 8, nullptr);
      LineTo(dc, cx + 2, cy - 8);
      LineTo(dc, cx + 7, cy - 3);
      LineTo(dc, cx + 7, cy + 8);
      LineTo(dc, cx - 7, cy + 8);
      LineTo(dc, cx - 7, cy - 8);
      MoveToEx(dc, cx, cy - 2, nullptr); LineTo(dc, cx, cy + 5);
      MoveToEx(dc, cx - 3, cy + 2, nullptr); LineTo(dc, cx, cy + 5); LineTo(dc, cx + 3, cy + 2);
      break;
    }
    case kModBtnOpenReport:
    case kModBtnPanelOpenReport: {
      // Открыть файл отчёта: квадрат со стрелкой наружу (вверх-вправо).
      MoveToEx(dc, cx + 1, cy - 7, nullptr);
      LineTo(dc, cx - 7, cy - 7);
      LineTo(dc, cx - 7, cy + 7);
      LineTo(dc, cx + 7, cy + 7);
      LineTo(dc, cx + 7, cy - 1);
      MoveToEx(dc, cx - 1, cy + 1, nullptr); LineTo(dc, cx + 8, cy - 8);
      MoveToEx(dc, cx + 3, cy - 8, nullptr); LineTo(dc, cx + 8, cy - 8); LineTo(dc, cx + 8, cy - 3);
      break;
    }
    default:
      break;
  }

  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(pen);
}

inline std::wstring buttonTooltip(const ModuleResultTab& tab, int btnId) {
  switch (btnId) {
    case kModBtnMap:
      return tab.showMap ? L"Карта: вкл (нажмите, чтобы скрыть)" : L"Карта: выкл (нажмите, чтобы показать)";
    case kModBtnActiveMap: {
      const int p = (tab.sideBySide && g_layout == 2 && g_activePane == 1) ? 1 : 0;
      const int idx = tabMapIndexForPane(tab, p);
      const MapOverlayState* m = tabMapForPane(tab, p);
      if (m) {
        return L"Слой " + std::to_wstring(idx + 1) + L"/" +
               std::to_wstring(tab.maps.size()) + L": " + widen(m->label) +
               L" (клик — переключить)";
      }
      return L"Переключить слой";
    }
    case kModBtnSideBySide:
      return tab.sideBySide ? L"Сравнение рядом: вкл (2 синхронных окна · клик — выкл)"
                            : L"Сравнение рядом: открыть 2 синхронных окна (например, ИА и ПЭТ)";
    case kModBtnPane0Layer:
    case kModBtnPane1Layer: {
      const int p = (btnId == kModBtnPane1Layer) ? 1 : 0;
      const MapOverlayState* m = tabMapForPane(tab, p);
      return (p == 0 ? L"Левое окно: " : L"Правое окно: ") +
             (m ? widen(m->label) : L"—") + L" (клик — сменить слой)";
    }
    case kModBtnPalette: {
      const MapOverlayState* m = tabActiveMap(tab);
      const pet::MapPalette pal = m ? m->palette : pet::MapPalette::Hot;
      return std::wstring(L"Палитра: ") + mapPaletteName(pal) + L" (клик — сменить)";
    }
    case kModBtnThrLowIcon:
    case kModBtnThrLowMinus:
    case kModBtnThrLowVal:
    case kModBtnThrLowPlus:
      return L"Нижний порог карты (также Alt+колесо / , . · клик по иконке — сброс)";
    case kModBtnThrHighIcon:
    case kModBtnThrHighMinus:
    case kModBtnThrHighVal:
    case kModBtnThrHighPlus:
      return L"Верхний порог карты (также Shift + , . · клик по иконке — сброс)";
    case kModBtnMapOpacityIcon:
    case kModBtnMapOpacitySlider: {
      const MapOverlayState* m = tabActiveMap(tab);
      const int pct = static_cast<int>(std::lround((m ? m->opacity : 0.78) * 100.0));
      return L"Прозрачность слоя «" + (m ? widen(m->label) : L"карта") + L"»: " +
             std::to_wstring(pct) + L"% (тяните ползунок или колесо · клик по иконке — сброс)";
    }
    case kModBtnMaskOpacityIcon:
    case kModBtnMaskOpacitySlider: {
      const int pct = static_cast<int>(std::lround(tab.maskOpacity * 100.0));
      return L"Прозрачность масок: " + std::to_wstring(pct) +
             L"% (тяните ползунок или колесо · клик по иконке — сброс)";
    }
    case kModBtnMasks:
      return tab.showMasks ? L"Маски: вкл (нажмите, чтобы скрыть)" : L"Маски: выкл (нажмите, чтобы показать)";
    case kModBtnFill:
      return tab.maskFill ? L"Режим маски: заливка + контур (переключить на контур)"
                          : L"Режим маски: только контур (переключить на заливку)";
    case kModBtnErodeIcon:
    case kModBtnErodeMinus:
    case kModBtnErodeVal:
    case kModBtnErodePlus:
      return L"Эрозия маски (" + std::to_wstring(tab.erosionVoxels) +
             L" вокс.) — живой пересчёт метрик без повторной сегментации";
    case kModBtnBrush:
      return L"2D-кисть: добавить к маске (ЛКМ, Esc — выход)";
    case kModBtnEraser:
      return L"Ластик: стереть из маски (ЛКМ, Esc — выход)";
    case kModBtnActiveMask: {
      if (tab.activeMaskIndex >= 0 &&
          tab.activeMaskIndex < static_cast<int>(tab.masks.size())) {
        return L"Активная маска: " +
               widen(tab.masks[static_cast<std::size_t>(tab.activeMaskIndex)].label) +
               L" (клик — переключить)";
      }
      return L"Выбрать активную маску";
    }
    case kModBtnRadiusMinus:
    case kModBtnRadiusVal:
    case kModBtnRadiusPlus:
      return L"Радиус кисти/ластика: " + std::to_wstring(tab.brushRadius) + L" пикс. ([ / ])";
    case kModBtnUndo:
      return tab.undoStack.empty()
                 ? L"Отменить штрих (Ctrl+Z) — нет изменений"
                 : L"Отменить последний штрих (Ctrl+Z, шагов: " +
                       std::to_wstring(tab.undoStack.size()) + L")";
    case kModBtnReport:
      return tab.showReportPanel ? L"Панель отчёта: вкл (скрыть)" : L"Панель отчёта: выкл (показать)";
    case kModBtnSaveBundle:
      return L"Сохранить результат модуля…";
    case kModBtnExportPdf:
    case kModBtnPanelExportPdf:
      return L"Экспортировать отчёт в PDF";
    case kModBtnOpenReport:
    case kModBtnPanelOpenReport:
      return L"Открыть исходный файл отчёта";
    default:
      return L"";
  }
}

}  // namespace module_tab_detail

inline void scheduleModuleReportRecompute(const ModuleResultTab& tab);

// Пересчитывает активные маски (с учётом erosionVoxels) и живые метрики по базовому объёму.
inline void rebuildModuleMasksAndMetrics(ModuleResultTab& tab, bool markModified) {
  if (tab.masks.empty()) return;
  if (tab.rawMasks.size() != tab.masks.size()) {
    tab.rawMasks.resize(tab.masks.size());
    for (std::size_t i = 0; i < tab.masks.size(); ++i) {
      pet::extractBinaryMask(tab.masks[i].volume, tab.masks[i].threshold, tab.rawMasks[i]);
    }
  }
  tab.activeMasks.resize(tab.masks.size());
  tab.liveMaskStats.resize(tab.masks.size());

  // Гарантируем, что базовый объём загружен в g_state.volumeVoxels для подсчёта интенсивностей.
  ensureVolume();
  const pet::VolumeGrid ct = ctGeometry();
  const std::int16_t* basePtr = g_state.volumeVoxels.empty() ? nullptr : g_state.volumeVoxels.data();
  const std::size_t baseCnt = g_state.volumeVoxels.size();

  for (std::size_t i = 0; i < tab.masks.size(); ++i) {
    MapOverlayState& m = tab.masks[i];
    if (!m.loaded || !m.volume.valid()) continue;
    pet::erodeMask2D(tab.rawMasks[i], m.volume.dim[0], m.volume.dim[1], m.volume.dim[2],
                     tab.erosionVoxels, tab.activeMasks[i]);
    pet::applyBinaryMaskToNifti(tab.activeMasks[i], m.volume);
    m.threshold = 0.5;
    mapRecountState(m);
    tab.liveMaskStats[i] = pet::computeMaskLiveStats(
        m.volume, tab.rawMasks[i], tab.activeMasks[i], ct, basePtr, baseCnt,
        tab.intensityScale, tab.intensityOffset);
  }

  if (markModified) {
    tab.postProcModified = true;
    ++tab.editRevision;
    // Пересобираем ключевые показатели с актуальными live-значениями.
    std::vector<ModuleScalar> liveScalars;
    const std::string unit = tab.intensityUnit;
    for (std::size_t i = 0; i < tab.masks.size(); ++i) {
      if (i >= tab.liveMaskStats.size()) break;
      const pet::MaskLiveStats& st = tab.liveMaskStats[i];
      const std::string name = module_tab_detail::shortMaskName(tab.masks[i].label, i);
      if (st.hasIntensity) {
        liveScalars.push_back(ModuleScalar{"медиана, " + name, st.median, unit});
        const std::string meanTag =
            tab.erosionVoxels > 0
                ? ("среднее (эр. " + std::to_string(tab.erosionVoxels) + "), " + name)
                : ("среднее, " + name);
        liveScalars.push_back(ModuleScalar{meanTag, st.mean, unit});
        liveScalars.push_back(ModuleScalar{"SD, " + name, st.sd, unit});
      }
      liveScalars.push_back(ModuleScalar{"Объём (исх.), " + name, st.rawVolumeCm3, "см³"});
      if (tab.erosionVoxels > 0) {
        liveScalars.push_back(ModuleScalar{
            "Объём (эр. " + std::to_string(tab.erosionVoxels) + "), " + name,
            st.activeVolumeCm3, "см³"});
      }
    }
    if (!liveScalars.empty()) {
      tab.scalars = std::move(liveScalars);
    }
  }
  if (markModified && tab.postProcModified) {
    scheduleModuleReportRecompute(tab);
  }
}

inline void initModuleMaskPostProc(ModuleResultTab& tab) {
  tab.originalScalars = tab.scalars;
  tab.erosionVoxels = 0;
  tab.postProcModified = false;
  tab.masksManuallyEdited = false;
  tab.editTool = kMaskToolNone;
  tab.activeMaskIndex = 0;
  tab.brushRadius = 4;
  tab.painting = false;
  tab.undoStack.clear();
  tab.editRevision = 0;
  tab.reportSyncedRevision = 0;
  tab.rawMasks.clear();
  tab.activeMasks.clear();
  tab.liveMaskStats.clear();

  if (tab.masks.empty()) return;

  tab.rawMasks.resize(tab.masks.size());
  for (std::size_t i = 0; i < tab.masks.size(); ++i) {
    pet::extractBinaryMask(tab.masks[i].volume, tab.masks[i].threshold, tab.rawMasks[i]);
  }

  // Калибровка шкалы значений базового объёма (PDFF %, HU, NIfTI rescale и т.д.).
  tab.intensityScale = 1.0;
  tab.intensityOffset = 0.0;
  tab.intensityUnit.clear();

  if (g_state.series.modality == "NIfTI" &&
      (g_state.series.rescaleSlope != 1.0 || g_state.series.rescaleIntercept != 0.0)) {
    tab.intensityScale = g_state.series.rescaleSlope;
    tab.intensityOffset = g_state.series.rescaleIntercept;
  } else if (g_state.series.rescaleSlope != 0.0 &&
             (g_state.series.rescaleSlope != 1.0 || g_state.series.rescaleIntercept != 0.0)) {
    tab.intensityScale = g_state.series.rescaleSlope;
    tab.intensityOffset = g_state.series.rescaleIntercept;
  }

  const bool percentScalars = std::any_of(tab.scalars.begin(), tab.scalars.end(),
                                          [](const ModuleScalar& sc) { return sc.unit == "%"; });
  if (percentScalars) {
    tab.intensityUnit = "%";
  } else if (g_state.series.modality == "CT") {
    tab.intensityUnit = "HU";
  } else if (!tab.scalars.empty() && !tab.scalars[0].unit.empty() && tab.scalars[0].unit != "см³") {
    tab.intensityUnit = tab.scalars[0].unit;
  }

  // Пробный расчёт статистик для автоопределения шкалы 0..1000 -> 0..100% на PDFF DICOM.
  ensureVolume();
  const pet::VolumeGrid ct = ctGeometry();
  const std::int16_t* basePtr = g_state.volumeVoxels.empty() ? nullptr : g_state.volumeVoxels.data();
  const std::size_t baseCnt = g_state.volumeVoxels.size();
  if (percentScalars && basePtr && !tab.rawMasks[0].empty()) {
    const pet::MaskLiveStats probe = pet::computeMaskLiveStats(
        tab.masks[0].volume, tab.rawMasks[0], tab.rawMasks[0], ct, basePtr, baseCnt,
        tab.intensityScale, tab.intensityOffset);
    if (probe.hasIntensity) {
      double refPct = 0.0;
      for (const ModuleScalar& sc : tab.scalars) {
        if (sc.unit == "%" && sc.value > 0.1) {
          refPct = sc.value;
          break;
        }
      }
      if ((refPct > 0.1 && probe.median / refPct > 5.0 && probe.median / refPct < 20.0) ||
          (probe.median > 100.0 && tab.intensityScale == 1.0)) {
        tab.intensityScale *= 0.1;
      }
    }
  }

  rebuildModuleMasksAndMetrics(tab, false);
}


inline bool toolsRecomputeModuleReport(const std::string& toolId,
                                       const std::string& outDir,
                                       const std::vector<std::string>& extraArgs,
                                       std::string& error);

namespace module_report_sync {

struct MaskSnapshot {
  std::string flag;  // "--mask-left" или "--mask-right"
  pet::NiftiVolume rasVol;
};

struct RecomputeJob {
  std::string toolId;
  std::string outDir;
  int erosionVoxels = 0;
  bool masksManuallyEdited = false;
  int revision = 0;
  std::vector<MaskSnapshot> masks;
};

inline std::mutex g_recomputeMutex;
inline std::atomic<int> g_latestRequestedRev{0};
inline std::atomic<int> g_lastCompletedRev{0};
inline std::string g_lastCompletedOutDir;

inline bool containsNoCase(const std::string& hay, const char* needle) {
  std::string h = hay;
  std::string n(needle);
  for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return h.find(n) != std::string::npos;
}

inline bool buildRecomputeJob(const ModuleResultTab& tab, RecomputeJob& job) {
  if (tab.toolId.empty() || tab.reportPath.empty() || tab.masks.empty()) return false;
  std::error_code ec;
  const std::filesystem::path reportP = pet::bundleUtf8ToPath(tab.reportPath);
  const std::filesystem::path outDir = reportP.parent_path();
  if (outDir.empty() || !std::filesystem::is_directory(outDir, ec)) return false;

  job.toolId = tab.toolId;
  job.outDir = pet::bundlePathToUtf8(outDir);
  job.erosionVoxels = tab.erosionVoxels;
  job.masksManuallyEdited = tab.masksManuallyEdited;
  job.revision = tab.editRevision;
  job.masks.clear();

  for (std::size_t i = 0; i < tab.masks.size(); ++i) {
    const MapOverlayState& mk = tab.masks[i];
    if (!mk.loaded) continue;
    std::string flag;
    if (containsNoCase(mk.path, "left") || mk.label.find("лев") != std::string::npos ||
        mk.label.find("Лев") != std::string::npos) {
      flag = "--mask-left";
    } else if (containsNoCase(mk.path, "right") || mk.label.find("прав") != std::string::npos ||
               mk.label.find("Прав") != std::string::npos) {
      flag = "--mask-right";
    } else if (tab.masks.size() == 2) {
      flag = (i == 0) ? "--mask-left" : "--mask-right";
    }
    if (flag.empty()) continue;

    pet::NiftiVolume vol = mk.volume;
    if (i < tab.rawMasks.size() && !tab.rawMasks[i].empty()) {
      pet::applyBinaryMaskToNifti(tab.rawMasks[i], vol);
    }
    pet::niftiAffineRasToLps(vol);  // LPS -> RAS
    job.masks.push_back(MaskSnapshot{flag, std::move(vol)});
  }
  return !job.masks.empty();
}

inline bool executeRecomputeJob(const RecomputeJob& job, std::string& error) {
  std::lock_guard<std::mutex> lock(g_recomputeMutex);
  if (g_lastCompletedOutDir == job.outDir && g_lastCompletedRev.load() >= job.revision &&
      job.revision > 0) {
    return true;
  }
  const std::filesystem::path outDir = pet::bundleUtf8ToPath(job.outDir);
  std::vector<std::filesystem::path> tempFiles;
  std::vector<std::string> extraArgs;
  for (std::size_t i = 0; i < job.masks.size(); ++i) {
    const std::filesystem::path tmpP =
        outDir / ("_aegleum_edited_mask_" + std::to_string(i) + ".nii");
    std::string saveErr;
    if (!pet::saveNiftiFile(pet::bundlePathToUtf8(tmpP), job.masks[i].rasVol, saveErr)) {
      for (const auto& p : tempFiles) {
        std::error_code ec;
        std::filesystem::remove(p, ec);
      }
      error = "не удалось сохранить маску: " + saveErr;
      return false;
    }
    tempFiles.push_back(tmpP);
    extraArgs.push_back(job.masks[i].flag);
    extraArgs.push_back(pet::bundlePathToUtf8(tmpP));
  }
  if (job.erosionVoxels > 0) {
    extraArgs.push_back("--erode");
    extraArgs.push_back(std::to_string(job.erosionVoxels));
  }
  if (job.masksManuallyEdited) {
    extraArgs.push_back("--edited");
  }

  const bool ok = toolsRecomputeModuleReport(job.toolId, job.outDir, extraArgs, error);
  for (const auto& p : tempFiles) {
    std::error_code ec;
    std::filesystem::remove(p, ec);
  }
  if (ok) {
    g_lastCompletedOutDir = job.outDir;
    g_lastCompletedRev.store(job.revision);
  }
  return ok;
}

}  // namespace module_report_sync

// Фоновая пересборка HTML-отчёта после правки масок (без блокировки UI).
inline void scheduleModuleReportRecompute(const ModuleResultTab& tab) {
  if (!tab.postProcModified || tab.editRevision <= tab.reportSyncedRevision) return;
  module_report_sync::RecomputeJob job;
  if (!module_report_sync::buildRecomputeJob(tab, job)) return;
  const int rev = job.revision;
  module_report_sync::g_latestRequestedRev.store(rev);
  std::thread([job = std::move(job), rev]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    if (module_report_sync::g_latestRequestedRev.load() != rev) return;
    std::string err;
    module_report_sync::executeRecomputeJob(job, err);
  }).detach();
}

// Синхронно гарантирует, что HTML-отчёт на диске отражает все правки масок.
inline bool syncModuleReportFromEditedMasks(ModuleResultTab& tab) {
  if (!tab.postProcModified || tab.editRevision <= tab.reportSyncedRevision) return true;
  module_report_sync::RecomputeJob job;
  if (!module_report_sync::buildRecomputeJob(tab, job)) return false;
  std::string err;
  const bool ok = module_report_sync::executeRecomputeJob(job, err);
  if (ok) {
    tab.reportSyncedRevision = tab.editRevision;
    tab.statusMsg = L"HTML-отчёт обновлён по изменённым маскам";
  } else if (!err.empty()) {
    tab.statusMsg = L"Отчёт не обновлён: " + widen(err);
  }
  return ok;
}

inline bool exportModuleReportToPdf(ModuleResultTab& tab) {
  wchar_t fileBuf[MAX_PATH] = {0};
  std::wstring defaultName = widen(tab.toolId.empty() ? "module" : tab.toolId) + L"_report.pdf";
  wcsncpy(fileBuf, defaultName.c_str(), MAX_PATH - 1);

  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = g_state.window;
  ofn.lpstrFilter = L"PDF-отчёт (*.pdf)\0*.pdf\0Все файлы (*.*)\0*.*\0";
  ofn.lpstrFile = fileBuf;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = L"pdf";
  ofn.lpstrTitle = L"Экспортировать отчёт модуля в PDF";
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
  if (!GetSaveFileNameW(&ofn)) return false;

  const std::wstring dest(fileBuf);
  bool ok = false;
  std::string err;

  // Если пользователь менял эрозию или правил маски, сначала пересобираем HTML-отчёт
  // по изменённым маскам — тогда печать через Edge даст полноценный обновлённый PDF.
  bool htmlSyncedAfterEdit = false;
  if (tab.postProcModified && !tab.reportPath.empty()) {
    htmlSyncedAfterEdit = syncModuleReportFromEditedMasks(tab);
  }
  if (!tab.postProcModified || htmlSyncedAfterEdit) {
    const auto copyPdf = [&](const std::string& path) {
      std::error_code ec;
      return std::filesystem::copy_file(pet::bundleUtf8ToPath(path), nativePath(dest),
                                         std::filesystem::copy_options::overwrite_existing, ec);
    };
    if (!tab.pdfPath.empty()) {
      ok = copyPdf(tab.pdfPath);
    } else if (!tab.reportPath.empty() && module_tab_detail::endsWithNoCase(tab.reportPath, ".pdf")) {
      ok = copyPdf(tab.reportPath);
    }

    #ifdef _WIN32
    if (!ok && !tab.reportPath.empty() &&
        (module_tab_detail::endsWithNoCase(tab.reportPath, ".html") ||
         module_tab_detail::endsWithNoCase(tab.reportPath, ".htm"))) {
      ok = module_tab_detail::tryPrintHtmlViaEdge(widen(tab.reportPath), dest);
    }
    #endif
  }

  if (!ok) {
    ok = module_tab_detail::renderFallbackReportPdf(tab, dest, err);
  }

  if (ok) {
    tab.statusMsg = L"PDF сохранён: " + widePath(nativePath(dest).filename());
    ShellExecuteW(nullptr, L"open", dest.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  } else {
    tab.statusMsg = L"Ошибка экспорта PDF" + (err.empty() ? L"" : L": " + widen(err));
  }
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  return ok;
}

struct ModulePendingRun {
  bool active = false;
  bool hasAnyResult = false;
  std::string toolId;
  std::wstring title;
  std::string preferredSeriesUid;

  std::vector<MapOverlayState> maps;
  std::vector<MapOverlayState> masks;
  std::vector<ModuleScalar> scalars;
  std::vector<ModuleTable> tables;
  std::vector<std::pair<double, double>> curve;
  std::wstring curveLabel;
  std::string reportPath;
  std::string pdfPath;
  std::string mrsViewPath;
  std::string dynPetViewPath;
  std::string fmriViewPath;
};

inline std::mutex g_modulePendingMutex;
inline ModulePendingRun g_modulePending;

inline void moduleBeginRun(const std::string& toolId, const std::wstring& title,
                           const std::string& preferredSeriesUid) {
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending = ModulePendingRun{};
  g_modulePending.active = true;
  g_modulePending.toolId = toolId;
  g_modulePending.title = title.empty() ? widen(toolId) : title;
  g_modulePending.preferredSeriesUid = preferredSeriesUid;
}

inline bool moduleStageOverlay(const std::string& path, const std::string& label, std::string& error,
                               const std::string& palette = {}, bool hasVmin = false, double vmin = 0.0,
                               bool hasVmax = false, double vmax = 0.0) {
  MapOverlayState loaded;
  if (!mapLoadInto(loaded, path, label, error)) return false;
  if (!palette.empty()) {
    loaded.palette = parseMapPaletteName(palette);
  }
  const double volMin = static_cast<double>(loaded.volume.minValue);
  const double volMax = static_cast<double>(loaded.volume.maxValue);
  bool rangeChanged = false;
  if (hasVmin && std::isfinite(vmin)) {
    loaded.threshold = std::clamp(vmin, volMin, volMax);
    loaded.defaultThreshold = loaded.threshold;
    rangeChanged = true;
  }
  if (hasVmax && std::isfinite(vmax) && vmax > loaded.threshold + 1e-6) {
    loaded.upper = std::clamp(vmax, loaded.threshold + 1e-5, volMax);
    loaded.defaultUpper = loaded.upper;
    rangeChanged = true;
  }
  if (rangeChanged) {
    const double span = (loaded.upper > loaded.threshold ? loaded.upper : volMax) - loaded.threshold;
    if (span > 1e-6) loaded.pixelStep = span / 100.0;
    mapRecountState(loaded);
  }
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.maps.push_back(std::move(loaded));
  g_modulePending.hasAnyResult = true;
  return true;
}

inline bool moduleStageMask(const std::string& path, const std::string& label, std::string& error) {
  int paletteIdx = 0;
  {
    std::lock_guard<std::mutex> lock(g_modulePendingMutex);
    paletteIdx = static_cast<int>(g_modulePending.masks.size());
  }
  MapOverlayState loaded;
  if (!maskLoadInto(loaded, path, label, error, paletteIdx)) return false;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.masks.push_back(std::move(loaded));
  g_modulePending.hasAnyResult = true;
  return true;
}

inline void moduleStageScalar(const std::string& label, double value, const std::string& unit) {
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.scalars.push_back(ModuleScalar{label, value, unit});
  g_modulePending.hasAnyResult = true;
}

inline bool moduleStageTable(const std::string& path, const std::string& label) {
  ModuleTable tbl;
  if (!module_tab_detail::parseCsvTable(path, label, tbl)) return false;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.tables.push_back(std::move(tbl));
  g_modulePending.hasAnyResult = true;
  return true;
}

inline bool moduleStageCurve(const std::string& path, const std::string& label) {
  std::vector<std::pair<double, double>> pts;
  if (!module_tab_detail::parseCurveCsv(path, pts)) return false;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.curve = std::move(pts);
  g_modulePending.curveLabel = widen(label.empty() ? path : label);
  g_modulePending.hasAnyResult = true;
  return true;
}

inline void moduleStageReport(const std::string& path, const std::string& label) {
  (void)label;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  if (module_tab_detail::endsWithNoCase(path, ".pdf")) {
    g_modulePending.pdfPath = path;
    if (g_modulePending.reportPath.empty()) g_modulePending.reportPath = path;
  } else {
    g_modulePending.reportPath = path;
    std::error_code ec;
    const auto p = nativePath(widen(path));
    const std::filesystem::path siblingPdf = std::filesystem::path(p).replace_extension(".pdf");
    if (std::filesystem::is_regular_file(siblingPdf, ec)) {
      g_modulePending.pdfPath = narrow(widePath(siblingPdf));
    }
  }
  g_modulePending.hasAnyResult = true;
}

inline bool moduleStageMrsView(const std::string& path, const std::string& label) {
  (void)label;
  mrs_ui::MrsViewState probe;
  if (!mrs_ui::loadMrsViewJson(path, probe)) return false;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.mrsViewPath = path;
  g_modulePending.hasAnyResult = true;
  return true;
}

inline bool modulePendingHasMrsView() {
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  return !g_modulePending.mrsViewPath.empty();
}

inline void dynPetSyncMasksFromClasses(ModuleResultTab& tab, const std::vector<std::uint8_t>& classes, const pet::NiftiVolume& refVol);
inline void dynPetSyncCursorVoxel(ModuleResultTab& tab, bool force);

inline bool moduleStageDynPetView(const std::string& path, const std::string& label) {
  (void)label;
  dynpet_ui::DynPetViewState probe;
  if (!dynpet_ui::loadDynPetViewJson(path, probe)) return false;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.dynPetViewPath = path;
  g_modulePending.hasAnyResult = true;
  return true;
}

inline bool modulePendingHasDynPetView() {
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  return !g_modulePending.dynPetViewPath.empty();
}

inline void fmriAfterLoad(ModuleResultTab& tab);
inline bool fmriOpenAnatomyIfNeeded(ModuleResultTab& tab, bool loadedPreferred);
inline void fmriFocusPeak(ModuleResultTab& tab);
inline void fmriDrawAtlasUnderlay(HDC dc, ModuleResultTab& tab, int width, int height);
inline void fmriUpdateProbe(ModuleResultTab& tab);
inline bool fmriHandlePanelClick(ModuleResultTab& tab, int x, int y);
inline void fmriSyncOverlays(ModuleResultTab& tab);

inline bool moduleStageFmriView(const std::string& path, const std::string& label) {
  (void)label;
  fmri_ui::FmriViewState probe;
  if (!fmri_ui::loadFmriViewJson(path, probe)) return false;
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  g_modulePending.fmriViewPath = path;
  g_modulePending.hasAnyResult = true;
  return true;
}

inline bool modulePendingHasFmriView() {
  std::lock_guard<std::mutex> lock(g_modulePendingMutex);
  return !g_modulePending.fmriViewPath.empty();
}

inline void moduleCommitPendingToUi() {
  bool shouldNotify = false;
  {
    std::lock_guard<std::mutex> lock(g_modulePendingMutex);
    shouldNotify = g_modulePending.active && g_modulePending.hasAnyResult;
  }
  if (shouldNotify && g_state.window && IsWindow(g_state.window)) {
    PostMessageW(g_state.window, kMsgToolResultReady, 0, 0);
  }
}

inline void applyPendingModuleResults() {
  ModulePendingRun run;
  {
    std::lock_guard<std::mutex> lock(g_modulePendingMutex);
    if (!g_modulePending.active || !g_modulePending.hasAnyResult) return;
    run = std::move(g_modulePending);
    g_modulePending = ModulePendingRun{};
  }

  pet::DicomSeries seriesCopy = g_state.series;
  std::vector<std::int16_t> voxelsCopy = g_state.volumeVoxels;
  const int vw = g_state.volumeWidth;
  const int vh = g_state.volumeHeight;
  const int vd = g_state.volumeDepth;
  const bool memVol = g_state.memoryVolume;
  const float ww = g_state.windowWidth;
  const float wl = g_state.windowLevel;
  const int sliceCount = g_state.sliceCount;
  const int sliceIdx = g_state.sliceIndex;
  const bool hadSeries = !seriesCopy.slices.empty() || memVol || !voxelsCopy.empty();

  const std::wstring tabId = L"mod:" + widen(run.toolId.empty() ? "result" : run.toolId);
  const std::wstring tabTitle = run.title.empty() ? L"Результат модуля" : run.title;

  ModuleResultTab tab;
  tab.tabId = tabId;
  tab.title = tabTitle;
  tab.toolId = run.toolId;
  tab.preferredSeriesUid = run.preferredSeriesUid;
  tab.maps = std::move(run.maps);
  tab.activeMapIndex = 0;
  tab.sideBySide = false;
  tab.paneMapIndex[0] = 0;
  tab.paneMapIndex[1] = tabDefaultSecondaryMapIndex(tab, 0);
  tab.masks = std::move(run.masks);
  tab.scalars = std::move(run.scalars);
  tab.tables = std::move(run.tables);
  tab.curve = std::move(run.curve);
  tab.curveLabel = std::move(run.curveLabel);
  tab.reportPath = std::move(run.reportPath);
  tab.pdfPath = std::move(run.pdfPath);
  tab.showMasks = !tab.masks.empty();
  tab.showMap = !tab.maps.empty() && tab.maps[0].loaded;
  tab.maskFill = true;
  // Скрываем пустую панель отчёта по умолчанию (модуль без метрик и без отчёта).
  if (!run.mrsViewPath.empty()) {
    mrs_ui::loadMrsViewJson(run.mrsViewPath, tab.mrsView);
  }
  if (!run.dynPetViewPath.empty()) {
    dynpet_ui::loadDynPetViewJson(run.dynPetViewPath, tab.dynPetView);
  }
  if (!run.fmriViewPath.empty()) {
    fmri_ui::loadFmriViewJson(run.fmriViewPath, tab.fmriView);
  }
  if (tab.fmriView.loaded) fmriAfterLoad(tab);
  if (tab.fmriView.loaded && !tab.fmriView.engine.view.anatomySeriesUid.empty()) {
    tab.preferredSeriesUid = tab.fmriView.engine.view.anatomySeriesUid;
  }
  if (tab.dynPetView.loaded) {
    if (!tab.dynPetView.anatomySeriesUid.empty()) {
      tab.preferredSeriesUid = tab.dynPetView.anatomySeriesUid;
    }
    if (dynpet_ui::loadLiveVolumes(tab.dynPetView)) {
      const pet::dynpet::RecomputeResult initRes =
          pet::dynpet::recomputeClusters(tab.dynPetView.liveVols, tab.dynPetView.thr);
      if (initRes.ok && tab.dynPetView.liveVols.refVolume()) {
        dynPetSyncMasksFromClasses(tab, initRes.classMask, *tab.dynPetView.liveVols.refVolume());
        tab.showMasks = true;
        tab.showMap = false;
      }
    }
  }
  if (tab.mrsView.loaded) {
    // На вкладке МР-спектроскопии базовый оверлей — цветные 3D-маски вокселей,
    // а не Viridis-карта, чтобы цвета ROI на T1 точно совпадали с графиками V1/V2.
    if (!tab.masks.empty()) {
      tab.showMap = false;
      tab.showMasks = true;
      for (std::size_t i = 0; i < tab.masks.size() && i < tab.mrsView.voxels.size(); ++i) {
        const COLORREF c = tab.mrsView.voxels[i].color;
        const std::uint32_t r = GetRValue(c), g = GetGValue(c), b = GetBValue(c);
        tab.masks[i].contourBgra = (0xFFu << 24) | (r << 16) | (g << 8) | b;
        tab.masks[i].fillBgra    = (0x55u << 24) | (r << 16) | (g << 8) | b;
      }
    }
    if (!tab.mrsView.anatomySeriesUid.empty()) {
      tab.preferredSeriesUid = tab.mrsView.anatomySeriesUid;
    }
  }
  tab.hasReportContent = tab.mrsView.loaded || tab.dynPetView.loaded || tab.fmriView.loaded || !tab.scalars.empty() || !tab.tables.empty() ||
                         !tab.curve.empty() || !tab.reportPath.empty() ||
                         !tab.pdfPath.empty() || !tab.masks.empty();
  tab.showReportPanel = tab.hasReportContent;

  openOrFocusModuleTab(tabId, tabTitle);
  g_seriesPanel.visible = false;
  setLayout(1, 1);

  bool loadedPreferred = false;
  if (!tab.preferredSeriesUid.empty()) {
    for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
      if (g_seriesPanel.records[static_cast<std::size_t>(i)].uid == tab.preferredSeriesUid) {
        applySeriesToPane(i, 0);
        loadedPreferred = true;
        break;
      }
    }
  }
  const std::string wantAnatFolder =
      tab.mrsView.loaded && !tab.mrsView.anatomyFolder.empty()
          ? tab.mrsView.anatomyFolder
          : (tab.dynPetView.loaded && !tab.dynPetView.anatomyFolder.empty()
                 ? tab.dynPetView.anatomyFolder
                 : std::string());
  if (!loadedPreferred && !wantAnatFolder.empty()) {
    auto normPath = [](std::string p) {
      for (char& ch : p) {
        if (ch == '\\') ch = '/';
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      }
      while (p.size() > 1 && p.back() == '/') p.pop_back();
      return p;
    };
    const std::string wantFolder = normPath(wantAnatFolder);
    for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
      const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(i)];
      const std::string fp = !rec.firstPath.empty() ? rec.firstPath : (!rec.files.empty() ? rec.files[0] : "");
      if (fp.empty()) continue;
      std::error_code ec;
      const std::string recDir = normPath(pet::bundlePathToUtf8(pet::bundleUtf8ToPath(fp).parent_path()));
      if (recDir == wantFolder) {
        applySeriesToPane(i, 0);
        loadedPreferred = true;
        break;
      }
    }
  }
  if (tab.fmriView.loaded) loadedPreferred = fmriOpenAnatomyIfNeeded(tab, loadedPreferred);
  if (!loadedPreferred && (tab.mrsView.loaded || tab.dynPetView.loaded || tab.fmriView.loaded)) {
    // Резервный выбор 3D-анатомии (MRI T1/FLAIR/T2 или КТ головы, >=16 срезов, никогда не ПЭТ/SCOUT),
    // чтобы маски DynPET и MRS всегда накладывались на анатомию.
    int bestIdx = -1;
    int bestScore = -1;
    for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
      const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(i)];
      if (rec.sliceCount < 16) continue;
      std::string mod = rec.modality;
      for (char& ch : mod) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      if (mod == "PT" || mod == "NM" || mod == "SR" || mod == "PR" || mod == "SEG") continue;
      std::string d = rec.description;
      for (char& ch : d) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      if (d.find("PROBE") != std::string::npos || d.find("CSI") != std::string::npos ||
          d.find("SPECTRO") != std::string::npos || d.find("LOCALIZER") != std::string::npos ||
          d.find("SCOUT") != std::string::npos || d.find("TOPOGRAM") != std::string::npos) continue;
      int sc = std::min(rec.sliceCount, 300);
      if (mod == "MR") {
        sc += 500;
        if (d.find("FSPGR") != std::string::npos || d.find("MPRAGE") != std::string::npos ||
            d.find("BRAVO") != std::string::npos || d.find("T1") != std::string::npos) sc += 400;
        else if (d.find("FLAIR") != std::string::npos) sc += 250;
        else if (d.find("T2") != std::string::npos) sc += 180;
      } else if (mod == "CT") {
        sc += 350;
        if (d.find("BRAIN") != std::string::npos || d.find("HEAD") != std::string::npos) sc += 120;
      }
      if (sc > bestScore) { bestScore = sc; bestIdx = i; }
    }
    if (bestIdx >= 0) {
      applySeriesToPane(bestIdx, 0);
      loadedPreferred = true;
    }
  }
  if (!loadedPreferred && hadSeries) {
    g_state.series = std::move(seriesCopy);
    g_state.volumeVoxels = std::move(voxelsCopy);
    g_state.volumeWidth = vw;
    g_state.volumeHeight = vh;
    g_state.volumeDepth = vd;
    g_state.memoryVolume = memVol;
    g_state.sliceCount = sliceCount > 0 ? sliceCount : (vd > 0 ? vd : static_cast<int>(g_state.series.slices.size()));
    g_state.sliceIndex = std::clamp(sliceIdx, 0, std::max(g_state.sliceCount - 1, 0));
    g_state.windowWidth = ww;
    g_state.windowLevel = wl;
    g_state.synthetic = false;
    g_activeSeriesPane = -1;
    releaseVolumeTextures(g_state);
    ensureVolume();
    storePane(0);
  }

  g_paneFusion[0] = PaneFusion{};
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;

  tab.patientName = widen(g_state.series.patientName);
  tab.studyDate = widen(g_state.series.studyDate);
  tab.seriesDescription = widen(g_state.series.description.empty() ? g_state.series.studyDescription : g_state.series.description);
  if (tab.preferredSeriesUid.empty()) tab.preferredSeriesUid = g_state.series.seriesInstanceUid;
  if (!g_state.series.slices.empty() && !g_state.series.slices[0].path.empty()) {
    std::error_code ec;
    const std::filesystem::path sp = pet::bundleUtf8ToPath(g_state.series.slices[0].path);
    if (std::filesystem::is_regular_file(sp, ec)) {
      tab.baseSeriesFolder = pet::bundlePathToUtf8(sp.parent_path());
    } else if (std::filesystem::is_directory(sp, ec)) {
      tab.baseSeriesFolder = pet::bundlePathToUtf8(sp);
    }
  }

  const MapOverlayState* focusOverlay = nullptr;
  if (!tab.masks.empty() && tab.masks[0].bbox.valid) {
    focusOverlay = &tab.masks[0];
  } else if (!tab.maps.empty() && tab.maps[0].bbox.valid) {
    focusOverlay = &tab.maps[0];
  }
  if (focusOverlay && g_state.sliceCount > 1) {
    const MapOverlayState& m0 = *focusOverlay;
    const double midIdx[3] = {
        0.5 * (m0.bbox.minI + m0.bbox.maxI),
        0.5 * (m0.bbox.minJ + m0.bbox.maxJ),
        0.5 * (m0.bbox.minK + m0.bbox.maxK),
    };
    double mm[3] = {0.0, 0.0, 0.0};
    for (int c = 0; c < 3; ++c) {
      double v = m0.volume.origin[c];
      for (int a = 0; a < 3; ++a) {
        v += static_cast<double>(m0.volume.direction[a][c]) *
             static_cast<double>(m0.volume.spacing[a]) * midIdx[a];
      }
      mm[c] = v;
    }
    const pet::VolumeGrid ct = ctGeometry();
    if (ct.depth > 0) {
      double ctVox[3] = {0.0, 0.0, 0.0};
      gridCoords(ct, mm, ctVox);
      const int targetSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                         0, std::max(g_state.sliceCount - 1, 0));
      g_state.sliceIndex = targetSlice;
      g_panes[0].sliceIndex = targetSlice;
    }
  }
  if (tab.dynPetView.loaded) {
    g_tool = kToolCursor3d;
    if (tab.dynPetView.hasPeakLps) {
      for (int k = 0; k < 3; ++k) g_cursor3d.mm[k] = tab.dynPetView.peakLps[k];
      g_cursor3d.visible = true;
      const pet::VolumeGrid ct = ctGeometry();
      if (ct.depth > 1) {
        double ctVox[3] = {0.0, 0.0, 0.0};
        gridCoords(ct, tab.dynPetView.peakLps, ctVox);
        const int targetSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                           0, std::max(g_state.sliceCount - 1, 0));
        g_state.sliceIndex = targetSlice;
        g_panes[0].sliceIndex = targetSlice;
      }
      dynPetSyncCursorVoxel(tab, true);
    }
  }

  if (tab.fmriView.loaded) fmriFocusPeak(tab);

  initModuleMaskPostProc(tab);

  if (tab.mrsView.loaded && !tab.mrsView.voxels.empty() && tab.mrsView.voxels[0].hasCenter) {
    const auto& v0 = tab.mrsView.voxels[0];
    for (int k = 0; k < 3; ++k) g_cursor3d.mm[k] = v0.centerLps[k];
    g_cursor3d.visible = true;
    const pet::VolumeGrid ct = ctGeometry();
    if (ct.depth > 1) {
      double ctVox[3] = {0.0, 0.0, 0.0};
      gridCoords(ct, v0.centerLps, ctVox);
      const int targetSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                         0, std::max(g_state.sliceCount - 1, 0));
      g_state.sliceIndex = targetSlice;
      g_panes[0].sliceIndex = targetSlice;
    }
  }

  g_moduleResults[tabId] = std::move(tab);
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}


// Форвард из tools_panel.hpp (определяется позже в этом же TU).
inline bool toolsSelectModuleById(const std::string& moduleId);
inline bool toolsRecomputeModuleReport(const std::string& toolId,
                                       const std::string& outDir,
                                       const std::vector<std::string>& extraArgs,
                                       std::string& error);

inline std::string resolveCurrentBaseSeriesFolder(const ModuleResultTab& tab) {
  if (!tab.baseSeriesFolder.empty()) return tab.baseSeriesFolder;
  const std::string targetUid = !tab.preferredSeriesUid.empty()
                                    ? tab.preferredSeriesUid
                                    : g_state.series.seriesInstanceUid;
  if (!targetUid.empty()) {
    for (const auto& rec : g_seriesPanel.records) {
      if (rec.uid == targetUid) {
        if (!rec.files.empty()) {
          const std::filesystem::path p = pet::bundleUtf8ToPath(rec.files.front());
          if (p.has_parent_path()) return pet::bundlePathToUtf8(p.parent_path());
        }
      }
    }
  }
  if (!g_state.series.slices.empty() && !g_state.series.slices[0].path.empty()) {
    const std::filesystem::path p = pet::bundleUtf8ToPath(g_state.series.slices[0].path);
    if (p.has_parent_path()) return pet::bundlePathToUtf8(p.parent_path());
  }
  return {};
}

inline bool saveModuleResultTabToBundle(ModuleResultTab& tab) {
  BROWSEINFOW binfo{};
  binfo.hwndOwner = g_state.window;
  binfo.lpszTitle = L"Папка для сохранения результата модуля";
  binfo.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST item = SHBrowseForFolderW(&binfo);
  std::wstring chosenDirW;
  if (item) {
    wchar_t dirBuf[MAX_PATH] = {0};
    if (SHGetPathFromIDListW(item, dirBuf)) chosenDirW = dirBuf;
    CoTaskMemFree(item);
  }
  if (chosenDirW.empty()) return false;

  const auto parentDir = nativePath(chosenDirW);
  const std::string folderSlug = pet::makeBundleFolderName(tab.toolId);
  std::filesystem::path bundleDir = parentDir / pet::bundleUtf8ToPath(folderSlug);
  std::error_code ec;
  std::filesystem::create_directories(bundleDir / "files", ec);
  if (ec) {
    tab.statusMsg = L"Ошибка создания папки: " + widen(ec.message());
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return false;
  }

  const int prevSaveSeriesPane = g_activeSeriesPane;
  struct SavePaneSeriesGuard {
    int prev;
    ~SavePaneSeriesGuard() { activatePaneSeries(prev); }
  } savePaneGuard{prevSaveSeriesPane};
  activatePaneSeries(std::clamp(g_activePane, 0, kMaxPanes - 1));

  pet::ModuleResultBundle bundle;
  bundle.moduleId = tab.toolId;
  bundle.moduleName = narrow(tab.title);
  bundle.createdAt = pet::bundleNowIso8601();

  bundle.baseSeries.uid = !tab.preferredSeriesUid.empty()
                              ? tab.preferredSeriesUid
                              : g_state.series.seriesInstanceUid;
  bundle.baseSeries.description = !tab.seriesDescription.empty()
                                      ? narrow(tab.seriesDescription)
                                      : (g_state.series.description.empty()
                                             ? g_state.series.studyDescription
                                             : g_state.series.description);
  bundle.baseSeries.folder = resolveCurrentBaseSeriesFolder(tab);
  bundle.baseSeries.patientName = !tab.patientName.empty() ? narrow(tab.patientName)
                                                           : g_state.series.patientName;
  bundle.baseSeries.studyDate = !tab.studyDate.empty() ? narrow(tab.studyDate)
                                                       : g_state.series.studyDate;

  auto saveVolumeToRasNifti = [](const pet::NiftiVolume& lpsVol,
                                 const std::filesystem::path& destPath,
                                 std::string& err) -> bool {
    pet::NiftiVolume rasVol = lpsVol;
    pet::niftiAffineRasToLps(rasVol);  // LPS -> RAS (инволюция)
    return pet::saveNiftiFile(pet::bundlePathToUtf8(destPath), rasVol, err);
  };

  std::string err;
  if (!g_state.synthetic) {
    const pet::VolumeGrid grid = ctGeometry();
    const std::size_t expected =
        static_cast<std::size_t>(std::max(0, grid.width)) *
        static_cast<std::size_t>(std::max(0, grid.height)) *
        static_cast<std::size_t>(std::max(0, grid.depth));
    if (expected > 0) {
      if (g_state.volumeVoxels.size() != expected) ensureVolume();
      if (g_state.volumeVoxels.size() == expected) {
        pet::NiftiVolume baseVol;
        baseVol.dim[0] = grid.width;
        baseVol.dim[1] = grid.height;
        baseVol.dim[2] = grid.depth;
        baseVol.frames = 1;
        baseVol.spacing[0] = static_cast<float>(grid.spacingX);
        baseVol.spacing[1] = static_cast<float>(grid.spacingY);
        baseVol.spacing[2] = static_cast<float>(grid.spacingZ);
        for (int c = 0; c < 3; ++c) {
          baseVol.origin[c] = static_cast<float>(grid.origin[c]);
          baseVol.direction[0][c] = static_cast<float>(grid.rowDirection[c]);
          baseVol.direction[1][c] = static_cast<float>(grid.columnDirection[c]);
          baseVol.direction[2][c] = static_cast<float>(grid.normalDirection[c]);
        }
        baseVol.values.resize(expected);
        float mn = static_cast<float>(g_state.volumeVoxels[0]);
        float mx = mn;
        for (std::size_t i = 0; i < expected; ++i) {
          const float v = static_cast<float>(g_state.volumeVoxels[i]);
          baseVol.values[i] = v;
          if (v < mn) mn = v;
          if (v > mx) mx = v;
        }
        baseVol.minValue = mn;
        baseVol.maxValue = mx;
        if (mx > mn) {
          const std::filesystem::path baseAnatDest = bundleDir / "files" / "base_anatomy.nii.gz";
          std::string baseErr;
          if (saveVolumeToRasNifti(baseVol, baseAnatDest, baseErr)) {
            bundle.baseSeries.bundledPath = pet::bundlePathToUtf8(baseAnatDest);
            bundle.baseSeries.modality = g_state.series.modality;
            bundle.baseSeries.windowWidth = g_state.windowWidth;
            bundle.baseSeries.windowLevel = g_state.windowLevel;
          }
        }
      }
    }
  }

  for (std::size_t i = 0; i < tab.maps.size(); ++i) {
    const MapOverlayState& m = tab.maps[i];
    if (!m.loaded) continue;
    pet::BundleOverlay bo;
    bo.label = m.label;
    bo.palette = mapPaletteKey(m.palette);
    bo.threshold = m.threshold;
    bo.upper = m.upper;
    bo.defaultThreshold = m.defaultThreshold;
    bo.defaultUpper = m.defaultUpper;
    bo.opacity = std::clamp(m.opacity, 0.05, 1.0);
    bo.visible = m.visible;
    bo.smooth = m.smooth;

    const std::filesystem::path srcP = pet::bundleUtf8ToPath(m.path);
    if (!m.path.empty() && std::filesystem::is_regular_file(srcP, ec)) {
      bo.path = m.path;
    } else {
      const std::filesystem::path destP =
          bundleDir / "files" / ("overlay_" + std::to_string(i) + ".nii");
      if (!saveVolumeToRasNifti(m.volume, destP, err)) {
        tab.statusMsg = L"Ошибка сохранения карты: " + widen(err);
        if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
        return false;
      }
      bo.path = pet::bundlePathToUtf8(destP);
    }
    bundle.overlays.push_back(std::move(bo));
  }

  bundle.activeOverlayIndex = tab.activeMapIndex;
  bundle.compareMode = tab.sideBySide;
  bundle.compareLeftIndex = tab.paneMapIndex[0];
  bundle.compareRightIndex = tab.paneMapIndex[1];
  bundle.showMap = tab.showMap;

  for (std::size_t i = 0; i < tab.masks.size(); ++i) {
    const MapOverlayState& mk = tab.masks[i];
    if (!mk.loaded) continue;
    pet::BundleMask bm;
    bm.label = mk.label;
    bm.contourBgra = mk.contourBgra;
    bm.fillBgra = mk.fillBgra;
    bm.opacity = std::clamp(tab.maskOpacity, 0.05, 1.0);
    bm.visible = mk.visible;
    bm.erosionVoxels = tab.erosionVoxels;
    bm.manuallyEdited = tab.masksManuallyEdited;

    const std::filesystem::path srcP = pet::bundleUtf8ToPath(mk.path);
    const bool needWriteEdited =
        tab.masksManuallyEdited || tab.erosionVoxels > 0 ||
        mk.path.empty() || !std::filesystem::is_regular_file(srcP, ec);
    if (needWriteEdited) {
      const std::filesystem::path activeDest =
          bundleDir / "files" / ("mask_" + std::to_string(i) + ".nii");
      if (!saveVolumeToRasNifti(mk.volume, activeDest, err)) {
        tab.statusMsg = L"Ошибка сохранения маски: " + widen(err);
        if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
        return false;
      }
      bm.path = pet::bundlePathToUtf8(activeDest);

      if (i < tab.rawMasks.size() && !tab.rawMasks[i].empty()) {
        pet::NiftiVolume rawVol = mk.volume;
        pet::applyBinaryMaskToNifti(tab.rawMasks[i], rawVol);
        const std::filesystem::path rawDest =
            bundleDir / "files" / ("mask_" + std::to_string(i) + "_raw.nii");
        if (saveVolumeToRasNifti(rawVol, rawDest, err)) {
          bm.rawPath = pet::bundlePathToUtf8(rawDest);
        }
      }
    } else {
      bm.path = mk.path;
    }
    bundle.masks.push_back(std::move(bm));
  }

  bundle.showMasks = tab.showMasks;
  bundle.maskFill = tab.maskFill;
  bundle.savedErosion = tab.erosionVoxels;
  bundle.postProcModified = tab.postProcModified;
  bundle.masksManuallyEdited = tab.masksManuallyEdited;

  for (const ModuleScalar& sc : tab.scalars) {
    bundle.scalars.push_back(pet::BundleScalar{sc.label, sc.value, sc.unit});
  }
  for (const ModuleScalar& sc : tab.originalScalars) {
    bundle.originalScalars.push_back(pet::BundleScalar{sc.label, sc.value, sc.unit});
  }
  for (const ModuleTable& t : tab.tables) {
    bundle.tables.push_back(pet::BundleTable{t.path, t.label});
  }
  bundle.curve.label = narrow(tab.curveLabel);
  bundle.curve.points = tab.curve;
  if (tab.postProcModified && !tab.reportPath.empty()) {
    syncModuleReportFromEditedMasks(tab);
  }
  bundle.reportHtmlPath = tab.reportPath;
  bundle.pdfPath = tab.pdfPath;
  bundle.showReportPanel = tab.showReportPanel;

  if (tab.fmriView.loaded && !tab.fmriView.jsonPath.empty()) {
    bundle.fmriViewPath = tab.fmriView.jsonPath;
  }
  if (tab.dynPetView.loaded) {
    bundle.dynPetViewPath = tab.dynPetView.jsonPath;
    bundle.dynPetTbr4dPath = tab.dynPetView.volTbr4dPath;
    bundle.dynPetBrainMaskPath = tab.dynPetView.volBrainMaskPath;
    bundle.dynPetThresholds.present = true;
    bundle.dynPetThresholds.tbr = tab.dynPetView.thr.tbrThreshold;
    bundle.dynPetThresholds.sul = tab.dynPetView.thr.sulThreshold;
    bundle.dynPetThresholds.deltaTbr = tab.dynPetView.thr.deltaTbr;
    bundle.dynPetThresholds.minClusterSize = tab.dynPetView.thr.minClusterSize;
    bundle.dynPetThresholds.sigTimeFrom = tab.dynPetView.thr.sigTimeFrom;
    bundle.dynPetThresholds.maskMetric = tab.dynPetView.thr.maskMetric;
    bundle.dynPetThresholds.curveMetric = tab.dynPetView.thr.curveMetric;
    for (int k = 0; k < 3; ++k) {
      bundle.dynPetThresholds.showClassMask[k] = tab.dynPetView.showClassMask[k];
    }
  }
  if (tab.mrsView.loaded) {
    bundle.mrsViewPath = tab.mrsView.jsonPath;
  }

  std::filesystem::path manifestPath;
  if (!pet::saveModuleResultBundle(bundleDir, bundle, manifestPath, err)) {
    tab.statusMsg = L"Ошибка сохранения результата: " + widen(err);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return false;
  }

  tab.statusMsg = L"Результат сохранён: " + widePath(bundleDir.filename());
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

inline void dynPetJumpCursorToLps(const double lps[3]);

inline bool openModuleResultFromBundle(const std::wstring& pathW) {
  pet::ModuleResultBundle bundle;
  std::string err;
  if (!pet::loadModuleResultBundle(nativePath(pathW), bundle, err)) {
    MessageBoxW(g_state.window,
                (L"Не удалось открыть результат модуля:\n" + widen(err)).c_str(),
                L"PET/CT Viewer", MB_OK | MB_ICONWARNING);
    return false;
  }

  const bool moduleInstalled =
      !bundle.moduleId.empty() && toolsSelectModuleById(bundle.moduleId);

  auto findMatchingSeriesIndex = [&]() -> int {
    if (!bundle.baseSeries.uid.empty()) {
      for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
        if (g_seriesPanel.records[static_cast<std::size_t>(i)].uid == bundle.baseSeries.uid) {
          return i;
        }
      }
    }
    if (!bundle.baseSeries.folder.empty()) {
      for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
        const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(i)];
        if (!rec.files.empty()) {
          const std::filesystem::path p = pet::bundleUtf8ToPath(rec.files.front());
          if (p.has_parent_path() &&
              pet::bundlePathToUtf8(p.parent_path()) == bundle.baseSeries.folder) {
            return i;
          }
        }
      }
    }
    if (!bundle.baseSeries.description.empty()) {
      for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
        if (g_seriesPanel.records[static_cast<std::size_t>(i)].description ==
            bundle.baseSeries.description) {
          return i;
        }
      }
    }
    return -1;
  };

  activatePaneSeries(std::clamp(g_activePane, 0, kMaxPanes - 1));
  auto hasReadableSlices = [](const pet::DicomSeries& s, bool memVol,
                              const std::vector<std::int16_t>& vox) -> bool {
    if (memVol && !vox.empty()) return true;
    if (!vox.empty()) {
      std::int16_t mn = vox[0], mx = vox[0];
      for (std::size_t i = 0; i < vox.size(); i += std::max<std::size_t>(1, vox.size() / 4096)) {
        if (vox[i] < mn) mn = vox[i];
        if (vox[i] > mx) mx = vox[i];
      }
      if (mx > mn) return true;
    }
    if (!s.slices.empty() && !s.slices.front().path.empty()) {
      std::error_code ec;
      return std::filesystem::is_regular_file(pet::bundleUtf8ToPath(s.slices.front().path), ec);
    }
    return false;
  };
  bool seriesAlreadyActive =
      !g_state.synthetic &&
      !bundle.baseSeries.uid.empty() &&
      g_state.series.seriesInstanceUid == bundle.baseSeries.uid &&
      hasReadableSlices(g_state.series, g_state.memoryVolume, g_state.volumeVoxels);
  int matchedSeriesIdx = seriesAlreadyActive ? -1 : findMatchingSeriesIndex();
  if (matchedSeriesIdx >= 0 &&
      matchedSeriesIdx < static_cast<int>(g_seriesPanel.records.size())) {
    const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(matchedSeriesIdx)];
    const std::string probe = !rec.files.empty() ? rec.files.front() : rec.firstPath;
    std::error_code ec;
    if (probe.empty() || !std::filesystem::is_regular_file(pet::bundleUtf8ToPath(probe), ec)) {
      matchedSeriesIdx = -1;
    }
  }
  bool usedFallbackMapGrid = false;

  // Priority 2: исходная папка серии на диске.
  if (!seriesAlreadyActive && matchedSeriesIdx < 0 && !bundle.baseSeries.folder.empty()) {
    std::error_code ec;
    const std::filesystem::path folderP = pet::bundleUtf8ToPath(bundle.baseSeries.folder);
    if (std::filesystem::exists(folderP, ec)) {
      const std::wstring folderW = widePath(folderP);
      if (pathLooksLikeNiftiW(folderW)) {
        openNiftiAsSeries(folderW, true);
      } else {
        openSeries(folderW, true, {}, bundle.baseSeries.uid);
      }
      seriesAlreadyActive =
          !g_state.synthetic && !bundle.baseSeries.uid.empty() &&
          g_state.series.seriesInstanceUid == bundle.baseSeries.uid;
      matchedSeriesIdx = seriesAlreadyActive ? -1 : findMatchingSeriesIndex();
    }
  }

  // Priority 3: встроенная анатомия из самого бандла (files/base_anatomy.nii.gz).
  if (!seriesAlreadyActive && matchedSeriesIdx < 0 && !bundle.baseSeries.bundledPath.empty()) {
    std::error_code ec;
    const std::filesystem::path bundledP = pet::bundleUtf8ToPath(bundle.baseSeries.bundledPath);
    if (std::filesystem::is_regular_file(bundledP, ec) &&
        openNiftiAsSeries(widePath(bundledP), true)) {
      if (!bundle.baseSeries.uid.empty()) {
        g_state.series.seriesInstanceUid = bundle.baseSeries.uid;
      }
      if (!bundle.baseSeries.description.empty()) {
        g_state.series.description = bundle.baseSeries.description;
      }
      if (!bundle.baseSeries.patientName.empty()) {
        g_state.series.patientName = bundle.baseSeries.patientName;
      }
      if (!bundle.baseSeries.studyDate.empty()) {
        g_state.series.studyDate = bundle.baseSeries.studyDate;
      }
      if (!bundle.baseSeries.modality.empty()) {
        g_state.series.modality = bundle.baseSeries.modality;
      }
      if (bundle.baseSeries.windowWidth > 1e-6) {
        const double slope =
            std::fabs(g_state.series.rescaleSlope) > 1e-9 ? g_state.series.rescaleSlope : 1.0;
        const double inter = g_state.series.rescaleIntercept;
        g_state.windowWidth =
            static_cast<float>(std::max(1.0, bundle.baseSeries.windowWidth / slope));
        g_state.windowLevel =
            static_cast<float>((bundle.baseSeries.windowLevel - inter) / slope);
      }
      if (g_seriesPanel.selected >= 0 &&
          g_seriesPanel.selected < static_cast<int>(g_seriesPanel.records.size())) {
        auto& rec = g_seriesPanel.records[static_cast<std::size_t>(g_seriesPanel.selected)];
        if (!bundle.baseSeries.uid.empty()) rec.uid = bundle.baseSeries.uid;
        if (!bundle.baseSeries.description.empty()) rec.description = bundle.baseSeries.description;
        if (!bundle.baseSeries.modality.empty()) rec.modality = bundle.baseSeries.modality;
      }
      seriesAlreadyActive = true;
    }
  }

  // Priority 4 (старые бандлы до 1.1.12 без base_anatomy и с удалённой temp-папкой PACS):
  // НИКОГДА не накладываем карты/маски на demo volume — открываем на сетке первой карты/маски.
  if (!seriesAlreadyActive && matchedSeriesIdx < 0) {
    const bool curEmptyOrDemo =
        g_state.synthetic ||
        (g_state.series.slices.empty() && !g_state.memoryVolume && g_state.volumeVoxels.empty());
    const bool patientMismatch =
        !bundle.baseSeries.patientName.empty() && !g_state.series.patientName.empty() &&
        g_state.series.patientName != bundle.baseSeries.patientName;
    if (curEmptyOrDemo || patientMismatch) {
      std::string fallbackPath;
      std::error_code ec;
      for (const pet::BundleOverlay& bo : bundle.overlays) {
        if (!bo.path.empty() && std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bo.path), ec)) {
          fallbackPath = bo.path;
          break;
        }
      }
      if (fallbackPath.empty()) {
        for (const pet::BundleMask& bm : bundle.masks) {
          if (!bm.path.empty() && std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bm.path), ec)) {
            fallbackPath = bm.path;
            break;
          }
        }
      }
      if (!fallbackPath.empty() && openNiftiAsSeries(widePath(pet::bundleUtf8ToPath(fallbackPath)), true)) {
        if (!bundle.baseSeries.patientName.empty()) {
          g_state.series.patientName = bundle.baseSeries.patientName;
        }
        if (!bundle.baseSeries.studyDate.empty()) {
          g_state.series.studyDate = bundle.baseSeries.studyDate;
        }
        seriesAlreadyActive = true;
        usedFallbackMapGrid = true;
      }
    }
  }

  pet::DicomSeries seriesCopy = g_state.series;
  std::vector<std::int16_t> voxelsCopy = g_state.volumeVoxels;
  const int vw = g_state.volumeWidth;
  const int vh = g_state.volumeHeight;
  const int vd = g_state.volumeDepth;
  const bool memVol = g_state.memoryVolume;
  const float ww = g_state.windowWidth;
  const float wl = g_state.windowLevel;
  const int sliceCount = g_state.sliceCount;
  const int sliceIdx = g_state.sliceIndex;
  const bool hadSeries = !seriesCopy.slices.empty() || memVol || !voxelsCopy.empty();

  const std::wstring tabId =
      L"mod:" + widen(bundle.moduleId.empty() ? "result" : bundle.moduleId);
  const std::wstring tabTitle =
      widen(bundle.moduleName.empty()
                ? (bundle.moduleId.empty() ? "Результат модуля" : bundle.moduleId)
                : bundle.moduleName);

  ModuleResultTab tab;
  tab.tabId = tabId;
  tab.title = tabTitle;
  tab.toolId = bundle.moduleId;
  tab.preferredSeriesUid = bundle.baseSeries.uid;
  tab.baseSeriesFolder = bundle.baseSeries.folder;

  for (const pet::BundleOverlay& bo : bundle.overlays) {
    if (bo.path.empty()) continue;
    MapOverlayState m;
    std::string mErr;
    if (!mapLoadInto(m, bo.path, bo.label, mErr)) continue;
    m.palette = parseMapPaletteName(bo.palette);
    m.threshold = bo.threshold;
    m.upper = bo.upper;
    m.defaultThreshold = bo.defaultThreshold;
    m.defaultUpper = bo.defaultUpper;
    m.opacity = std::clamp(bo.opacity > 0.0 ? bo.opacity : 0.78, 0.05, 1.0);
    m.visible = bo.visible;
    m.smooth = bo.smooth;
    const double volMax = static_cast<double>(m.volume.maxValue);
    const double span = (m.upper > m.threshold ? m.upper : volMax) - m.threshold;
    if (span > 1e-6) m.pixelStep = span / 100.0;
    mapRecountState(m);
    tab.maps.push_back(std::move(m));
  }

  const int nMaps = static_cast<int>(tab.maps.size());
  tab.activeMapIndex = nMaps > 0 ? std::clamp(bundle.activeOverlayIndex, 0, nMaps - 1) : 0;
  tab.paneMapIndex[0] = nMaps > 0 ? std::clamp(bundle.compareLeftIndex, 0, nMaps - 1) : 0;
  tab.paneMapIndex[1] = nMaps > 1 ? std::clamp(bundle.compareRightIndex, 0, nMaps - 1)
                                  : tabDefaultSecondaryMapIndex(tab, tab.paneMapIndex[0]);
  tab.showMap = bundle.showMap && nMaps > 0;

  for (std::size_t i = 0; i < bundle.masks.size(); ++i) {
    const pet::BundleMask& bm = bundle.masks[i];
    std::error_code ec;
    const std::string loadPath =
        (!bm.rawPath.empty() && std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bm.rawPath), ec))
            ? bm.rawPath
            : bm.path;
    if (loadPath.empty()) continue;
    MapOverlayState mk;
    std::string mkErr;
    if (!maskLoadInto(mk, loadPath, bm.label, mkErr, static_cast<int>(i))) continue;
    mk.contourBgra = bm.contourBgra;
    mk.fillBgra = bm.fillBgra;
    mk.opacity = std::clamp(bm.opacity > 0.0 ? bm.opacity : 0.85, 0.05, 1.0);
    if (i == 0) tab.maskOpacity = mk.opacity;
    mk.visible = bm.visible;
    tab.masks.push_back(std::move(mk));
  }
  tab.showMasks = bundle.showMasks && !tab.masks.empty();
  tab.maskFill = bundle.maskFill;

  for (const pet::BundleScalar& sc : bundle.scalars) {
    tab.scalars.push_back(ModuleScalar{sc.label, sc.value, sc.unit});
  }
  for (const pet::BundleTable& bt : bundle.tables) {
    if (bt.path.empty()) continue;
    ModuleTable tbl;
    if (module_tab_detail::parseCsvTable(bt.path, bt.label, tbl)) {
      tab.tables.push_back(std::move(tbl));
    }
  }
  tab.curve = bundle.curve.points;
  tab.curveLabel = widen(bundle.curve.label);
  tab.reportPath = bundle.reportHtmlPath;
  tab.pdfPath = bundle.pdfPath;

  if (!bundle.fmriViewPath.empty()) {
    std::error_code fmriEc;
    if (std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bundle.fmriViewPath), fmriEc)) {
      fmri_ui::loadFmriViewJson(bundle.fmriViewPath, tab.fmriView);
      if (tab.fmriView.loaded) fmriAfterLoad(tab);
    }
  }
  if (!bundle.dynPetViewPath.empty()) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bundle.dynPetViewPath), ec)) {
      dynpet_ui::loadDynPetViewJson(bundle.dynPetViewPath, tab.dynPetView);
    }
  }
  if (tab.dynPetView.loaded) {
    std::error_code ec;
    if (!bundle.dynPetTbr4dPath.empty() &&
        std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bundle.dynPetTbr4dPath), ec)) {
      tab.dynPetView.volTbr4dPath = bundle.dynPetTbr4dPath;
    }
    if (!bundle.dynPetBrainMaskPath.empty() &&
        std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bundle.dynPetBrainMaskPath), ec)) {
      tab.dynPetView.volBrainMaskPath = bundle.dynPetBrainMaskPath;
    }
    // Привязываем пути к параметрическим картам из самого бандла (100% автономность).
    auto lowerStr = [](std::string s) {
      for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      return s;
    };
    std::string mTbrmax, mTbrpeak, mSulmax, mSlope;
    for (const auto& mp : tab.maps) {
      const std::string lbl = lowerStr(mp.label);
      if (mTbrmax.empty() && lbl.find("tbrmax") != std::string::npos) mTbrmax = mp.path;
      else if (mTbrpeak.empty() && (lbl.find("tbrpeak") != std::string::npos || lbl.find("peak") != std::string::npos)) mTbrpeak = mp.path;
      else if (mSulmax.empty() && (lbl.find("sulmax") != std::string::npos || lbl.find("sul") != std::string::npos)) mSulmax = mp.path;
      else if (mSlope.empty() && (lbl.find("slope") != std::string::npos || lbl.find("наклон") != std::string::npos)) mSlope = mp.path;
    }
    if (mTbrmax.empty() && tab.maps.size() > 0) mTbrmax = tab.maps[0].path;
    if (mTbrpeak.empty() && tab.maps.size() > 1) mTbrpeak = tab.maps[1].path;
    if (mSulmax.empty() && tab.maps.size() > 2) mSulmax = tab.maps[2].path;
    if (mSlope.empty() && tab.maps.size() > 3) mSlope = tab.maps[3].path;
    if (!mTbrmax.empty()) tab.dynPetView.volTbrmaxPath = mTbrmax;
    if (!mTbrpeak.empty()) tab.dynPetView.volTbrpeakPath = mTbrpeak;
    if (!mSulmax.empty()) tab.dynPetView.volSulmaxPath = mSulmax;
    if (!mSlope.empty()) tab.dynPetView.volSlopePath = mSlope;
    if (!bundle.reportHtmlPath.empty()) tab.dynPetView.htmlReportPath = bundle.reportHtmlPath;

    if (bundle.dynPetThresholds.present) {
      tab.dynPetView.thr.tbrThreshold = bundle.dynPetThresholds.tbr;
      tab.dynPetView.thr.sulThreshold = bundle.dynPetThresholds.sul;
      tab.dynPetView.thr.deltaTbr = bundle.dynPetThresholds.deltaTbr;
      tab.dynPetView.thr.minClusterSize = bundle.dynPetThresholds.minClusterSize;
      tab.dynPetView.thr.sigTimeFrom = bundle.dynPetThresholds.sigTimeFrom;
      tab.dynPetView.thr.maskMetric = bundle.dynPetThresholds.maskMetric;
      tab.dynPetView.thr.curveMetric = bundle.dynPetThresholds.curveMetric;
      for (int k = 0; k < 3; ++k) {
        tab.dynPetView.showClassMask[k] = bundle.dynPetThresholds.showClassMask[k];
      }
    }

    if (dynpet_ui::loadLiveVolumes(tab.dynPetView)) {
      const pet::dynpet::RecomputeResult initRes =
          pet::dynpet::recomputeClusters(tab.dynPetView.liveVols, tab.dynPetView.thr);
      if (initRes.ok && tab.dynPetView.liveVols.refVolume()) {
        dynpet_ui::applyRecomputeResult(tab.dynPetView, initRes);
        dynPetSyncMasksFromClasses(tab, initRes.classMask, *tab.dynPetView.liveVols.refVolume());
        for (std::size_t k = 0; k < 3 && k < tab.masks.size(); ++k) {
          tab.masks[k].visible = tab.dynPetView.showClassMask[k];
        }
        tab.showMasks = bundle.showMasks && !tab.masks.empty();
        tab.showMap = bundle.showMap && nMaps > 0;
      }
    }
  }

  if (!bundle.mrsViewPath.empty()) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(pet::bundleUtf8ToPath(bundle.mrsViewPath), ec)) {
      mrs_ui::loadMrsViewJson(bundle.mrsViewPath, tab.mrsView);
      if (tab.mrsView.loaded && !bundle.reportHtmlPath.empty()) {
        tab.mrsView.htmlReportPath = bundle.reportHtmlPath;
      }
    }
  }

  tab.hasReportContent = tab.dynPetView.loaded || tab.mrsView.loaded ||
                         !tab.scalars.empty() || !tab.tables.empty() ||
                         !tab.curve.empty() || !tab.reportPath.empty() ||
                         !tab.pdfPath.empty() || !tab.masks.empty();
  tab.showReportPanel = bundle.showReportPanel && tab.hasReportContent;

  openOrFocusModuleTab(tabId, tabTitle);
  g_seriesPanel.visible = false;
  setLayout(1, 1);

  if (matchedSeriesIdx >= 0 &&
      matchedSeriesIdx < static_cast<int>(g_seriesPanel.records.size())) {
    applySeriesToPane(matchedSeriesIdx, 0);
  } else if (hadSeries) {
    clearPaneSeries();
    for (int p = 0; p < kMaxPanes; ++p) {
      releaseVolumeTextures(g_paneSeries[p]);
      g_paneSeries[p] = PaneSeries{};
    }
    g_state.cache.clear();
    g_state.series = std::move(seriesCopy);
    g_state.volumeVoxels = std::move(voxelsCopy);
    g_state.volumeWidth = vw;
    g_state.volumeHeight = vh;
    g_state.volumeDepth = vd;
    g_state.memoryVolume = memVol;
    g_state.sliceCount = sliceCount > 0 ? sliceCount
                                        : (vd > 0 ? vd : static_cast<int>(g_state.series.slices.size()));
    g_state.sliceIndex = std::clamp(sliceIdx, 0, std::max(g_state.sliceCount - 1, 0));
    g_state.windowWidth = ww;
    g_state.windowLevel = wl;
    g_state.synthetic = false;
    g_activeSeriesPane = -1;
    releaseVolumeTextures(g_state);
    if (!ensureVolume() && !bundle.baseSeries.bundledPath.empty()) {
      std::error_code ec;
      const std::filesystem::path bundledP = pet::bundleUtf8ToPath(bundle.baseSeries.bundledPath);
      if (std::filesystem::is_regular_file(bundledP, ec) &&
          openNiftiAsSeries(widePath(bundledP), true)) {
        if (!bundle.baseSeries.uid.empty()) g_state.series.seriesInstanceUid = bundle.baseSeries.uid;
        if (!bundle.baseSeries.description.empty()) g_state.series.description = bundle.baseSeries.description;
        if (!bundle.baseSeries.patientName.empty()) g_state.series.patientName = bundle.baseSeries.patientName;
        if (!bundle.baseSeries.studyDate.empty()) g_state.series.studyDate = bundle.baseSeries.studyDate;
        if (!bundle.baseSeries.modality.empty()) g_state.series.modality = bundle.baseSeries.modality;
        if (bundle.baseSeries.windowWidth > 1e-6) {
          const double slope =
              std::fabs(g_state.series.rescaleSlope) > 1e-9 ? g_state.series.rescaleSlope : 1.0;
          const double inter = g_state.series.rescaleIntercept;
          g_state.windowWidth = static_cast<float>(std::max(1.0, bundle.baseSeries.windowWidth / slope));
          g_state.windowLevel = static_cast<float>((bundle.baseSeries.windowLevel - inter) / slope);
        }
        ensureVolume();
      }
    }
    storePane(0);
  }

  g_paneFusion[0] = PaneFusion{};
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;

  tab.patientName = !bundle.baseSeries.patientName.empty()
                        ? widen(bundle.baseSeries.patientName)
                        : widen(g_state.series.patientName);
  tab.studyDate = !bundle.baseSeries.studyDate.empty()
                      ? widen(bundle.baseSeries.studyDate)
                      : widen(g_state.series.studyDate);
  tab.seriesDescription = !bundle.baseSeries.description.empty()
                              ? widen(bundle.baseSeries.description)
                              : widen(g_state.series.studyDescription);

  const MapOverlayState* focusOverlay = nullptr;
  if (!tab.masks.empty() && tab.masks[0].bbox.valid) {
    focusOverlay = &tab.masks[0];
  } else if (!tab.maps.empty() && tab.maps[0].bbox.valid) {
    focusOverlay = &tab.maps[0];
  }
  if (focusOverlay && g_state.sliceCount > 1) {
    const MapOverlayState& m0 = *focusOverlay;
    const double midIdx[3] = {
        0.5 * (m0.bbox.minI + m0.bbox.maxI),
        0.5 * (m0.bbox.minJ + m0.bbox.maxJ),
        0.5 * (m0.bbox.minK + m0.bbox.maxK),
    };
    double mm[3] = {0.0, 0.0, 0.0};
    for (int c = 0; c < 3; ++c) {
      double v = m0.volume.origin[c];
      for (int a = 0; a < 3; ++a) {
        v += static_cast<double>(m0.volume.direction[a][c]) *
             static_cast<double>(m0.volume.spacing[a]) * midIdx[a];
      }
      mm[c] = v;
    }
    const pet::VolumeGrid ct = ctGeometry();
    if (ct.depth > 0) {
      double ctVox[3] = {0.0, 0.0, 0.0};
      gridCoords(ct, mm, ctVox);
      const int targetSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                         0, std::max(g_state.sliceCount - 1, 0));
      g_state.sliceIndex = targetSlice;
      g_panes[0].sliceIndex = targetSlice;
    }
  }

  if (tab.dynPetView.loaded) {
    g_tool = kToolCursor3d;
    double targetLps[3] = {0.0, 0.0, 0.0};
    bool hasTarget = false;
    if (tab.dynPetView.hasPeakLps) {
      for (int k = 0; k < 3; ++k) targetLps[k] = tab.dynPetView.peakLps[k];
      hasTarget = true;
    } else if (!tab.dynPetView.clusters.empty() && tab.dynPetView.clusters[0].hasCenter) {
      for (int k = 0; k < 3; ++k) targetLps[k] = tab.dynPetView.clusters[0].centerLps[k];
      hasTarget = true;
    }
    if (hasTarget) {
      dynPetJumpCursorToLps(targetLps);
      dynPetSyncCursorVoxel(tab, true);
    }
  }
  if (tab.mrsView.loaded && !tab.mrsView.voxels.empty() && tab.mrsView.voxels[0].hasCenter) {
    const auto& v0 = tab.mrsView.voxels[0];
    for (int k = 0; k < 3; ++k) g_cursor3d.mm[k] = v0.centerLps[k];
    g_cursor3d.visible = true;
    const pet::VolumeGrid ct = ctGeometry();
    if (ct.depth > 1) {
      double ctVox[3] = {0.0, 0.0, 0.0};
      gridCoords(ct, v0.centerLps, ctVox);
      const int targetSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                         0, std::max(g_state.sliceCount - 1, 0));
      g_state.sliceIndex = targetSlice;
      g_panes[0].sliceIndex = targetSlice;
    }
  }

  const std::vector<ModuleScalar> savedScalars = tab.scalars;
  initModuleMaskPostProc(tab);
  if (!bundle.originalScalars.empty()) {
    tab.originalScalars.clear();
    for (const pet::BundleScalar& sc : bundle.originalScalars) {
      tab.originalScalars.push_back(ModuleScalar{sc.label, sc.value, sc.unit});
    }
  }
  tab.erosionVoxels = std::clamp(bundle.savedErosion, 0, 8);
  tab.postProcModified = bundle.postProcModified;
  tab.masksManuallyEdited = bundle.masksManuallyEdited;
  if (!tab.masks.empty() && !tab.dynPetView.loaded) {
    rebuildModuleMasksAndMetrics(tab, false);
  }
  if (!savedScalars.empty()) {
    tab.scalars = savedScalars;
  }

  const std::wstring bundleFolderName =
      widePath(std::filesystem::path(pet::bundleUtf8ToPath(bundle.manifestPath)).parent_path().filename());
  if (usedFallbackMapGrid) {
    const std::wstring baseLabel = !bundle.baseSeries.description.empty()
                                       ? widen(bundle.baseSeries.description)
                                       : L"исходная анатомия";
    tab.statusMsg = L"Серия «" + baseLabel +
                    L"» не найдена (временная папка PACS удалена) — открыто на сетке карты. "
                    L"Откройте исследование из PACS для просмотра на анатомии.";
  } else {
    tab.statusMsg = L"Открыт результат: " + bundleFolderName;
  }
  if (!bundle.moduleId.empty() && !moduleInstalled) {
    tab.statusMsg += L" (модуль «" + widen(bundle.moduleId) + L"» не установлен)";
  }

  const bool wantCompare = bundle.compareMode && tab.maps.size() > 1;
  const int savedLeft = tab.paneMapIndex[0];
  const int savedRight = tab.paneMapIndex[1];
  g_moduleResults[tabId] = std::move(tab);
  if (wantCompare) {
    ModuleResultTab& stored = g_moduleResults[tabId];
    setModuleSideBySide(stored, true);
    stored.paneMapIndex[0] = std::clamp(savedLeft, 0, static_cast<int>(stored.maps.size()) - 1);
    stored.paneMapIndex[1] = std::clamp(savedRight, 0, static_cast<int>(stored.maps.size()) - 1);
  }

  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

inline bool openModuleResultDialogUi() {
  wchar_t fileBuf[MAX_PATH] = {0};
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = g_state.window;
  ofn.lpstrFilter =
      L"Результат модуля (pet-viewer-result.json)\0pet-viewer-result.json;*.pvres.json;*.json\0"
      L"Все файлы (*.*)\0*.*\0";
  ofn.lpstrFile = fileBuf;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrTitle = L"Открыть сохранённый результат модуля";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
  if (!GetOpenFileNameW(&ofn)) return false;
  return openModuleResultFromBundle(std::wstring(fileBuf));
}

inline void drawModuleBrushCursor(HDC dc, const ModuleResultTab& tab, int width, int height) {
  if (tab.editTool == kMaskToolNone || !tab.cursorInViewport || tab.masks.empty()) return;
  const int mIdx = std::clamp(tab.activeMaskIndex, 0, static_cast<int>(tab.masks.size()) - 1);
  const MapOverlayState& mask = tab.masks[static_cast<std::size_t>(mIdx)];
  if (!mask.loaded || !mask.volume.valid()) return;

  const PlaneView view = planeViewOf(0, width, height);
  if (tab.cursorPos.x < view.area.left || tab.cursorPos.x >= view.area.right ||
      tab.cursorPos.y < view.area.top || tab.cursorPos.y >= view.area.bottom) {
    return;
  }

  const pet::VolumeGrid ct = ctGeometry();
  const pet::OverlayViewTransform vt = makeOverlayViewTransform(view);
  double p0[3] = {0, 0, 0}, px[3] = {0, 0, 0}, py[3] = {0, 0, 0};
  pet::detail::screenToNiftiIndex(ct, mask.volume, vt, tab.cursorPos.x, tab.cursorPos.y, p0);
  pet::detail::screenToNiftiIndex(ct, mask.volume, vt, tab.cursorPos.x + 10.0, tab.cursorPos.y, px);
  pet::detail::screenToNiftiIndex(ct, mask.volume, vt, tab.cursorPos.x, tab.cursorPos.y + 10.0, py);
  const double voxPer10PxX = std::sqrt((px[0] - p0[0]) * (px[0] - p0[0]) +
                                       (px[1] - p0[1]) * (px[1] - p0[1]) +
                                       (px[2] - p0[2]) * (px[2] - p0[2]));
  const double voxPer10PxY = std::sqrt((py[0] - p0[0]) * (py[0] - p0[0]) +
                                       (py[1] - p0[1]) * (py[1] - p0[1]) +
                                       (py[2] - p0[2]) * (py[2] - p0[2]));
  const double rx = voxPer10PxX > 1e-4 ? (static_cast<double>(tab.brushRadius) * 10.0 / voxPer10PxX) : 12.0;
  const double ry = voxPer10PxY > 1e-4 ? (static_cast<double>(tab.brushRadius) * 10.0 / voxPer10PxY) : 12.0;
  const int rPxX = std::clamp(static_cast<int>(std::llround(rx)), 3, 240);
  const int rPxY = std::clamp(static_cast<int>(std::llround(ry)), 3, 240);

  const int saved = SaveDC(dc);
  IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
  const COLORREF col = (tab.editTool == kMaskToolEraser)
                           ? RGB(255, 108, 108)
                           : module_tab_detail::bgraToColorref(mask.contourBgra);
  HPEN outerPen = CreatePen(PS_SOLID, 2, col);
  HGDIOBJ oldPen = SelectObject(dc, outerPen);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Ellipse(dc, tab.cursorPos.x - rPxX, tab.cursorPos.y - rPxY,
          tab.cursorPos.x + rPxX, tab.cursorPos.y + rPxY);
  // Маленькое перекрестие в центре курсора.
  MoveToEx(dc, tab.cursorPos.x - 3, tab.cursorPos.y, nullptr);
  LineTo(dc, tab.cursorPos.x + 4, tab.cursorPos.y);
  MoveToEx(dc, tab.cursorPos.x, tab.cursorPos.y - 3, nullptr);
  LineTo(dc, tab.cursorPos.x, tab.cursorPos.y + 4);
  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(outerPen);
  RestoreDC(dc, saved);
}

inline void drawActiveModuleOverlays(HDC dc, int width, int height) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return;
  tab->paneLayerChip[0] = RECT{};
  tab->paneLayerChip[1] = RECT{};
  const bool sbs = tab->sideBySide && g_layout == 2 && tab->maps.size() >= 2;
  // Атлас рисуется один раз под картами активации (функция обходит все панели сама).
  if (tab->fmriView.loaded) fmriDrawAtlasUnderlay(dc, *tab, width, height);
  for (int pane = 0; pane < g_layout; ++pane) {
    const int saved = SaveDC(dc);
    const PlaneView view = planeViewOf(pane, width, height);
    IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
    MapOverlayState* paneMap = tabMapForPane(*tab, pane);
    if (tab->showMap && paneMap) {
      paneMap->visible = true;
      drawMapOverlayState(*paneMap, view, true);
    }
    if (tab->showMasks) {
      for (MapOverlayState& mask : tab->masks) {
        if (mask.loaded && mask.visible) {
          mask.opacity = tab->maskOpacity;
          drawMaskOverlayState(mask, view, tab->maskFill);
        }
      }
    }
    RestoreDC(dc, saved);
  }
  // Легенды и компактные чипы выбора слоя в каждой панели.
  for (int pane = 0; pane < g_layout; ++pane) {
    if (!sbs && pane != g_activePane) continue;
    const PlaneView view = planeViewOf(pane, width, height);
    MapOverlayState* paneMap = tabMapForPane(*tab, pane);
    if (tab->showMap && paneMap) {
      const int saved = SaveDC(dc);
      IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
      drawMapLegendInPane(dc, *paneMap, view);
      RestoreDC(dc, saved);
    }
    if (sbs && pane < 2 && paneMap) {
      const int saved = SaveDC(dc);
      IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
      const int idx = tabMapIndexForPane(*tab, pane);
      const std::wstring chipText = widen(paneMap->label) + L"  ▾";
      SIZE tsz{};
      GetTextExtentPoint32W(dc, chipText.c_str(), static_cast<int>(chipText.size()), &tsz);
      const int cw = std::clamp(static_cast<int>(tsz.cx) + 28, 86,
                                std::max(86, static_cast<int>(view.area.right - view.area.left) - 24));
      const int cx0 = view.area.left + 10;
      const int cy0 = view.area.top + 8;
      RECT chip{cx0, cy0, cx0 + cw, cy0 + 24};
      tab->paneLayerChip[pane] = chip;
      const int btnId = (pane == 0) ? kModBtnPane0Layer : kModBtnPane1Layer;
      const bool active = (g_activePane == pane);
      const bool hovered = (tab->hoverBtn == btnId);
      COLORREF fill = hovered ? RGB(44, 62, 92) : (active ? RGB(28, 42, 64) : RGB(20, 26, 36));
      COLORREF border = active ? RGB(92, 152, 236) : (hovered ? RGB(86, 114, 156) : RGB(58, 70, 90));
      HBRUSH b = CreateSolidBrush(fill);
      HPEN p = CreatePen(PS_SOLID, 1, border);
      HGDIOBJ ob = SelectObject(dc, b);
      HGDIOBJ op = SelectObject(dc, p);
      RoundRect(dc, chip.left, chip.top, chip.right, chip.bottom, 6, 6);
      SelectObject(dc, op);
      SelectObject(dc, ob);
      DeleteObject(p);
      DeleteObject(b);
      // Мини-полоска палитры слева внутри чипа.
      const std::uint32_t bgra = pet::sampleMapPaletteBgra(paneMap->palette, 0.75, 0);
      HBRUSH dot = CreateSolidBrush(RGB((bgra >> 16) & 0xFFu, (bgra >> 8) & 0xFFu, bgra & 0xFFu));
      RECT sw{chip.left + 7, chip.top + 6, chip.left + 13, chip.bottom - 6};
      FillRect(dc, &sw, dot);
      DeleteObject(dot);
      SetTextColor(dc, active ? RGB(238, 246, 255) : RGB(196, 212, 234));
      RECT tr{chip.left + 18, chip.top, chip.right - 6, chip.bottom};
      DrawTextW(dc, chipText.c_str(), -1, &tr,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      (void)idx;
      RestoreDC(dc, saved);
    }
  }
  drawModuleBrushCursor(dc, *tab, width, height);
}

inline void drawModuleResultBar(HDC dc, int width, int height) {
  (void)height;
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return;

  const int top = kPanelHeight + (g_tabs.size() > 1 ? kTabBarHeight : 0);
  const int bottom = top + kModuleResultBarH;
  RECT bar{0, top, width, bottom};
  HBRUSH bg = CreateSolidBrush(ui_tokens::kSurfaceElevated);
  FillRect(dc, &bar, bg);
  DeleteObject(bg);

  HPEN line = CreatePen(PS_SOLID, 1, ui_tokens::kBorderHairline);
  HGDIOBJ op = SelectObject(dc, line);
  MoveToEx(dc, 0, bottom - 1, nullptr);
  LineTo(dc, width, bottom - 1);
  SelectObject(dc, op);
  DeleteObject(line);

  tab->btnMap = tab->btnActiveMap = tab->btnSideBySide = tab->btnPalette = RECT{};
  tab->btnThrLowIcon = tab->btnThrLowMinus = tab->btnThrLowVal = tab->btnThrLowPlus = RECT{};
  tab->btnThrHighIcon = tab->btnThrHighMinus = tab->btnThrHighVal = tab->btnThrHighPlus = RECT{};
  tab->btnMapOpacityIcon = tab->mapOpacitySlider = RECT{};
  tab->btnMasks = tab->btnFill = tab->btnMaskOpacityIcon = tab->maskOpacitySlider = RECT{};
  tab->btnErodeIcon = tab->btnErodeMinus = tab->btnErodeVal = tab->btnErodePlus = RECT{};
  tab->btnBrush = tab->btnEraser = tab->btnActiveMask = RECT{};
  tab->btnRadiusMinus = tab->btnRadiusVal = tab->btnRadiusPlus = tab->btnUndo = RECT{};
  tab->btnSaveBundle = tab->btnReport = tab->btnExportPdf = tab->btnOpenReport = RECT{};

  constexpr int kBtnW = 30;
  constexpr int kBtnH = 28;
  const int by0 = top + (kModuleResultBarH - kBtnH) / 2;
  const int by1 = by0 + kBtnH;

  RECT hoveredRect{};
  auto drawIconBtn = [&](int& x, int btnId, bool active, bool accent, bool disabled,
                         RECT& outRect, COLORREF swatch = RGB(48, 224, 180)) {
    if (x + kBtnW > width - 8) return;
    RECT r{x, by0, x + kBtnW, by1};
    const bool hovered = !disabled && (tab->hoverBtn == btnId);
    COLORREF fill = accent ? (hovered ? ui_tokens::kAccentActiveHov : ui_tokens::kAccentActiveFill)
                           : (active ? (hovered ? ui_tokens::kAccentActiveHov : ui_tokens::kAccentActiveFill)
                                     : (hovered ? ui_tokens::kSurfaceHover : ui_tokens::kSurfacePill));
    COLORREF border = accent ? ui_tokens::kAccent
                             : (active ? ui_tokens::kAccent
                                       : (hovered ? ui_tokens::kBorderHover : ui_tokens::kBorderSubtle));
    COLORREF iconCol = disabled ? ui_tokens::kTextDisabled
                                : (accent || active ? ui_tokens::kAccentBright
                                                    : (hovered ? ui_tokens::kTextPrimary : RGB(194, 206, 220)));
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ opp = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 6, 6);
    SelectObject(dc, opp);
    SelectObject(dc, ob);
    DeleteObject(p);
    DeleteObject(b);

    module_tab_detail::drawModIcon(dc, r, btnId, iconCol, tab->maskFill, swatch);
    outRect = r;
    if (hovered) hoveredRect = r;
    x += kBtnW + 5;
  };

  auto drawSmallBtn = [&](int& x, int btnId, int w, const wchar_t* text, bool isValue,
                          bool disabled, RECT& outRect) {
    if (x + w > width - 8) return;
    RECT r{x, by0 + 1, x + w, by1 - 1};
    const bool hovered = !disabled && !isValue && (tab->hoverBtn == btnId);
    COLORREF fill = isValue ? ui_tokens::kChromeBg
                            : (hovered ? ui_tokens::kSurfaceHover : ui_tokens::kSurfacePill);
    COLORREF border = isValue ? ui_tokens::kBorderSubtle
                              : (hovered ? ui_tokens::kBorderHover : ui_tokens::kBorderSubtle);
    COLORREF fg = disabled ? ui_tokens::kTextDisabled
                           : (isValue ? ui_tokens::kTextHud : ui_tokens::kTextPrimary);
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ opp = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 5, 5);
    SelectObject(dc, opp);
    SelectObject(dc, ob);
    DeleteObject(p);
    DeleteObject(b);
    SetTextColor(dc, fg);
    DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    outRect = r;
    if (tab->hoverBtn == btnId) hoveredRect = r;
    x += w + 3;
  };

  auto drawOpacitySlider = [&](int& x, int sliderBtnId, int w, double opacityVal, RECT& outRect) {
    if (x + w > width - 8) return;
    RECT r{x, by0 + 1, x + w, by1 - 1};
    const bool hovered = (tab->hoverBtn == sliderBtnId) ||
                         (sliderBtnId == kModBtnMapOpacitySlider && tab->draggingOpacityTarget == 1) ||
                         (sliderBtnId == kModBtnMaskOpacitySlider && tab->draggingOpacityTarget == 2);
    const double op = std::clamp(opacityVal, 0.05, 1.0);
    HBRUSH bgB = CreateSolidBrush(RGB(20, 25, 34));
    HPEN bdP = CreatePen(PS_SOLID, 1, hovered ? RGB(96, 156, 240) : RGB(54, 66, 86));
    HGDIOBJ ob = SelectObject(dc, bgB);
    HGDIOBJ opp = SelectObject(dc, bdP);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 5, 5);
    SelectObject(dc, opp);
    SelectObject(dc, ob);
    DeleteObject(bdP);
    DeleteObject(bgB);

    const int innerL = r.left + 3;
    const int innerR = r.right - 3;
    const int innerW = std::max(1, innerR - innerL);
    const double frac = (op - 0.05) / 0.95;
    const int fillW = std::clamp(static_cast<int>(std::lround(frac * innerW)), 2, innerW);
    RECT fillR{innerL, r.top + 3, innerL + fillW, r.bottom - 3};
    HBRUSH fb = CreateSolidBrush(hovered ? RGB(56, 122, 212) : RGB(44, 96, 168));
    FillRect(dc, &fillR, fb);
    DeleteObject(fb);

    const int thumbX = std::clamp(innerL + fillW, innerL + 2, innerR - 2);
    RECT thumbR{thumbX - 2, r.top + 2, thumbX + 2, r.bottom - 2};
    HBRUSH tb = CreateSolidBrush(hovered ? RGB(240, 246, 255) : RGB(196, 216, 244));
    FillRect(dc, &thumbR, tb);
    DeleteObject(tb);

    wchar_t pctBuf[16];
    swprintf(pctBuf, 16, L"%d%%", static_cast<int>(std::lround(op * 100.0)));
    SetTextColor(dc, RGB(238, 244, 255));
    DrawTextW(dc, pctBuf, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    outRect = r;
    if (hovered) hoveredRect = r;
    x += w + 5;
  };

  auto drawSep = [&](int& x) {
    if (x + 8 > width - 8) return;
    HPEN sp = CreatePen(PS_SOLID, 1, RGB(52, 64, 84));
    HGDIOBJ osp = SelectObject(dc, sp);
    MoveToEx(dc, x + 2, top + 8, nullptr);
    LineTo(dc, x + 2, bottom - 8);
    SelectObject(dc, osp);
    DeleteObject(sp);
    x += 9;
  };

  int x = 10;
  bool anyLayerBtn = false;
  if (MapOverlayState* activeMap = tabActiveMap(*tab)) {
    drawIconBtn(x, kModBtnMap, tab->showMap, false, false, tab->btnMap);
    if (tab->maps.size() > 1) {
      drawIconBtn(x, kModBtnActiveMap, tab->activeMapIndex > 0, false, false, tab->btnActiveMap);
      drawIconBtn(x, kModBtnSideBySide, tab->sideBySide, false, false, tab->btnSideBySide);
    }
    drawIconBtn(x, kModBtnPalette, false, false, false, tab->btnPalette,
                static_cast<COLORREF>(static_cast<int>(activeMap->palette)));
    drawSep(x);
    // Нижний порог карты.
    drawIconBtn(x, kModBtnThrLowIcon, false, false, false, tab->btnThrLowIcon);
    x -= 2;
    drawSmallBtn(x, kModBtnThrLowMinus, 22, L"−", false, false, tab->btnThrLowMinus);
    wchar_t lowBuf[32];
    swprintf(lowBuf, 32, L"%.2f", activeMap->threshold);
    drawSmallBtn(x, kModBtnThrLowVal, 42, lowBuf, true, false, tab->btnThrLowVal);
    drawSmallBtn(x, kModBtnThrLowPlus, 22, L"+", false, false, tab->btnThrLowPlus);
    x += 3;
    // Верхний порог карты.
    drawIconBtn(x, kModBtnThrHighIcon, false, false, false, tab->btnThrHighIcon);
    x -= 2;
    drawSmallBtn(x, kModBtnThrHighMinus, 22, L"−", false, false, tab->btnThrHighMinus);
    const double hiVal = activeMap->upper > 0.0 ? activeMap->upper
                                                : static_cast<double>(activeMap->volume.maxValue);
    wchar_t hiBuf[32];
    swprintf(hiBuf, 32, L"%.2f", hiVal);
    drawSmallBtn(x, kModBtnThrHighVal, 42, hiBuf, true, false, tab->btnThrHighVal);
    drawSmallBtn(x, kModBtnThrHighPlus, 22, L"+", false, false, tab->btnThrHighPlus);
    x += 3;
    drawIconBtn(x, kModBtnMapOpacityIcon, false, false, false, tab->btnMapOpacityIcon);
    x -= 2;
    drawOpacitySlider(x, kModBtnMapOpacitySlider, 74, activeMap->opacity, tab->mapOpacitySlider);
    anyLayerBtn = true;
  }
  if (!tab->masks.empty()) {
    drawIconBtn(x, kModBtnMasks, tab->showMasks, false, false, tab->btnMasks);
    drawIconBtn(x, kModBtnFill, tab->maskFill, false, false, tab->btnFill);
    drawIconBtn(x, kModBtnMaskOpacityIcon, false, false, false, tab->btnMaskOpacityIcon);
    x -= 2;
    drawOpacitySlider(x, kModBtnMaskOpacitySlider, 68, tab->maskOpacity, tab->maskOpacitySlider);
    anyLayerBtn = true;
  }

  if (!tab->masks.empty()) {
    if (anyLayerBtn) drawSep(x);
    // Постобработка: эрозия 0..8 вокселей.
    drawIconBtn(x, kModBtnErodeIcon, tab->erosionVoxels > 0, false, false, tab->btnErodeIcon);
    x -= 2;
    drawSmallBtn(x, kModBtnErodeMinus, 22, L"−", false, tab->erosionVoxels <= 0, tab->btnErodeMinus);
    const std::wstring erStr = std::to_wstring(tab->erosionVoxels);
    drawSmallBtn(x, kModBtnErodeVal, 24, erStr.c_str(), true, false, tab->btnErodeVal);
    drawSmallBtn(x, kModBtnErodePlus, 22, L"+", false, tab->erosionVoxels >= 8, tab->btnErodePlus);

    drawSep(x);
    // 2D-правка маски: кисть, ластик, активная маска, радиус, отмена.
    drawIconBtn(x, kModBtnBrush, tab->editTool == kMaskToolBrush, false, false, tab->btnBrush);
    drawIconBtn(x, kModBtnEraser, tab->editTool == kMaskToolEraser, false, false, tab->btnEraser);
    const int mIdx = std::clamp(tab->activeMaskIndex, 0, static_cast<int>(tab->masks.size()) - 1);
    const COLORREF swatch = module_tab_detail::bgraToColorref(
        tab->masks[static_cast<std::size_t>(mIdx)].contourBgra);
    drawIconBtn(x, kModBtnActiveMask, false, false, false, tab->btnActiveMask, swatch);
    drawSmallBtn(x, kModBtnRadiusMinus, 22, L"−", false, tab->brushRadius <= 1, tab->btnRadiusMinus);
    const std::wstring radStr = std::to_wstring(tab->brushRadius);
    drawSmallBtn(x, kModBtnRadiusVal, 26, radStr.c_str(), true, false, tab->btnRadiusVal);
    drawSmallBtn(x, kModBtnRadiusPlus, 22, L"+", false, tab->brushRadius >= 20, tab->btnRadiusPlus);
    x += 2;
    drawIconBtn(x, kModBtnUndo, false, false, tab->undoStack.empty(), tab->btnUndo);
  }

  if (anyLayerBtn || !tab->masks.empty()) drawSep(x);
  drawIconBtn(x, kModBtnSaveBundle, false, false, false, tab->btnSaveBundle);

  if (tab->hasReportContent) {
    drawSep(x);
    drawIconBtn(x, kModBtnReport, tab->showReportPanel, false, false, tab->btnReport);
    drawIconBtn(x, kModBtnExportPdf, false, true, false, tab->btnExportPdf);
    if (!tab->reportPath.empty()) {
      drawIconBtn(x, kModBtnOpenReport, false, false, false, tab->btnOpenReport);
    }
  }

  // Правая строка подсказки / статуса.
  const std::wstring hoverTip = module_tab_detail::buttonTooltip(*tab, tab->hoverBtn);
  if (x + 60 < width - 10) {
    std::wstring info = !hoverTip.empty() ? hoverTip : tab->statusMsg;
    if (info.empty() && tab->editTool != kMaskToolNone) {
      info = (tab->editTool == kMaskToolBrush ? L"2D-кисть" : L"Ластик") +
             std::wstring(L" · радиус ") + std::to_wstring(tab->brushRadius) +
             L" · ЛКМ — править · [ ] — размер · Ctrl+Z — отмена";
    } else if (info.empty() && tab->showMap) {
      if (const MapOverlayState* am = tabActiveMap(*tab)) {
        info = widen(am->label) + L" · Alt+колесо — порог";
      }
    }
    if (!info.empty()) {
      RECT sr{x + 8, top, width - 12, bottom};
      SetTextColor(dc, !hoverTip.empty() ? RGB(214, 228, 248) : RGB(154, 174, 202));
      DrawTextW(dc, info.c_str(), -1, &sr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
  }

  // Компактный всплывающий тултип под наведённой иконкой (полезно при узком окне).
  if (!hoverTip.empty() && hoveredRect.right > hoveredRect.left &&
      tab->hoverBtn != kModBtnPanelExportPdf && tab->hoverBtn != kModBtnPanelOpenReport) {
    SIZE tsz{};
    GetTextExtentPoint32W(dc, hoverTip.c_str(), static_cast<int>(hoverTip.size()), &tsz);
    const int tw = std::min(static_cast<int>(tsz.cx) + 16, std::max(120, width - 20));
    const int tx = std::clamp(static_cast<int>(hoveredRect.left), 8, std::max(8, width - tw - 8));
    const int ty = bottom + 3;
    RECT tipR{tx, ty, tx + tw, ty + 24};
    HBRUSH tb = CreateSolidBrush(RGB(16, 20, 28));
    HPEN tp = CreatePen(PS_SOLID, 1, RGB(88, 126, 184));
    HGDIOBJ ob = SelectObject(dc, tb);
    HGDIOBJ opp = SelectObject(dc, tp);
    RoundRect(dc, tipR.left, tipR.top, tipR.right, tipR.bottom, 6, 6);
    SelectObject(dc, opp);
    SelectObject(dc, ob);
    DeleteObject(tp);
    DeleteObject(tb);
    SetTextColor(dc, RGB(232, 240, 252));
    RECT tipText{tipR.left + 8, tipR.top, tipR.right - 8, tipR.bottom};
    DrawTextW(dc, hoverTip.c_str(), -1, &tipText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }
}

inline void drawMrsViewReportPanel(HDC dc, ModuleResultTab& tab, int left, int top, int panelW, int height) {
  mrs_ui::MrsViewState& mv = tab.mrsView;
  mv.panelRect = RECT{left, top, left + panelW, height};
  tab.reportArea = mv.panelRect;
  mv.hits.clear();

  HBRUSH panelBg = CreateSolidBrush(RGB(14, 18, 28));
  FillRect(dc, &mv.panelRect, panelBg);
  DeleteObject(panelBg);

  HPEN divPen = CreatePen(PS_SOLID, 1, RGB(34, 46, 68));
  HGDIOBJ oldP = SelectObject(dc, divPen);
  MoveToEx(dc, left, top, nullptr);
  LineTo(dc, left, height);
  SelectObject(dc, oldP);
  DeleteObject(divPen);

  HFONT fTitle = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fBody = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fBold = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fSmall = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fTiny = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

  const int pad = 10;
  int y = top + 8;

  // --- Row 1: Voxel selector pills + Crosshair jump + Overlay compare + Copy + HTML ---
  int x = left + pad;
  for (int i = 0; i < static_cast<int>(mv.voxels.size()); ++i) {
    const auto& v = mv.voxels[static_cast<std::size_t>(i)];
    RECT r{x, y, x + 52, y + 24};
    const bool act = (!mv.overlayVoxels && mv.selectedVoxel == i);
    std::wstring lbl = widen(v.label + (v.hemisphereShort.empty() ? "" : (" " + v.hemisphereShort)));
    mrs_ui::drawChipBtn(dc, r, lbl, act, v.color, fBold);
    mv.hits.push_back({r, 1, i, L"Выбрать воксель " + widen(v.label) + L" и перейти 3D-курсором MPR"});
    x += 56;
  }
  {
    RECT rJump{x, y, x + 26, y + 24};
    mrs_ui::drawIconChip(dc, rJump, 1, false, RGB(56, 189, 248));
    mv.hits.push_back({rJump, 2, mv.selectedVoxel, L"Перевести 3D-курсор MPR в центр активного вокселя"});
    x += 30;
  }
  if (mv.voxels.size() >= 2) {
    RECT rCmp{x, y, x + 28, y + 24};
    mrs_ui::drawIconChip(dc, rCmp, 2, mv.overlayVoxels, RGB(56, 189, 248));
    mv.hits.push_back({rCmp, 3, 0, L"Наложение спектров всех вокселей (V1 vs V2)"});
    x += 32;
  }

  // Right-aligned utility icons: HTML report & Copy protocol
  int rx = left + panelW - pad;
  if (!mv.htmlReportPath.empty() || !tab.reportPath.empty()) {
    RECT rHtml{rx - 26, y, rx, y + 24};
    mrs_ui::drawIconChip(dc, rHtml, 4, false, RGB(56, 189, 248));
    mv.hits.push_back({rHtml, 10, 0, L"Открыть полный интерактивный HTML-отчёт в браузере"});
    rx -= 30;
  }
  if (!mv.protocolText.empty()) {
    RECT rCopy{rx - 26, y, rx, y + 24};
    mrs_ui::drawIconChip(dc, rCopy, 3, !mv.copiedToast.empty(), RGB(34, 197, 94));
    mv.hits.push_back({rCopy, 9, 0, L"Скопировать готовый текст для протокола в буфер обмена"});
    rx -= 30;
  }
  y += 30;

  // --- Row 2: TE selector + 35+144 pair + Norm (Cr/H2O/Raw) + Layer toggles + Reset Zoom ---
  x = left + pad;
  for (int i = 0; i < static_cast<int>(mv.uniqueTes.size()); ++i) {
    wchar_t tb[24];
    std::swprintf(tb, 24, L"TE %.0f", mv.uniqueTes[static_cast<std::size_t>(i)]);
    RECT r{x, y, x + 46, y + 22};
    mrs_ui::drawChipBtn(dc, r, tb, !mv.pairTeMode && mv.selectedTe == i, RGB(56, 189, 248), fSmall);
    mv.hits.push_back({r, 4, i, L"Показать спектр TE " + std::wstring(tb + 3) + L" мс"});
    x += 49;
  }
  if (mv.uniqueTes.size() >= 2) {
    RECT rPair{x, y, x + 52, y + 22};
    mrs_ui::drawChipBtn(dc, rPair, L"35+144", mv.pairTeMode, RGB(244, 63, 94), fSmall);
    mv.hits.push_back({rPair, 5, 0, L"Парный вид TE 35 + TE 144 для оценки инверсии лактата"});
    x += 56;
  }
  x += 4;
  static const wchar_t* kNormNames[3] = {L"Cr", L"H2O", L"Raw"};
  static const wchar_t* kNormTips[3] = {
    L"Нормировка по креатину (Cr = 1.0)",
    L"Поправка на неподавленную воду (H2O)",
    L"Исходная амплитуда спектра"
  };
  for (int nm = 0; nm < 3; ++nm) {
    RECT r{x, y, x + 34, y + 22};
    mrs_ui::drawChipBtn(dc, r, kNormNames[nm], mv.normMode == nm, RGB(34, 197, 94), fSmall);
    mv.hits.push_back({r, 6, nm, kNormTips[nm]});
    x += 37;
  }
  x += 4;
  struct LayerChip { const wchar_t* lbl; bool on; int id; const wchar_t* tip; };
  LayerChip lcs[4] = {
    {L"Фит", mv.showFit, 1, L"Показать/скрыть кривую Voigt-фита"},
    {L"База", mv.showBaseline, 2, L"Показать/скрыть базовую линию AsLS"},
    {L"Ост", mv.showResidual, 3, L"Показать/скрыть остаток фита (residual)"},
    {L"Пики", mv.showPeakLabels, 4, L"Показать/скрыть подписи метаболитов"},
  };
  for (const auto& lc : lcs) {
    if (x + 36 > left + panelW - pad - 28) break;
    RECT r{x, y, x + 34, y + 22};
    mrs_ui::drawChipBtn(dc, r, lc.lbl, lc.on, RGB(167, 139, 250), fTiny);
    mv.hits.push_back({r, 7, lc.id, lc.tip});
    x += 37;
  }
  {
    RECT rZ{left + panelW - pad - 24, y, left + panelW - pad, y + 22};
    mrs_ui::drawIconChip(dc, rZ, 5, mv.ppmMin > 0.30 || mv.ppmMax < 4.15, RGB(56, 189, 248));
    mv.hits.push_back({rZ, 8, 0, L"Сбросить зум оси ppm (колёсико мыши над графиком — зум)"});
  }
  y += 28;

  // --- Compact Color Legend Strip above plot ---
  const int vIdx = std::clamp(mv.selectedVoxel, 0, std::max(0, static_cast<int>(mv.voxels.size()) - 1));
  const mrs_ui::MrsVoxel& curV = mv.voxels[static_cast<std::size_t>(vIdx)];
  const double curTe = mv.uniqueTes.empty() ? 35.0 : mv.uniqueTes[static_cast<std::size_t>(std::clamp(mv.selectedTe, 0, static_cast<int>(mv.uniqueTes.size()) - 1))];
  {
    RECT legR{left + pad, y, left + panelW - pad, y + 22};
    HBRUSH legBg = CreateSolidBrush(RGB(17, 24, 38));
    FillRect(dc, &legR, legBg);
    DeleteObject(legBg);
    int lx = legR.left + 8;
    const int ly = (legR.top + legR.bottom) / 2;
    SelectObject(dc, fTiny);
    SetBkMode(dc, TRANSPARENT);
    auto addLegLine = [&](COLORREF col, const std::wstring& txt, bool dashed = false) {
      if (lx + 90 > legR.right) return;
      HPEN lp = CreatePen(dashed ? PS_DOT : PS_SOLID, dashed ? 1 : 2, col);
      HGDIOBJ op = SelectObject(dc, lp);
      MoveToEx(dc, lx, ly, nullptr);
      LineTo(dc, lx + 14, ly);
      SelectObject(dc, op);
      DeleteObject(lp);
      lx += 18;
      SIZE sz{};
      GetTextExtentPoint32W(dc, txt.c_str(), static_cast<int>(txt.size()), &sz);
      SetTextColor(dc, RGB(203, 213, 225));
      RECT tr{lx, legR.top, std::min(legR.right - 4, lx + sz.cx + 4), legR.bottom};
      DrawTextW(dc, txt.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      lx += sz.cx + 12;
    };
    auto addLegBox = [&](COLORREF col, const std::wstring& txt) {
      if (lx + 90 > legR.right) return;
      RECT bx{lx, ly - 5, lx + 10, ly + 5};
      HBRUSH bb = CreateSolidBrush(col);
      FillRect(dc, &bx, bb);
      DeleteObject(bb);
      lx += 14;
      SIZE sz{};
      GetTextExtentPoint32W(dc, txt.c_str(), static_cast<int>(txt.size()), &sz);
      SetTextColor(dc, RGB(203, 213, 225));
      RECT tr{lx, legR.top, std::min(legR.right - 4, lx + sz.cx + 4), legR.bottom};
      DrawTextW(dc, txt.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      lx += sz.cx + 10;
    };
    if (mv.overlayVoxels) {
      for (const auto& vx : mv.voxels) {
        std::wstring nm = widen(vx.label);
        if (!vx.role.empty()) {
          if (vx.role.find("Очаг") != std::string::npos) nm += L" Очаг";
          else if (vx.role.find("Норма") != std::string::npos || vx.role.find("норма") != std::string::npos) nm += L" Норма";
        }
        addLegLine(vx.color, nm, false);
      }
      addLegBox(RGB(100, 38, 66), L"Lac 1.33 ppm");
    } else {
      if (mv.showFit) addLegLine(curV.color, L"Фит " + widen(curV.label), false);
      addLegLine(RGB(226, 232, 240), L"Спектр", false);
      if (mv.showBaseline) addLegLine(RGB(245, 158, 11), L"База", true);
      if (mv.showResidual) addLegLine(RGB(100, 116, 139), L"Остаток", false);
      addLegBox(RGB(100, 38, 66), L"Зона Lac 1.33");
    }
    y += 26;
  }

  // --- Interactive Spectrum Plot Canvas (larger adaptive height) ---
  const int availH = std::max(360, height - top);
  const int plotH = mv.pairTeMode
      ? std::clamp(static_cast<int>(availH * 0.43), 350, 430)
      : std::clamp(static_cast<int>(availH * 0.34), 270, 340);
  mv.plotRect = RECT{left + pad, y, left + panelW - pad, y + plotH};

  if (mv.pairTeMode && mv.uniqueTes.size() >= 2) {
    const int halfH = (plotH - 6) / 2;
    for (int pi = 0; pi < 2; ++pi) {
      const double teVal = mv.uniqueTes[static_cast<std::size_t>(pi)];
      RECT subR{mv.plotRect.left, y + pi * (halfH + 6), mv.plotRect.right, y + pi * (halfH + 6) + halfH};
      std::vector<std::pair<const mrs_ui::MrsVoxel*, const mrs_ui::MrsSpectrum*>> items;
      if (mv.overlayVoxels) {
        for (const auto& vx : mv.voxels) {
          if (const auto* sp = mrs_ui::findSpectrumForTe(vx, teVal)) items.push_back({&vx, sp});
        }
      } else if (const auto* sp = mrs_ui::findSpectrumForTe(curV, teVal)) {
        items.push_back({&curV, sp});
      }
      wchar_t tb[96];
      std::swprintf(tb, 96, L"%ls · TE %.0f мс (%ls)",
                    mv.overlayVoxels ? L"Сравнение" : widen(curV.label).c_str(),
                    teVal, kNormNames[mv.normMode]);
      mrs_ui::drawSingleSpectrumCanvas(dc, subR, mv, items, tb, fSmall, fTiny);
    }
  } else {
    std::vector<std::pair<const mrs_ui::MrsVoxel*, const mrs_ui::MrsSpectrum*>> items;
    if (mv.overlayVoxels) {
      for (const auto& vx : mv.voxels) {
        if (const auto* sp = mrs_ui::findSpectrumForTe(vx, curTe)) items.push_back({&vx, sp});
      }
    } else if (const auto* sp = mrs_ui::findSpectrumForTe(curV, curTe)) {
      items.push_back({&curV, sp});
    }
    wchar_t tb[128];
    if (mv.overlayVoxels) {
      std::swprintf(tb, 128, L"Наложение вокселей · TE %.0f мс · %ls", curTe, kNormNames[mv.normMode]);
    } else {
      std::swprintf(tb, 128, L"%ls (%ls) · TE %.0f мс · %ls",
                    widen(curV.label).c_str(), widen(curV.role).c_str(), curTe, kNormNames[mv.normMode]);
    }
    mrs_ui::drawSingleSpectrumCanvas(dc, mv.plotRect, mv, items, tb, fSmall, fTiny);
  }
  y += plotH + 8;

  // --- Scrollable Clinical Summary Below Plot ---
  const int scrollTop = y;
  int cy = scrollTop - mv.scrollY;
  const int cw = panelW - pad * 2;
  const auto* curSp = mrs_ui::findSpectrumForTe(curV, curTe);

  const int savedDc = SaveDC(dc);
  IntersectClipRect(dc, left, scrollTop, left + panelW, height);

  if (!mv.copiedToast.empty()) {
    RECT tr{left + pad, cy, left + pad + cw, cy + 20};
    HBRUSH tb = CreateSolidBrush(RGB(20, 58, 38));
    FillRect(dc, &tr, tb);
    DeleteObject(tb);
    SelectObject(dc, fSmall);
    SetTextColor(dc, RGB(134, 239, 172));
    DrawTextW(dc, mv.copiedToast.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    cy += 24;
  }

  // QC badge strip
  if (curSp) {
    RECT qR{left + pad, cy, left + pad + cw, cy + 24};
    HBRUSH qb = CreateSolidBrush(RGB(19, 27, 42));
    FillRect(dc, &qR, qb);
    DeleteObject(qb);
    wchar_t qbuf[192];
    std::swprintf(qbuf, 192, L"Качество: %ls  ·  SNR %.0f  ·  R² %.2f  ·  FWHM %.0f Гц  ·  H2O supp %.0f%%",
                  widen(curSp->qcGrade).c_str(), curSp->snr, curSp->r2,
                  curSp->fwhmHz > 0 ? curSp->fwhmHz : 0.0,
                  curSp->waterSuppPct > 0 ? curSp->waterSuppPct : 0.0);
    SelectObject(dc, fSmall);
    SetTextColor(dc, curSp->qcColor);
    RECT qText{qR.left + 8, qR.top, qR.right - 8, qR.bottom};
    DrawTextW(dc, qbuf, -1, &qText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    cy += 30;
  }

  // Metabolite ratios & water-corrected table
  if (curSp) {
    const mrs_ui::MrsComparison* comp = nullptr;
    for (const auto& c : mv.comparisons) {
      if (std::abs(c.teMs - curSp->teMs) < 15.0) { comp = &c; break; }
    }
    SelectObject(dc, fBold);
    SetTextColor(dc, RGB(226, 232, 240));
    RECT hR{left + pad, cy, left + pad + cw, cy + 18};
    wchar_t hdr[128];
    std::swprintf(hdr, 128, L"Метаболиты %ls (TE %.0f мс)  ·  Объём %.1f см³",
                  widen(curV.label).c_str(), curSp->teMs, curV.volumeCm3);
    DrawTextW(dc, hdr, -1, &hR, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    cy += 20;

    // Header row
    RECT thR{left + pad, cy, left + pad + cw, cy + 20};
    HBRUSH thB = CreateSolidBrush(RGB(22, 32, 49));
    FillRect(dc, &thR, thB);
    DeleteObject(thB);
    SelectObject(dc, fTiny);
    SetTextColor(dc, RGB(148, 163, 184));
    const int c1 = left + pad + 6;
    const int c2 = left + pad + 110;
    const int c3 = left + pad + 210;
    const int c4 = left + pad + 320;
    const int c5 = left + pad + 420;
    auto colTxt = [&](int lx, int rx2, const wchar_t* t, UINT al) {
      RECT rr{lx, cy, rx2, cy + 20};
      DrawTextW(dc, t, -1, &rr, al | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    };
    colTxt(c1, c2, L"Показатель", DT_LEFT);
    colTxt(c2, c3, L"Значение", DT_RIGHT);
    colTxt(c3, c4, L"GE реф.", DT_RIGHT);
    colTxt(c4, c5, L"По H2O", DT_RIGHT);
    colTxt(c5, left + pad + cw - 6, comp ? L"Δ% Очаг" : L"Статус", DT_RIGHT);
    cy += 20;

    struct MRow { const wchar_t* name; double val; double ge; double h2o; bool hasD; double d; COLORREF col; };
    std::vector<MRow> rows;
    rows.push_back({L"Cho / NAA", curSp->choNaa, -1.0, -1.0, comp != nullptr, comp ? comp->dChoNaa : 0.0, curSp->choNaaColor});
    rows.push_back({L"NAA / Cr", curSp->naaCr, curSp->geNaaCr, curSp->naaH2o, comp != nullptr, comp ? comp->dNaaCr : 0.0, RGB(74, 222, 128)});
    rows.push_back({L"Cho / Cr", curSp->choCr, curSp->geChoCr, curSp->choH2o, comp != nullptr, comp ? comp->dChoCr : 0.0, RGB(251, 113, 133)});
    if (curSp->hasMiCr) {
      rows.push_back({L"mI / Cr", curSp->miCr, curSp->geMiCr, curSp->miH2o, comp && comp->hasDMi, comp ? comp->dMiCr : 0.0, RGB(192, 132, 252)});
    }
    if (curSp->crH2o > 0) {
      rows.push_back({L"Cr / H2O", curSp->crH2o, curSp->geH2o, curSp->crH2o, comp && comp->hasWaterD, comp ? comp->dCrH2o : 0.0, RGB(56, 189, 248)});
    }

    for (std::size_t ri = 0; ri < rows.size(); ++ri) {
      const auto& rw = rows[ri];
      RECT rr{left + pad, cy, left + pad + cw, cy + 20};
      if (ri % 2 == 1) {
        HBRUSH rb = CreateSolidBrush(RGB(18, 24, 38));
        FillRect(dc, &rr, rb);
        DeleteObject(rb);
      }
      SelectObject(dc, fSmall);
      SetTextColor(dc, rw.col);
      colTxt(c1, c2, rw.name, DT_LEFT);
      wchar_t b[32];
      SetTextColor(dc, RGB(241, 245, 249));
      if (rw.val >= 0) { std::swprintf(b, 32, L"%.2f", rw.val); colTxt(c2, c3, b, DT_RIGHT); }
      else colTxt(c2, c3, L"—", DT_RIGHT);
      SetTextColor(dc, RGB(148, 163, 184));
      if (rw.ge > 0) { std::swprintf(b, 32, rw.ge > 100 ? L"%.0f" : L"%.2f", rw.ge); colTxt(c3, c4, b, DT_RIGHT); }
      else colTxt(c3, c4, L"—", DT_RIGHT);
      if (rw.h2o > 0) { std::swprintf(b, 32, L"%.1f", rw.h2o); colTxt(c4, c5, b, DT_RIGHT); }
      else colTxt(c4, c5, L"—", DT_RIGHT);
      if (rw.hasD) {
        SetTextColor(dc, RGB(253, 224, 71));
        std::swprintf(b, 32, L"%+.0f%%", rw.d);
        colTxt(c5, left + pad + cw - 6, b, DT_RIGHT);
      } else if (ri == 0 && !curSp->choNaaGrade.empty()) {
        SetTextColor(dc, curSp->choNaaColor);
        colTxt(c5, left + pad + cw - 6, widen(curSp->choNaaGrade).c_str(), DT_RIGHT);
      }
      cy += 20;
    }
    cy += 8;
  }

  // Lactate / Lipid inversion card (TE 35 <-> TE 144)
  if (curV.lactate.valid) {
    const auto& la = curV.lactate;
    RECT cardR{left + pad, cy, left + pad + cw, cy + 72};
    HBRUSH cb = CreateSolidBrush(RGB(19, 25, 39));
    FillRect(dc, &cardR, cb);
    DeleteObject(cb);
    RECT barR{cardR.left, cardR.top, cardR.left + 3, cardR.bottom};
    HBRUSH barB = CreateSolidBrush(la.color);
    FillRect(dc, &barR, barB);
    DeleteObject(barB);

    SelectObject(dc, fBold);
    SetTextColor(dc, la.color);
    RECT ltR{cardR.left + 10, cardR.top + 5, cardR.right - 8, cardR.top + 22};
    std::wstring lTitle = L"Лактат / Липиды (TE 35 ↔ 144): " + widen(la.status);
    DrawTextW(dc, lTitle.c_str(), -1, &ltR, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(dc, fSmall);
    SetTextColor(dc, RGB(203, 213, 225));
    RECT leR{cardR.left + 10, cardR.top + 24, cardR.right - 8, cardR.bottom - 4};
    DrawTextW(dc, widen(la.explanation).c_str(), -1, &leR, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    cy += 80;
  }

  // Clinical flags (H2O/Cr drop warning, Cho/NAA, etc.)
  for (const auto& fl : mv.flags) {
    RECT flR{left + pad, cy, left + pad + cw, cy + 54};
    HBRUSH fb = CreateSolidBrush(RGB(18, 24, 37));
    FillRect(dc, &flR, fb);
    DeleteObject(fb);
    RECT barR{flR.left, flR.top, flR.left + 3, flR.bottom};
    HBRUSH barB = CreateSolidBrush(fl.color);
    FillRect(dc, &barR, barB);
    DeleteObject(barB);

    SelectObject(dc, fBold);
    SetTextColor(dc, fl.color);
    RECT tR{flR.left + 10, flR.top + 4, flR.right - 8, flR.top + 20};
    DrawTextW(dc, widen(fl.title).c_str(), -1, &tR, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(dc, fTiny);
    SetTextColor(dc, RGB(180, 194, 212));
    RECT bR{flR.left + 10, flR.top + 20, flR.right - 8, flR.bottom - 3};
    DrawTextW(dc, widen(fl.text).c_str(), -1, &bR, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    cy += 60;
  }

  const int totalContentH = (cy + mv.scrollY) - scrollTop;
  const int visH = std::max(1, height - scrollTop);
  mv.maxScrollY = std::max(0, totalContentH - visH + 16);
  mv.scrollY = std::clamp(mv.scrollY, 0, mv.maxScrollY);

  RestoreDC(dc, savedDc);

  // Subtle vertical scrollbar indicator when clinical cards overflow
  if (mv.maxScrollY > 0 && visH > 30) {
    const int trackTop = scrollTop + 4;
    const int trackH = std::max(24, visH - 8);
    const int thumbH = std::clamp(static_cast<int>(trackH * (static_cast<double>(visH) / std::max(1, totalContentH))), 26, trackH);
    const int thumbTop = trackTop + static_cast<int>(static_cast<double>(mv.scrollY) / std::max(1, mv.maxScrollY) * (trackH - thumbH));
    RECT sbR{left + panelW - 6, thumbTop, left + panelW - 2, thumbTop + thumbH};
    HBRUSH sbB = CreateSolidBrush(RGB(71, 85, 105));
    FillRect(dc, &sbR, sbB);
    DeleteObject(sbB);
  }

  // Hover tooltip over toolbar chips
  if (mv.hoverX >= left && mv.hoverX < left + panelW && mv.hoverY >= top && mv.hoverY < height) {
    for (const auto& h : mv.hits) {
      if (mv.hoverX >= h.rect.left && mv.hoverX < h.rect.right &&
          mv.hoverY >= h.rect.top && mv.hoverY < h.rect.bottom && !h.tip.empty()) {
        SelectObject(dc, fSmall);
        RECT calc{0, 0, 360, 0};
        DrawTextW(dc, h.tip.c_str(), -1, &calc, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        int tw = static_cast<int>(calc.right - calc.left) + 14;
        int tx = std::clamp(mv.hoverX - tw / 2, left + 4, left + panelW - tw - 4);
        int ty = h.rect.bottom + 4;
        RECT tipR{tx, ty, tx + tw, ty + 22};
        HBRUSH tb = CreateSolidBrush(RGB(15, 23, 42));
        HPEN tp = CreatePen(PS_SOLID, 1, RGB(71, 85, 105));
        HGDIOBJ ob = SelectObject(dc, tb);
        HGDIOBJ op = SelectObject(dc, tp);
        RoundRect(dc, tipR.left, tipR.top, tipR.right, tipR.bottom, 5, 5);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(tb); DeleteObject(tp);
        SetTextColor(dc, RGB(241, 245, 249));
        DrawTextW(dc, h.tip.c_str(), -1, &tipR, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        break;
      }
    }
  }

  DeleteObject(fTitle);
  DeleteObject(fBody);
  DeleteObject(fBold);
  DeleteObject(fSmall);
  DeleteObject(fTiny);
}

inline void mrsJumpCursorToVoxel(const mrs_ui::MrsVoxel& v) {
  if (!v.hasCenter) return;
  for (int k = 0; k < 3; ++k) g_cursor3d.mm[k] = v.centerLps[k];
  g_cursor3d.visible = true;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.depth > 1 && g_state.sliceCount > 1) {
    double ctVox[3] = {0.0, 0.0, 0.0};
    gridCoords(ct, v.centerLps, ctVox);
    const int targetSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                       0, std::max(g_state.sliceCount - 1, 0));
    g_state.sliceIndex = targetSlice;
    if (g_activePane >= 0 && g_activePane < kMaxPanes) {
      g_panes[g_activePane].sliceIndex = targetSlice;
    }
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
}

inline void dynPetJumpCursorToLps(const double lps[3]) {
  for (int k = 0; k < 3; ++k) g_cursor3d.mm[k] = lps[k];
  g_cursor3d.visible = true;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width > 0 && ct.height > 0 && ct.depth > 0) {
    double ctVox[3] = {0.0, 0.0, 0.0};
    gridCoords(ct, lps, ctVox);
    const int nativeSlice = std::clamp(static_cast<int>(std::llround(ctVox[2])),
                                       0, std::max(g_state.sliceCount - 1, 0));
    const int paneCount = std::clamp(g_layout, 1, kMaxPanes);
    for (int p = 0; p < paneCount; ++p) {
      const int vm = g_panes[p].viewMode;
      if (vm == 0) {
        g_panes[p].sliceIndex = nativeSlice;
      } else if (vm >= 1 && vm <= 3) {
        const MprAxes axes = mprAxes(vm);
        const int limit = axisSize(axes.fixedAxis);
        if (limit > 0) {
          g_panes[p].mprIndex = std::clamp(
              static_cast<int>(std::llround(ctVox[axes.fixedAxis])), 0, limit - 1);
        }
      }
      g_paneDirty[p] = true;
    }
    const int ap = std::clamp(g_activePane, 0, kMaxPanes - 1);
    g_state.sliceIndex = g_panes[ap].sliceIndex;
    if (g_panes[ap].viewMode >= 1 && g_panes[ap].viewMode <= 3) {
      g_state.mprIndex = g_panes[ap].mprIndex;
      g_state.mprCenterPending = false;
    }
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
}

#include "fmri_result_integration.hpp"

inline void dynPetSyncMasksFromClasses(ModuleResultTab& tab,
                                       const std::vector<std::uint8_t>& classes,
                                       const pet::NiftiVolume& refVol) {
  if (!refVol.valid() || classes.size() != refVol.voxelCount()) return;
  const struct ClassSpec {
    std::uint8_t clsId;
    const char* label;
    std::uint32_t contour;
    std::uint32_t fill;
  } kSpecs[3] = {
      {2u, "Тип III · Вымывание", 0xFFF06464u, 0x66F06464u},
      {3u, "Тип II · Плато",      0xFFF5B747u, 0x66F5B747u},
      {1u, "Тип I · Рост",        0xFF5CC8FFu, 0x665CC8FFu},
  };
  tab.masks.resize(3);
  tab.rawMasks.resize(3);
  tab.activeMasks.resize(3);
  for (int m = 0; m < 3; ++m) {
    MapOverlayState& ms = tab.masks[static_cast<std::size_t>(m)];
    ms.label = kSpecs[m].label;
    ms.loaded = true;
    ms.threshold = 0.5;
    ms.contourBgra = kSpecs[m].contour;
    ms.fillBgra = kSpecs[m].fill;
    ms.volume.dim[0] = refVol.dim[0];
    ms.volume.dim[1] = refVol.dim[1];
    ms.volume.dim[2] = refVol.dim[2];
    ms.volume.frames = 1;
    ms.volume.spacing[0] = refVol.spacing[0];
    ms.volume.spacing[1] = refVol.spacing[1];
    ms.volume.spacing[2] = refVol.spacing[2];
    ms.volume.origin[0] = refVol.origin[0];
    ms.volume.origin[1] = refVol.origin[1];
    ms.volume.origin[2] = refVol.origin[2];
    for (int a = 0; a < 3; ++a)
      for (int c = 0; c < 3; ++c) ms.volume.direction[a][c] = refVol.direction[a][c];
    const std::size_t nVox = refVol.voxelCount();
    ms.volume.values.assign(nVox, 0.0f);
    std::vector<std::uint8_t> bin(nVox, 0u);
    const bool visible = tab.dynPetView.showClassMask[m];
    if (visible) {
      for (std::size_t v = 0; v < nVox; ++v) {
        if (classes[v] == kSpecs[m].clsId) {
          ms.volume.values[v] = 1.0f;
          bin[v] = 1u;
        }
      }
    }
    ms.volume.minValue = 0.0f;
    ms.volume.maxValue = 1.0f;
    ms.bbox = pet::computeOverlayBBox(ms.volume, 0.5);
    tab.rawMasks[static_cast<std::size_t>(m)] = bin;
    tab.activeMasks[static_cast<std::size_t>(m)] = std::move(bin);
  }
  ++tab.editRevision;
  g_state.sliceDirty = true;
}

inline void dynPetSyncCursorVoxel(ModuleResultTab& tab, bool force = false) {
  auto& dv = tab.dynPetView;
  if (!dv.loaded) return;
  if (!dv.liveVolumesLoaded) dynpet_ui::loadLiveVolumes(dv);
  if (!dv.liveVols.refVolume()) return;
  if (!g_cursor3d.visible) return;
  const bool moved = !dv.hasLastSampledLps ||
                     std::fabs(g_cursor3d.mm[0] - dv.lastSampledLps[0]) > 1e-3 ||
                     std::fabs(g_cursor3d.mm[1] - dv.lastSampledLps[1]) > 1e-3 ||
                     std::fabs(g_cursor3d.mm[2] - dv.lastSampledLps[2]) > 1e-3;
  if (!force && !moved) return;
  for (int k = 0; k < 3; ++k) dv.lastSampledLps[k] = g_cursor3d.mm[k];
  dv.hasLastSampledLps = true;
  dv.cursorVoxel = pet::dynpet::sampleVoxelTacAtLps(dv.liveVols, g_cursor3d.mm, dv.thr);
}

inline void dynPetRecomputeLive(ModuleResultTab& tab) {
  auto& dv = tab.dynPetView;
  if (!dv.loaded) return;
  if (!dynpet_ui::loadLiveVolumes(dv)) return;
  const pet::dynpet::RecomputeResult res = pet::dynpet::recomputeClusters(dv.liveVols, dv.thr);
  if (!res.ok) return;
  dynpet_ui::applyRecomputeResult(dv, res);
  if (const pet::NiftiVolume* ref = dv.liveVols.refVolume()) {
    dynPetSyncMasksFromClasses(tab, res.classMask, *ref);
  }
  dynPetSyncCursorVoxel(tab, true);
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

inline void dynPetCycleUnderlay(ModuleResultTab& tab) {
  if (g_seriesPanel.records.size() < 2) return;
  std::vector<int> cands;
  for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
    const auto& rec = g_seriesPanel.records[static_cast<std::size_t>(i)];
    if (rec.sliceCount > 0 && rec.sliceCount < 10) continue;
    std::string d = rec.description;
    for (char& ch : d) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (d.find("SCOUT") != std::string::npos || d.find("TOPOGRAM") != std::string::npos ||
        d.find("LOCALIZER") != std::string::npos) continue;
    cands.push_back(i);
  }
  if (cands.size() < 2) return;
  int curPos = -1;
  for (int p = 0; p < static_cast<int>(cands.size()); ++p) {
    if (g_seriesPanel.records[static_cast<std::size_t>(cands[static_cast<std::size_t>(p)])].uid ==
        g_state.series.seriesInstanceUid) {
      curPos = p;
      break;
    }
  }
  const int nextIdx = cands[static_cast<std::size_t>((curPos + 1) % static_cast<int>(cands.size()))];
  applySeriesToPane(nextIdx, 0);
  tab.preferredSeriesUid = g_state.series.seriesInstanceUid;
  tab.seriesDescription = widen(g_state.series.description.empty() ? g_state.series.studyDescription
                                                                   : g_state.series.description);
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

inline bool exportDynPetVoxelCardPng(ModuleResultTab& tab) {
  auto& dv = tab.dynPetView;
  if (!dv.loaded) return false;

  // 1. Determine target voxel (live cursor voxel, or fallback to selected cluster peak / overall peak)
  pet::dynpet::VoxelTac vox = dv.cursorVoxel;
  double targetLps[3] = {0.0, 0.0, 0.0};
  bool hasTargetLps = false;
  if (vox.valid) {
    for (int k = 0; k < 3; ++k) targetLps[k] = vox.lps[k];
    hasTargetLps = true;
  } else {
    if (g_cursor3d.visible) {
      for (int k = 0; k < 3; ++k) targetLps[k] = g_cursor3d.mm[k];
      hasTargetLps = true;
    } else if (dv.selectedCluster >= 0 &&
               dv.selectedCluster < static_cast<int>(dv.clusters.size()) &&
               dv.clusters[static_cast<std::size_t>(dv.selectedCluster)].hasCenter) {
      const auto& c = dv.clusters[static_cast<std::size_t>(dv.selectedCluster)];
      for (int k = 0; k < 3; ++k) targetLps[k] = c.centerLps[k];
      hasTargetLps = true;
    } else if (dv.hasPeakLps) {
      for (int k = 0; k < 3; ++k) targetLps[k] = dv.peakLps[k];
      hasTargetLps = true;
    }
    if (hasTargetLps) {
      if (!dv.liveVolumesLoaded) dynpet_ui::loadLiveVolumes(dv);
      if (dv.liveVols.canRecompute()) {
        vox = pet::dynpet::sampleVoxelTacAtLps(dv.liveVols, targetLps, dv.thr);
      }
    }
  }

  // 2. Active viewport geometry & underlay modality
  RECT client{};
  if (g_state.window) GetClientRect(g_state.window, &client);
  const int clientW = std::max(1, static_cast<int>(client.right - client.left));
  const int clientH = std::max(1, static_cast<int>(client.bottom - client.top));
  const int pane = std::clamp(g_activePane, 0, std::min(kMaxPanes, std::max(1, g_layout)) - 1);
  const int prevActiveSeriesPane = g_activeSeriesPane;
  struct PaneSeriesGuard {
    int prev;
    ~PaneSeriesGuard() { activatePaneSeries(prev); }
  } paneGuard{prevActiveSeriesPane};
  activatePaneSeries(pane);
  const PlaneView view = planeViewOf(pane, clientW, clientH);

  std::string planeLabel = "аксиальная";
  if (view.viewMode == 2) planeLabel = "корональная";
  else if (view.viewMode == 3) planeLabel = "сагиттальная";

  std::string modLabel = "MRI";
  if (g_state.series.modality == "CT") modLabel = "CT";
  else if (g_state.series.modality == "PT") modLabel = "PET";
  else if (g_state.series.modality == "MR") modLabel = "MRI";

  // 3. Render exact active slice (underlay anatomy with current W/L + active overlay/masks) into 660x660 BGRA
  constexpr int kSliceS = 660;
  std::vector<std::uint32_t> sliceBgra(static_cast<std::size_t>(kSliceS) * kSliceS, 0xFF05070Au);
  double crossNormX = 0.5;
  double crossNormY = 0.5;
  bool hasCrosshair = false;
  std::string overlayCaption;

  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width > 0 && ct.height > 0 && ct.depth > 0) {
    // Active pane series is already loaded in g_state via activatePaneSeries(pane).
    // Always read live g_state.windowWidth/windowLevel (never stale swapped-out g_paneSeries).
    const float ww = g_state.windowWidth;
    const float wl = g_state.windowLevel;

    int srcW = 0, srcH = 0;
    double spacingU = 1.0, spacingV = 1.0;
    std::vector<std::uint8_t> gray;

    if (view.viewMode == 0) {
      const std::int16_t* data = nullptr;
      std::string err;
      if (sliceFor(view.index, data, srcW, srcH, err) && data && srcW > 0 && srcH > 0) {
        spacingU = ct.spacingX > 0.001 ? ct.spacingX : 1.0;
        spacingV = ct.spacingY > 0.001 ? ct.spacingY : spacingU;
        gray.resize(static_cast<std::size_t>(srcW) * srcH);
        for (std::size_t i = 0; i < gray.size(); ++i) {
          gray[i] = dynpet_export::windowLevelToGray(static_cast<float>(data[i]), ww, wl);
        }
      }
    } else if (view.viewMode >= 1 && view.viewMode <= 3) {
      if (g_state.volumeVoxels.empty()) ensureVolume();
      if (!g_state.volumeVoxels.empty()) {
        const MprAxes axes = mprAxes(view.viewMode);
        const int uSize = axisSize(axes.u.axis);
        const int vSize = axisSize(axes.v.axis);
        const int fixedSize = axisSize(axes.fixedAxis);
        const int fixedIdx = std::clamp(view.index, 0, std::max(0, fixedSize - 1));
        if (uSize > 0 && vSize > 0) {
          srcW = uSize;
          srcH = vSize;
          spacingU = axisSpacing(axes.u.axis);
          spacingV = axisSpacing(axes.v.axis);
          gray.resize(static_cast<std::size_t>(srcW) * srcH, 0);
          const int vw = ct.width;
          const int vh = ct.height;
          const int vd = ct.depth;
          const std::size_t totalVox = g_state.volumeVoxels.size();
          for (int py = 0; py < srcH; ++py) {
            const int vv = axes.vFlip ? (vSize - 1 - py) : py;
            for (int px = 0; px < srcW; ++px) {
              const int uu = axes.u.sign < 0 ? (uSize - 1 - px) : px;
              int coord[3] = {0, 0, 0};
              coord[axes.u.axis] = uu;
              coord[axes.v.axis] = vv;
              coord[axes.fixedAxis] = fixedIdx;
              if (coord[0] >= 0 && coord[0] < vw && coord[1] >= 0 && coord[1] < vh &&
                  coord[2] >= 0 && coord[2] < vd) {
                const std::size_t idx = (static_cast<std::size_t>(coord[2]) * vh + coord[1]) * vw + coord[0];
                if (idx < totalVox) {
                  gray[static_cast<std::size_t>(py) * srcW + px] =
                      dynpet_export::windowLevelToGray(static_cast<float>(g_state.volumeVoxels[idx]), ww, wl);
                }
              }
            }
          }
        }
      }
    }

    if (srcW > 0 && srcH > 0 && !gray.empty()) {
      double scaleX = 1.0, scaleY = 1.0;
      dynpet_export::rasterizeUnderlaySliceBgra(gray.data(), srcW, srcH, g_state.map,
                                                spacingU, spacingV, kSliceS, sliceBgra,
                                                scaleX, scaleY, g_panes[pane].invert);

      // Build matching OverlayViewTransform for this kSliceS x kSliceS canvas
      pet::OverlayViewTransform vt;
      vt.areaLeft = 0;
      vt.areaTop = 0;
      vt.areaRight = kSliceS;
      vt.areaBottom = kSliceS;
      vt.viewWidth = srcW;
      vt.viewHeight = srcH;
      vt.panX = 0.0;
      vt.panY = 0.0;
      vt.scaleX = scaleX;
      vt.scaleY = scaleY;
      vt.viewMode = view.viewMode;
      vt.sliceIndex = view.index;
      if (view.viewMode >= 1 && view.viewMode <= 3) {
        const MprAxes axes = mprAxes(view.viewMode);
        vt.uAxis = axes.u.axis;
        vt.uSign = axes.u.sign;
        vt.uSize = axisSize(axes.u.axis);
        vt.vAxis = axes.v.axis;
        vt.vFlip = axes.vFlip;
        vt.vSize = axisSize(axes.v.axis);
        vt.fixedAxis = axes.fixedAxis;
      }

      // Composite EXACTLY the currently displayed overlay(s) in ONE shared BGRA buffer,
      // matching drawActiveModuleOverlays() + PSOverlay in main.cpp pixel-for-pixel:
      // masks overwrite map pixels in ovBuf, then ovBuf is alpha-blended ONCE over sliceBgra.
      std::vector<std::uint32_t> ovBuf(static_cast<std::size_t>(kSliceS) * kSliceS, 0u);
      MapOverlayState* paneMap = tabMapForPane(tab, pane);
      bool drewMap = false;
      bool drewMask = false;
      std::string mapName;
      if (tab.showMap && paneMap && paneMap->loaded && paneMap->volume.valid()) {
        const double low = paneMap->threshold;
        const double high = paneMap->upper > low ? paneMap->upper : static_cast<double>(paneMap->volume.maxValue);
        pet::rasterizeMapOverlayBGRA(ovBuf.data(), kSliceS, kSliceS, ct, paneMap->volume, paneMap->bbox,
                                     vt, low, high, true, paneMap->palette, paneMap->smooth, paneMap->opacity);
        drewMap = true;
        mapName = paneMap->label;
      }
      if (tab.showMasks) {
        for (const MapOverlayState& mask : tab.masks) {
          if (mask.loaded && mask.visible && mask.volume.valid()) {
            pet::rasterizeMaskOverlayBGRA(ovBuf.data(), kSliceS, kSliceS, ct, mask.volume, mask.bbox,
                                          vt, mask.threshold, mask.contourBgra, mask.fillBgra,
                                          tab.maskFill, tab.maskOpacity);
            drewMask = true;
          }
        }
      }
      if (drewMap || drewMask) {
        dynpet_export::compositeSinglePassOverlayBgra(sliceBgra, ovBuf);
      }

      if (drewMap && drewMask) overlayCaption = mapName + " + кластеры · " + planeLabel;
      else if (drewMap) overlayCaption = mapName + " · " + planeLabel;
      else if (drewMask) overlayCaption = "кластеры · " + planeLabel;
      else overlayCaption = "анатомия · " + planeLabel;

      // Project targetLps -> normalized crosshair position inside kSliceS x kSliceS
      if (hasTargetLps) {
        double ctVox[3] = {0.0, 0.0, 0.0};
        gridCoords(ct, targetLps, ctVox);
        double px = 0.0, py = 0.0;
        if (view.viewMode == 0) {
          px = ctVox[0];
          py = ctVox[1];
        } else {
          px = vt.uSign < 0 ? (static_cast<double>(vt.uSize - 1) - ctVox[vt.uAxis]) : ctVox[vt.uAxis];
          py = vt.vFlip ? (static_cast<double>(vt.vSize - 1) - ctVox[vt.vAxis]) : ctVox[vt.vAxis];
        }
        const double nx = 0.5 + (px / std::max(1.0, static_cast<double>(srcW)) - 0.5) * scaleX;
        const double ny = 0.5 + (py / std::max(1.0, static_cast<double>(srcH)) - 0.5) * scaleY;
        crossNormX = std::clamp(nx, 0.0, 1.0);
        crossNormY = std::clamp(ny, 0.0, 1.0);
        hasCrosshair = true;
      }
    }
  }

  // 4. Populate VoxelCardInput
  dynpet_export::VoxelCardInput card;
  card.modalityLabel = modLabel;
  card.planeLabel = planeLabel;
  card.sliceNumber1Based = view.index + 1;
  {
    auto cleanDicomName = [](std::string s) {
      for (char& ch : s) {
        if (ch == '^') ch = ' ';
      }
      std::string out;
      bool prevSpace = true;
      for (char ch : s) {
        const bool sp = (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n');
        if (sp) {
          if (!prevSpace) out.push_back(' ');
        } else {
          out.push_back(ch);
        }
        prevSpace = sp;
      }
      while (!out.empty() && out.back() == ' ') out.pop_back();
      return out;
    };
    const std::string pat = cleanDicomName(g_state.series.patientName);
    const std::string desc = !g_state.series.description.empty()
                                 ? g_state.series.description
                                 : narrow(tab.seriesDescription);
    if (!pat.empty() && !desc.empty()) {
      card.studyLabel = pat + " · " + desc;
    } else if (!pat.empty()) {
      card.studyLabel = pat;
    } else if (!desc.empty()) {
      card.studyLabel = desc;
    } else if (!dv.baseFolder.empty() &&
               dv.baseFolder.find("pet-viewer-pacs-") == std::string::npos) {
      card.studyLabel = dv.baseFolder;
    }
  }
  card.overlayCaption = overlayCaption.empty() ? ("кластеры · " + planeLabel) : overlayCaption;
  card.sliceW = kSliceS;
  card.sliceH = kSliceS;
  card.sliceBgra = std::move(sliceBgra);
  card.crossNormX = crossNormX;
  card.crossNormY = crossNormY;
  card.hasCrosshair = hasCrosshair;
  card.sigTimeFromMin = dv.thr.sigTimeFrom;
  card.hasThrSul = dv.hasSulThreshold || (dv.thr.sulThreshold > 0.0);
  card.thrSul = dv.thr.sulThreshold;
  card.thrTbr = dv.thr.tbrThreshold;
  card.thrUsePeak = (dv.thr.maskMetric == 0);
  card.thrDelta = dv.thr.deltaTbr;
  card.thrMinCluster = dv.thr.minClusterSize;
  card.peakVolumeMl = dv.peakVolumeMl > 0.0 ? dv.peakVolumeMl : 1.0;
  card.peakRadiusMm = std::cbrt(3.0 * card.peakVolumeMl * 1000.0 / (4.0 * 3.14159265358979323846));

  if (vox.valid) {
    card.voxI = vox.ijk[0];
    card.voxJ = vox.ijk[1];
    card.voxK = vox.ijk[2];
    card.curveClass = (vox.klass == 2) ? "falling" : (vox.klass == 3 ? "plateau" : (vox.klass == 1 ? "rising" : "none"));
    card.slope = vox.slope;
    card.tbrMax = vox.tbrMax;
    card.tbrPeak = vox.tbrPeak;
    card.hasSul = dv.liveVols.hasSul && (vox.sulMax > 0.0 || !vox.tacSul.empty());
    card.sulMax = vox.sulMax;
    card.hasTtp = (vox.ttpMin > 0.0);
    card.ttpMin = vox.ttpMin;
    card.inBrain = vox.inBrain ? 1 : 0;
    card.timesMin = dv.liveVols.timePointsMin;
    const bool useSul = (dv.chartMode == 2 || dv.thr.curveMetric == 2) && !vox.tacSul.empty();
    const bool usePeak = (!useSul && dv.thr.curveMetric == 1 && !vox.tacPeak.empty());
    if (useSul) {
      card.metricLabel = "SULmax";
      card.values = vox.tacSul;
    } else if (usePeak) {
      card.metricLabel = "TBRpeak";
      card.values = vox.tacPeak;
    } else {
      card.metricLabel = "TBRmax";
      card.values = vox.tacTbr;
    }
  } else if (!dv.clusters.empty()) {
    const int ci = std::clamp(dv.selectedCluster, 0, static_cast<int>(dv.clusters.size()) - 1);
    const auto& c = dv.clusters[static_cast<std::size_t>(ci)];
    card.curveClass = c.curveClass;
    card.slope = c.slopeTbrPerMin;
    card.tbrMax = c.tbrMax;
    card.tbrPeak = c.tbrPeak;
    card.hasSul = c.sulMax > 0.0;
    card.sulMax = c.sulMax;
    card.hasTtp = c.ttpMin > 0.0;
    card.ttpMin = c.ttpMin;
    card.inBrain = 1;
    card.timesMin = dv.timePointsMin;
    if (dv.chartMode == 2 && !c.tacSulMean.empty()) {
      card.metricLabel = "SULmax";
      card.values = c.tacSulMean;
    } else if (!c.tacTbrMax.empty() && dv.thr.curveMetric == 0) {
      card.metricLabel = "TBRmax";
      card.values = c.tacTbrMax;
    } else {
      card.metricLabel = (dv.thr.curveMetric == 1) ? "TBRpeak" : "TBRmax";
      card.values = !c.tacTbrMean.empty() ? c.tacTbrMean : c.tacTbrMax;
    }
  }

  // 5. Save File dialog
  const std::wstring defaultName = L"dynpet_voxel_" + std::to_wstring(card.voxI) + L"_" +
                                   std::to_wstring(card.voxJ) + L"_" + std::to_wstring(card.voxK) + L".png";
  wchar_t fileBuf[MAX_PATH] = {0};
  std::wcsncpy(fileBuf, defaultName.c_str(), MAX_PATH - 1);
  OPENFILENAMEW dlg{};
  dlg.lStructSize = sizeof(dlg);
  dlg.hwndOwner = g_state.window;
  dlg.lpstrFile = fileBuf;
  dlg.nMaxFile = MAX_PATH;
  dlg.lpstrFilter = L"PNG (*.png)\0*.png\0";
  dlg.lpstrTitle = L"Экспорт карточки вокселя DynPET в PNG";
  dlg.lpstrDefExt = L"png";
#ifdef _WIN32
  std::wstring initDir;
  if (!dv.baseFolder.empty()) {
    std::error_code dirEc;
    const std::filesystem::path dirP = pet::bundleUtf8ToPath(dv.baseFolder);
    if (std::filesystem::is_directory(dirP, dirEc)) {
      initDir = widePath(dirP);
      dlg.lpstrInitialDir = initDir.c_str();
    }
  }
#endif
  dlg.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!GetSaveFileNameW(&dlg)) return false;

  const std::wstring outPath(fileBuf);
  if (!dynpet_export::renderVoxelCardPng(card, narrow(outPath))) {
    dv.copiedToast = L"Ошибка сохранения PNG";
    tab.statusMsg = dv.copiedToast;
    return false;
  }

  const std::filesystem::path savedPath = nativePath(outPath);
  dv.copiedToast = L"PNG сохранён: " + savedPath.filename().wstring();
  tab.statusMsg = dv.copiedToast;
  return true;
}

inline void drawDynPetViewReportPanel(HDC dc, ModuleResultTab& tab, int left, int top, int panelW, int height) {
  dynpet_ui::DynPetViewState& dv = tab.dynPetView;
  dynPetSyncCursorVoxel(tab, false);
  dv.panelRect = RECT{left, top, left + panelW, height};
  tab.reportArea = dv.panelRect;
  dv.hits.clear();

  HBRUSH panelBg = CreateSolidBrush(RGB(14, 18, 28));
  FillRect(dc, &dv.panelRect, panelBg);
  DeleteObject(panelBg);

  HPEN divPen = CreatePen(PS_SOLID, 1, RGB(34, 46, 68));
  HGDIOBJ oldP = SelectObject(dc, divPen);
  MoveToEx(dc, left, top, nullptr);
  LineTo(dc, left, height);
  SelectObject(dc, oldP);
  DeleteObject(divPen);

  HFONT fTitle = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fBody = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fBold = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fSmall = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fTiny = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

  const int pad = 10;
  int y = top + 8;

  // Строка 1: Кластеры + иконки (прыжок к пику, сравнение, воксель, пороги, подложка, копирование, HTML)
  int x = left + pad;
  const int maxClusterPills = std::min(static_cast<int>(dv.clusters.size()), 5);
  for (int i = 0; i < maxClusterPills; ++i) {
    const auto& c = dv.clusters[static_cast<std::size_t>(i)];
    RECT r{x, y, x + 38, y + 24};
    const bool act = (!dv.compareAll && !dv.voxelMode && dv.selectedCluster == i);
    mrs_ui::drawChipBtn(dc, r, widen(c.id), act, c.color, fBold);
    dv.hits.push_back({r, 1, i,
                       L"Кластер " + widen(c.id) + L" (" + widen(c.classShort) +
                       L") — выбрать и перейти 3D-курсором"});
    x += 41;
  }
  if (!dv.clusters.empty()) {
    RECT rJump{x, y, x + 24, y + 24};
    mrs_ui::drawIconChip(dc, rJump, 1, false, RGB(56, 189, 248));
    dv.hits.push_back({rJump, 2, dv.selectedCluster, L"Перевести 3D-курсор в пик выбранного кластера"});
    x += 27;
  }
  if (dv.clusters.size() >= 2) {
    RECT rCmp{x, y, x + 26, y + 24};
    mrs_ui::drawIconChip(dc, rCmp, 2, dv.compareAll, RGB(56, 189, 248));
    dv.hits.push_back({rCmp, 3, 0, L"Сравнить TAC-кривые всех кластеров"});
    x += 29;
  }
  {
    RECT rVox{x, y, x + 36, y + 24};
    mrs_ui::drawChipBtn(dc, rVox, L"Вкс", dv.voxelMode, RGB(56, 189, 248), fTiny);
    dv.hits.push_back({rVox, 11, 0, L"Режим вокселя: акцент на кривой точки под 3D-курсором (клик по любому месту среза)"});
    x += 39;
  }

  int rx = left + panelW - pad;
  if (!dv.htmlReportPath.empty() || !tab.reportPath.empty()) {
    RECT rHtml{rx - 24, y, rx, y + 24};
    mrs_ui::drawIconChip(dc, rHtml, 4, false, RGB(56, 189, 248));
    dv.hits.push_back({rHtml, 10, 0, L"Открыть полный HTML-отчёт DynPET"});
    rx -= 27;
  }
  if (!dv.reportText.empty()) {
    RECT rCopy{rx - 24, y, rx, y + 24};
    mrs_ui::drawIconChip(dc, rCopy, 3, !dv.copiedToast.empty(), RGB(34, 197, 94));
    dv.hits.push_back({rCopy, 9, 0, L"Скопировать протокол DynPET (с текущими порогами)"});
    rx -= 27;
  }
  {
    RECT rPng{rx - 24, y, rx, y + 24};
    mrs_ui::drawIconChip(dc, rPng, 6, false, RGB(56, 189, 248));
    dv.hits.push_back({rPng, 28, 0, L"Экспорт карточки вокселя в PNG"});
    rx -= 27;
  }
  {
    RECT rThr{rx - 26, y, rx, y + 24};
    mrs_ui::drawChipBtn(dc, rThr, L"⚙", dv.showThresholds, RGB(245, 183, 71), fBold);
    dv.hits.push_back({rThr, 12, 0, L"Показать/скрыть живые пороги расчёта кластеров"});
    rx -= 29;
  }
  if (g_seriesPanel.records.size() >= 2) {
    RECT rUnd{rx - 38, y, rx, y + 24};
    mrs_ui::drawChipBtn(dc, rUnd, L"Слой", false, RGB(148, 163, 184), fTiny);
    dv.hits.push_back({rUnd, 13, 0, L"Сменить подложку (КТ / МРТ / ПЭТ): " + tab.seriesDescription});
    rx -= 41;
  }
  y += 28;

  // Строка 2: Наложения (Класт. / TBR / Peak / SUL / Slope) + Режим графика + Слои кривой
  x = left + pad;
  {
    RECT rCl{x, y, x + 44, y + 22};
    mrs_ui::drawChipBtn(dc, rCl, L"Класт", tab.showMasks && !tab.showMap, RGB(240, 100, 100), fTiny);
    dv.hits.push_back({rCl, 14, 0, L"Показать цветные кластеры (Тип III/II/I) поверх анатомии"});
    x += 47;
  }
  for (int i = 0; i < static_cast<int>(tab.maps.size()) && i < 4; ++i) {
    std::wstring shortLbl = widen(tab.maps[static_cast<std::size_t>(i)].label);
    if (shortLbl.find(L"TBRpeak") != std::wstring::npos) shortLbl = L"Peak";
    else if (shortLbl.find(L"TBRmax") != std::wstring::npos) shortLbl = L"TBR";
    else if (shortLbl.find(L"SUL") != std::wstring::npos) shortLbl = L"SUL";
    else if (shortLbl.find(L"Slope") != std::wstring::npos || shortLbl.find(L"Наклон") != std::wstring::npos) shortLbl = L"Slope";
    RECT r{x, y, x + 40, y + 22};
    const bool act = (tab.showMap && tab.activeMapIndex == i);
    mrs_ui::drawChipBtn(dc, r, shortLbl, act, RGB(56, 189, 248), fTiny);
    dv.hits.push_back({r, 4, i, L"Параметрическая карта: " + widen(tab.maps[static_cast<std::size_t>(i)].label)});
    x += 43;
  }
  x += 4;
  const wchar_t* modeLabels[3] = {L"TBR", L"Бол.", L"SUL"};
  const wchar_t* modeTips[3] = {
      L"Кривая TBR(t) в окне анализа",
      L"Полная кривая TBR(t) включая болюсную фазу",
      L"Кривая активности SUL(t) и фона"
  };
  for (int m = 0; m < 3; ++m) {
    RECT r{x, y, x + 36, y + 22};
    mrs_ui::drawChipBtn(dc, r, modeLabels[m], dv.chartMode == m, RGB(168, 85, 247), fTiny);
    dv.hits.push_back({r, 5, m, modeTips[m]});
    x += 39;
  }
  rx = left + panelW - pad;
  {
    RECT rBg{rx - 32, y, rx, y + 22};
    mrs_ui::drawChipBtn(dc, rBg, L"Фон", dv.showBgCurve, RGB(110, 128, 155), fTiny);
    dv.hits.push_back({rBg, 6, 3, L"Показать/скрыть фон"});
    rx -= 35;
    RECT rSl{rx - 36, y, rx, y + 22};
    mrs_ui::drawChipBtn(dc, rSl, L"Накл", dv.showSlopeFit, RGB(226, 232, 240), fTiny);
    dv.hits.push_back({rSl, 6, 2, L"Показать/скрыть линию наклона (slope)"});
    rx -= 39;
    RECT rPk{rx - 32, y, rx, y + 22};
    mrs_ui::drawChipBtn(dc, rPk, L"Пик", dv.showPeakCurve, RGB(255, 198, 112), fTiny);
    dv.hits.push_back({rPk, 6, 1, L"Показать/скрыть кривую пика (сфера 1 см³ / макс.)"});
  }
  y += 26;

  // Основной график TAC + мини-график болюса
  const int plotH = 166;
  dv.plotRect = RECT{left + pad, y, left + panelW - pad, y + plotH};
  dynpet_ui::drawTacPlot(dc, dv, dv.plotRect, false, fSmall, fTiny);
  y += plotH + 4;

  const int miniH = 44;
  dv.miniPlotRect = RECT{left + pad, y, left + panelW - pad, y + miniH};
  dynpet_ui::drawTacPlot(dc, dv, dv.miniPlotRect, true, fSmall, fTiny);
  y += miniH + 5;

  // Живая строка вокселя под 3D-курсором
  {
    RECT vr{left + pad, y, left + panelW - pad, y + 22};
    HBRUSH vb = CreateSolidBrush(RGB(18, 28, 44));
    FillRect(dc, &vr, vb);
    DeleteObject(vb);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, fTiny);
    if (dv.cursorVoxel.valid) {
      const auto& vx = dv.cursorVoxel;
      const COLORREF vc = vx.klass == 2 ? RGB(240, 100, 100)
                                        : (vx.klass == 3 ? RGB(245, 183, 71) : RGB(92, 200, 255));
      const wchar_t* kName = vx.klass == 2 ? L"Тип III" : (vx.klass == 3 ? L"Тип II" : L"Тип I");
      RECT dot{vr.left + 6, vr.top + 7, vr.left + 13, vr.top + 14};
      HBRUSH db = CreateSolidBrush(vc);
      FillRect(dc, &dot, db);
      DeleteObject(db);
      wchar_t vbuf[200];
      std::swprintf(vbuf, 200,
                    L"Воксель (%d,%d,%d) · %ls · TBR=%.2f · Сф=%.2f · SUL=%.2f · sl=%+.3f · TTP=%.0fм",
                    vx.ijk[0], vx.ijk[1], vx.ijk[2], kName, vx.tbrMax, vx.tbrPeak, vx.sulMax,
                    vx.slope, vx.ttpMin);
      SetTextColor(dc, RGB(214, 232, 252));
      RECT vt{vr.left + 18, vr.top, vr.right - 4, vr.bottom};
      DrawTextW(dc, vbuf, -1, &vt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
      SetTextColor(dc, RGB(130, 148, 174));
      RECT vt{vr.left + 8, vr.top, vr.right - 4, vr.bottom};
      DrawTextW(dc, L"Кликните в любую точку мозга (3D-курсор), чтобы увидеть кривую TAC вокселя",
                -1, &vt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    SelectObject(dc, of);
    y += 26;
  }

  // 4 KPI-карточки (живые!)
  const int kpiW = (panelW - pad * 2 - 18) / 4;
  const int kpiH = 40;
  auto drawKpi = [&](int idx, const wchar_t* lbl, const std::wstring& val, COLORREF accent) {
    RECT r{left + pad + idx * (kpiW + 6), y, left + pad + idx * (kpiW + 6) + kpiW, y + kpiH};
    HBRUSH kb = CreateSolidBrush(RGB(20, 27, 42));
    FillRect(dc, &r, kb);
    DeleteObject(kb);
    RECT bar{r.left, r.top, r.left + 3, r.bottom};
    HBRUSH ab = CreateSolidBrush(accent);
    FillRect(dc, &bar, ab);
    DeleteObject(ab);
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, fTiny);
    SetTextColor(dc, RGB(140, 158, 186));
    RECT rl{r.left + 7, r.top + 3, r.right - 4, r.top + 16};
    DrawTextW(dc, lbl, -1, &rl, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, fTitle);
    SetTextColor(dc, RGB(238, 244, 255));
    RECT rv{r.left + 7, r.top + 17, r.right - 4, r.bottom - 2};
    DrawTextW(dc, val.c_str(), -1, &rv, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
  };
  wchar_t kb1[32], kb2[32], kb3[32], kb4[32];
  std::swprintf(kb1, 32, L"%.2f см³", dv.btvMl);
  if (dv.hasTbrPeak) std::swprintf(kb2, 32, L"%.2f", dv.tbrPeak); else std::swprintf(kb2, 32, L"—");
  if (dv.hasTbrMax) std::swprintf(kb3, 32, L"%.2f", dv.tbrMax); else std::swprintf(kb3, 32, L"—");
  if (dv.hasPeakTime) std::swprintf(kb4, 32, L"%.0f мин", dv.peakTimeMin); else std::swprintf(kb4, 32, L"—");
  drawKpi(0, L"BTV (объём)", kb1, RGB(56, 189, 248));
  drawKpi(1, L"TBRpeak (1см³)", kb2, RGB(240, 100, 100));
  drawKpi(2, L"TBRmax", kb3, RGB(245, 183, 71));
  drawKpi(3, L"TTP", kb4, RGB(92, 200, 255));
  y += kpiH + 6;

  // Полоса распределения + кликабельные чипы вкл/выкл масок Тип III / II / I
  if (dv.nSignificant > 0) {
    const int bw = panelW - pad * 2;
    const int bh = 8;
    const int wFall = static_cast<int>(std::lround(bw * static_cast<double>(dv.nFalling) / dv.nSignificant));
    const int wPlat = static_cast<int>(std::lround(bw * static_cast<double>(dv.nPlateau) / dv.nSignificant));
    const int wRise = std::max(0, bw - wFall - wPlat);
    int bx = left + pad;
    auto fillSeg = [&](int w, COLORREF col) {
      if (w <= 0) return;
      RECT sr{bx, y, bx + w, y + bh};
      HBRUSH sb = CreateSolidBrush(col);
      FillRect(dc, &sr, sb);
      DeleteObject(sb);
      bx += w;
    };
    fillSeg(wFall, RGB(240, 100, 100));
    fillSeg(wPlat, RGB(245, 183, 71));
    fillSeg(wRise, RGB(92, 200, 255));
    y += bh + 4;
  }
  {
    const int cw3 = (panelW - pad * 2 - 12) / 3;
    const COLORREF cols[3] = {RGB(240, 100, 100), RGB(245, 183, 71), RGB(92, 200, 255)};
    wchar_t cLbl[3][48];
    std::swprintf(cLbl[0], 48, L"III Вымыв %.1fсм³", dv.btvFallingMl);
    std::swprintf(cLbl[1], 48, L"II Плато %.1fсм³", dv.btvPlateauMl);
    std::swprintf(cLbl[2], 48, L"I Рост %.1fсм³", dv.btvRisingMl);
    for (int k = 0; k < 3; ++k) {
      RECT cr{left + pad + k * (cw3 + 6), y, left + pad + k * (cw3 + 6) + cw3, y + 20};
      mrs_ui::drawChipBtn(dc, cr, cLbl[k], dv.showClassMask[k], cols[k], fTiny);
      dv.hits.push_back({cr, 15, k, L"Показать/скрыть маску этого класса кривой на анатомии"});
    }
    y += 25;
  }

  const int scrollTop = y;
  const int scrollBottom = height - 22;
  dv.scrollRect = RECT{left + pad, scrollTop, left + panelW - pad, std::max(scrollTop + 20, scrollBottom)};

  const int saved = SaveDC(dc);
  IntersectClipRect(dc, dv.scrollRect.left, dv.scrollRect.top, dv.scrollRect.right, dv.scrollRect.bottom);
  int cy = scrollTop - dv.scrollY;
  const int cw = dv.scrollRect.right - dv.scrollRect.left - 8;

  // Секция живых порогов (полный паритет с веб-просмотром DynPET!)
  if (dv.showThresholds) {
    const int boxTop = cy;
    const int boxH = 114;
    RECT tb{dv.scrollRect.left, boxTop, dv.scrollRect.left + cw, boxTop + boxH};
    HBRUSH tbg = CreateSolidBrush(RGB(18, 24, 38));
    FillRect(dc, &tb, tbg);
    DeleteObject(tbg);

    int ty = boxTop + 5;
    const int colW = (cw - 14) / 2;
    auto drawStepper = [&](int col, int rowY, const wchar_t* lbl, const wchar_t* valStr, int kind, const wchar_t* tip) {
      const int cx = dv.scrollRect.left + 5 + col * (colW + 4);
      SetBkMode(dc, TRANSPARENT);
      HGDIOBJ of = SelectObject(dc, fTiny);
      SetTextColor(dc, RGB(156, 174, 200));
      RECT lr{cx, rowY, cx + colW - 86, rowY + 20};
      DrawTextW(dc, lbl, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      RECT rMinus{cx + colW - 84, rowY, cx + colW - 64, rowY + 20};
      RECT rVal{cx + colW - 62, rowY, cx + colW - 22, rowY + 20};
      RECT rPlus{cx + colW - 20, rowY, cx + colW, rowY + 20};
      mrs_ui::drawChipBtn(dc, rMinus, L"−", false, RGB(56, 189, 248), fBold);
      mrs_ui::drawChipBtn(dc, rPlus, L"+", false, RGB(56, 189, 248), fBold);
      HBRUSH vb = CreateSolidBrush(RGB(26, 35, 52));
      FillRect(dc, &rVal, vb);
      DeleteObject(vb);
      SetTextColor(dc, RGB(255, 214, 96));
      DrawTextW(dc, valStr, -1, &rVal, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      if (rowY + 20 > scrollTop && rowY < scrollBottom) {
        dv.hits.push_back({rMinus, kind, -1, std::wstring(L"Уменьшить ") + tip});
        dv.hits.push_back({rPlus, kind, +1, std::wstring(L"Увеличить ") + tip});
      }
      SelectObject(dc, of);
    };

    wchar_t v1[16], v2[16], v3[16], v4[16], v5[16];
    std::swprintf(v1, 16, L"%.2f", dv.thr.tbrThreshold);
    std::swprintf(v2, 16, L"%.2f", dv.thr.sulThreshold);
    std::swprintf(v3, 16, L"%.2f", dv.thr.deltaTbr);
    std::swprintf(v4, 16, L"%d", dv.thr.minClusterSize);
    std::swprintf(v5, 16, L"%.0fм", dv.thr.sigTimeFrom);

    drawStepper(0, ty, L"TBR >", v1, 20, L"порог TBR (±0.1)");
    drawStepper(1, ty, L"SUL >", v2, 21, L"порог SULmax (±0.1)");
    ty += 24;
    drawStepper(0, ty, L"ΔTBR >", v3, 22, L"порог тренда ΔTBR (±0.05)");
    drawStepper(1, ty, L"Мин.кл.", v4, 23, L"мин. размер кластера (±5 вокс.)");
    ty += 24;
    drawStepper(0, ty, L"Slope с", v5, 24, L"минуту начала анализа slope (±1 мин)");

    // Кнопка сброса порогов к значениям из отчёта
    {
      const int rx2 = dv.scrollRect.left + 5 + colW + 4;
      RECT rReset{rx2, ty, rx2 + colW, ty + 20};
      mrs_ui::drawChipBtn(dc, rReset, L"↺ Из отчёта", false, RGB(148, 163, 184), fTiny);
      if (ty + 20 > scrollTop && ty < scrollBottom) {
        dv.hits.push_back({rReset, 27, 0, L"Сбросить все пороги к исходным значениям из отчёта"});
      }
    }
    ty += 25;

    // Переключатели: Порог TBR по (Сфера 1см³ / Воксель) и Классы по кривой (TBRmax / TBRpeak / SUL)
    {
      int mx = dv.scrollRect.left + 5;
      RECT rPk{mx, ty, mx + 68, ty + 20};
      RECT rVx{mx + 71, ty, mx + 126, ty + 20};
      mrs_ui::drawChipBtn(dc, rPk, L"Сфера 1см³", dv.thr.maskMetric == 0, RGB(56, 189, 248), fTiny);
      mrs_ui::drawChipBtn(dc, rVx, L"Воксель", dv.thr.maskMetric == 1, RGB(56, 189, 248), fTiny);
      if (ty + 20 > scrollTop && ty < scrollBottom) {
        dv.hits.push_back({rPk, 25, 0, L"Порог TBR по среднему в сфере 1 см³ (устойчиво к шуму)"});
        dv.hits.push_back({rVx, 25, 1, L"Порог TBR по одному вокселю"});
      }
      mx += 136;
      const wchar_t* cmLbl[3] = {L"TBRmx", L"TBRpk", L"SUL"};
      for (int cmi = 0; cmi < 3; ++cmi) {
        RECT rCm{mx, ty, mx + 44, ty + 20};
        mrs_ui::drawChipBtn(dc, rCm, cmLbl[cmi], dv.thr.curveMetric == cmi, RGB(168, 85, 247), fTiny);
        if (ty + 20 > scrollTop && ty < scrollBottom) {
          dv.hits.push_back({rCm, 26, cmi, L"Классифицировать наклон кривой по этой метрике"});
        }
        mx += 47;
      }
    }

    cy += boxH + 8;
  }

  if (!dv.clusters.empty()) {
    HGDIOBJ of = SelectObject(dc, fTiny);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(136, 156, 188));
    RECT hdr{dv.scrollRect.left, cy, dv.scrollRect.left + cw, cy + 16};
    DrawTextW(dc, L"ID   Класс          Объём      TBRpk   TBRmx   TTP     Наклон", -1, &hdr,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    cy += 18;

    for (int i = 0; i < static_cast<int>(dv.clusters.size()); ++i) {
      const auto& c = dv.clusters[static_cast<std::size_t>(i)];
      RECT rowR{dv.scrollRect.left, cy, dv.scrollRect.left + cw, cy + 22};
      const bool sel = (!dv.compareAll && !dv.voxelMode && dv.selectedCluster == i);
      HBRUSH rb = CreateSolidBrush(sel ? RGB(28, 40, 62) : (i % 2 ? RGB(17, 22, 34) : RGB(14, 18, 28)));
      FillRect(dc, &rowR, rb);
      DeleteObject(rb);
      RECT dot{rowR.left + 4, rowR.top + 7, rowR.left + 10, rowR.top + 13};
      HBRUSH db = CreateSolidBrush(c.color);
      FillRect(dc, &dot, db);
      DeleteObject(db);

      wchar_t line[160];
      std::swprintf(line, 160, L"%-3ls %-10ls %5.2fсм³  %5.2f   %5.2f  %4.0fм  %+.3f",
                    widen(c.id).c_str(), widen(c.classShort).c_str(),
                    c.volumeMl, c.tbrPeak, c.tbrMax, c.ttpMin, c.slopeTbrPerMin);
      SetTextColor(dc, sel ? RGB(244, 248, 255) : RGB(204, 216, 234));
      RECT tr{rowR.left + 14, rowR.top, rowR.right - 4, rowR.bottom};
      DrawTextW(dc, line, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      if (rowR.bottom > scrollTop && rowR.top < scrollBottom) {
        dv.hits.push_back({rowR, 1, i,
                           L"Клик: выбрать кластер " + widen(c.id) + L" и перейти 3D-курсором"});
      }
      cy += 23;
    }
    SelectObject(dc, of);
    cy += 8;
  }

  for (const auto& card : dv.cards) {
    const std::wstring wTitle = widen(card.title);
    const std::wstring wBody = widen(card.body);
    HGDIOBJ of = SelectObject(dc, fSmall);
    RECT calcR{0, 0, cw - 20, 0};
    DrawTextW(dc, wBody.c_str(), -1, &calcR, DT_LEFT | DT_WORDBREAK | DT_CALCRECT);
    const int cardH = 26 + static_cast<int>(calcR.bottom - calcR.top) + 10;

    RECT cR{dv.scrollRect.left, cy, dv.scrollRect.left + cw, cy + cardH};
    HBRUSH cb = CreateSolidBrush(RGB(20, 26, 40));
    FillRect(dc, &cR, cb);
    DeleteObject(cb);
    RECT acc{cR.left, cR.top, cR.left + 4, cR.bottom};
    HBRUSH ab = CreateSolidBrush(dynpet_ui::severityColor(card.severity));
    FillRect(dc, &acc, ab);
    DeleteObject(ab);

    SetBkMode(dc, TRANSPARENT);
    SelectObject(dc, fBold);
    SetTextColor(dc, RGB(236, 242, 252));
    RECT tR{cR.left + 10, cR.top + 5, cR.right - 8, cR.top + 22};
    DrawTextW(dc, wTitle.c_str(), -1, &tR, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);

    SelectObject(dc, fSmall);
    SetTextColor(dc, RGB(188, 202, 224));
    RECT bR{cR.left + 10, cR.top + 23, cR.right - 8, cR.bottom - 5};
    DrawTextW(dc, wBody.c_str(), -1, &bR, DT_LEFT | DT_TOP | DT_WORDBREAK);
    SelectObject(dc, of);
    cy += cardH + 6;
  }

  RestoreDC(dc, saved);

  const int totalContentH = (cy + dv.scrollY) - scrollTop;
  const int visH = std::max(1, static_cast<int>(dv.scrollRect.bottom - dv.scrollRect.top));
  dv.maxScroll = std::max(0, totalContentH - visH);
  dv.scrollY = std::clamp(dv.scrollY, 0, dv.maxScroll);

  if (dv.maxScroll > 0) {
    const int sbX = dv.scrollRect.right - 5;
    RECT track{sbX, dv.scrollRect.top, sbX + 4, dv.scrollRect.bottom};
    HBRUSH trB = CreateSolidBrush(RGB(22, 30, 44));
    FillRect(dc, &track, trB);
    DeleteObject(trB);
    const int thumbH = std::max(24, visH * visH / std::max(1, totalContentH));
    const int thumbY = dv.scrollRect.top +
                       static_cast<int>((visH - thumbH) * static_cast<double>(dv.scrollY) / dv.maxScroll);
    RECT thumb{sbX, thumbY, sbX + 4, thumbY + thumbH};
    HBRUSH thB = CreateSolidBrush(RGB(74, 102, 146));
    FillRect(dc, &thumb, thB);
    DeleteObject(thB);
  }

  RECT foot{left + pad, height - 22, left + panelW - pad, height - 4};
  std::wstring tipText = dv.copiedToast;
  if (tipText.empty() && dv.hoverX >= 0 && dv.hoverY >= 0) {
    for (const auto& h : dv.hits) {
      if (dv.hoverX >= h.rect.left && dv.hoverX < h.rect.right &&
          dv.hoverY >= h.rect.top && dv.hoverY < h.rect.bottom && !h.tip.empty()) {
        tipText = h.tip;
        break;
      }
    }
  }
  if (!tipText.empty()) {
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ of = SelectObject(dc, fTiny);
    SetTextColor(dc, dv.copiedToast.empty() ? RGB(154, 186, 232) : RGB(74, 222, 128));
    DrawTextW(dc, tipText.c_str(), -1, &foot, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
  }

  DeleteObject(fTitle);
  DeleteObject(fBody);
  DeleteObject(fBold);
  DeleteObject(fSmall);
  DeleteObject(fTiny);
}

inline void drawModuleReportPanel(HDC dc, int width, int height) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return;
  tab->panelExportPdf = tab->panelOpenReport = tab->reportArea = RECT{};
  tab->reportHoverRows.clear();
  if (!moduleReportPanelEffectiveVisible(width)) return;
  if (tab->mrsView.loaded) {
    const int pw = moduleActiveReportWidth(tab, width);
    drawMrsViewReportPanel(dc, *tab, width - pw, contentTopY(), pw, height);
    return;
  }
  if (tab->dynPetView.loaded) {
    const int pw = moduleActiveReportWidth(tab, width);
    drawDynPetViewReportPanel(dc, *tab, width - pw, contentTopY(), pw, height);
    return;
  }
  if (tab->fmriView.loaded) {
    const int pw = moduleActiveReportWidth(tab, width);
    fmriUpdateProbe(*tab);
    fmri_ui::drawFmriPanel(dc, tab->fmriView, width - pw, contentTopY(), pw, height);
    tab->reportArea = tab->fmriView.panelRect;
    return;
  }

  const int top = contentTopY();
  const int left = width - kModuleReportWidth;
  RECT panel{left, top, width, height};
  tab->reportArea = panel;

  HBRUSH bg = CreateSolidBrush(ui_tokens::kSurfaceElevated);
  FillRect(dc, &panel, bg);
  DeleteObject(bg);

  HPEN sep = CreatePen(PS_SOLID, 1, ui_tokens::kBorderHairline);
  HGDIOBJ op = SelectObject(dc, sep);
  MoveToEx(dc, left, top, nullptr);
  LineTo(dc, left, height);
  SelectObject(dc, op);
  DeleteObject(sep);

  const int footerH = 44;
  const int bodyBottom = std::max(top + 40, height - footerH);

  const int saved = SaveDC(dc);
  IntersectClipRect(dc, left + 1, top, width, bodyBottom);

  const int pad = 14;
  const int contentW = kModuleReportWidth - pad * 2;
  int y = top + pad - tab->reportScroll;
  const int yStart = y;

  SetTextColor(dc, RGB(236, 242, 252));
  RECT rTitle{left + pad, y, width - pad, y + 24};
  DrawTextW(dc, (L"Отчёт: " + tab->title).c_str(), -1, &rTitle,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  y += 26;

  if (!tab->patientName.empty() || !tab->studyDate.empty()) {
    SetTextColor(dc, RGB(144, 162, 188));
    std::wstring sub = tab->patientName;
    if (!tab->studyDate.empty()) {
      if (!sub.empty()) sub += L" · ";
      sub += tab->studyDate;
    }
    RECT rSub{left + pad, y, width - pad, y + 18};
    DrawTextW(dc, sub.c_str(), -1, &rSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += 22;
  }

  if (tab->postProcModified) {
    RECT badge{left + pad, y, width - pad, y + 24};
    HBRUSH bb = CreateSolidBrush(RGB(26, 48, 78));
    FillRect(dc, &badge, bb);
    DeleteObject(bb);
    SetTextColor(dc, RGB(148, 206, 255));
    std::wstring pp = L"Живой пересчёт · эрозия " + std::to_wstring(tab->erosionVoxels) + L" вокс.";
    if (tab->masksManuallyEdited) pp += L" · ручная правка";
    RECT bt{badge.left + 8, badge.top, badge.right - 8, badge.bottom};
    DrawTextW(dc, pp.c_str(), -1, &bt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += 30;
  }
  y += 4;

  if (!tab->scalars.empty()) {
    SetTextColor(dc, RGB(120, 178, 250));
    RECT rSec{left + pad, y, width - pad, y + 20};
    DrawTextW(dc, tab->postProcModified ? L"КЛЮЧЕВЫЕ ПОКАЗАТЕЛИ (ОБНОВЛЕНО)" : L"КЛЮЧЕВЫЕ ПОКАЗАТЕЛИ",
              -1, &rSec, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    y += 24;

    for (std::size_t i = 0; i < tab->scalars.size(); ++i) {
      const ModuleScalar& sc = tab->scalars[i];
      RECT card{left + pad, y, width - pad, y + 28};
      HBRUSH cb = CreateSolidBrush((i & 1) == 0 ? RGB(26, 32, 44) : RGB(22, 27, 37));
      FillRect(dc, &card, cb);
      DeleteObject(cb);

      SetTextColor(dc, RGB(192, 206, 226));
      RECT kR{card.left + 8, card.top, card.right - 110, card.bottom};
      DrawTextW(dc, widen(sc.label).c_str(), -1, &kR,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

      SetTextColor(dc, RGB(242, 246, 255));
      RECT vR{card.right - 110, card.top, card.right - 8, card.bottom};
      const std::wstring valStr = module_tab_detail::formatScalarValue(sc.value, sc.unit);
      DrawTextW(dc, valStr.c_str(), -1, &vR,
                DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      tab->reportHoverRows.push_back(ModuleResultTab::ReportHoverRow{
          card, widen(sc.label) + L": " + valStr});
      y += 30;
    }
    y += 12;
  }

  if (!tab->masks.empty()) {
    SetTextColor(dc, RGB(120, 178, 250));
    RECT rSec{left + pad, y, width - pad, y + 20};
    DrawTextW(dc, L"СЕГМЕНТАЦИЯ (МАСКИ)", -1, &rSec, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    y += 24;

    for (std::size_t i = 0; i < tab->masks.size(); ++i) {
      const MapOverlayState& m = tab->masks[i];
      const bool isActive = (static_cast<int>(i) == tab->activeMaskIndex);
      const bool hasLive = i < tab->liveMaskStats.size() && tab->liveMaskStats[i].hasIntensity;
      const int cardH = hasLive ? 44 : 28;
      RECT card{left + pad, y, width - pad, y + cardH};
      HBRUSH cb = CreateSolidBrush(isActive ? RGB(30, 40, 56) : RGB(25, 31, 42));
      FillRect(dc, &card, cb);
      DeleteObject(cb);

      HBRUSH sw = CreateSolidBrush(module_tab_detail::bgraToColorref(m.contourBgra));
      RECT swR{card.left + 8, card.top + 7, card.left + 22, card.top + 21};
      FillRect(dc, &swR, sw);
      DeleteObject(sw);

      SetTextColor(dc, RGB(214, 224, 238));
      RECT lR{card.left + 30, card.top + 2, card.right - 92, card.top + 24};
      DrawTextW(dc, widen(m.label).c_str(), -1, &lR,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

      wchar_t vbuf[48];
      swprintf(vbuf, 48, L"%.1f см³", m.aboveCm3);
      SetTextColor(dc, RGB(164, 224, 200));
      RECT vR{card.right - 92, card.top + 2, card.right - 8, card.top + 24};
      DrawTextW(dc, vbuf, -1, &vR, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

      if (hasLive) {
        const pet::MaskLiveStats& st = tab->liveMaskStats[i];
        const std::wstring u = tab->intensityUnit.empty() ? L"" : (L" " + widen(tab->intensityUnit));
        wchar_t sbuf[160];
        swprintf(sbuf, 160, L"Мед. %.2f%ls · Ср. %.2f ± %.2f%ls · %zu вокс.",
                 st.median, u.c_str(), st.mean, st.sd, u.c_str(), st.activeVoxels);
        SetTextColor(dc, RGB(150, 174, 204));
        RECT subR{card.left + 30, card.top + 23, card.right - 8, card.bottom - 2};
        DrawTextW(dc, sbuf, -1, &subR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        tab->reportHoverRows.push_back(ModuleResultTab::ReportHoverRow{
            card, widen(m.label) + L" · " + vbuf + L" · " + sbuf});
      } else {
        tab->reportHoverRows.push_back(ModuleResultTab::ReportHoverRow{
            card, widen(m.label) + L" · " + vbuf});
      }
      y += cardH + 2;
    }
    y += 12;
  }

  if (tab->curve.size() >= 2) {
    SetTextColor(dc, RGB(120, 178, 250));
    RECT rSec{left + pad, y, width - pad, y + 20};
    DrawTextW(dc, tab->curveLabel.empty() ? L"КРИВАЯ" : tab->curveLabel.c_str(), -1, &rSec,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += 24;
    RECT plot{left + pad, y, width - pad, y + 110};
    HBRUSH pb = CreateSolidBrush(RGB(14, 18, 24));
    FillRect(dc, &plot, pb);
    DeleteObject(pb);
    double minX = tab->curve[0].first, maxX = minX;
    double minY = tab->curve[0].second, maxY = minY;
    for (const auto& pt : tab->curve) {
      minX = std::min(minX, pt.first); maxX = std::max(maxX, pt.first);
      minY = std::min(minY, pt.second); maxY = std::max(maxY, pt.second);
    }
    const double dx = std::max(maxX - minX, 1e-6);
    const double dy = std::max(maxY - minY, 1e-6);
    HPEN cp = CreatePen(PS_SOLID, 2, RGB(78, 196, 255));
    HGDIOBJ ocp = SelectObject(dc, cp);
    for (std::size_t i = 0; i < tab->curve.size(); ++i) {
      const int px = plot.left + 8 + static_cast<int>((tab->curve[i].first - minX) / dx * (contentW - 16));
      const int py = plot.bottom - 8 - static_cast<int>((tab->curve[i].second - minY) / dy * (110 - 16));
      if (i == 0) MoveToEx(dc, px, py, nullptr);
      else LineTo(dc, px, py);
    }
    SelectObject(dc, ocp);
    DeleteObject(cp);
    y += 122;
  }

  for (const ModuleTable& tbl : tab->tables) {
    SetTextColor(dc, RGB(120, 178, 250));
    RECT rSec{left + pad, y, width - pad, y + 20};
    DrawTextW(dc, widen(tbl.label).c_str(), -1, &rSec,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    y += 24;

    const int cols = std::max(1, static_cast<int>(std::min<std::size_t>(tbl.headers.size(), 5)));
    // Веса колонок: «Область» шире, «Ранг» и числа компактнее.
    std::vector<int> colW(static_cast<std::size_t>(cols), 0);
    {
      std::vector<int> weights(static_cast<std::size_t>(cols), 2);
      int sumW = 0;
      for (int c = 0; c < cols; ++c) {
        const std::string h = tbl.headers[static_cast<std::size_t>(c)];
        std::string hl;
        hl.reserve(h.size());
        for (unsigned char ch : h) {
          if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch - 'A' + 'a');
          hl.push_back(static_cast<char>(ch));
        }
        int w = 2;
        if (hl.find("ранг") != std::string::npos || hl.find("rank") != std::string::npos ||
            hl == "#" || hl == "n") {
          w = 1;
        } else if (hl.find("област") != std::string::npos || hl.find("region") != std::string::npos ||
                   hl.find("area") != std::string::npos || hl.find("label") != std::string::npos ||
                   hl.find("name") != std::string::npos || hl.find("zone") != std::string::npos) {
          w = 5;
        } else if (hl.find("сторон") != std::string::npos || hl.find("side") != std::string::npos ||
                   hl.find("hemisphere") != std::string::npos) {
          w = 2;
        } else {
          w = 2;  // числовые / прочие
        }
        weights[static_cast<std::size_t>(c)] = w;
        sumW += w;
      }
      if (sumW <= 0) sumW = cols;
      int used = 0;
      for (int c = 0; c < cols; ++c) {
        if (c + 1 == cols) {
          colW[static_cast<std::size_t>(c)] = std::max(24, contentW - used);
        } else {
          const int ww = std::max(24, (contentW * weights[static_cast<std::size_t>(c)]) / sumW);
          colW[static_cast<std::size_t>(c)] = ww;
          used += ww;
        }
      }
    }
    auto colLeft = [&](int c) {
      int x0 = left + pad;
      for (int i = 0; i < c; ++i) x0 += colW[static_cast<std::size_t>(i)];
      return x0;
    };

    RECT hdr{left + pad, y, width - pad, y + 24};
    HBRUSH hb = CreateSolidBrush(RGB(32, 42, 58));
    FillRect(dc, &hdr, hb);
    DeleteObject(hb);
    SetTextColor(dc, RGB(210, 226, 248));
    for (int c = 0; c < cols; ++c) {
      const int x0 = colLeft(c);
      RECT cell{x0 + 4, y, x0 + colW[static_cast<std::size_t>(c)] - 4, y + 24};
      DrawTextW(dc, widen(tbl.headers[static_cast<std::size_t>(c)]).c_str(), -1, &cell,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    y += 26;

    const std::size_t showRows = std::min<std::size_t>(tbl.rows.size(), 40);
    for (std::size_t r = 0; r < showRows; ++r) {
      RECT rr{left + pad, y, width - pad, y + 22};
      HBRUSH rb = CreateSolidBrush((r & 1) == 0 ? RGB(23, 28, 38) : RGB(19, 24, 33));
      FillRect(dc, &rr, rb);
      DeleteObject(rb);
      SetTextColor(dc, RGB(198, 210, 228));
      const auto& row = tbl.rows[r];
      std::wstring tip;
      for (int c = 0; c < cols && static_cast<std::size_t>(c) < row.size(); ++c) {
        const int x0 = colLeft(c);
        RECT cell{x0 + 4, y, x0 + colW[static_cast<std::size_t>(c)] - 4, y + 22};
        const std::wstring cellText = widen(row[static_cast<std::size_t>(c)]);
        DrawTextW(dc, cellText.c_str(), -1, &cell,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (!tip.empty()) tip += L" | ";
        if (c < static_cast<int>(tbl.headers.size()) && !tbl.headers[static_cast<std::size_t>(c)].empty()) {
          tip += widen(tbl.headers[static_cast<std::size_t>(c)]) + L": ";
        }
        tip += cellText;
      }
      if (!tip.empty()) {
        tab->reportHoverRows.push_back(ModuleResultTab::ReportHoverRow{rr, tip});
      }
      y += 23;
    }
    if (tbl.rows.size() > showRows) {
      SetTextColor(dc, RGB(130, 148, 174));
      RECT more{left + pad, y, width - pad, y + 20};
      const std::wstring mStr = L"… ещё " + std::to_wstring(tbl.rows.size() - showRows) + L" строк (все данные в PDF/CSV)";
      DrawTextW(dc, mStr.c_str(), -1, &more, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      y += 22;
    }
    y += 14;
  }

  if (tab->scalars.empty() && tab->tables.empty() && tab->masks.empty()) {
    SetTextColor(dc, RGB(150, 166, 190));
    RECT emptyR{left + pad, y, width - pad, y + 48};
    DrawTextW(dc, L"Модуль не вернул табличных метрик.",
              -1, &emptyR, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    y += 52;
  }

  const int totalContentH = (y - yStart) + pad;
  const int visibleH = std::max(1, bodyBottom - top);
  tab->reportMaxScroll = std::max(0, totalContentH - visibleH);
  tab->reportScroll = std::clamp(tab->reportScroll, 0, tab->reportMaxScroll);

  RestoreDC(dc, saved);

  // Всплывающий тултип полной строки отчёта (скаляры / таблица AAL).
  if (tab->reportHoverX >= 0 && tab->reportHoverY >= 0) {
    const POINT hp{tab->reportHoverX, tab->reportHoverY};
    for (const ModuleResultTab::ReportHoverRow& row : tab->reportHoverRows) {
      if (PtInRect(&row.rect, hp) == FALSE || row.tip.empty()) continue;
      SIZE tsz{};
      GetTextExtentPoint32W(dc, row.tip.c_str(), static_cast<int>(row.tip.size()), &tsz);
      const int maxTipW = std::max(160, width - left - 16);
      const int tipW = std::min(static_cast<int>(tsz.cx) + 18, maxTipW);
      const int tipH = 26;
      const int tipXMax = std::max(left + 8, width - tipW - 8);
      int tipX = std::clamp(static_cast<int>(hp.x + 14), left + 8, tipXMax);
      int tipY = hp.y + 18;
      if (tipY + tipH > bodyBottom - 4) tipY = hp.y - tipH - 8;
      if (tipY < top + 4) tipY = top + 4;
      RECT tipR{tipX, tipY, tipX + tipW, tipY + tipH};
      HBRUSH tb = CreateSolidBrush(RGB(14, 18, 26));
      HPEN tp = CreatePen(PS_SOLID, 1, RGB(96, 140, 200));
      HGDIOBJ ob = SelectObject(dc, tb);
      HGDIOBJ opp = SelectObject(dc, tp);
      RoundRect(dc, tipR.left, tipR.top, tipR.right, tipR.bottom, 6, 6);
      SelectObject(dc, opp);
      SelectObject(dc, ob);
      DeleteObject(tp);
      DeleteObject(tb);
      RECT textR{tipR.left + 8, tipR.top, tipR.right - 6, tipR.bottom};
      SetTextColor(dc, RGB(236, 244, 255));
      DrawTextW(dc, row.tip.c_str(), -1, &textR,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      break;
    }
  }

  // Нижняя панель отчёта с компактными кнопками-иконками.
  RECT foot{left + 1, bodyBottom, width, height};
  HBRUSH fb = CreateSolidBrush(RGB(22, 27, 36));
  FillRect(dc, &foot, fb);
  DeleteObject(fb);

  HPEN fsep = CreatePen(PS_SOLID, 1, RGB(46, 56, 74));
  HGDIOBJ ofp = SelectObject(dc, fsep);
  MoveToEx(dc, left + 1, bodyBottom, nullptr);
  LineTo(dc, width, bodyBottom);
  SelectObject(dc, ofp);
  DeleteObject(fsep);

  const bool hasReportFile = !tab->reportPath.empty();
  const int fBtnW = 32;
  const int fBtnH = 28;
  const int fBtnY0 = bodyBottom + (footerH - fBtnH) / 2;
  const int fBtnY1 = fBtnY0 + fBtnH;
  int fx = width - pad;

  auto drawFooterIcon = [&](int btnId, bool accent, RECT& outRect) {
    fx -= fBtnW;
    RECT r{fx, fBtnY0, fx + fBtnW, fBtnY1};
    const bool hovered = (tab->hoverBtn == btnId);
    COLORREF fill = accent ? (hovered ? RGB(56, 128, 228) : RGB(42, 114, 214))
                           : (hovered ? RGB(50, 62, 82) : RGB(36, 44, 58));
    COLORREF border = accent ? RGB(96, 166, 252) : (hovered ? RGB(92, 116, 150) : RGB(62, 74, 94));
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ opp = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 6, 6);
    SelectObject(dc, opp);
    SelectObject(dc, ob);
    DeleteObject(p);
    DeleteObject(b);
    module_tab_detail::drawModIcon(dc, r, btnId, RGB(240, 246, 255));
    outRect = r;
    fx -= 6;
  };

  if (hasReportFile) {
    drawFooterIcon(kModBtnPanelOpenReport, false, tab->panelOpenReport);
  }
  drawFooterIcon(kModBtnPanelExportPdf, true, tab->panelExportPdf);

  // Подпись-подсказка слева в футере отчёта.
  const std::wstring fTip =
      (tab->hoverBtn == kModBtnPanelExportPdf || tab->hoverBtn == kModBtnPanelOpenReport)
          ? module_tab_detail::buttonTooltip(*tab, tab->hoverBtn)
          : (tab->postProcModified ? L"PDF с обновлёнными метриками" : L"Экспорт отчёта");
  SetTextColor(dc, RGB(154, 174, 202));
  RECT fl{left + pad, bodyBottom, fx - 4, height};
  DrawTextW(dc, fTip.c_str(), -1, &fl, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

inline int moduleResultHitBtn(const ModuleResultTab& tab, int x, int y) {
  const auto hit = [&](const RECT& r) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  };
  if (hit(tab.btnMap)) return kModBtnMap;
  if (hit(tab.btnActiveMap)) return kModBtnActiveMap;
  if (hit(tab.btnSideBySide)) return kModBtnSideBySide;
  if (hit(tab.paneLayerChip[0])) return kModBtnPane0Layer;
  if (hit(tab.paneLayerChip[1])) return kModBtnPane1Layer;
  if (hit(tab.btnPalette)) return kModBtnPalette;
  if (hit(tab.btnThrLowIcon)) return kModBtnThrLowIcon;
  if (hit(tab.btnThrLowMinus)) return kModBtnThrLowMinus;
  if (hit(tab.btnThrLowVal)) return kModBtnThrLowVal;
  if (hit(tab.btnThrLowPlus)) return kModBtnThrLowPlus;
  if (hit(tab.btnThrHighIcon)) return kModBtnThrHighIcon;
  if (hit(tab.btnThrHighMinus)) return kModBtnThrHighMinus;
  if (hit(tab.btnThrHighVal)) return kModBtnThrHighVal;
  if (hit(tab.btnThrHighPlus)) return kModBtnThrHighPlus;
  if (hit(tab.btnMapOpacityIcon)) return kModBtnMapOpacityIcon;
  if (hit(tab.mapOpacitySlider)) return kModBtnMapOpacitySlider;
  if (hit(tab.btnMasks)) return kModBtnMasks;
  if (hit(tab.btnMaskOpacityIcon)) return kModBtnMaskOpacityIcon;
  if (hit(tab.maskOpacitySlider)) return kModBtnMaskOpacitySlider;
  if (hit(tab.btnFill)) return kModBtnFill;
  if (hit(tab.btnErodeIcon)) return kModBtnErodeIcon;
  if (hit(tab.btnErodeMinus)) return kModBtnErodeMinus;
  if (hit(tab.btnErodeVal)) return kModBtnErodeVal;
  if (hit(tab.btnErodePlus)) return kModBtnErodePlus;
  if (hit(tab.btnBrush)) return kModBtnBrush;
  if (hit(tab.btnEraser)) return kModBtnEraser;
  if (hit(tab.btnActiveMask)) return kModBtnActiveMask;
  if (hit(tab.btnRadiusMinus)) return kModBtnRadiusMinus;
  if (hit(tab.btnRadiusVal)) return kModBtnRadiusVal;
  if (hit(tab.btnRadiusPlus)) return kModBtnRadiusPlus;
  if (hit(tab.btnUndo)) return kModBtnUndo;
  if (hit(tab.btnSaveBundle)) return kModBtnSaveBundle;
  if (hit(tab.btnReport)) return kModBtnReport;
  if (hit(tab.btnExportPdf)) return kModBtnExportPdf;
  if (hit(tab.btnOpenReport)) return kModBtnOpenReport;
  if (hit(tab.panelExportPdf)) return kModBtnPanelExportPdf;
  if (hit(tab.panelOpenReport)) return kModBtnPanelOpenReport;
  return kModBtnNone;
}

inline bool moduleUndoLastStroke(ModuleResultTab& tab) {
  if (tab.undoStack.empty()) return false;
  const pet::MaskUndoEntry entry = std::move(tab.undoStack.back());
  tab.undoStack.pop_back();
  if (entry.maskIndex >= 0 && entry.maskIndex < static_cast<int>(tab.rawMasks.size())) {
    pet::applyMaskUndo(tab.rawMasks[static_cast<std::size_t>(entry.maskIndex)], entry);
    rebuildModuleMasksAndMetrics(tab, true);
    tab.statusMsg = L"Отменён последний штрих";
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  return false;
}

inline double opacityFromSliderX(const RECT& r, int x) {
  const int innerL = r.left + 3;
  const int innerR = r.right - 3;
  const double frac = std::clamp(static_cast<double>(x - innerL) /
                                     static_cast<double>(std::max(1, innerR - innerL)),
                                 0.0, 1.0);
  const double raw = 0.05 + frac * 0.95;
  return std::clamp(std::round(raw * 100.0) / 100.0, 0.05, 1.0);
}

inline void applyOpacityDragAt(ModuleResultTab& tab, int x) {
  if (tab.draggingOpacityTarget == 1) {
    if (MapOverlayState* am = tabActiveMap(tab)) {
      am->opacity = opacityFromSliderX(tab.mapOpacitySlider, x);
      tab.showMap = true;
      tab.statusMsg = widen(am->label) + L" · прозрачность " +
                      std::to_wstring(static_cast<int>(std::lround(am->opacity * 100.0))) + L"%";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
  } else if (tab.draggingOpacityTarget == 2) {
    tab.maskOpacity = opacityFromSliderX(tab.maskOpacitySlider, x);
    tab.showMasks = true;
    tab.statusMsg = L"Прозрачность масок: " +
                    std::to_wstring(static_cast<int>(std::lround(tab.maskOpacity * 100.0))) + L"%";
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  }
}

inline bool handleModuleResultClick(int x, int y) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return false;
  const auto hit = [&](const RECT& r) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  };
  if (hit(tab->btnMap) && tabActiveMap(*tab)) {
    tab->showMap = !tab->showMap;
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  auto cyclePaneLayer = [&](int pane) {
    const int n = static_cast<int>(tab->maps.size());
    if (n <= 1) return;
    if (tab->sideBySide && g_layout == 2 && (pane == 0 || pane == 1)) {
      g_activePane = pane;
      tab->paneMapIndex[pane] = (tab->paneMapIndex[pane] + 1) % n;
      if (pane == 0) tab->activeMapIndex = tab->paneMapIndex[0];
      tab->showMap = true;
      if (MapOverlayState* m = tabMapForPane(*tab, pane)) {
        tab->statusMsg = (pane == 0 ? L"Левое окно: " : L"Правое окно: ") + widen(m->label);
      }
    } else {
      tab->activeMapIndex = (tab->activeMapIndex + 1) % n;
      tab->paneMapIndex[0] = tab->activeMapIndex;
      tab->showMap = true;
      if (MapOverlayState* m = tabActiveMap(*tab)) {
        tab->statusMsg = L"Слой " + std::to_wstring(tab->activeMapIndex + 1) + L"/" +
                         std::to_wstring(n) + L": " + widen(m->label);
      }
    }
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  };
  if (hit(tab->btnActiveMap) && tab->maps.size() > 1) {
    cyclePaneLayer((tab->sideBySide && g_layout == 2 && g_activePane == 1) ? 1 : 0);
    return true;
  }
  if (hit(tab->btnSideBySide) && tab->maps.size() > 1) {
    setModuleSideBySide(*tab, !tab->sideBySide);
    return true;
  }
  if (hit(tab->paneLayerChip[0]) && tab->sideBySide && tab->maps.size() > 1) {
    cyclePaneLayer(0);
    return true;
  }
  if (hit(tab->paneLayerChip[1]) && tab->sideBySide && tab->maps.size() > 1) {
    cyclePaneLayer(1);
    return true;
  }
  if (hit(tab->btnPalette) && !tab->maps.empty()) {
    if (MapOverlayState* am = tabActiveMap(*tab)) {
      const int cur = static_cast<int>(am->palette);
      const auto nextPal = static_cast<pet::MapPalette>((cur + 1) % static_cast<int>(pet::MapPalette::Count));
      // Меняем палитру только активного слоя, чтобы ИА и ПЭТ сохраняли свои независимые палитры.
      am->palette = nextPal;
      tab->statusMsg = widen(am->label) + L" · палитра: " + mapPaletteName(nextPal);
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  auto stepMapThreshold = [&](int dir, bool upperBound) {
    MapOverlayState* m = tabActiveMap(*tab);
    if (!m) return;
    const double vmin = static_cast<double>(m->volume.minValue);
    const double vmax = static_cast<double>(m->volume.maxValue);
    const double range = vmax - vmin;
    const double step = range > 1e-6 ? range / 20.0 : 0.05;
    if (upperBound) {
      if (m->upper <= 0.0) m->upper = vmax;
      m->upper = std::clamp(m->upper + dir * step, m->threshold + 1e-4, vmax);
    } else {
      const double hi = m->upper > 0.0 ? m->upper : vmax;
      m->threshold = std::clamp(m->threshold + dir * step, vmin, std::max(vmin, hi - 1e-4));
    }
    mapRecountState(*m);
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  };
  if (hit(tab->btnThrLowMinus)) { stepMapThreshold(-1, false); return true; }
  if (hit(tab->btnThrLowPlus))  { stepMapThreshold(+1, false); return true; }
  if (hit(tab->btnThrHighMinus)) { stepMapThreshold(-1, true); return true; }
  if (hit(tab->btnThrHighPlus))  { stepMapThreshold(+1, true); return true; }
  if (hit(tab->btnThrLowIcon)) {
    if (MapOverlayState* m = tabActiveMap(*tab)) {
      m->threshold = m->defaultThreshold;
      mapRecountState(*m);
      tab->statusMsg = L"Нижний порог сброшен";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  if (hit(tab->btnThrHighIcon)) {
    if (MapOverlayState* m = tabActiveMap(*tab)) {
      m->upper = m->defaultUpper;
      mapRecountState(*m);
      tab->statusMsg = L"Верхний порог сброшен";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  if (hit(tab->btnMapOpacityIcon) && !tab->maps.empty()) {
    if (MapOverlayState* am = tabActiveMap(*tab)) {
      am->opacity = (std::fabs(am->opacity - 0.78) < 0.03) ? 1.0 : 0.78;
      tab->showMap = true;
      tab->statusMsg = widen(am->label) + L" · прозрачность " +
                       std::to_wstring(static_cast<int>(std::lround(am->opacity * 100.0))) + L"%";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  if (hit(tab->mapOpacitySlider) && !tab->maps.empty()) {
    tab->draggingOpacityTarget = 1;
    applyOpacityDragAt(*tab, x);
    if (g_state.window) SetCapture(g_state.window);
    return true;
  }
  if (hit(tab->btnMaskOpacityIcon) && !tab->masks.empty()) {
    tab->maskOpacity = (std::fabs(tab->maskOpacity - 0.85) < 0.03) ? 1.0 : 0.85;
    tab->showMasks = true;
    tab->statusMsg = L"Прозрачность масок: " +
                     std::to_wstring(static_cast<int>(std::lround(tab->maskOpacity * 100.0))) + L"%";
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->maskOpacitySlider) && !tab->masks.empty()) {
    tab->draggingOpacityTarget = 2;
    applyOpacityDragAt(*tab, x);
    if (g_state.window) SetCapture(g_state.window);
    return true;
  }
  if (hit(tab->btnMasks) && !tab->masks.empty()) {
    tab->showMasks = !tab->showMasks;
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnFill) && !tab->masks.empty()) {
    tab->maskFill = !tab->maskFill;
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnErodeMinus) && !tab->masks.empty()) {
    if (tab->erosionVoxels > 0) {
      --tab->erosionVoxels;
      rebuildModuleMasksAndMetrics(*tab, true);
      tab->statusMsg = L"Эрозия: " + std::to_wstring(tab->erosionVoxels) + L" вокс.";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  if (hit(tab->btnErodePlus) && !tab->masks.empty()) {
    if (tab->erosionVoxels < 8) {
      ++tab->erosionVoxels;
      rebuildModuleMasksAndMetrics(*tab, true);
      tab->statusMsg = L"Эрозия: " + std::to_wstring(tab->erosionVoxels) + L" вокс.";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  if (hit(tab->btnBrush) && !tab->masks.empty()) {
    tab->editTool = (tab->editTool == kMaskToolBrush) ? kMaskToolNone : kMaskToolBrush;
    if (tab->editTool != kMaskToolNone) tab->showMasks = true;
    tab->statusMsg = (tab->editTool == kMaskToolBrush) ? L"2D-кисть активна" : L"";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnEraser) && !tab->masks.empty()) {
    tab->editTool = (tab->editTool == kMaskToolEraser) ? kMaskToolNone : kMaskToolEraser;
    if (tab->editTool != kMaskToolNone) tab->showMasks = true;
    tab->statusMsg = (tab->editTool == kMaskToolEraser) ? L"Ластик активен" : L"";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnActiveMask) && !tab->masks.empty()) {
    tab->activeMaskIndex = (tab->activeMaskIndex + 1) % static_cast<int>(tab->masks.size());
    tab->statusMsg = L"Активная маска: " +
                     widen(tab->masks[static_cast<std::size_t>(tab->activeMaskIndex)].label);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnRadiusMinus) && !tab->masks.empty()) {
    tab->brushRadius = std::max(1, tab->brushRadius - 1);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnRadiusPlus) && !tab->masks.empty()) {
    tab->brushRadius = std::min(20, tab->brushRadius + 1);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnUndo) && !tab->undoStack.empty()) {
    moduleUndoLastStroke(*tab);
    return true;
  }
  if (hit(tab->btnSaveBundle)) {
    saveModuleResultTabToBundle(*tab);
    return true;
  }
  if (hit(tab->btnReport)) {
    tab->showReportPanel = !tab->showReportPanel;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (hit(tab->btnExportPdf) || hit(tab->panelExportPdf)) {
    exportModuleReportToPdf(*tab);
    return true;
  }
  if ((hit(tab->btnOpenReport) || hit(tab->panelOpenReport)) && !tab->reportPath.empty()) {
    if (tab->postProcModified && tab->editRevision > tab->reportSyncedRevision) {
      tab->statusMsg = L"Обновление HTML-отчёта по изменённым маскам…";
      if (g_state.window) {
        InvalidateRect(g_state.window, nullptr, FALSE);
        UpdateWindow(g_state.window);
      }
      syncModuleReportFromEditedMasks(*tab);
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    ShellExecuteW(nullptr, L"open", widen(tab->reportPath).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return true;
  }
  const int barTop = kPanelHeight + (g_tabs.size() > 1 ? kTabBarHeight : 0);
  if (y >= barTop && y < barTop + kModuleResultBarH) return true;
  if (tab->mrsView.loaded && hit(tab->reportArea)) {
    auto& mv = tab->mrsView;
    for (const auto& h : mv.hits) {
      if (hit(h.rect)) {
        mv.copiedToast.clear();
        if (h.action == 1) {
          mv.selectedVoxel = h.param;
          mv.overlayVoxels = false;
          if (h.param >= 0 && h.param < static_cast<int>(mv.voxels.size())) {
            mrsJumpCursorToVoxel(mv.voxels[static_cast<std::size_t>(h.param)]);
            tab->showMasks = true;
          }
        } else if (h.action == 2) {
          if (mv.selectedVoxel >= 0 && mv.selectedVoxel < static_cast<int>(mv.voxels.size())) {
            mrsJumpCursorToVoxel(mv.voxels[static_cast<std::size_t>(mv.selectedVoxel)]);
            tab->showMasks = true;
          }
        } else if (h.action == 3) {
          mv.overlayVoxels = !mv.overlayVoxels;
        } else if (h.action == 4) {
          mv.selectedTe = h.param;
          mv.pairTeMode = false;
        } else if (h.action == 5) {
          mv.pairTeMode = !mv.pairTeMode;
        } else if (h.action == 6) {
          mv.normMode = h.param;
        } else if (h.action == 7) {
          if (h.param == 1) mv.showFit = !mv.showFit;
          else if (h.param == 2) mv.showBaseline = !mv.showBaseline;
          else if (h.param == 3) mv.showResidual = !mv.showResidual;
          else if (h.param == 4) mv.showPeakLabels = !mv.showPeakLabels;
        } else if (h.action == 8) {
          mv.ppmMin = 0.25;
          mv.ppmMax = 4.20;
        } else if (h.action == 9 && !mv.protocolText.empty()) {
          mrs_ui::copyUtf8ToClipboard(g_state.window, mv.protocolText);
          mv.copiedToast = L"Текст для протокола скопирован в буфер обмена!";
        } else if (h.action == 10) {
          const std::string& rp = !mv.htmlReportPath.empty() ? mv.htmlReportPath : tab->reportPath;
          if (!rp.empty()) {
            ShellExecuteW(nullptr, L"open", widen(rp).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
          }
        }
        if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
        return true;
      }
    }
    return true;
  }
  if (tab->fmriView.loaded && hit(tab->reportArea)) {
    return fmriHandlePanelClick(*tab, x, y);
  }
  if (tab->dynPetView.loaded && hit(tab->reportArea)) {
    auto& dv = tab->dynPetView;
    for (const auto hitCopy : dv.hits) {
      const auto& h = hitCopy;
      if (hit(h.rect)) {
        dv.copiedToast.clear();
        if (h.kind == 1) {
          dv.selectedCluster = h.index;
          dv.compareAll = false;
          dv.voxelMode = false;
          if (h.index >= 0 && h.index < static_cast<int>(dv.clusters.size()) &&
              dv.clusters[static_cast<std::size_t>(h.index)].hasCenter) {
            dynPetJumpCursorToLps(dv.clusters[static_cast<std::size_t>(h.index)].centerLps);
            dynPetSyncCursorVoxel(*tab, true);
            tab->showMasks = true;
          }
        } else if (h.kind == 2) {
          if (dv.selectedCluster >= 0 && dv.selectedCluster < static_cast<int>(dv.clusters.size()) &&
              dv.clusters[static_cast<std::size_t>(dv.selectedCluster)].hasCenter) {
            dynPetJumpCursorToLps(dv.clusters[static_cast<std::size_t>(dv.selectedCluster)].centerLps);
            dynPetSyncCursorVoxel(*tab, true);
            tab->showMasks = true;
          }
        } else if (h.kind == 3) {
          dv.compareAll = !dv.compareAll;
        } else if (h.kind == 4) {
          if (h.index >= 0 && h.index < static_cast<int>(tab->maps.size())) {
            tab->activeMapIndex = h.index;
            tab->showMap = true;
            g_state.sliceDirty = true;
          }
        } else if (h.kind == 5) {
          dv.chartMode = h.index;
        } else if (h.kind == 6) {
          if (h.index == 1) dv.showPeakCurve = !dv.showPeakCurve;
          else if (h.index == 2) dv.showSlopeFit = !dv.showSlopeFit;
          else if (h.index == 3) dv.showBgCurve = !dv.showBgCurve;
        } else if (h.kind == 9 && !dv.reportText.empty()) {
          mrs_ui::copyUtf8ToClipboard(g_state.window, dv.reportText);
          dv.copiedToast = L"Протокол DynPET скопирован в буфер обмена!";
        } else if (h.kind == 10) {
          const std::string& rp = !dv.htmlReportPath.empty() ? dv.htmlReportPath : tab->reportPath;
          if (!rp.empty()) {
            ShellExecuteW(nullptr, L"open", widen(rp).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
          }
        } else if (h.kind == 11) {
          dv.voxelMode = !dv.voxelMode;
          if (dv.voxelMode) {
            dv.compareAll = false;
            g_tool = kToolCursor3d;
          }
        } else if (h.kind == 12) {
          dv.showThresholds = !dv.showThresholds;
        } else if (h.kind == 13) {
          dynPetCycleUnderlay(*tab);
        } else if (h.kind == 14) {
          tab->showMasks = true;
          tab->showMap = false;
          g_state.sliceDirty = true;
        } else if (h.kind == 15 && h.index >= 0 && h.index < 3) {
          dv.showClassMask[h.index] = !dv.showClassMask[h.index];
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 20) {
          dv.thr.tbrThreshold = std::clamp(std::round((dv.thr.tbrThreshold + h.index * 0.1) * 100.0) / 100.0, 0.2, 10.0);
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 21) {
          dv.thr.sulThreshold = std::clamp(std::round((dv.thr.sulThreshold + h.index * 0.1) * 100.0) / 100.0, 0.0, 10.0);
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 22) {
          dv.thr.deltaTbr = std::clamp(std::round((dv.thr.deltaTbr + h.index * 0.05) * 100.0) / 100.0, 0.0, 2.0);
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 23) {
          dv.thr.minClusterSize = std::clamp(dv.thr.minClusterSize + h.index * 5, 0, 500);
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 24) {
          dv.thr.sigTimeFrom = std::clamp(std::round(dv.thr.sigTimeFrom + h.index * 1.0), 0.0, 60.0);
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 25) {
          dv.thr.maskMetric = h.index;
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 26) {
          dv.thr.curveMetric = h.index;
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 27) {
          dv.thr = dv.defaultThr;
          dynPetRecomputeLive(*tab);
        } else if (h.kind == 28) {
          exportDynPetVoxelCardPng(*tab);
        }
        if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
        return true;
      }
    }
    return true;
  }
  if (hit(tab->reportArea)) return true;
  return false;
}

// Начало штриха 2D-кистью/ластиком во вьюпорте вкладки результатов.
inline bool handleModuleResultMouseDown(int x, int y, int width, int height) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab || tab->editTool == kMaskToolNone || tab->masks.empty()) return false;

  const PlaneView view = planeViewOf(0, width, height);
  if (x < view.area.left || x >= view.area.right || y < view.area.top || y >= view.area.bottom) {
    return false;
  }
  const int mIdx = std::clamp(tab->activeMaskIndex, 0, static_cast<int>(tab->masks.size()) - 1);
  if (tab->rawMasks.size() != tab->masks.size()) {
    initModuleMaskPostProc(*tab);
  }
  MapOverlayState& mask = tab->masks[static_cast<std::size_t>(mIdx)];
  if (!mask.loaded || !mask.volume.valid()) return false;

  const pet::VolumeGrid ct = ctGeometry();
  const pet::OverlayViewTransform vt = makeOverlayViewTransform(view);
  tab->paintFixedAxis = pet::detectMaskFixedAxis(ct, mask.volume, vt, x, y);
  tab->currentStroke.clear(mIdx);
  tab->painting = true;
  tab->lastPaintPos = POINT{x, y};
  tab->cursorPos = POINT{x, y};
  tab->cursorInViewport = true;

  double idx[3] = {0, 0, 0};
  pet::detail::screenToNiftiIndex(ct, mask.volume, vt, x, y, idx);
  const std::uint8_t paintVal = (tab->editTool == kMaskToolBrush) ? 1u : 0u;
  pet::paintMaskSegmentOnPlane(tab->rawMasks[static_cast<std::size_t>(mIdx)], &mask.volume,
                               mask.volume.dim[0], mask.volume.dim[1], mask.volume.dim[2],
                               idx, idx, tab->paintFixedAxis, tab->brushRadius, paintVal,
                               &tab->currentStroke);
  mask.bbox = pet::computeOverlayBBox(mask.volume, mask.threshold);
  ++tab->editRevision;
  g_state.sliceDirty = true;
  if (g_state.window) {
    SetCapture(g_state.window);
    InvalidateRect(g_state.window, nullptr, FALSE);
  }
  return true;
}

// Движение мыши: hover иконок, положение курсора кисти и продолжение штриха.
inline bool inR_report(ModuleResultTab* tab, int x, int y) {
  const RECT& rc = tab->reportArea;
  return rc.right > rc.left && x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

inline bool handleModuleResultMouseMove(int x, int y, int width, int height) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return false;

  if (tab->draggingOpacityTarget != 0) {
    applyOpacityDragAt(*tab, x);
    return true;
  }
  if (tab->fmriView.loaded && tab->fmriView.dragSlider != 0) {
    fmriDragSlider(*tab, x);
    return true;
  }
  const int hit = moduleResultHitBtn(*tab, x, y);
  if (hit != tab->hoverBtn) {
    tab->hoverBtn = hit;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  }
  // Тултип полной строки в панели «Отчёт».
  {
    const bool overReport = tab->reportArea.right > tab->reportArea.left &&
                            x >= tab->reportArea.left && x < tab->reportArea.right &&
                            y >= tab->reportArea.top && y < tab->reportArea.bottom;
    const int nx = overReport ? x : -1;
    const int ny = overReport ? y : -1;
    if (nx != tab->reportHoverX || ny != tab->reportHoverY) {
      tab->reportHoverX = nx;
      tab->reportHoverY = ny;
      if (tab->mrsView.loaded) {
        tab->mrsView.hoverX = nx;
        tab->mrsView.hoverY = ny;
      }
      if (tab->dynPetView.loaded) {
        tab->dynPetView.hoverX = nx;
        tab->dynPetView.hoverY = ny;
      }
      if (tab->fmriView.loaded) {
        tab->fmriView.hoverX = nx;
        tab->fmriView.hoverY = ny;
      }
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
  }

  const PlaneView view = planeViewOf(0, width, height);
  const bool inVp = (x >= view.area.left && x < view.area.right &&
                     y >= view.area.top && y < view.area.bottom);
  if (tab->fmriView.loaded) {
    auto& fv = tab->fmriView;
    fv.hoverMouseKnown = true;
    fv.hoverMouseX = x;
    fv.hoverMouseY = y;
    fv.hoverMouseW = width;
    fv.hoverMouseH = height;
    const bool wasValid = fv.hoverValid;
    const double prev[3] = {fv.hoverLps[0], fv.hoverLps[1], fv.hoverLps[2]};
    fmriRefreshHoverFromMouse(*tab);
    if (wasValid != fv.hoverValid || (fv.hoverValid && (std::fabs(prev[0] - fv.hoverLps[0]) > 1e-3 ||
        std::fabs(prev[1] - fv.hoverLps[1]) > 1e-3 || std::fabs(prev[2] - fv.hoverLps[2]) > 1e-3))) {
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
  }

  if (tab->editTool != kMaskToolNone) {
    const bool changedPos = (tab->cursorPos.x != x || tab->cursorPos.y != y || tab->cursorInViewport != inVp);
    tab->cursorPos = POINT{x, y};
    tab->cursorInViewport = inVp;
    if (tab->painting && !tab->masks.empty()) {
      const int mIdx = std::clamp(tab->activeMaskIndex, 0, static_cast<int>(tab->masks.size()) - 1);
      MapOverlayState& mask = tab->masks[static_cast<std::size_t>(mIdx)];
      if (mask.loaded && mask.volume.valid()) {
        const pet::VolumeGrid ct = ctGeometry();
        const pet::OverlayViewTransform vt = makeOverlayViewTransform(view);
        double p0[3] = {0, 0, 0}, p1[3] = {0, 0, 0};
        pet::detail::screenToNiftiIndex(ct, mask.volume, vt, tab->lastPaintPos.x, tab->lastPaintPos.y, p0);
        pet::detail::screenToNiftiIndex(ct, mask.volume, vt, x, y, p1);
        const std::uint8_t paintVal = (tab->editTool == kMaskToolBrush) ? 1u : 0u;
        pet::paintMaskSegmentOnPlane(tab->rawMasks[static_cast<std::size_t>(mIdx)], &mask.volume,
                                     mask.volume.dim[0], mask.volume.dim[1], mask.volume.dim[2],
                                     p0, p1, tab->paintFixedAxis, tab->brushRadius, paintVal,
                                     &tab->currentStroke);
        mask.bbox = pet::computeOverlayBBox(mask.volume, mask.threshold);
        tab->lastPaintPos = POINT{x, y};
        ++tab->editRevision;
        g_state.sliceDirty = true;
        if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
      }
      return true;
    }
    if (changedPos && g_state.window) {
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
  } else if (tab->cursorInViewport) {
    tab->cursorInViewport = false;
  }
  return false;
}

// Завершение штриха: запись в Undo (до 30 шагов), применение эрозии и пересчёт метрик.
inline bool handleModuleResultMouseUp() {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return false;
  if (tab->fmriView.dragSlider != 0) {
    tab->fmriView.dragSlider = 0;
    if (g_state.window && GetCapture() == g_state.window) ReleaseCapture();
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (tab->draggingOpacityTarget != 0) {
    tab->draggingOpacityTarget = 0;
    if (g_state.window && GetCapture() == g_state.window) ReleaseCapture();
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (!tab->painting) return false;
  tab->painting = false;
  if (g_state.window && GetCapture() == g_state.window) {
    ReleaseCapture();
  }
  if (!tab->currentStroke.empty()) {
    tab->undoStack.push_back(tab->currentStroke.finalize());
    if (tab->undoStack.size() > 30) {
      tab->undoStack.erase(tab->undoStack.begin());
    }
    tab->masksManuallyEdited = true;
    rebuildModuleMasksAndMetrics(*tab, true);
    tab->statusMsg = (tab->editTool == kMaskToolBrush)
                         ? L"Маска дополнена, метрики пересчитаны"
                         : L"Фрагмент стёрт, метрики пересчитаны";
  } else {
    // Даже если ничего не изменилось в rawMask, восстанавливаем отображение с текущей эрозией.
    rebuildModuleMasksAndMetrics(*tab, false);
  }
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

inline bool handleModuleResultKeyDown(WPARAM wParam) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab || tab->masks.empty()) return false;
  if (wParam == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
    if (!tab->undoStack.empty()) {
      moduleUndoLastStroke(*tab);
      return true;
    }
  }
  if (wParam == VK_OEM_4) {  // [
    tab->brushRadius = std::max(1, tab->brushRadius - 1);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (wParam == VK_OEM_6) {  // ]
    tab->brushRadius = std::min(20, tab->brushRadius + 1);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (wParam == VK_ESCAPE && tab->editTool != kMaskToolNone) {
    tab->editTool = kMaskToolNone;
    tab->cursorInViewport = false;
    tab->statusMsg.clear();
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  return false;
}

inline bool handleModuleResultWheel(int x, int y, int delta) {
  ModuleResultTab* tab = activeModuleResultTab();
  if (!tab) return false;
  const auto inR = [&](const RECT& rc) {
    return rc.right > rc.left && x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
  };
  if (tab->mrsView.loaded && inR(tab->reportArea)) {
    auto& mv = tab->mrsView;
    if (inR(mv.plotRect)) {
      const double span = mv.ppmMax - mv.ppmMin;
      const double factor = (delta > 0) ? 0.80 : 1.25;
      const double newSpan = std::clamp(span * factor, 0.40, 3.95);
      const int pw = std::max(1, static_cast<int>(mv.plotRect.right - mv.plotRect.left) - 44);
      const double rel = std::clamp(static_cast<double>(x - (mv.plotRect.left + 34)) / pw, 0.0, 1.0);
      const double centerPpm = mv.ppmMax - rel * span;
      double nMax = centerPpm + rel * newSpan;
      double nMin = nMax - newSpan;
      if (nMin < 0.25) { nMin = 0.25; nMax = nMin + newSpan; }
      if (nMax > 4.20) { nMax = 4.20; nMin = nMax - newSpan; }
      mv.ppmMin = std::max(0.25, nMin);
      mv.ppmMax = std::min(4.20, nMax);
    } else {
      mv.scrollY = std::clamp(mv.scrollY + (delta > 0 ? -36 : 36), 0, mv.maxScrollY);
    }
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (tab->fmriView.loaded && inR(tab->reportArea)) {
    if (inR(tab->fmriView.clusterViewport)) {
      tab->fmriView.clusterScroll = std::max(0, tab->fmriView.clusterScroll + (delta > 0 ? -2 : 2));
    } else {
      auto& fv = tab->fmriView;
      fv.scrollY = std::clamp(fv.scrollY + (delta > 0 ? -36 : 36), 0, fv.maxScroll);
    }
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (tab->dynPetView.loaded && inR(tab->reportArea)) {
    auto& dv = tab->dynPetView;
    dv.scrollY = std::clamp(dv.scrollY + (delta > 0 ? -36 : 36), 0, dv.maxScroll);
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if ((inR(tab->mapOpacitySlider) || inR(tab->btnMapOpacityIcon)) && !tab->maps.empty()) {
    if (MapOverlayState* am = tabActiveMap(*tab)) {
      const double step = delta > 0 ? 0.05 : -0.05;
      am->opacity = std::clamp(std::round((am->opacity + step) * 20.0) / 20.0, 0.05, 1.0);
      tab->showMap = true;
      tab->statusMsg = widen(am->label) + L" · прозрачность " +
                       std::to_wstring(static_cast<int>(std::lround(am->opacity * 100.0))) + L"%";
      g_state.sliceDirty = true;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  if ((inR(tab->maskOpacitySlider) || inR(tab->btnMaskOpacityIcon)) && !tab->masks.empty()) {
    const double step = delta > 0 ? 0.05 : -0.05;
    tab->maskOpacity = std::clamp(std::round((tab->maskOpacity + step) * 20.0) / 20.0, 0.05, 1.0);
    tab->showMasks = true;
    tab->statusMsg = L"Прозрачность масок: " +
                     std::to_wstring(static_cast<int>(std::lround(tab->maskOpacity * 100.0))) + L"%";
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  const RECT& r = tab->reportArea;
  if (r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom) {
    const int step = (delta > 0 ? -48 : 48);
    const int next = std::clamp(tab->reportScroll + step, 0, tab->reportMaxScroll);
    if (next != tab->reportScroll) {
      tab->reportScroll = next;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    }
    return true;
  }
  return false;
}
