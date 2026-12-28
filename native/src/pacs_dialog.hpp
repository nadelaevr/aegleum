#pragma once
// Окно ПАКС — отдельное окно с настоящими Win32-контролами.
//
// Почему так: нарисованная в кадре панель перехватывала клавиши у горячих
// клавиш вьюера (Backspace стирал измерение вместо символа), не давала
// нормально выделять текст и не масштабировалась под список исследований.
// Настоящие EDIT/LISTBOX решают это штатно: ввод, стрелки, Home/End, Ctrl+A
// работают как в любом Windows-приложении, а горячие клавиши вьюера в это
// время не срабатывают, потому что фокус у другого окна.
//
// Здесь же — весь путь получения исследования: C-FIND по пациенту/ID,
// выбор исследования и C-MOVE на локальный SCP вьюера с последующим
// открытием папки. Настройки узлов читаются из pacs-nodes.txt рядом с exe;
// если файла нет, при первом открытии импортируются серверы RadiAnt
// (%APPDATA%\RadiAntViewer\pacs.xml), если RadiAnt установлен.

#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "dicom_net.hpp"

// Реализована в main.cpp: открыть папку, полученную из ПАКС, как исследование.
void openStudyFromPacs(const std::wstring& folder);
void streamPacsStudy(const std::wstring& folder, std::size_t count, bool finished,
                     const std::vector<std::string>* newFiles = nullptr);
// Режим открытия из ПАКС: 0=заменить, 1=добавить к текущему, 2=другое окно.
void setPacsOpenMode(int mode);
int pacsOpenMode();
void openPacsFolderInNewWindow(const std::wstring& folder);
// Копит папки пакета «Открыть в другом окне»; на finalJob открывает все одним окном.
void queuePacsFolderForNewWindow(const std::wstring& folder, bool finalJob);
void appendStudyFromPacs(const std::wstring& folder);

namespace pacs_dialog {

constexpr int kIdServers = 1001;
constexpr int kIdStudies = 1002;
constexpr int kIdAe = 1003;
constexpr int kIdHost = 1004;
constexpr int kIdPort = 1005;
constexpr int kIdLocalAe = 1006;
constexpr int kIdLocalPort = 1007;
constexpr int kIdPatient = 1008;
constexpr int kIdPatientId = 1009;
constexpr int kIdAdd = 1010;
constexpr int kIdDelete = 1011;
constexpr int kIdSave = 1012;
constexpr int kIdEcho = 1013;
constexpr int kIdFind = 1014;
constexpr int kIdOpen = 1015;
constexpr int kIdStatus = 1016;
constexpr int kIdSend = 1017;
constexpr int kIdDate = 1018;
constexpr int kIdToday = 1019;
constexpr int kIdAllDates = 1020;
constexpr int kIdDateMenu = 1024;
constexpr int kMenuDateToday = 4101;
constexpr int kMenuDateYesterday = 4102;
constexpr int kMenuDatePick = 4103;
constexpr int kMenuDateAll = 4104;
constexpr int kMenuDownload = 4201;
constexpr int kMenuAddCurrent = 4202;
constexpr int kMenuOpenOther = 4203;
constexpr int kMenuFindPatientAll = 4204;
constexpr int kIdSeries = 1021;
constexpr int kIdModality = 1022;
constexpr int kIdClear = 1023;
constexpr int kIdSettings = 1025;
constexpr UINT kMsgSeries = WM_APP + 106;

constexpr UINT kMsgEcho = WM_APP + 101;
constexpr UINT kMsgFind = WM_APP + 102;
constexpr UINT kMsgRetrieve = WM_APP + 103;
constexpr UINT kMsgSend = WM_APP + 104;
constexpr UINT kMsgRetrieveProgress = WM_APP + 105;

struct FindResult {
  std::vector<pet::PacsStudy> studies;
  std::string error;
};

struct RetrieveResult {
  std::wstring folder;
  std::string error;
  bool ok = false;
  int mode = 0;  // 0 replace, 1 append, 2 new window
  bool finalJob = true;
};

struct RetrieveProgress {
  std::wstring folder;
  std::size_t count = 0;
  int mode = 0;
  // Новые пути с прошлого тика (из PacsScp::received), чтобы UI не
  // перечислял всю папку на каждый progress.
  std::vector<std::string> files;
};

struct State {
  HWND window = nullptr;
  HWND parent = nullptr;
  HWND servers = nullptr;
  HWND studies = nullptr;
  HWND series = nullptr;
  HWND modality = nullptr;
  HWND clear = nullptr;
  HWND ae = nullptr;
  HWND host = nullptr;
  HWND port = nullptr;
  HWND localAe = nullptr;
  HWND localPort = nullptr;
  HWND patient = nullptr;
  HWND patientId = nullptr;
  HWND date = nullptr;
  HWND status = nullptr;
  HWND add = nullptr;
  HWND remove = nullptr;
  HWND save = nullptr;
  HWND echo = nullptr;
  HWND find = nullptr;
  HWND open = nullptr;
  HWND send = nullptr;
#ifdef _WIN32
  HWND dateMenuBtn = nullptr;
  HWND settingsBtn = nullptr;
  HWND lblPatient = nullptr;
  HWND lblPatientId = nullptr;
  HFONT font = nullptr;
  HFONT smallFont = nullptr;
  double splitRatio = 0.58;
  bool draggingSplitter = false;
  RECT splitterRect{0, 0, 0, 0};
#endif
  std::vector<pet::PacsNode> nodes;
  std::vector<pet::PacsStudy> found;
  std::vector<pet::PacsSeries> seriesFound;
  int seriesStudy = -1;
  std::wstring localAeValue = L"PETVIEWER";
  int localPortValue = 104;
  bool busy = false;
  bool loaded = false;
  std::string lastFindError;
  std::string lastFindQuery;
  int sortColumn = 0;
  bool sortAscending = true;
  // t78u: сохранение состояния последнего поиска при закрытии/повторном открытии окна ПАКС.
  bool hasSavedUi = false;
  int savedServerIndex = 0;
  int savedModalityIndex = 0;
  std::wstring savedDate;
  std::wstring savedPatient;
  std::wstring savedPatientId;
  std::wstring savedStatus;
  int savedSelectedStudy = -1;
  int savedTopIndex = 0;
};

inline State g;

#ifdef _WIN32
// --- файл узлов ---------------------------------------------------------

inline std::wstring nodesPath() {
  wchar_t module[32768] = {0};
  GetModuleFileNameW(nullptr, module, 32768);
  std::wstring folder(module);
  const std::size_t slash = folder.find_last_of(L"\\/");
  if (slash != std::wstring::npos) folder.resize(slash);
  return folder + L"\\pacs-nodes.txt";
}

inline std::string readTextFile(const std::wstring& path) {
  std::string text;
  FILE* file = _wfopen(path.c_str(), L"rb");
  if (!file) return text;
  char buffer[8192];
  std::size_t got = 0;
  while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) text.append(buffer, got);
  std::fclose(file);
  return text;
}

// Серверы из RadiAnt: <listener ae="..." port="..."/> и <host ae ip port>.
// Позволяют не вбивать уже настроенные узлы руками.
inline bool importRadiAnt(std::vector<pet::PacsNode>& nodes, std::wstring& localAe, int& localPort) {
  wchar_t* appData = nullptr;
  std::size_t length = 0;
  if (_wdupenv_s(&appData, &length, L"APPDATA") != 0 || appData == nullptr) return false;
  const std::wstring path = std::wstring(appData) + L"\\RadiAntViewer\\pacs.xml";
  std::free(appData);
  const std::string text = readTextFile(path);
  if (text.empty()) return false;
  const auto attribute = [&](const std::string& tag, const char* name) {
    const std::size_t at = text.find(tag);
    if (at == std::string::npos) return std::string();
    const std::size_t end = text.find('>', at);
    if (end == std::string::npos) return std::string();
    const std::string marker = std::string(name) + "=\"";
    const std::size_t start = text.find(marker, at);
    if (start == std::string::npos || start > end) return std::string();
    const std::size_t valueStart = start + marker.size();
    const std::size_t valueEnd = text.find('"', valueStart);
    if (valueEnd == std::string::npos) return std::string();
    return text.substr(valueStart, valueEnd - valueStart);
  };
  const std::string listenerAe = attribute("<listener", "ae");
  const std::string listenerPort = attribute("<listener", "port");
  if (!listenerAe.empty()) localAe = std::wstring(listenerAe.begin(), listenerAe.end());
  if (!listenerPort.empty()) {
    const int port = std::atoi(listenerPort.c_str());
    if (port > 0 && port < 65536) localPort = port;
  }
  std::size_t at = 0;
  while ((at = text.find("<host ", at)) != std::string::npos) {
    const std::size_t end = text.find("/>", at);
    if (end == std::string::npos) break;
    const std::string block = text.substr(at, end - at);
    const auto field = [&](const char* name) {
      const std::string marker = std::string(name) + "=\"";
      const std::size_t start = block.find(marker);
      if (start == std::string::npos) return std::string();
      const std::size_t valueStart = start + marker.size();
      const std::size_t valueEnd = block.find('"', valueStart);
      if (valueEnd == std::string::npos) return std::string();
      return block.substr(valueStart, valueEnd - valueStart);
    };
    pet::PacsNode node;
    node.aeTitle = field("ae");
    node.host = field("ip");
    const int port = std::atoi(field("port").c_str());
    node.port = static_cast<std::uint16_t>(port > 0 && port < 65536 ? port : 104);
    if (!node.aeTitle.empty() && !node.host.empty()) nodes.push_back(node);
    at = end + 2;
  }
  return !nodes.empty();
}

inline void loadNodes() {
  if (g.loaded) return;
  g.loaded = true;
  const std::wstring path = nodesPath();
  const std::string text = readTextFile(path);
  if (!text.empty()) {
    std::size_t at = 0;
    while (at < text.size()) {
      std::size_t end = text.find('\n', at);
      if (end == std::string::npos) end = text.size();
      std::string line = text.substr(at, end - at);
      at = end + 1;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty() || line[0] == '#') continue;
      const std::size_t first = line.find('|');
      if (first == std::string::npos) continue;
      std::string head = line.substr(0, std::min<std::size_t>(6, line.size()));
      for (char& ch : head) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      if (head == "local|") {
        std::string rest = line.substr(6);
        const std::size_t second = rest.find('|');
        if (second != std::string::npos) {
          g.localAeValue = std::wstring(rest.begin(), rest.begin() + second);
          const int port = std::atoi(rest.substr(second + 1).c_str());
          if (port > 0 && port < 65536) g.localPortValue = port;
        } else {
          g.localAeValue = std::wstring(rest.begin(), rest.end());
        }
        continue;
      }
      const std::size_t second = line.find('|', first + 1);
      if (second == std::string::npos) continue;
      pet::PacsNode node;
      node.aeTitle = line.substr(0, first);
      node.host = line.substr(first + 1, second - first - 1);
      const int port = std::atoi(line.substr(second + 1).c_str());
      if (node.aeTitle.empty() || node.host.empty() || port <= 0 || port > 65535) continue;
      node.port = static_cast<std::uint16_t>(port);
      g.nodes.push_back(node);
    }
  }
  if (g.nodes.empty() && !importRadiAnt(g.nodes, g.localAeValue, g.localPortValue)) {
    // Запасной список: пример узла (адрес из диапазона документации RFC 5737).
    g.nodes = {
        {"PACS_EXAMPLE", "192.0.2.10", 4242},
    };
  }
  if (g.nodes.empty()) {
    g.nodes.push_back(pet::PacsNode{"PACS", "127.0.0.1", 104});
  }
}

inline void saveNodes() {
  FILE* file = _wfopen(nodesPath().c_str(), L"wb");
  if (!file) {
    SetWindowTextW(g.status, L"Не удалось записать pacs-nodes.txt рядом с программой");
    return;
  }
  std::string text = "local|" + std::string(g.localAeValue.begin(), g.localAeValue.end()) + "|" +
                     std::to_string(g.localPortValue) + "\n";
  for (const pet::PacsNode& node : g.nodes) {
    text += node.aeTitle + "|" + node.host + "|" + std::to_string(node.port) + "\n";
  }
  std::fwrite(text.data(), 1, text.size(), file);
  std::fclose(file);
}

inline std::wstring widenText(const std::string& text) {
  if (text.empty()) return std::wstring();
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0);
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

inline std::string narrowText(const std::wstring& text) {
  if (text.empty()) return std::string();
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                       nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size,
                      nullptr, nullptr);
  return out;
}

// --- контролы ------------------------------------------------------------

inline std::wstring controlText(HWND control) {
  const int length = GetWindowTextLengthW(control);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  GetWindowTextW(control, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(length));
  return text;
}

inline void setStatus(const std::wstring& text) {
  if (g.status) SetWindowTextW(g.status, text.c_str());
}

inline void fillServerFields(int index) {
  if (index < 0 || index >= static_cast<int>(g.nodes.size())) return;
  const pet::PacsNode& node = g.nodes[static_cast<std::size_t>(index)];
  if (g.ae) SetWindowTextW(g.ae, widenText(node.aeTitle).c_str());
  if (g.host) SetWindowTextW(g.host, widenText(node.host).c_str());
  if (g.port) SetWindowTextW(g.port, std::to_wstring(node.port).c_str());
  if (g.localAe) SetWindowTextW(g.localAe, g.localAeValue.c_str());
  if (g.localPort) SetWindowTextW(g.localPort, std::to_wstring(g.localPortValue).c_str());
}

inline void refreshServers(int select = 0) {
  SendMessageW(g.servers, CB_RESETCONTENT, 0, 0);
  for (const pet::PacsNode& node : g.nodes) {
    std::wstring label = widenText(node.aeTitle) + L"   " + widenText(node.host) + L":" +
                         std::to_wstring(node.port);
    SendMessageW(g.servers, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
  }
  if (!g.nodes.empty()) {
    if (select < 0 || select >= static_cast<int>(g.nodes.size())) select = 0;
    SendMessageW(g.servers, CB_SETCURSEL, static_cast<WPARAM>(select), 0);
    fillServerFields(select);
  }
}

inline int selectedServerIndex() {
  return static_cast<int>(SendMessageW(g.servers, CB_GETCURSEL, 0, 0));
}

inline void clearStudyRows() {
  SendMessageW(g.studies, LVM_DELETEALLITEMS, 0, 0);
}

inline void clearSeriesRows() {
  SendMessageW(g.series, LVM_DELETEALLITEMS, 0, 0);
}

inline void setPatientId(const std::string& id) {
  SetWindowTextW(g.patientId, widenText(id).c_str());
}
#else
// Адаптеры GTK определены после общих операций в pacs_dialog_gtk.hpp.
inline std::string narrowText(const std::wstring& text) { return linuxUtf8(text); }
inline std::wstring widenText(const std::string& text) { return linuxWide(text); }
inline std::wstring controlText(HWND control);
inline void setStatus(const std::wstring& text);
inline int selectedServerIndex();
inline void clearStudyRows();
inline void clearSeriesRows();
inline void setPatientId(const std::string& id);
inline std::wstring retrieveFolder(std::size_t index);
inline std::vector<int> selectedStudyIndices();
inline std::vector<int> selectedSeriesIndices();
#endif

template <typename T>
inline void postDialogResult(HWND window, HWND parent, UINT message, WPARAM param,
                             std::unique_ptr<T> result) {
  if (!IsWindow(window)) window = parent;
  if (window && IsWindow(window) &&
      PostMessageW(window, message, param, reinterpret_cast<LPARAM>(result.get()))) {
    result.release();
  }
}

#ifdef _WIN32
inline std::wstring retrieveFolder(std::size_t index) {
  wchar_t temp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, temp);
  return std::wstring(temp) + L"pet-viewer-pacs-" +
         std::to_wstring(GetTickCount64() % 10000000) + L"-" + std::to_wstring(index);
}
#endif

// Сетевые операции общие для Win32 и GTK. Все обращения к контролам — до
// запуска потока или после доставки результата в главный цикл интерфейса.

inline pet::PacsNode selectedNode() {
  const int index = selectedServerIndex();
  if (index < 0 || index >= static_cast<int>(g.nodes.size())) return pet::PacsNode{};
  return g.nodes[static_cast<std::size_t>(index)];
}

inline pet::PacsNode studyNode(const pet::PacsStudy& study) {
  if (!study.sourceServer.empty()) {
    for (const auto& node : g.nodes) {
      if (node.aeTitle == study.sourceServer) return node;
    }
  }
  return selectedNode();
}

// Некоторые серверы разрешают только одну ассоциацию (включая C-FIND SERIES).
inline std::wstring effectiveLocalAe() {
  if (g.localAe) {
    const std::wstring v = controlText(g.localAe);
    if (!v.empty()) return v;
  }
  return g.localAeValue.empty() ? L"PETVIEWER" : g.localAeValue;
}

inline int effectiveLocalPort() {
  if (g.localPort) {
    const std::wstring v = controlText(g.localPort);
    const int p = std::atoi(narrowText(v).c_str());
    if (p > 0 && p < 65536) return p;
  }
  return (g.localPortValue > 0 && g.localPortValue < 65536) ? g.localPortValue : 104;
}

inline std::string formatDicomNameQuery(std::string raw) {
  auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!raw.empty() && isSpace(raw.front())) raw.erase(raw.begin());
  while (!raw.empty() && isSpace(raw.back())) raw.pop_back();
  if (raw.empty() || raw == "*" || raw == "%") return {};
  if (raw.find('*') != std::string::npos || raw.find('?') != std::string::npos ||
      raw.find('^') != std::string::npos) {
    return raw;
  }
  std::string out = "*";
  bool lastStar = true;
  for (char c : raw) {
    if (isSpace(c)) {
      if (!lastStar) {
        out.push_back('*');
        lastStar = true;
      }
    } else {
      out.push_back(c);
      lastStar = false;
    }
  }
  if (!lastStar) out.push_back('*');
  return out;
}

inline std::string formatDicomIdQuery(std::string raw) {
  auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!raw.empty() && isSpace(raw.front())) raw.erase(raw.begin());
  while (!raw.empty() && isSpace(raw.back())) raw.pop_back();
  if (raw == "*" || raw == "%") return {};
  return raw;
}

inline std::mutex associationMutex;
inline std::atomic<unsigned> seriesRequest{0};

inline void startEcho() {
  if (g.busy) return;
  const int index = selectedServerIndex();
  if (index < 0 || index >= static_cast<int>(g.nodes.size())) return;
  const pet::PacsNode node = g.nodes[static_cast<std::size_t>(index)];
  const std::string local = narrowText(effectiveLocalAe());
  g.busy = true;
  setStatus(L"C-ECHO " + widenText(node.aeTitle) + L"…");
  const HWND window = g.window;
  std::thread([window, node, local]() {
    std::lock_guard<std::mutex> lock(associationMutex);
    std::string error;
    const bool ok = pet::PacsClient(local.empty() ? "PETVIEWER" : local).echo(node, error);
    postDialogResult(window, nullptr, kMsgEcho, ok ? 1 : 0,
                     std::make_unique<std::string>(ok ? node.aeTitle : error));
  }).detach();
}

inline void startFind() {
  if (g.busy) {
    setStatus(L"ПАКС занят предыдущей операцией — подождите или закройте окно и откройте снова");
    return;
  }
  const int index = selectedServerIndex();
  if (index < 0 || index >= static_cast<int>(g.nodes.size())) {
    setStatus(L"Сначала выберите сервер");
    return;
  }
  const pet::PacsNode node = g.nodes[static_cast<std::size_t>(index)];
  const std::string local = narrowText(effectiveLocalAe());
  pet::PacsQuery query;
  query.patientName = formatDicomNameQuery(narrowText(controlText(g.patient)));
  query.patientId = formatDicomIdQuery(narrowText(controlText(g.patientId)));
  query.studyDate = narrowText(controlText(g.date));
  g.lastFindQuery = "local=" + local + " name=[" + query.patientName + "] id=[" +
                    query.patientId + "] date=[" + query.studyDate + "]";
  g.busy = true;
  setStatus(L"Поиск на " + widenText(node.aeTitle) + L"…");
  ++seriesRequest;
  clearStudyRows();
  const HWND window = g.window;
  const HWND parent = g.parent;
  std::thread([window, parent, node, local, query]() {
    std::lock_guard<std::mutex> lock(associationMutex);
    auto result = std::make_unique<FindResult>();
    pet::PacsClient client(local.empty() ? "PETVIEWER" : local);
    if (!client.findStudies(node, query, result->studies, result->error)) {
      result->studies.clear();
    }
    for (pet::PacsStudy& study : result->studies) {
      if (study.sourceServer.empty()) study.sourceServer = node.aeTitle;
    }
    postDialogResult(window, parent, kMsgFind, 0, std::move(result));
  }).detach();
}

#ifdef _WIN32
inline std::wstring studyLabel(const pet::PacsStudy& study) {
  std::string name = study.patientName;
  for (char& c : name) {
    if (c == '^') c = ' ';
  }
  std::wstring label = widenText(name);
  if (label.empty()) label = L"без имени";
  const std::string& d = study.studyDate;
  if (d.size() >= 8) {
    label += L"    " + widenText(d.substr(6, 2) + "." + d.substr(4, 2) + "." + d.substr(0, 4));
  } else if (!d.empty()) {
    label += L"    " + widenText(d);
  } else {
    label += L"    без даты";
  }
  if (!study.studyDescription.empty()) label += L"    " + widenText(study.studyDescription);
  if (!study.modalities.empty()) label += L"    " + widenText(study.modalities);
  if (!study.patientId.empty()) label += L"    ID " + widenText(study.patientId);
  label += L"    серий " + std::to_wstring(study.seriesCount);
  return label;
}

// Приём исследования: локальный SCP + C-MOVE на него. PACS сам открывает
// соединение к нашему AE, поэтому порт прослушивания должен быть тем, что
// прописан в PACS (в RadiAnt это обычно 104).
inline int selectedStudyIndex();


inline int studyIndexFromRow(int row) {
  if (!g.studies || row < 0) return -1;
  LVITEMW item{};
  item.mask = LVIF_PARAM;
  item.iItem = row;
  if (!SendMessageW(g.studies, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item))) return -1;
  return static_cast<int>(item.lParam);
}

inline std::vector<int> selectedStudyIndices() {
  std::vector<int> indices;
  if (!g.studies) return indices;
  int row = -1;
  while (true) {
    row = static_cast<int>(SendMessageW(g.studies, LVM_GETNEXTITEM, static_cast<WPARAM>(row),
                                        LVNI_SELECTED));
    if (row < 0) break;
    const int studyIndex = studyIndexFromRow(row);
    if (studyIndex >= 0 && studyIndex < static_cast<int>(g.found.size())) {
      indices.push_back(studyIndex);
    }
  }
  return indices;
}

inline int selectedSeriesIndex() {
  if (!g.series) return -1;
  return static_cast<int>(
      SendMessageW(g.series, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
}

// Все выделенные серии (Ctrl/Shift): по ним строятся задания на получение.
inline std::vector<int> selectedSeriesIndices() {
  std::vector<int> indices;
  if (!g.series) return indices;
  int row = -1;
  while (true) {
    row = static_cast<int>(
        SendMessageW(g.series, LVM_GETNEXTITEM, static_cast<WPARAM>(row), LVNI_SELECTED));
    if (row < 0) break;
    if (row < static_cast<int>(g.seriesFound.size())) indices.push_back(row);
  }
  return indices;
}
#endif

struct RetrieveJob {
  pet::PacsNode node;
  pet::PacsStudy study;
  std::string seriesUid;  // пусто = всё исследование
};

inline bool runOneRetrieve(const RetrieveJob& job, const std::wstring& localAe, int localPort,
                           const std::wstring& folder, int mode, HWND window, HWND parent,
                           std::string& error) {
  pet::PacsScpOptions options;
  options.aeTitle = narrowText(localAe);
  options.host = "0.0.0.0";
  options.port = static_cast<std::uint16_t>(localPort);
#ifdef _WIN32
  options.folder = std::filesystem::path(folder);
#else
  options.folder = std::filesystem::u8path(narrowText(folder));
#endif
  pet::PacsScp scp;
  if (!scp.start(options, error)) return false;

  // Один курсор для монитора C-MOVE и последующего ожидания последних C-STORE.
  std::size_t posted = 0;
  ULONGLONG lastPost = 0;
  auto postProgress = [&](bool flush = false) {
    const ULONGLONG now = GetTickCount64();
    if (!flush && now - lastPost < 400) return;
    const auto received = scp.received();
    if (received.size() <= posted) return;
    auto progress = std::make_unique<RetrieveProgress>();
    progress->folder = folder;
    progress->count = received.size();
    progress->mode = mode;
    for (; posted < received.size(); ++posted) {
      const auto u8 = received[posted].u8string();
      progress->files.emplace_back(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    lastPost = now;
    postDialogResult(parent, window, kMsgRetrieveProgress, mode, std::move(progress));
  };
  std::atomic<bool> moveDone{false};
  std::thread monitor([&]() {
    while (!moveDone.load()) {
      postProgress();
      Sleep(200);
    }
  });

  pet::PacsClient client(narrowText(localAe));
  bool moved = false;
  if (!job.seriesUid.empty()) {
    moved = client.forwardSeries(job.node, narrowText(localAe), job.study.studyInstanceUid,
                                 job.seriesUid, error);
    if (!moved) {
      // Запасной путь: скачать исследование целиком, если серийный C-MOVE не принят.
      error.clear();
      moved = client.forwardStudy(job.node, narrowText(localAe), job.study.studyInstanceUid, error);
    }
  } else {
    moved = client.forwardStudy(job.node, narrowText(localAe), job.study.studyInstanceUid, error);
  }
  moveDone = true;
  monitor.join();
  if (!moved) {
    scp.stop();
    return false;
  }

  std::size_t lastCount = 0;
  int stableTicks = 0;
  ULONGLONG deadline = GetTickCount64() + 180000;
  while (GetTickCount64() < deadline) {
    const std::size_t count = scp.received().size();
    if (count == lastCount && count > 0) {
      // Тишина после последнего файла. Пока PACS держит ассоциацию (идёт
      // C-STORE) — ждём как раньше, до 5 с. Если ассоциаций нет, хватает
      // ~0.75 с: 5 с тишины и были тем «долго думает» после загрузки.
      if (++stableTicks >= (scp.activeAssociations() == 0 ? 3 : 20)) break;
    } else {
      stableTicks = 0;
      if (count > lastCount) deadline = GetTickCount64() + 180000;
    }
    lastCount = count;
    postProgress();
    Sleep(250);
  }
  postProgress(true);
  const bool ok = !scp.received().empty();
  if (!ok) error = "PACS не передал ни одного файла";
  scp.stop();
  return ok;
}

// mode: 0=заменить, 1=добавить, 2=другое окно.
// seriesOnly: если true и выбрана серия — C-MOVE SERIES (с запасным путём на STUDY).
inline void startRetrieveJobs(std::vector<RetrieveJob> jobs, int mode, bool seriesOnly) {
  if (g.busy) {
    setStatus(L"ПАКС занят предыдущей операцией — подождите");
    return;
  }
  if (jobs.empty()) {
    setStatus(L"Выберите исследование в списке");
    return;
  }
  const std::wstring localAe = effectiveLocalAe();
  const int localPort = effectiveLocalPort();
  if (localAe.empty() || localPort <= 0 || localPort > 65535) {
    setStatus(L"Проверьте свой AE и порт прослушивания");
    return;
  }
  if (!seriesOnly) {
    for (RetrieveJob& job : jobs) job.seriesUid.clear();
  }
  g.busy = true;
  setPacsOpenMode(mode);
  const wchar_t* modeLabel = mode == 1 ? L"добавить к текущему" : (mode == 2 ? L"другое окно" : L"скачать/заменить");
  setStatus(std::wstring(L"Режим ") + std::to_wstring(mode) + L" (" + modeLabel + L"), заданий: " +
            std::to_wstring(jobs.size()) + L"…");
  const HWND window = g.window;
  const HWND parent = g.parent;
  std::thread([window, parent, jobs, localAe, localPort, mode]() {
    std::lock_guard<std::mutex> lock(associationMutex);
    std::vector<std::wstring> folders;
    std::vector<int> folderModes;
    std::string lastError;
    for (std::size_t i = 0; i < jobs.size(); ++i) {
      const RetrieveJob& job = jobs[i];
      const std::wstring folder = retrieveFolder(i);
      if (folder.empty()) {
        lastError = "Не удалось создать временную папку ПАКС";
        continue;
      }
      int jobMode = mode;
      if (mode == 0 && !folders.empty()) jobMode = 1;
      setPacsOpenMode(jobMode);
      std::string error;
      if (!runOneRetrieve(job, localAe, localPort, folder, jobMode, window, parent, error)) {
        lastError = error;
        Sleep(400);
        continue;
      }
      folders.push_back(folder);
      folderModes.push_back(jobMode);
      Sleep(400);
    }
    if (folders.empty()) {
      auto fail = std::make_unique<RetrieveResult>();
      fail->ok = false;
      fail->error = lastError.empty() ? "не удалось получить исследования" : lastError;
      fail->mode = mode;
      fail->finalJob = true;
      postDialogResult(parent, window, kMsgRetrieve, mode, std::move(fail));
      return;
    }
    for (std::size_t i = 0; i < folders.size(); ++i) {
      auto done = std::make_unique<RetrieveResult>();
      done->folder = folders[i];
      done->ok = true;
      done->mode = folderModes[i];
      done->finalJob = (i + 1 == folders.size());
      postDialogResult(parent, window, kMsgRetrieve, folderModes[i], std::move(done));
    }
  }).detach();
}

inline void startRetrieve(int mode = 0) {
  const int serverIndex = selectedServerIndex();
  if (serverIndex < 0 || serverIndex >= static_cast<int>(g.nodes.size())) {
    setStatus(L"Выберите сервер");
    return;
  }
  std::vector<int> studies = selectedStudyIndices();
  std::vector<RetrieveJob> jobs;
  for (int studyIndex : studies) {
    if (studyIndex < 0 || studyIndex >= static_cast<int>(g.found.size())) continue;
    const pet::PacsStudy& study = g.found[static_cast<std::size_t>(studyIndex)];
    jobs.push_back({studyNode(study), study, {}});
  }
  startRetrieveJobs(std::move(jobs), mode, false);
}

inline void startRetrieveSelectedSeries(int mode) {
  const int serverIndex = selectedServerIndex();
  if (serverIndex < 0 || serverIndex >= static_cast<int>(g.nodes.size())) {
    setStatus(L"Выберите сервер");
    return;
  }
  const std::vector<int> seriesRows = selectedSeriesIndices();
  if (seriesRows.empty()) {
    setStatus(L"Выберите серию");
    return;
  }
  int studyIndex = g.seriesStudy;
  if (studyIndex < 0 || studyIndex >= static_cast<int>(g.found.size())) {
    setStatus(L"Сначала выберите исследование");
    return;
  }
  const pet::PacsStudy& study = g.found[static_cast<std::size_t>(studyIndex)];
  const pet::PacsNode node = studyNode(study);
  // Ctrl+клик по сериям: каждая выделенная серия — отдельное задание.
  std::vector<RetrieveJob> jobs;
  for (int seriesRow : seriesRows) {
    RetrieveJob job;
    job.node = node;
    job.study = study;
    job.seriesUid = g.seriesFound[static_cast<std::size_t>(seriesRow)].seriesInstanceUid;
    jobs.push_back(std::move(job));
  }
  startRetrieveJobs(std::move(jobs), mode, true);
}

inline void startFindPatientAllServers(const std::string& patientId) {
  if (patientId.empty()) {
    setStatus(L"У исследования нет Patient ID");
    return;
  }
  if (g.busy) {
    setStatus(L"ПАКС занят предыдущей операцией");
    return;
  }
  if (g.nodes.empty()) {
    setStatus(L"Нет настроенных серверов ПАКС");
    return;
  }
  g.busy = true;
  setPatientId(patientId);
  setStatus(L"Поиск исследований пациента на всех серверах…");
  ++seriesRequest;
  clearStudyRows();
  const HWND window = g.window;
  const HWND parent = g.parent;
  const std::string local = narrowText(effectiveLocalAe());
  const std::vector<pet::PacsNode> nodes = g.nodes;
  std::thread([window, parent, nodes, local, patientId]() {
    std::lock_guard<std::mutex> lock(associationMutex);
    auto result = std::make_unique<FindResult>();
    pet::PacsClient client(local.empty() ? "PETVIEWER" : local);
    pet::PacsQuery query;
    query.patientId = patientId;
    for (const pet::PacsNode& node : nodes) {
      std::vector<pet::PacsStudy> batch;
      std::string error;
      if (!client.findStudies(node, query, batch, error)) {
        if (result->error.empty()) result->error = node.aeTitle + ": " + error;
        else result->error += "; " + node.aeTitle + ": " + error;
        // maxassoc=1 — не долбим параллельно, просто следующий сервер.
        Sleep(300);
        continue;
      }
      for (pet::PacsStudy& study : batch) {
        study.sourceServer = node.aeTitle;
        result->studies.push_back(std::move(study));
      }
      Sleep(300);
    }
    postDialogResult(window, parent, kMsgFind, 0, std::move(result));
  }).detach();
}

#ifdef _WIN32
inline void requestSeries(int studyIndex);

inline void showStudiesContextMenu(int screenX, int screenY, int hitRow) {
  if (!g.studies) return;
  // Если клик по строке вне выделения — выделяем только её.
  if (hitRow >= 0) {
    const UINT state = static_cast<UINT>(
        SendMessageW(g.studies, LVM_GETITEMSTATE, static_cast<WPARAM>(hitRow), LVIS_SELECTED));
    if (!(state & LVIS_SELECTED)) {
      const int count = static_cast<int>(SendMessageW(g.studies, LVM_GETITEMCOUNT, 0, 0));
      for (int row = 0; row < count; ++row) {
        LVITEMW clear{};
        clear.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        clear.state = 0;
        SendMessageW(g.studies, LVM_SETITEMSTATE, static_cast<WPARAM>(row),
                     reinterpret_cast<LPARAM>(&clear));
      }
      LVITEMW select{};
      select.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
      select.state = LVIS_SELECTED | LVIS_FOCUSED;
      SendMessageW(g.studies, LVM_SETITEMSTATE, static_cast<WPARAM>(hitRow),
                   reinterpret_cast<LPARAM>(&select));
      const int studyIndex = studyIndexFromRow(hitRow);
      if (studyIndex >= 0) requestSeries(studyIndex);
    }
  }
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, kMenuDownload, L"Скачать");
  AppendMenuW(menu, MF_STRING, kMenuAddCurrent, L"Добавить к текущему");
  AppendMenuW(menu, MF_STRING, kMenuOpenOther, L"Открыть в другом окне");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kMenuFindPatientAll,
              L"Найти все исследования пациента по всем серверам ПАКСа");
  const int command =
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, g.window, nullptr);
  DestroyMenu(menu);
  if (command == kMenuDownload) {
    setStatus(L"Скачать: замена текущего исследования…");
    startRetrieve(0);
  } else if (command == kMenuAddCurrent) {
    setStatus(L"Добавить к текущему…");
    startRetrieve(1);
  } else if (command == kMenuOpenOther) {
    setStatus(L"Открыть в другом окне…");
    startRetrieve(2);
  } else if (command == kMenuFindPatientAll) {
    std::vector<int> studies = selectedStudyIndices();
    if (studies.empty() && hitRow >= 0) {
      const int idx = studyIndexFromRow(hitRow);
      if (idx >= 0) studies.push_back(idx);
    }
    if (studies.empty()) {
      setStatus(L"Выберите исследование пациента");
      return;
    }
    const std::string pid = g.found[static_cast<std::size_t>(studies.front())].patientId;
    startFindPatientAllServers(pid);
  }
}

inline void showSeriesContextMenu(int screenX, int screenY, int hitRow) {
  if (!g.series) return;
  if (hitRow >= 0) {
    // Если строка уже в выделении (Ctrl+клик), выбор не сбрасываем: ПКМ по
    // одной из выделенных серий относится ко всей группе.
    const bool already = (SendMessageW(g.series, LVM_GETITEMSTATE, static_cast<WPARAM>(hitRow),
                                       LVIS_SELECTED) &
                          LVIS_SELECTED) != 0;
    if (!already) {
      const int count = static_cast<int>(SendMessageW(g.series, LVM_GETITEMCOUNT, 0, 0));
      for (int row = 0; row < count; ++row) {
        LVITEMW clear{};
        clear.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        clear.state = 0;
        SendMessageW(g.series, LVM_SETITEMSTATE, static_cast<WPARAM>(row),
                     reinterpret_cast<LPARAM>(&clear));
      }
      LVITEMW select{};
      select.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
      select.state = LVIS_SELECTED | LVIS_FOCUSED;
      SendMessageW(g.series, LVM_SETITEMSTATE, static_cast<WPARAM>(hitRow),
                   reinterpret_cast<LPARAM>(&select));
    }
  }
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, kMenuDownload, L"Скачать");
  AppendMenuW(menu, MF_STRING, kMenuAddCurrent, L"Добавить к текущему");
  AppendMenuW(menu, MF_STRING, kMenuOpenOther, L"Открыть в другом окне");
  const int command =
      TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, g.window, nullptr);
  DestroyMenu(menu);
  if (command == kMenuDownload) {
    setStatus(L"Скачать серию: замена текущего…");
    startRetrieveSelectedSeries(0);
  } else if (command == kMenuAddCurrent) {
    setStatus(L"Добавить серию к текущему…");
    startRetrieveSelectedSeries(1);
  } else if (command == kMenuOpenOther) {
    setStatus(L"Открыть серию в другом окне…");
    startRetrieveSelectedSeries(2);
  }
}

#endif

inline void startSend() {
  if (g.busy) return;
  const int index = selectedServerIndex();
  if (index < 0 || index >= static_cast<int>(g.nodes.size())) {
    setStatus(L"Выберите сервер");
    return;
  }
  if (g_state.series.slices.empty()) {
    setStatus(L"Нет открытой серии для отправки");
    return;
  }
  const pet::PacsNode node = g.nodes[static_cast<std::size_t>(index)];
  const std::string local = narrowText(effectiveLocalAe());
  std::vector<std::filesystem::path> files;
  files.reserve(g_state.series.slices.size());
  for (const pet::DicomSlice& slice : g_state.series.slices) {
    files.push_back(std::filesystem::u8path(slice.path));
  }
  g.busy = true;
  setStatus(L"C-STORE на " + widenText(node.aeTitle) + L"…");
  const HWND window = g.window;
  std::thread([window, node, local, files]() {
    std::lock_guard<std::mutex> lock(associationMutex);
    pet::PacsClient client(local.empty() ? "PETVIEWER" : local);
    int sent = 0;
    std::string lastError;
    for (const std::filesystem::path& file : files) {
      std::string error;
      if (client.store(node, file, error)) {
        ++sent;
      } else {
        lastError = error;
      }
      if (sent > 0 && sent % 16 == 0 && error.empty()) {
        postDialogResult(window, nullptr, kMsgSend, 0, std::make_unique<std::string>(
            "отправлено " + std::to_string(sent) + "/" + std::to_string(files.size())));
      }
    }
    const std::string count = std::to_string(sent) + "/" + std::to_string(files.size());
    // 0 — только прогресс; ошибка тоже завершает операцию и снимает busy.
    postDialogResult(window, nullptr, kMsgSend, 1, std::make_unique<std::string>(
        lastError.empty() ? "отправлено " + count : "ошибка: " + lastError + " (" + count + ")"));
  }).detach();
}

#ifdef _WIN32
// --- окно ----------------------------------------------------------------

inline HWND createControl(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y,
                          int width, int height, int id = 0) {
  HWND control = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
                                 g.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                 GetModuleHandleW(nullptr), nullptr);
  if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
  return control;
}

inline void applyNodeFields() {
  const int length = GetWindowTextLengthW(g.ae);
  std::wstring ae(static_cast<std::size_t>(length) + 1, L'\0');
  GetWindowTextW(g.ae, ae.data(), length + 1);
  ae.resize(static_cast<std::size_t>(length));
  (void)ae;
}

inline LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
#endif

inline std::wstring dicomDateText(const std::string& value) {
  if (value.size() >= 8) {
    return widenText(value.substr(6, 2) + "." + value.substr(4, 2) + "." + value.substr(0, 4));
  }
  return widenText(value);
}

inline std::wstring dicomTimeText(const std::string& value) {
  if (value.size() >= 6) return widenText(value.substr(0, 2) + ":" + value.substr(2, 2) + ":" + value.substr(4, 2));
  return widenText(value);
}

inline std::wstring patientNameText(std::string name) {
  for (char& c : name) if (c == '^') c = ' ';
  return widenText(name);
}

#ifdef _WIN32
inline void listSet(HWND list, int row, int column, const std::wstring& text) {
  LVITEMW item{};
  item.mask = LVIF_TEXT;
  item.iItem = row;
  item.iSubItem = column;
  item.pszText = const_cast<wchar_t*>(text.c_str());
  SendMessageW(list, LVM_SETITEMTEXTW, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(&item));
}

inline int selectedStudyIndex() {
  if (!g.studies) return -1;
  return static_cast<int>(SendMessageW(g.studies, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
}

inline void addColumn(HWND list, int index, const wchar_t* title, int width) {
  LVCOLUMNW column{};
  column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
  column.pszText = const_cast<wchar_t*>(title);
  column.cx = width;
  column.iSubItem = index;
  SendMessageW(list, LVM_INSERTCOLUMNW, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(&column));
}
#endif

struct SeriesFindResult {
  std::vector<pet::PacsSeries> series;
  std::string error;
  int studyIndex = -1;
  unsigned request = 0;
};

inline void requestSeries(int studyIndex) {
  if (!g.series) return;
  // aws/aws2: maxassoc=1 — параллельный C-FIND SERIES во время busy ломает aws2.
  if (g.busy) return;
  const unsigned request = ++seriesRequest;
  clearSeriesRows();
  g.seriesFound.clear();
  g.seriesStudy = studyIndex;
  if (studyIndex < 0 || studyIndex >= static_cast<int>(g.found.size())) return;
  const int serverIndex = selectedServerIndex();
  if (serverIndex < 0 || serverIndex >= static_cast<int>(g.nodes.size())) return;
  const auto& study = g.found[static_cast<std::size_t>(studyIndex)];
  const pet::PacsNode node = studyNode(study);
  const std::string uid = study.studyInstanceUid;
  const std::wstring localAe = effectiveLocalAe();
  const HWND window = g.window;
  std::thread([window, node, uid, localAe, studyIndex, request]() {
    std::lock_guard<std::mutex> lock(associationMutex);
    if (request != seriesRequest) return;
    auto result = std::make_unique<SeriesFindResult>();
    result->studyIndex = studyIndex;
    result->request = request;
    pet::PacsClient client(narrowText(localAe).empty() ? "PETVIEWER" : narrowText(localAe));
    if (!client.findSeries(node, uid, result->series, result->error)) result->series.clear();
    postDialogResult(window, nullptr, kMsgSeries, 0, std::move(result));
  }).detach();
}


inline int compareStudyText(const std::string& a, const std::string& b) {
  // Без учёта регистра: имена пациентов в DICOM часто в разном регистре.
  const std::size_t n = (std::min)(a.size(), b.size());
  for (std::size_t i = 0; i < n; ++i) {
    const unsigned char ca = static_cast<unsigned char>(a[i]);
    const unsigned char cb = static_cast<unsigned char>(b[i]);
    const int da = std::tolower(ca);
    const int db = std::tolower(cb);
    if (da != db) return da < db ? -1 : 1;
  }
  if (a.size() == b.size()) return 0;
  return a.size() < b.size() ? -1 : 1;
}

inline int compareStudyDate(const std::string& a, const std::string& b) {
  // DICOM DA = YYYYMMDD: лексикографический порядок совпадает с хронологией.
  // Пустые даты уводим в конец при возрастании.
  if (a.empty() && b.empty()) return 0;
  if (a.empty()) return 1;
  if (b.empty()) return -1;
  if (a.size() >= 8 && b.size() >= 8) {
    const int cmp = a.compare(0, 8, b, 0, 8);
    if (cmp != 0) return cmp;
    // Время исследования (если есть) — после даты.
    return a.compare(b);
  }
  return compareStudyText(a, b);
}

inline int compareStudies(int i1, int i2, int column) {
  if (i1 < 0 || i1 >= static_cast<int>(g.found.size()) ||
      i2 < 0 || i2 >= static_cast<int>(g.found.size())) {
    return 0;
  }
  const pet::PacsStudy& a = g.found[static_cast<std::size_t>(i1)];
  const pet::PacsStudy& b = g.found[static_cast<std::size_t>(i2)];
  int cmp = 0;
  switch (column) {
    case 0: {  // Study date (+ time)
      cmp = compareStudyDate(a.studyDate, b.studyDate);
      if (cmp == 0) cmp = compareStudyDate(a.studyTime, b.studyTime);
      break;
    }
    case 1:
      cmp = compareStudyText(a.patientName, b.patientName);
      break;
    case 2:
      cmp = compareStudyDate(a.patientBirthDate, b.patientBirthDate);
      break;
    case 3:
      cmp = compareStudyText(a.patientId, b.patientId);
      break;
    case 4:
      cmp = compareStudyText(a.modalities, b.modalities);
      break;
    case 5:
      cmp = compareStudyText(a.studyDescription, b.studyDescription);
      break;
    case 6:
      cmp = compareStudyText(a.accessionNumber, b.accessionNumber);
      break;
    case 7: {
      const std::string sa = a.sourceServer.empty() ? selectedNode().aeTitle : a.sourceServer;
      const std::string sb = b.sourceServer.empty() ? selectedNode().aeTitle : b.sourceServer;
      cmp = compareStudyText(sa, sb);
      break;
    }
    default:
      cmp = 0;
      break;
  }
  return cmp;
}

#ifdef _WIN32
inline int CALLBACK studyListCompare(LPARAM left, LPARAM right, LPARAM sortParam) {
  const int cmp = compareStudies(static_cast<int>(left), static_cast<int>(right),
                                 static_cast<int>(sortParam));
  return g.sortAscending ? cmp : -cmp;
}

inline void updateStudySortArrow() {
  if (!g.studies) return;
  HWND header = reinterpret_cast<HWND>(SendMessageW(g.studies, LVM_GETHEADER, 0, 0));
  if (!header) return;
  const int count = static_cast<int>(SendMessageW(header, HDM_GETITEMCOUNT, 0, 0));
  for (int i = 0; i < count; ++i) {
    HDITEMW item{};
    item.mask = HDI_FORMAT;
    SendMessageW(header, HDM_GETITEMW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&item));
    item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
    if (i == g.sortColumn) {
      item.fmt |= g.sortAscending ? HDF_SORTUP : HDF_SORTDOWN;
    }
    SendMessageW(header, HDM_SETITEMW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&item));
  }
}

inline void sortStudyList(int column, bool toggleDirection) {
  if (!g.studies) return;
  if (toggleDirection && column == g.sortColumn) {
    g.sortAscending = !g.sortAscending;
  } else {
    g.sortColumn = column;
    if (!toggleDirection) {
      // оставляем текущее направление при повторном fill
    } else {
      g.sortAscending = true;
    }
  }
  // Запоминаем выбранное исследование по индексу в g.found (lParam),
  // а не по номеру строки: после сортировки строки переставляются.
  const int selectedStudy = [&]() -> int {
    const int row = static_cast<int>(
        SendMessageW(g.studies, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
    return studyIndexFromRow(row);
  }();
  SendMessageW(g.studies, LVM_SORTITEMS, static_cast<WPARAM>(g.sortColumn),
               reinterpret_cast<LPARAM>(&studyListCompare));
  updateStudySortArrow();
  if (selectedStudy >= 0) {
    const int count = static_cast<int>(SendMessageW(g.studies, LVM_GETITEMCOUNT, 0, 0));
    for (int row = 0; row < count; ++row) {
      if (studyIndexFromRow(row) != selectedStudy) continue;
      LVITEMW select{};
      select.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
      select.state = LVIS_SELECTED | LVIS_FOCUSED;
      SendMessageW(g.studies, LVM_SETITEMSTATE, static_cast<WPARAM>(row),
                   reinterpret_cast<LPARAM>(&select));
      SendMessageW(g.studies, LVM_ENSUREVISIBLE, static_cast<WPARAM>(row), FALSE);
      break;
    }
    // Серии уже относятся к selectedStudy — не перезапрашиваем, если индекс
    // тот же: иначе мигал бы список серий при каждом клике по заголовку.
    if (g.seriesStudy != selectedStudy) requestSeries(selectedStudy);
  }
}

inline void fillStudyList(bool autoRequestSeries = true) {
  SendMessageW(g.studies, LVM_DELETEALLITEMS, 0, 0);
  const std::wstring modality = controlText(g.modality);
  int row = 0;
  for (std::size_t i = 0; i < g.found.size(); ++i) {
    const pet::PacsStudy& study = g.found[i];
    if (!modality.empty() && modality != L"All modalities" &&
        modality != L"Все модальности" &&
        widenText(study.modalities).find(modality) == std::wstring::npos) {
      continue;
    }
    LVITEMW item{};
    item.mask = LVIF_TEXT | LVIF_PARAM;
    item.iItem = row;
    std::wstring date = dicomDateText(study.studyDate);
    const std::wstring time = dicomTimeText(study.studyTime);
    if (!time.empty()) date += L" " + time;
    item.pszText = date.data();
    item.lParam = static_cast<LPARAM>(i);
    SendMessageW(g.studies, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
    listSet(g.studies, row, 1, patientNameText(study.patientName));
    listSet(g.studies, row, 2, dicomDateText(study.patientBirthDate));
    listSet(g.studies, row, 3, widenText(study.patientId));
    listSet(g.studies, row, 4, widenText(study.modalities));
    listSet(g.studies, row, 5, widenText(study.studyDescription));
    listSet(g.studies, row, 6, widenText(study.accessionNumber));
    listSet(g.studies, row, 7, widenText(study.sourceServer.empty()
                                             ? selectedNode().aeTitle
                                             : study.sourceServer));
    ++row;
  }
  if (row > 0) {
    // Сортируем по текущему столбцу без смены направления, затем выделяем
    // первую строку уже отсортированного списка.
    SendMessageW(g.studies, LVM_SORTITEMS, static_cast<WPARAM>(g.sortColumn),
                 reinterpret_cast<LPARAM>(&studyListCompare));
    updateStudySortArrow();
    LVITEMW select{};
    select.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
    select.state = LVIS_SELECTED | LVIS_FOCUSED;
    SendMessageW(g.studies, LVM_SETITEMSTATE, 0, reinterpret_cast<LPARAM>(&select));
    LVITEMW first{};
    first.mask = LVIF_PARAM;
    first.iItem = 0;
    SendMessageW(g.studies, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&first));
    if (autoRequestSeries) requestSeries(static_cast<int>(first.lParam));
  }
}

inline void populateSeriesListFromCache() {
  if (!g.series) return;
  SendMessageW(g.series, LVM_DELETEALLITEMS, 0, 0);
  int row = 0;
  for (const pet::PacsSeries& series : g.seriesFound) {
    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = row;
    std::wstring number = std::to_wstring(row + 1);
    item.pszText = number.data();
    SendMessageW(g.series, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
    listSet(g.series, row, 1, widenText(series.seriesNumber));
    listSet(g.series, row, 2, widenText(series.modality));
    listSet(g.series, row, 3, widenText(series.seriesDescription));
    listSet(g.series, row, 4, series.imageCount > 0 ? std::to_wstring(series.imageCount) : L"");
    ++row;
  }
}

inline void saveUiState() {
  if (!g.window || !IsWindow(g.window)) return;
  if (g.servers && IsWindow(g.servers)) {
    const int sel = static_cast<int>(SendMessageW(g.servers, CB_GETCURSEL, 0, 0));
    if (sel >= 0) g.savedServerIndex = sel;
  }
  if (g.modality && IsWindow(g.modality)) {
    const int sel = static_cast<int>(SendMessageW(g.modality, CB_GETCURSEL, 0, 0));
    if (sel >= 0) g.savedModalityIndex = sel;
  }
  if (g.date && IsWindow(g.date)) g.savedDate = controlText(g.date);
  if (g.patient && IsWindow(g.patient)) g.savedPatient = controlText(g.patient);
  if (g.patientId && IsWindow(g.patientId)) g.savedPatientId = controlText(g.patientId);
  if (g.status && IsWindow(g.status)) g.savedStatus = controlText(g.status);
  if (g.studies && IsWindow(g.studies)) {
    g.savedTopIndex = static_cast<int>(SendMessageW(g.studies, LVM_GETTOPINDEX, 0, 0));
    const int selRow = static_cast<int>(
        SendMessageW(g.studies, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
    if (selRow >= 0) {
      LVITEMW item{};
      item.mask = LVIF_PARAM;
      item.iItem = selRow;
      if (SendMessageW(g.studies, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item))) {
        g.savedSelectedStudy = static_cast<int>(item.lParam);
      }
    } else {
      g.savedSelectedStudy = -1;
    }
  }
  g.hasSavedUi = true;
}

inline void restoreUiState() {
  if (!g.hasSavedUi) {
    refreshServers(0);
    return;
  }
  const int maxSrv = g.nodes.empty() ? 0 : static_cast<int>(g.nodes.size()) - 1;
  refreshServers(std::clamp(g.savedServerIndex, 0, maxSrv));
  if (g.modality) {
    const int count = static_cast<int>(SendMessageW(g.modality, CB_GETCOUNT, 0, 0));
    if (count > 0) {
      SendMessageW(g.modality, CB_SETCURSEL,
                   static_cast<WPARAM>(std::clamp(g.savedModalityIndex, 0, count - 1)), 0);
    }
  }
  if (g.date) SetWindowTextW(g.date, g.savedDate.c_str());
  if (g.patient) SetWindowTextW(g.patient, g.savedPatient.c_str());
  if (g.patientId) SetWindowTextW(g.patientId, g.savedPatientId.c_str());
  if (!g.found.empty()) {
    fillStudyList(false);
    const int count = static_cast<int>(SendMessageW(g.studies, LVM_GETITEMCOUNT, 0, 0));
    if (g.savedSelectedStudy >= 0 && count > 0) {
      for (int row = 0; row < count; ++row) {
        LVITEMW item{};
        item.mask = LVIF_PARAM;
        item.iItem = row;
        if (SendMessageW(g.studies, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item)) &&
            static_cast<int>(item.lParam) == g.savedSelectedStudy) {
          // Clear default row 0 selection and select saved row.
          LVITEMW clearSel{};
          clearSel.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
          clearSel.state = 0;
          SendMessageW(g.studies, LVM_SETITEMSTATE, static_cast<WPARAM>(-1),
                       reinterpret_cast<LPARAM>(&clearSel));
          LVITEMW setSel{};
          setSel.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
          setSel.state = LVIS_SELECTED | LVIS_FOCUSED;
          SendMessageW(g.studies, LVM_SETITEMSTATE, static_cast<WPARAM>(row),
                       reinterpret_cast<LPARAM>(&setSel));
          SendMessageW(g.studies, LVM_ENSUREVISIBLE, static_cast<WPARAM>(row), FALSE);
          break;
        }
      }
    }
    if (g.savedTopIndex > 0 && g.savedTopIndex < count) {
      SendMessageW(g.studies, LVM_ENSUREVISIBLE, static_cast<WPARAM>(count - 1), FALSE);
      SendMessageW(g.studies, LVM_ENSUREVISIBLE, static_cast<WPARAM>(g.savedTopIndex), FALSE);
    }
    if (!g.seriesFound.empty()) {
      populateSeriesListFromCache();
    }
  }
  if (g.status && !g.savedStatus.empty()) {
    SetWindowTextW(g.status, g.savedStatus.c_str());
  }
}


inline void writeDate(const SYSTEMTIME& time) {
  wchar_t buffer[16];
  swprintf(buffer, 16, L"%04d%02d%02d", time.wYear, time.wMonth, time.wDay);
  SetWindowTextW(g.date, buffer);
}

inline void shiftLocalDays(SYSTEMTIME& time, int days) {
  FILETIME file{};
  SystemTimeToFileTime(&time, &file);
  ULARGE_INTEGER value{};
  value.LowPart = file.dwLowDateTime;
  value.HighPart = file.dwHighDateTime;
  value.QuadPart += static_cast<LONGLONG>(days) * 24LL * 60LL * 60LL * 10000000LL;
  file.dwLowDateTime = value.LowPart;
  file.dwHighDateTime = value.HighPart;
  FileTimeToSystemTime(&file, &time);
}

struct DatePickState {
  HWND calendar = nullptr;
  bool done = false;
  bool accepted = false;
  SYSTEMTIME chosen{};
};

inline LRESULT CALLBACK datePickProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == WM_NCCREATE) {
    auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  auto* state = reinterpret_cast<DatePickState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NOTIFY && state != nullptr) {
    const auto* notify = reinterpret_cast<NMHDR*>(lParam);
    if (notify->code == MCN_SELECT || notify->code == MCN_SELCHANGE) {
      SendMessageW(state->calendar, MCM_GETCURSEL, 0, reinterpret_cast<LPARAM>(&state->chosen));
      state->accepted = true;
      state->done = true;
      return 0;
    }
  }
  if (message == WM_CLOSE && state != nullptr) {
    state->done = true;
    return 0;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

inline bool chooseStudyDate(HWND owner, SYSTEMTIME& chosen) {
  static bool registered = false;
  if (!registered) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = datePickProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"PetViewerDatePick";
    cls.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_WINDOW + 1));
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&cls);
    registered = true;
  }
  DatePickState state;
  RECT ownerRect{};
  GetWindowRect(owner, &ownerRect);
  HWND dialog = CreateWindowExW(
      WS_EX_DLGMODALFRAME, L"PetViewerDatePick", L"Выбрать дату",
      WS_POPUP | WS_CAPTION | WS_SYSMENU, ownerRect.left + 360, ownerRect.top + 48, 260, 250,
      owner, nullptr, GetModuleHandleW(nullptr), &state);
  if (!dialog) return false;
  state.calendar = CreateWindowExW(0, MONTHCAL_CLASSW, L"", WS_CHILD | WS_VISIBLE,
                                   8, 8, 228, 190, dialog, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
  if (state.calendar && g.font) {
    SendMessageW(state.calendar, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);
  }
  RECT needed{};
  if (state.calendar && MonthCal_GetMinReqRect(state.calendar, &needed)) {
    SetWindowPos(state.calendar, nullptr, 8, 8, needed.right, needed.bottom, SWP_NOZORDER);
    RECT windowRect{0, 0, needed.right + 16, needed.bottom + 16};
    AdjustWindowRectEx(&windowRect, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, WS_EX_DLGMODALFRAME);
    SetWindowPos(dialog, nullptr, 0, 0, windowRect.right - windowRect.left,
                 windowRect.bottom - windowRect.top, SWP_NOMOVE | SWP_NOZORDER);
  }
  EnableWindow(owner, FALSE);
  ShowWindow(dialog, SW_SHOW);
  MSG message{};
  while (!state.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(dialog, &message)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }
  EnableWindow(owner, TRUE);
  SetForegroundWindow(owner);
  DestroyWindow(dialog);
  if (state.accepted) chosen = state.chosen;
  return state.accepted;
}

inline void showDateMenu(HWND owner) {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, kMenuDateToday, L"Сегодня");
  AppendMenuW(menu, MF_STRING, kMenuDateYesterday, L"Вчера");
  AppendMenuW(menu, MF_STRING, kMenuDatePick, L"Выбрать дату");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kMenuDateAll, L"Все даты");
  RECT button{};
  HWND control = GetDlgItem(owner, kIdDateMenu);
  if (control) GetWindowRect(control, &button);
  else GetWindowRect(owner, &button);
  const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                     button.left, button.bottom, 0, owner, nullptr);
  DestroyMenu(menu);
  if (command == kMenuDateToday || command == kMenuDateYesterday) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    if (command == kMenuDateYesterday) shiftLocalDays(now, -1);
    writeDate(now);
    startFind();
  } else if (command == kMenuDatePick) {
    SYSTEMTIME chosen{};
    if (chooseStudyDate(owner, chosen)) {
      writeDate(chosen);
      startFind();
    }
  } else if (command == kMenuDateAll) {
    SetWindowTextW(g.date, L"");
    startFind();
  }
}

inline void layoutControls(int cw, int ch) {
  if (cw < 300 || ch < 260) return;
  const int pad = 12;
  const int gap = 8;

  // Row 1: Server, Modality, Date button, Date edit, right-aligned Settings button
  const int y1 = 10;
  const int h1 = 26;
  const int settingsW = 124;
  const int settingsX = std::max(pad + 420, cw - pad - settingsW);
  if (g.settingsBtn) MoveWindow(g.settingsBtn, settingsX, y1, settingsW, h1, TRUE);

  int x = pad;
  const int serverW = 185;
  if (g.servers) MoveWindow(g.servers, x, y1, serverW, 240, TRUE);
  x += serverW + gap;
  const int modW = 135;
  if (g.modality) MoveWindow(g.modality, x, y1, modW, 200, TRUE);
  x += modW + gap;
  const int dateBtnW = 82;
  if (g.dateMenuBtn) MoveWindow(g.dateMenuBtn, x, y1, dateBtnW, h1, TRUE);
  x += dateBtnW + 4;
  const int dateW = std::clamp(settingsX - gap - x, 90, 145);
  if (g.date) MoveWindow(g.date, x, y1 + 1, dateW, 24, TRUE);

  // Row 2: Clean labeled search fields + Search / Clear buttons
  const int yLbl = 44;
  const int yEdit = 62;
  const int hEdit = 26;
  const int btnFindW = 92;
  const int btnClearW = 90;
  const int buttonsTotalW = btnFindW + gap + btnClearW;
  const int fieldsAvailW = std::max(240, cw - 2 * pad - buttonsTotalW - gap);
  const int idW = std::clamp(fieldsAvailW / 3, 130, 220);
  const int nameW = std::max(140, fieldsAvailW - idW - gap);

  if (g.lblPatient) MoveWindow(g.lblPatient, pad, yLbl, nameW, 16, TRUE);
  if (g.patient) MoveWindow(g.patient, pad, yEdit, nameW, hEdit, TRUE);
  const int idX = pad + nameW + gap;
  if (g.lblPatientId) MoveWindow(g.lblPatientId, idX, yLbl, idW, 16, TRUE);
  if (g.patientId) MoveWindow(g.patientId, idX, yEdit, idW, hEdit, TRUE);
  const int btnX = cw - pad - buttonsTotalW;
  if (g.find) MoveWindow(g.find, btnX, yEdit - 1, btnFindW, 28, TRUE);
  if (g.clear) MoveWindow(g.clear, btnX + btnFindW + gap, yEdit - 1, btnClearW, 28, TRUE);

  // Lists area with draggable horizontal splitter
  const int listTop = 98;
  const int bottomH = 44;
  const int splitH = 8;
  const int availH = std::max(160, ch - bottomH - listTop - splitH);
  const int minPaneH = 72;
  int studiesH = static_cast<int>(availH * g.splitRatio);
  studiesH = std::clamp(studiesH, minPaneH, std::max(minPaneH, availH - minPaneH));
  const int seriesH = std::max(minPaneH, availH - studiesH);

  if (g.studies) MoveWindow(g.studies, pad, listTop, cw - 2 * pad, studiesH, TRUE);
  g.splitterRect = RECT{pad, listTop + studiesH, cw - pad, listTop + studiesH + splitH};
  if (g.series) MoveWindow(g.series, pad, listTop + studiesH + splitH, cw - 2 * pad, seriesH, TRUE);

  // Bottom bar: status + Download
  const int yBot = ch - bottomH + 6;
  const int openW = 136;
  if (g.open) MoveWindow(g.open, cw - pad - openW, yBot, openW, 30, TRUE);
  if (g.status) MoveWindow(g.status, pad, yBot + 5, std::max(100, cw - 2 * pad - openW - gap), 24, TRUE);
}

inline void openSettingsDialog(HWND owner) {
  loadNodes();
  struct SettingsState {
    HWND dlg = nullptr;
    HWND servers = nullptr;
    HWND ae = nullptr;
    HWND host = nullptr;
    HWND port = nullptr;
    HWND localAe = nullptr;
    HWND localPort = nullptr;
    HWND status = nullptr;
    HFONT font = nullptr;
    bool done = false;
  };
  SettingsState st;
  st.font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

  static bool reg = false;
  constexpr int kSetServers = 2001, kSetAdd = 2002, kSetDel = 2003, kSetEcho = 2004,
                kSetSave = 2005, kSetClose = 2006;
  auto refreshCombo = [](SettingsState* s, int sel) {
    SendMessageW(s->servers, CB_RESETCONTENT, 0, 0);
    for (const pet::PacsNode& n : g.nodes) {
      const std::wstring text = widenText(n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")");
      SendMessageW(s->servers, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    if (!g.nodes.empty()) {
      sel = std::clamp(sel, 0, static_cast<int>(g.nodes.size()) - 1);
      SendMessageW(s->servers, CB_SETCURSEL, sel, 0);
      const pet::PacsNode& n = g.nodes[static_cast<std::size_t>(sel)];
      SetWindowTextW(s->ae, widenText(n.aeTitle).c_str());
      SetWindowTextW(s->host, widenText(n.host).c_str());
      SetWindowTextW(s->port, std::to_wstring(n.port).c_str());
    } else {
      SetWindowTextW(s->ae, L"");
      SetWindowTextW(s->host, L"");
      SetWindowTextW(s->port, L"");
    }
    SetWindowTextW(s->localAe, g.localAeValue.c_str());
    SetWindowTextW(s->localPort, std::to_wstring(g.localPortValue).c_str());
  };

  auto dlgProc = +[](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
    auto* s = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    if (!s) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_COMMAND) {
      const int id = LOWORD(wp);
      const int code = HIWORD(wp);
      const int sel = static_cast<int>(SendMessageW(s->servers, CB_GETCURSEL, 0, 0));
      if (id == kSetServers && code == CBN_SELCHANGE) {
        if (sel >= 0 && sel < static_cast<int>(g.nodes.size())) {
          const pet::PacsNode& n = g.nodes[static_cast<std::size_t>(sel)];
          SetWindowTextW(s->ae, widenText(n.aeTitle).c_str());
          SetWindowTextW(s->host, widenText(n.host).c_str());
          SetWindowTextW(s->port, std::to_wstring(n.port).c_str());
        }
        return 0;
      }
      if (id == kSetAdd) {
        g.nodes.push_back(pet::PacsNode{"NEW_PACS", "127.0.0.1", 104});
        const int ni = static_cast<int>(g.nodes.size()) - 1;
        SendMessageW(s->servers, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"NEW_PACS (127.0.0.1:104)"));
        SendMessageW(s->servers, CB_SETCURSEL, ni, 0);
        SetWindowTextW(s->ae, L"NEW_PACS");
        SetWindowTextW(s->host, L"127.0.0.1");
        SetWindowTextW(s->port, L"104");
        SetFocus(s->ae);
        SendMessageW(s->ae, EM_SETSEL, 0, -1);
        SetWindowTextW(s->status, L"Заполните AE, хост, порт и нажмите «Сохранить»");
        return 0;
      }
      if (id == kSetDel) {
        if (sel >= 0 && sel < static_cast<int>(g.nodes.size())) {
          g.nodes.erase(g.nodes.begin() + sel);
          saveNodes();
          SendMessageW(s->servers, CB_RESETCONTENT, 0, 0);
          for (const pet::PacsNode& n : g.nodes) {
            const std::wstring text = widenText(n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")");
            SendMessageW(s->servers, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
          }
          if (!g.nodes.empty()) {
            const int ns = std::clamp(sel > 0 ? sel - 1 : 0, 0, static_cast<int>(g.nodes.size()) - 1);
            SendMessageW(s->servers, CB_SETCURSEL, ns, 0);
            const pet::PacsNode& n = g.nodes[static_cast<std::size_t>(ns)];
            SetWindowTextW(s->ae, widenText(n.aeTitle).c_str());
            SetWindowTextW(s->host, widenText(n.host).c_str());
            SetWindowTextW(s->port, std::to_wstring(n.port).c_str());
          } else {
            SetWindowTextW(s->ae, L"");
            SetWindowTextW(s->host, L"");
            SetWindowTextW(s->port, L"");
          }
          SetWindowTextW(s->status, L"Сервер удалён");
        }
        return 0;
      }
      if (id == kSetEcho) {
        const std::string ae = narrowText(controlText(s->ae));
        const std::string host = narrowText(controlText(s->host));
        const int port = _wtoi(controlText(s->port).c_str());
        const std::string local = narrowText(controlText(s->localAe));
        if (ae.empty() || host.empty() || port <= 0 || port > 65535) {
          SetWindowTextW(s->status, L"Укажите AE, хост и порт (1..65535)");
          return 0;
        }
        SetWindowTextW(s->status, (L"C-ECHO " + widenText(ae) + L"…").c_str());
        UpdateWindow(hwnd);
        std::string err;
        const bool ok = pet::PacsClient(local.empty() ? "PETVIEWER" : local)
                            .echo(pet::PacsNode{ae, host, static_cast<std::uint16_t>(port)}, err);
        SetWindowTextW(s->status,
                       (ok ? (L"C-ECHO OK: " + widenText(ae)) : (L"Ошибка C-ECHO: " + widenText(err))).c_str());
        return 0;
      }
      if (id == kSetSave) {
        if (sel >= 0 && sel < static_cast<int>(g.nodes.size())) {
          const std::string ae = narrowText(controlText(s->ae));
          const std::string host = narrowText(controlText(s->host));
          const int port = _wtoi(controlText(s->port).c_str());
          if (ae.empty() || host.empty() || port <= 0 || port > 65535) {
            SetWindowTextW(s->status, L"AE, хост и порт (1..65535) обязательны");
            return 0;
          }
          g.nodes[static_cast<std::size_t>(sel)] = pet::PacsNode{ae, host, static_cast<std::uint16_t>(port)};
          SendMessageW(s->servers, CB_RESETCONTENT, 0, 0);
          for (const pet::PacsNode& n : g.nodes) {
            const std::wstring text = widenText(n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")");
            SendMessageW(s->servers, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
          }
          SendMessageW(s->servers, CB_SETCURSEL, sel, 0);
        }
        const std::wstring lae = controlText(s->localAe);
        const int lp = _wtoi(controlText(s->localPort).c_str());
        if (!lae.empty()) g.localAeValue = lae;
        if (lp > 0 && lp < 65536) g.localPortValue = lp;
        saveNodes();
        if (g.servers && IsWindow(g.servers)) refreshServers(std::max(sel, 0));
        SetWindowTextW(s->status, L"Настройки PACS и приёма сохранены");
        return 0;
      }
      if (id == kSetClose || id == IDCANCEL) {
        s->done = true;
        return 0;
      }
    } else if (msg == WM_CLOSE) {
      s->done = true;
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  };

  if (!reg) {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dlgProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    cls.lpszClassName = L"PetViewerPacsSettings";
    RegisterClassExW(&cls);
    reg = true;
  }

  RECT pr{};
  if (owner) GetWindowRect(owner, &pr);
  const int W = 540, H = 330;
  const int x = pr.left + std::max(20, static_cast<int>((pr.right - pr.left - W) / 2));
  const int y = pr.top + std::max(20, static_cast<int>((pr.bottom - pr.top - H) / 2));
  st.dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"PetViewerPacsSettings",
                           L"Настройки PACS и локального приёмника",
                           WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, W, H, owner, nullptr,
                           GetModuleHandleW(nullptr), &st);
  if (!st.dlg) {
    if (st.font) DeleteObject(st.font);
    return;
  }
  auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id = 0) {
    HWND h = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, st.dlg,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
    return h;
  };
  mk(L"STATIC", L"Удалённые серверы PACS", 0, 14, 12, 260, 18);
  st.servers = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 14, 34, 240, 200, kSetServers);
  mk(L"BUTTON", L"Добавить", BS_PUSHBUTTON, 262, 33, 82, 26, kSetAdd);
  mk(L"BUTTON", L"Удалить", BS_PUSHBUTTON, 348, 33, 76, 26, kSetDel);
  mk(L"BUTTON", L"Проверить", BS_PUSHBUTTON, 428, 33, 90, 26, kSetEcho);

  mk(L"STATIC", L"AE Title:", 0, 14, 72, 120, 18);
  st.ae = mk(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 14, 92, 150, 26);
  mk(L"STATIC", L"Хост / IP:", 0, 174, 72, 180, 18);
  st.host = mk(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 174, 92, 230, 26);
  mk(L"STATIC", L"Порт:", 0, 414, 72, 90, 18);
  st.port = mk(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, 414, 92, 104, 26);

  mk(L"STATIC", L"Локальный приёмник (DICOM SCP для C-MOVE)", 0, 14, 136, 400, 18);
  mk(L"STATIC", L"Свой AE Title:", 0, 14, 160, 160, 18);
  st.localAe = mk(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 14, 180, 220, 26);
  mk(L"STATIC", L"Локальный порт SCP:", 0, 246, 160, 180, 18);
  st.localPort = mk(L"EDIT", L"", WS_BORDER | ES_NUMBER | WS_TABSTOP, 246, 180, 120, 26);

  st.status = mk(L"STATIC", L"", 0, 14, 222, 504, 20);
  mk(L"BUTTON", L"Сохранить", BS_DEFPUSHBUTTON | WS_TABSTOP, 296, 254, 110, 30, kSetSave);
  mk(L"BUTTON", L"Закрыть", BS_PUSHBUTTON | WS_TABSTOP, 414, 254, 104, 30, kSetClose);

  refreshCombo(&st, selectedServerIndex() >= 0 ? selectedServerIndex() : 0);
  if (owner) EnableWindow(owner, FALSE);
  ShowWindow(st.dlg, SW_SHOW);
  MSG m{};
  while (!st.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(st.dlg, &m)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
  }
  if (owner) {
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
  }
  DestroyWindow(st.dlg);
  if (st.font) DeleteObject(st.font);
  if (g.servers && IsWindow(g.servers)) refreshServers(std::max(selectedServerIndex(), 0));
}

inline void openSendDialog(HWND owner, const std::wstring& scopeTitle,
                           std::vector<std::filesystem::path> files) {
  loadNodes();
  constexpr UINT kMsgSendProg = WM_APP + 121;
  constexpr UINT kMsgSendDone = WM_APP + 122;
  constexpr int kSndServers = 3001, kSndSettings = 3002, kSndStart = 3003, kSndCancel = 3004;

  struct SendState {
    HWND dlg = nullptr;
    HWND servers = nullptr;
    HWND progress = nullptr;
    HWND status = nullptr;
    HWND startBtn = nullptr;
    HWND cancelBtn = nullptr;
    HFONT font = nullptr;
    std::vector<std::filesystem::path> files;
    std::atomic<bool> cancel{false};
    std::atomic<bool> running{false};
    bool done = false;
    std::string finalMsg;
  };
  SendState st;
  st.files = std::move(files);
  st.font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

  auto fillServers = [](HWND combo) {
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    for (const pet::PacsNode& n : g.nodes) {
      const std::wstring text = widenText(n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")");
      SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    }
    if (!g.nodes.empty()) SendMessageW(combo, CB_SETCURSEL, 0, 0);
  };

  static bool reg = false;
  auto dlgProc = +[](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
    auto* s = reinterpret_cast<SendState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    if (!s) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_COMMAND) {
      const int id = LOWORD(wp);
      if (id == kSndSettings) {
        if (s->running.load()) return 0;
        openSettingsDialog(hwnd);
        SendMessageW(s->servers, CB_RESETCONTENT, 0, 0);
        for (const pet::PacsNode& n : g.nodes) {
          const std::wstring text = widenText(n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")");
          SendMessageW(s->servers, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        }
        if (!g.nodes.empty()) SendMessageW(s->servers, CB_SETCURSEL, 0, 0);
        return 0;
      }
      if (id == kSndStart) {
        if (s->running.load()) return 0;
        const int sel = static_cast<int>(SendMessageW(s->servers, CB_GETCURSEL, 0, 0));
        if (sel < 0 || sel >= static_cast<int>(g.nodes.size())) {
          SetWindowTextW(s->status, L"Сначала добавьте и выберите сервер PACS (кнопка ⚙)");
          return 0;
        }
        if (s->files.empty()) {
          SetWindowTextW(s->status, L"Нет DICOM-файлов для отправки");
          return 0;
        }
        const pet::PacsNode node = g.nodes[static_cast<std::size_t>(sel)];
        const std::string local = narrowText(effectiveLocalAe());
        s->cancel.store(false);
        s->running.store(true);
        EnableWindow(s->startBtn, FALSE);
        EnableWindow(s->servers, FALSE);
        SetWindowTextW(s->cancelBtn, L"Отменить");
        SendMessageW(s->progress, PBM_SETRANGE32, 0, static_cast<LPARAM>(s->files.size()));
        SendMessageW(s->progress, PBM_SETPOS, 0, 0);
        SetWindowTextW(s->status,
                       (L"Отправка в " + widenText(node.aeTitle) + L": 0 / " +
                        std::to_wstring(s->files.size()) + L"…")
                           .c_str());
        std::thread([hwnd, s, node, local]() {
          std::lock_guard<std::mutex> lock(associationMutex);
          pet::PacsClient client(local.empty() ? "PETVIEWER" : local);
          int sent = 0;
          int failed = 0;
          std::string lastErr;
          const std::size_t total = s->files.size();
          for (std::size_t i = 0; i < total; ++i) {
            if (s->cancel.load()) break;
            std::string err;
            if (client.store(node, s->files[i], err)) {
              ++sent;
            } else {
              ++failed;
              lastErr = err;
            }
            PostMessageW(hwnd, kMsgSendProg, static_cast<WPARAM>(i + 1), static_cast<LPARAM>(sent));
          }
          if (s->cancel.load()) {
            s->finalMsg = "Отменено: отправлено " + std::to_string(sent) + " из " + std::to_string(total);
          } else if (failed == 0) {
            s->finalMsg = "Готово: отправлено " + std::to_string(sent) + " из " + std::to_string(total) +
                          " в " + node.aeTitle;
          } else {
            s->finalMsg = "Отправлено " + std::to_string(sent) + "/" + std::to_string(total) +
                          " (ошибок " + std::to_string(failed) + ": " + lastErr + ")";
          }
          s->running.store(false);
          PostMessageW(hwnd, kMsgSendDone, 0, 0);
        }).detach();
        return 0;
      }
      if (id == kSndCancel || id == IDCANCEL) {
        if (s->running.load()) {
          s->cancel.store(true);
          SetWindowTextW(s->status, L"Отмена отправки…");
        } else {
          s->done = true;
        }
        return 0;
      }
    } else if (msg == kMsgSendProg) {
      const std::size_t processed = static_cast<std::size_t>(wp);
      const std::size_t sent = static_cast<std::size_t>(lp);
      SendMessageW(s->progress, PBM_SETPOS, static_cast<WPARAM>(processed), 0);
      SetWindowTextW(s->status,
                     (L"Отправка: " + std::to_wstring(processed) + L" / " +
                      std::to_wstring(s->files.size()) + L" (успешно: " + std::to_wstring(sent) + L")…")
                         .c_str());
      return 0;
    } else if (msg == kMsgSendDone) {
      EnableWindow(s->startBtn, TRUE);
      EnableWindow(s->servers, TRUE);
      SetWindowTextW(s->cancelBtn, L"Закрыть");
      SetWindowTextW(s->status, widenText(s->finalMsg).c_str());
      return 0;
    } else if (msg == WM_CLOSE) {
      if (s->running.load()) {
        s->cancel.store(true);
        SetWindowTextW(s->status, L"Дождитесь отмены отправки…");
        return 0;
      }
      s->done = true;
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  };

  if (!reg) {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dlgProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    cls.lpszClassName = L"PetViewerPacsSend";
    RegisterClassExW(&cls);
    reg = true;
  }

  INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS};
  InitCommonControlsEx(&icc);

  RECT pr{};
  if (owner) GetWindowRect(owner, &pr);
  const int W = 490, H = 240;
  const int x = pr.left + std::max(20, static_cast<int>((pr.right - pr.left - W) / 2));
  const int y = pr.top + std::max(20, static_cast<int>((pr.bottom - pr.top - H) / 2));
  st.dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"PetViewerPacsSend", L"Отправить в PACS",
                           WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, W, H, owner, nullptr,
                           GetModuleHandleW(nullptr), &st);
  if (!st.dlg) {
    if (st.font) DeleteObject(st.font);
    return;
  }
  auto mk = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int cx, int cy, int cw, int ch, int id = 0) {
    HWND h = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style, cx, cy, cw, ch, st.dlg,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(st.font), TRUE);
    return h;
  };
  mk(L"STATIC", scopeTitle.c_str(), SS_ENDELLIPSIS, 14, 12, W - 36, 22);
  mk(L"STATIC", L"Сервер PACS:", 0, 14, 42, 100, 22);
  st.servers = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 118, 39, 304, 200, kSndServers);
  mk(L"BUTTON", L"⚙", BS_PUSHBUTTON, 428, 38, 36, 26, kSndSettings);
  st.progress = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                                14, 80, W - 36, 22, st.dlg, nullptr, GetModuleHandleW(nullptr), nullptr);
  st.status = mk(L"STATIC", L"Выберите сервер PACS и нажмите «Отправить»", SS_ENDELLIPSIS,
                 14, 110, W - 36, 22);
  st.startBtn = mk(L"BUTTON", L"Отправить", BS_DEFPUSHBUTTON | WS_TABSTOP, 248, 154, 108, 30, kSndStart);
  st.cancelBtn = mk(L"BUTTON", L"Закрыть", BS_PUSHBUTTON | WS_TABSTOP, 362, 154, 102, 30, kSndCancel);

  fillServers(st.servers);
  if (owner) EnableWindow(owner, FALSE);
  ShowWindow(st.dlg, SW_SHOW);
  MSG m{};
  while (!st.done && GetMessageW(&m, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(st.dlg, &m)) {
      TranslateMessage(&m);
      DispatchMessageW(&m);
    }
  }
  if (owner) {
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
  }
  DestroyWindow(st.dlg);
  if (st.font) DeleteObject(st.font);
}

inline void createControls() {
  g.font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  g.smallFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_DATE_CLASSES | ICC_PROGRESS_CLASS};
  InitCommonControlsEx(&icc);

  g.servers = createControl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                            12, 10, 185, 240, kIdServers);
  g.modality = createControl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                             205, 10, 135, 200, kIdModality);
  SendMessageW(g.modality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Все модальности"));
  for (const wchar_t* modality : {L"CT", L"PT", L"MR", L"NM"}) {
    SendMessageW(g.modality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(modality));
  }
  SendMessageW(g.modality, CB_SETCURSEL, 0, 0);

  g.dateMenuBtn = createControl(L"BUTTON", L"Дата ▾", BS_PUSHBUTTON, 348, 10, 82, 26, kIdDateMenu);
  g.date = createControl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 434, 11, 130, 24, kIdDate);
  SendMessageW(g.date, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"ГГГГММДД"));

  g.settingsBtn = createControl(L"BUTTON", L"⚙ Настройки", BS_PUSHBUTTON, 816, 10, 124, 26, kIdSettings);

  g.lblPatient = createControl(L"STATIC", L"ФИО / Фамилия (достаточно фамилии)", 0, 12, 44, 380, 16);
  if (g.lblPatient && g.smallFont) {
    SendMessageW(g.lblPatient, WM_SETFONT, reinterpret_cast<WPARAM>(g.smallFont), TRUE);
  }
  g.patient = createControl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 12, 62, 380, 26, kIdPatient);
  SendMessageW(g.patient, EM_SETCUEBANNER, TRUE,
               reinterpret_cast<LPARAM>(L"Например: Иванов или Barabanova"));

  g.lblPatientId = createControl(L"STATIC", L"ID пациента", 0, 400, 44, 180, 16);
  if (g.lblPatientId && g.smallFont) {
    SendMessageW(g.lblPatientId, WM_SETFONT, reinterpret_cast<WPARAM>(g.smallFont), TRUE);
  }
  g.patientId = createControl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 400, 62, 180, 26, kIdPatientId);
  SendMessageW(g.patientId, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Например: BTV090971"));

  g.find = createControl(L"BUTTON", L"Найти", BS_DEFPUSHBUTTON | WS_TABSTOP, 750, 61, 92, 28, kIdFind);
  g.clear = createControl(L"BUTTON", L"Очистить", BS_PUSHBUTTON | WS_TABSTOP, 850, 61, 90, 28, kIdClear);

  g.ae = g.host = g.port = g.localAe = g.localPort = nullptr;
  g.add = g.remove = g.echo = g.save = g.send = nullptr;

  g.studies = createControl(WC_LISTVIEWW, L"",
                            WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS,
                            12, 98, 928, 280, kIdStudies);
  SendMessageW(g.studies, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
               LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
  addColumn(g.studies, 0, L"Дата", 140);
  addColumn(g.studies, 1, L"ФИО пациента", 210);
  addColumn(g.studies, 2, L"Дата рожд.", 100);
  addColumn(g.studies, 3, L"ID пациента", 110);
  addColumn(g.studies, 4, L"Мод.", 65);
  addColumn(g.studies, 5, L"Описание исследования", 160);
  addColumn(g.studies, 6, L"Accession", 80);
  addColumn(g.studies, 7, L"Сервер", 90);

  g.series = createControl(WC_LISTVIEWW, L"",
                           WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS,
                           12, 386, 928, 180, kIdSeries);
  SendMessageW(g.series, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
               LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
  addColumn(g.series, 0, L"#", 40);
  addColumn(g.series, 1, L"Номер", 70);
  addColumn(g.series, 2, L"Мод.", 70);
  addColumn(g.series, 3, L"Описание серии", 560);
  addColumn(g.series, 4, L"Срезов", 80);

  g.open = createControl(L"BUTTON", L"Скачать", BS_PUSHBUTTON, 800, 586, 136, 30, kIdOpen);
  g.status = createControl(L"STATIC", L"Выберите сервер и найдите исследование", SS_ENDELLIPSIS,
                           12, 590, 760, 24, kIdStatus);
  restoreUiState();
  RECT cr{};
  GetClientRect(g.window, &cr);
  layoutControls(cr.right - cr.left, cr.bottom - cr.top);
}

#else
}  // namespace pacs_dialog
#include "pacs_dialog_gtk.hpp"
namespace pacs_dialog {
#endif

inline LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
#ifdef _WIN32
    case WM_CREATE:
      g.window = window;
      createControls();
      return 0;
    case WM_COMMAND: {
      const int id = LOWORD(wParam);
      const int code = HIWORD(wParam);
      if (id == kIdServers && code == CBN_SELCHANGE) {
        fillServerFields(static_cast<int>(SendMessageW(g.servers, CB_GETCURSEL, 0, 0)));
        return 0;
      }
      if (id == kIdAdd) {
        const pet::PacsNode node{"NEW", "127.0.0.1", 104};
        g.nodes.push_back(node);
        refreshServers(static_cast<int>(g.nodes.size()) - 1);
        SetFocus(g.ae);
        SendMessageW(g.ae, EM_SETSEL, 0, -1);
        return 0;
      }
      if (id == kIdDelete) {
        const int index = static_cast<int>(SendMessageW(g.servers, CB_GETCURSEL, 0, 0));
        if (index >= 0 && index < static_cast<int>(g.nodes.size())) {
          g.nodes.erase(g.nodes.begin() + index);
          refreshServers(index > 0 ? index - 1 : 0);
          saveNodes();
          setStatus(L"Узел удалён");
        }
        return 0;
      }
      if (id == kIdSave) {
        const int index = static_cast<int>(SendMessageW(g.servers, CB_GETCURSEL, 0, 0));
        if (index < 0 || index >= static_cast<int>(g.nodes.size())) return 0;
        const std::string ae = narrowText(controlText(g.ae));
        const std::string host = narrowText(controlText(g.host));
        const int port = _wtoi(controlText(g.port).c_str());
        if (ae.empty() || host.empty() || port <= 0 || port > 65535) {
          setStatus(L"AE, хост и порт (1..65535) обязательны");
          return 0;
        }
        g.nodes[static_cast<std::size_t>(index)] = pet::PacsNode{ae, host,
                                                                 static_cast<std::uint16_t>(port)};
        const std::wstring localAeText = controlText(g.localAe);
        const int localPort = effectiveLocalPort();
        if (!localAeText.empty()) g.localAeValue = localAeText;
        if (localPort > 0 && localPort < 65536) g.localPortValue = localPort;
        saveNodes();
        refreshServers(index);
        setStatus(L"Настройки сохранены");
        return 0;
      }
      if (id == kIdEcho) {
        startEcho();
        return 0;
      }
      if (id == kIdSettings) {
        openSettingsDialog(window);
        return 0;
      }
      if (id == kIdFind) {
        startFind();
        return 0;
      }
      if (id == kIdDateMenu || id == kIdToday) {
        showDateMenu(window);
        return 0;
      }
      if (id == kIdAllDates) {
        SetWindowTextW(g.date, L"");
        startFind();
        return 0;
      }
      if (id == kIdOpen) {
        // Выделены серии в нижнем списке — качаем их (можно несколько через
        // Ctrl); иначе — исследование целиком.
        if (!selectedSeriesIndices().empty()) {
          startRetrieveSelectedSeries(0);
        } else {
          startRetrieve();
        }
        return 0;
      }
      if (id == kIdClear) {
        SetWindowTextW(g.patient, L"");
        SetWindowTextW(g.patientId, L"");
        SetWindowTextW(g.date, L"");
        SendMessageW(g.studies, LVM_DELETEALLITEMS, 0, 0);
        SendMessageW(g.series, LVM_DELETEALLITEMS, 0, 0);
        g.found.clear();
        g.seriesFound.clear();
        setStatus(L"Поиск очищен");
        return 0;
      }
      if (id == kIdModality && code == CBN_SELCHANGE) {
        fillStudyList();
        return 0;
      }
      if (id == kIdSend) {
        startSend();
        return 0;
      }
      break;
    }
#endif
    case kMsgEcho: {
      g.busy = false;
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (wParam != 0) {
        setStatus(L"C-ECHO ok: " + widenText(*text));
      } else {
        setStatus(L"C-ECHO: " + widenText(*text));
      }
      return 0;
    }
    case kMsgFind: {
      g.busy = false;
      std::unique_ptr<FindResult> result(reinterpret_cast<FindResult*>(lParam));
      g.found = result->studies;
      g.lastFindError = result->error;
      fillStudyList();
      if (!result->error.empty() && g.found.empty()) {
        setStatus(L"Поиск: " + widenText(result->error));
      } else if (g.found.empty()) {
        setStatus(L"Ничего не найдено");
      } else if (!result->error.empty()) {
        setStatus(L"Найдено: " + std::to_wstring(g.found.size()) +
                  L" (часть серверов с ошибкой: " + widenText(result->error) + L")");
      } else {
        setStatus(L"Найдено исследований: " + std::to_wstring(g.found.size()) +
                  L" — ПКМ: скачать / добавить / другое окно");
      }
      return 0;
    }
    case kMsgSend: {
      std::unique_ptr<std::string> text(reinterpret_cast<std::string*>(lParam));
      if (wParam != 0) g.busy = false;
      setStatus(L"C-STORE: " + widenText(*text));
      return 0;
    }
    case kMsgRetrieveProgress: {
      std::unique_ptr<RetrieveProgress> progress(reinterpret_cast<RetrieveProgress*>(lParam));
      // wParam дублирует mode (0=скачать — валидное значение).
      if (wParam <= 2) progress->mode = static_cast<int>(wParam);
      const int mode = progress->mode;
      if (g.parent && IsWindow(g.parent) && g.parent != window) {
        auto* copy = new RetrieveProgress(*progress);
        PostMessageW(g.parent, kMsgRetrieveProgress, static_cast<WPARAM>(mode),
                     reinterpret_cast<LPARAM>(copy));
        if (g.window) {
          setStatus(L"Получено файлов: " + std::to_wstring(progress->count));
        }
        return 0;
      }
      setPacsOpenMode(mode);
      if (g.window) {
        if (mode == 2) {
          setStatus(L"Получено файлов: " + std::to_wstring(progress->count) +
                    L" — для другого окна");
        } else if (mode == 1) {
          setStatus(L"Получено файлов: " + std::to_wstring(progress->count) +
                    L" — добавляю к текущему");
        } else {
          setStatus(L"Получено файлов: " + std::to_wstring(progress->count) +
                    L" — просмотрщик открывает по мере поступления");
        }
      }
      if (mode == 1 || mode == 2) return 0;
      streamPacsStudy(progress->folder, progress->count, false, &progress->files);
      return 0;
    }
    case kMsgRetrieve: {
      std::unique_ptr<RetrieveResult> result(reinterpret_cast<RetrieveResult*>(lParam));
      if (wParam <= 2) result->mode = static_cast<int>(wParam);
      const int mode = result->mode;
      // Исполнитель — главное окно; диалог не вызывает CreateProcess/append сам,
      // чтобы режимы не срабатывали дважды и не перепутывались.
      if (g.parent && IsWindow(g.parent) && g.parent != window) {
        auto* copy = new RetrieveResult(*result);
        PostMessageW(g.parent, kMsgRetrieve, static_cast<WPARAM>(mode),
                     reinterpret_cast<LPARAM>(copy));
        if (mode == 2) setStatus(L"Получено, открываю в другом окне…");
        else if (mode == 1) setStatus(L"Получено, добавляю к текущему…");
        else setStatus(L"Получено, открываю в просмотрщике…");
        return 0;
      }
      if (result->finalJob) g.busy = false;
      if (!result->ok) {
        setStatus(L"Получение: " + widenText(result->error));
        if (g.window) ShowWindow(g.window, SW_SHOW);
        return 0;
      }
      setPacsOpenMode(mode);
      if (mode == 2) {
        setStatus(L"Получено, открываю в другом окне…");
        queuePacsFolderForNewWindow(result->folder, result->finalJob);
      } else if (mode == 1) {
        setStatus(L"Получено, добавляю к текущему…");
        appendStudyFromPacs(result->folder);
        setStatus(L"Добавлено к текущему");
      } else {
        setStatus(L"Получено, открываю в просмотрщике…");
        streamPacsStudy(result->folder, 0, true);
      }
      if (g.parent && IsWindow(g.parent) && mode != 2) {
        if (IsIconic(g.parent)) ShowWindow(g.parent, SW_RESTORE);
        SetForegroundWindow(g.parent);
      }
      if (mode == 0 && result->finalJob) DestroyWindow(window);
      return 0;
    }
#ifdef _WIN32
    case WM_NOTIFY: {
      const NMHDR* header = reinterpret_cast<NMHDR*>(lParam);
      if (!header) break;
      if (header->idFrom == kIdStudies && header->code == NM_DBLCLK) {
        startRetrieve(0);
        return 0;
      }
      if ((header->idFrom == kIdStudies || header->idFrom == kIdSeries) &&
          header->code == NM_RCLICK) {
        const NMITEMACTIVATE* click = reinterpret_cast<const NMITEMACTIVATE*>(lParam);
        POINT pt{};
        GetCursorPos(&pt);
        if (header->idFrom == kIdStudies) {
          showStudiesContextMenu(pt.x, pt.y, click ? click->iItem : -1);
        } else {
          showSeriesContextMenu(pt.x, pt.y, click ? click->iItem : -1);
        }
        return 0;
      }
      if (header->idFrom == kIdStudies && header->code == LVN_COLUMNCLICK) {
        const NMLISTVIEW* click = reinterpret_cast<const NMLISTVIEW*>(lParam);
        if (click) sortStudyList(click->iSubItem, true);
        return 0;
      }
      if (header->idFrom == kIdStudies && header->code == LVN_ITEMCHANGED) {
        const NMLISTVIEW* change = reinterpret_cast<NMLISTVIEW*>(lParam);
        if ((change->uNewState & LVIS_SELECTED) && !(change->uOldState & LVIS_SELECTED)) {
          LVITEMW item{};
          item.mask = LVIF_PARAM;
          item.iItem = change->iItem;
          SendMessageW(g.studies, LVM_GETITEMW, 0, reinterpret_cast<LPARAM>(&item));
          const int studyIndex = static_cast<int>(item.lParam);
          // После сортировки ListView может заново выставить selection на
          // ту же строку — не сбрасываем список серий зря.
          if (studyIndex != g.seriesStudy) requestSeries(studyIndex);
        }
        return 0;
      }
      break;
    }
#endif
    case kMsgSeries: {
      std::unique_ptr<SeriesFindResult> result(reinterpret_cast<SeriesFindResult*>(lParam));
      if (!result || result->request != seriesRequest || result->studyIndex != g.seriesStudy) return 0;
      g.seriesFound = std::move(result->series);
      populateSeriesListFromCache();
      if (!g.busy && !result->error.empty()) setStatus(L"Серии: " + widenText(result->error));
      return 0;
    }
#ifdef _WIN32
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
      if (mmi) {
        mmi->ptMinTrackSize.x = 760;
        mmi->ptMinTrackSize.y = 480;
      }
      return 0;
    }
    case WM_SIZE: {
      if (wParam != SIZE_MINIMIZED) {
        layoutControls(LOWORD(lParam), HIWORD(lParam));
        InvalidateRect(window, &g.splitterRect, TRUE);
      }
      return 0;
    }
    case WM_SETCURSOR: {
      if (LOWORD(lParam) == HTCLIENT) {
        POINT pt{};
        GetCursorPos(&pt);
        ScreenToClient(window, &pt);
        if (PtInRect(&g.splitterRect, pt) || g.draggingSplitter) {
          SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
          return TRUE;
        }
      }
      break;
    }
    case WM_LBUTTONDOWN: {
      POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
      if (PtInRect(&g.splitterRect, pt)) {
        g.draggingSplitter = true;
        SetCapture(window);
        return 0;
      }
      break;
    }
    case WM_MOUSEMOVE: {
      if (g.draggingSplitter) {
        RECT cr{};
        GetClientRect(window, &cr);
        const int ch = cr.bottom - cr.top;
        const int listTop = 98;
        const int bottomH = 44;
        const int splitH = 8;
        const int availH = std::max(160, ch - bottomH - listTop - splitH);
        const int y = static_cast<short>(HIWORD(lParam));
        g.splitRatio = std::clamp(static_cast<double>(y - listTop) / static_cast<double>(availH),
                                  0.18, 0.85);
        layoutControls(cr.right - cr.left, ch);
        InvalidateRect(window, &g.splitterRect, TRUE);
        return 0;
      }
      break;
    }
    case WM_LBUTTONUP: {
      if (g.draggingSplitter) {
        g.draggingSplitter = false;
        ReleaseCapture();
        return 0;
      }
      break;
    }
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      HDC dc = BeginPaint(window, &ps);
      if (g.splitterRect.bottom > g.splitterRect.top) {
        HBRUSH bg = CreateSolidBrush(GetSysColor(COLOR_WINDOW));
        FillRect(dc, &g.splitterRect, bg);
        DeleteObject(bg);
        const int midY = (g.splitterRect.top + g.splitterRect.bottom) / 2;
        const int midX = (g.splitterRect.left + g.splitterRect.right) / 2;
        HBRUSH grip = CreateSolidBrush(RGB(150, 158, 170));
        RECT bar{midX - 24, midY - 1, midX + 24, midY + 2};
        FillRect(dc, &bar, grip);
        DeleteObject(grip);
      }
      EndPaint(window, &ps);
      return 0;
    }
    case WM_CLOSE:
      saveUiState();
      DestroyWindow(window);
      return 0;
    case WM_DESTROY:
      if (g.font) {
        DeleteObject(g.font);
        g.font = nullptr;
      }
      if (g.smallFont) {
        DeleteObject(g.smallFont);
        g.smallFont = nullptr;
      }
      if (g.window == window) g.window = nullptr;
      if (g.parent) SetForegroundWindow(g.parent);
      return 0;
#endif
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

#ifdef _WIN32
inline void open(HWND parent) {
  if (g.window && IsWindow(g.window)) {
    ShowWindow(g.window, SW_SHOW);
    SetForegroundWindow(g.window);
    return;
  }
  // Новое окно: сбрасываем залипший busy (ответ find/retrieve ушёл в мёртвый HWND).
  g.busy = false;
  loadNodes();
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    cls.lpszClassName = L"PetViewerPacsDialog";
    cls.hIcon = static_cast<HICON>(LoadImageW(cls.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                              LR_DEFAULTCOLOR));
    if (!cls.hIcon) cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    cls.hIconSm = static_cast<HICON>(LoadImageW(cls.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                LR_DEFAULTCOLOR));
    RegisterClassExW(&cls);
    registered = true;
  }
  g.parent = parent;
  g.loaded = true;
  RECT parentRect{};
  if (parent) GetWindowRect(parent, &parentRect);
  const int width = 970;
  const int height = 680;
  int x = parentRect.left + 60;
  int y = parentRect.top + 60;
  g.window = CreateWindowExW(0, L"PetViewerPacsDialog",
                             L"Поиск и загрузка исследований из PACS", WS_OVERLAPPEDWINDOW,
                             x, y, width, height, parent, nullptr, GetModuleHandleW(nullptr),
                             nullptr);
  if (!g.window) return;
  ShowWindow(g.window, SW_SHOW);
  SetForegroundWindow(g.window);
}

#endif
}  // namespace pacs_dialog
