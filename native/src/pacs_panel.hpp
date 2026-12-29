#pragma once
// Панель ПАКС в интерфейсе вьюера: список узлов, правка настроек как в RadiAnt
// (AE узла, хост, порт, свой calling AE), C-ECHO и отправка открытой серии по
// C-STORE. Сетевые вызовы уходят в фоновый поток — UI-поток не должен
// подвисать на TCP, как это уже было с загрузкой DICOM.
// Тела включаются в main.cpp после объявления AppState, поэтому здесь доступны
// g_state, widen/narrow и все состояния панелей.

#include "dicom_net.hpp"
#ifndef _WIN32
#include "pacs_state.hpp"
#endif

#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

inline std::atomic<int> g_pacsSent{0};
inline std::atomic<int> g_pacsTotal{0};
inline std::atomic<bool> g_pacsBusy{false};
inline std::mutex g_pacsMutex;
inline std::string g_pacsStatus;

inline std::string pacsStatus() {
  std::lock_guard<std::mutex> lock(g_pacsMutex);
  return g_pacsStatus;
}
inline void setPacsStatus(const std::string& text) {
  {
    std::lock_guard<std::mutex> lock(g_pacsMutex);
    g_pacsStatus = text;
  }
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

#ifdef _WIN32
inline std::wstring pacsNodesPath() {
  wchar_t module[32768] = {0};
  GetModuleFileNameW(nullptr, module, 32768);
  std::wstring folder(module);
  const std::size_t slash = folder.find_last_of(L"\\/");
  if (slash != std::wstring::npos) folder.resize(slash);
  return folder + L"\\pacs-nodes.txt";
}

inline bool pacsSaveNodes() {
  FILE* file = _wfopen(pacsNodesPath().c_str(), L"wb");
  if (!file) {
    setPacsStatus("не записать pacs-nodes.txt");
    return false;
  }
  std::string text = "local|" + narrow(g_pacsPanel.localAe) + "\n";
  for (const pet::PacsNode& node : g_pacsPanel.nodes) {
    text += node.aeTitle + "|" + node.host + "|" + std::to_string(node.port) + "\n";
  }
  std::fwrite(text.data(), 1, text.size(), file);
  std::fclose(file);
  setPacsStatus("сохранено: узлов " + std::to_string(g_pacsPanel.nodes.size()));
  return true;
}

inline void pacsLoadNodes() {
  PacsPanel& panel = g_pacsPanel;
  panel.nodes.clear();
  const std::wstring path = pacsNodesPath();
  std::string text;
  if (FILE* file = _wfopen(path.c_str(), L"rb")) {
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) text.append(buffer, got);
    std::fclose(file);
  }
  // Первая строка local|<AE> — свой calling AE; остальное отдаём общему парсеру.
  std::string nodesText;
  std::istringstream stream(text);
  std::string line;
  while (std::getline(stream, line)) {
    if (line.rfind("local|", 0) == 0) {
      panel.localAe = widen(line.substr(6));
      continue;
    }
    nodesText += line;
    nodesText += "\n";
  }
  pet::PacsDirectory directory;
  std::string error;
  if (!nodesText.empty() && pet::loadPacsDirectory(nodesText, directory, error)) {
    panel.nodes = directory.nodes;
    setPacsStatus("узлов: " + std::to_string(panel.nodes.size()));
  } else if (!text.empty()) {
    setPacsStatus("файл узлов: " + error);
  }
  if (panel.nodes.empty()) {
    panel.nodes.push_back(pet::PacsNode{"PETVIEWER_SCP", "127.0.0.1", 11112});
    if (text.empty()) setPacsStatus("файл узлов не найден, локальный SCP по умолчанию");
  }
  panel.selected = 0;
  panel.target = panel.nodes.size() > 1 ? 1 : 0;
}
#else
// И окно GTK, и панель используют прежний файл узлов Linux в XDG_CONFIG_HOME.
// При первом запуске импортируется pacs-nodes.txt (включая порт локального SCP).
inline std::uint16_t g_pacsLocalPort = 104;

inline bool pacsSaveNodes() {
  pvpacs::PacsUiState config;
  config.nodes = g_pacsPanel.nodes;
  config.localAe = linuxUtf8(g_pacsPanel.localAe);
  config.localPort = g_pacsLocalPort;
  if (!config.saveJson()) {
    setPacsStatus("Не удалось записать pacs_servers.json");
    return false;
  }
  setPacsStatus("Сохранено узлов: " + std::to_string(config.nodes.size()));
  return true;
}

inline void pacsLoadNodes() {
  pvpacs::PacsUiState config;
  try {
    // Пустой массив после удаления последнего узла — тоже сохранённая настройка.
    const auto text = config.readFile(config.configDir() / "pacs_servers.json");
    std::size_t pos = 0;
    if (!config.parseJson(text) &&
        !(pvpacs::js::findKey(text, "servers", pos) &&
          text.find_first_not_of(" \t\r\n[", pos) == text.find(']', pos) &&
          text.find(']', pos) != std::string::npos)) {
      config.loadConfig();
    }
    setPacsStatus("Узлов: " + std::to_string(config.nodes.size()));
  } catch (const std::filesystem::filesystem_error& error) {
    setPacsStatus(error.what());
  }
  g_pacsPanel.nodes = std::move(config.nodes);
  g_pacsPanel.localAe = linuxWide(config.localAe);
  g_pacsLocalPort = config.localPort;
  g_pacsPanel.selected = 0;
  g_pacsPanel.target = g_pacsPanel.nodes.size() > 1 ? 1 : 0;
}
#endif

inline void togglePacsPanel() {
  if (!g_pacsPanel.visible && g_pacsPanel.nodes.empty()) pacsLoadNodes();
  g_pacsPanel.visible = !g_pacsPanel.visible;
  g_pacsPanel.editing = false;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

inline void pacsBeginEdit(int index) {
  PacsPanel& panel = g_pacsPanel;
  panel.editing = true;
  panel.editIndex = index;
  panel.editField = 0;
  if (index >= 0 && index < static_cast<int>(panel.nodes.size())) {
    const pet::PacsNode& node = panel.nodes[static_cast<std::size_t>(index)];
    panel.editValues[0] = widen(node.aeTitle);
    panel.editValues[1] = widen(node.host);
    panel.editValues[2] = std::to_wstring(node.port);
    panel.editValues[3] = panel.localAe;
  } else {
    panel.editValues[0] = L"PACS";
    panel.editValues[1] = L"192.0.2.10";
    panel.editValues[2] = L"11112";
    panel.editValues[3] = panel.localAe;
  }
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// Сохранение формы: пустые поля не пропускаем, порт проверяем диапазоном.
inline bool pacsCommitEdit() {
  PacsPanel& panel = g_pacsPanel;
  if (!panel.editing) return false;
  const std::wstring ae = panel.editValues[0];
  const std::wstring host = panel.editValues[1];
  const std::wstring portText = panel.editValues[2];
  const std::wstring local = panel.editValues[3];
  if (ae.empty() || host.empty()) {
    setPacsStatus("AE и хост не могут быть пустыми");
    return false;
  }
  const long port = _wtoi(portText.c_str());
  if (port < 1 || port > 65535) {
    setPacsStatus("порт должен быть 1..65535");
    return false;
  }
  pet::PacsNode node;
  node.aeTitle = narrow(ae);
  node.host = narrow(host);
  node.port = static_cast<std::uint16_t>(port);
  const bool replacing = panel.editIndex >= 0 &&
                         panel.editIndex < static_cast<int>(panel.nodes.size());
  if (replacing) {
    const std::string previous = panel.nodes[static_cast<std::size_t>(panel.editIndex)].aeTitle;
    for (const pet::PacsNode& other : panel.nodes) {
      if (&other == &panel.nodes[static_cast<std::size_t>(panel.editIndex)]) continue;
      if (other.aeTitle == node.aeTitle) {
        setPacsStatus("такой AE уже есть");
        return false;
      }
    }
    panel.nodes[static_cast<std::size_t>(panel.editIndex)] = node;
    (void)previous;
  } else {
    for (const pet::PacsNode& other : panel.nodes) {
      if (other.aeTitle == node.aeTitle) {
        setPacsStatus("такой AE уже есть");
        return false;
      }
    }
    panel.nodes.push_back(node);
    panel.selected = static_cast<int>(panel.nodes.size()) - 1;
  }
  if (!local.empty()) panel.localAe = local;
  panel.editing = false;
  const bool saved = pacsSaveNodes();
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  return saved;
}

inline bool pacsDeleteNode() {
  PacsPanel& panel = g_pacsPanel;
  if (panel.editIndex < 0 || panel.editIndex >= static_cast<int>(panel.nodes.size())) return false;
  panel.nodes.erase(panel.nodes.begin() + panel.editIndex);
  panel.editing = false;
  panel.selected = std::clamp(panel.selected, 0,
                              std::max(static_cast<int>(panel.nodes.size()) - 1, 0));
  panel.target = panel.selected;
  const bool saved = pacsSaveNodes();
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  return saved;
}

inline void pacsPanelGeometry(int width, int height) {
  PacsPanel& panel = g_pacsPanel;
  const int top = kPanelHeight + 6;
  const int panelWidth = panel.editing ? kPacsPanelWidth + 60 : kPacsPanelWidth;
  const int left = std::max(2, width - panelWidth - 6);
  const int rows = std::min(static_cast<int>(panel.nodes.size()), 8);
  // Высота — по содержимому: пустые строки под восемь узлов больше не
  // растягивают панель и не наезжают кнопками на статус.
  int contentHeight = 0;
  if (panel.editing) {
    contentHeight = 34 + 4 * 44 + 10 + 30 + 40 + 40;
  } else {
    contentHeight = 34 + std::max(rows, 1) * kPacsRowHeight + 10 + 30 + 40 + 34;
  }
  const int panelHeight = std::min(contentHeight, std::max(height - top - 6, 120));
  panel.bounds = RECT{left, top, width - 6, top + panelHeight};
  const RECT& box = panel.bounds;
  for (int i = 0; i < 8; ++i) {
    panel.rows[i] = i < rows
        ? RECT{box.left + 10, box.top + 34 + i * kPacsRowHeight,
               box.right - 10, box.top + 34 + (i + 1) * kPacsRowHeight}
        : RECT{0, 0, 0, 0};
  }
  if (!panel.editing) {
    const int buttonsTop = box.top + 34 + std::max(rows, 1) * kPacsRowHeight + 6;
    const int buttonWidth = (box.right - box.left - 40) / 3;
    panel.echoRect = RECT{box.left + 10, buttonsTop, box.left + 10 + buttonWidth,
                          buttonsTop + 30};
    panel.sendRect = RECT{box.left + 15 + buttonWidth, buttonsTop,
                          box.left + 15 + 2 * buttonWidth, buttonsTop + 30};
    panel.addRect = RECT{box.left + 20 + 2 * buttonWidth, buttonsTop, box.right - 10,
                         buttonsTop + 30};
    panel.editRect = RECT{box.left + 10, buttonsTop + 36, box.right - 10, buttonsTop + 64};
  }
  panel.closeRect = RECT{box.right - 26, box.top + 4, box.right - 4, box.top + 26};
  for (int i = 0; i < 4; ++i) {
    panel.fieldRects[i] = RECT{box.left + 10, box.top + 34 + i * 44, box.right - 10,
                               box.top + 34 + i * 44 + 32};
  }
  const int formTop = box.top + 34 + 4 * 44 + 10;
  const int formWidth = (box.right - box.left - 30) / 2;
  panel.saveRect = RECT{box.left + 10, formTop, box.left + 10 + formWidth, formTop + 30};
  panel.cancelRect = RECT{box.right - 10 - formWidth, formTop, box.right - 10, formTop + 30};
  panel.deleteRect = RECT{box.left + 10, formTop + 38, box.right - 10, formTop + 66};
}

inline void drawPacsPanel(HDC dc, int width, int height) {
  if (!g_pacsPanel.visible) return;
  pacsPanelGeometry(width, height);
  const RECT& box = g_pacsPanel.bounds;
  ui_tokens::drawRoundedBox(dc, box, 8, ui_tokens::kSurfaceElevated,
                            ui_tokens::kBorderHairline, 1);

  SetTextColor(dc, ui_tokens::kTextPrimary);
  const std::wstring title = g_pacsPanel.editing ? L"ПАКС · настройка узла" : L"ПАКС · узлы";
  TextOutW(dc, box.left + 12, box.top + 10, title.c_str(), static_cast<int>(title.size()));
  ui_tokens::drawRoundedBox(dc, g_pacsPanel.closeRect, 5, ui_tokens::kSurfacePill,
                            ui_tokens::kBorderSubtle, 1);
  SetTextColor(dc, ui_tokens::kTextSecondary);
  RECT closeTr = g_pacsPanel.closeRect;
  DrawTextW(dc, L"×", -1, &closeTr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  const auto button = [&](const RECT& r, const wchar_t* text, COLORREF fillCol,
                          COLORREF borderCol = ui_tokens::kBorderHairline,
                          COLORREF fgCol = ui_tokens::kTextPrimary) {
    ui_tokens::drawRoundedBox(dc, r, 6, fillCol, borderCol, 1);
    SetTextColor(dc, fgCol);
    RECT centered{r.left, r.top, r.right, r.bottom};
    DrawTextW(dc, text, -1, &centered, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  };

  if (g_pacsPanel.editing) {
    const wchar_t* labels[4] = {L"AE узла", L"Хост / IP", L"Порт", L"Свой AE (calling)"};
    for (int i = 0; i < 4; ++i) {
      const RECT& field = g_pacsPanel.fieldRects[i];
      SetTextColor(dc, RGB(160, 174, 194));
      TextOutW(dc, field.left, field.top + 1, labels[i], static_cast<int>(wcslen(labels[i])));
      HBRUSH fill = CreateSolidBrush(i == g_pacsPanel.editField ? RGB(44, 72, 112)
                                                                : RGB(20, 24, 32));
      HGDIOBJ prev = SelectObject(dc, fill);
      HGDIOBJ prevPen = SelectObject(dc, CreatePen(PS_SOLID, 1,
                                                  i == g_pacsPanel.editField
                                                      ? RGB(96, 148, 240)
                                                      : RGB(70, 78, 92)));
      Rectangle(dc, field.left, field.top + 14, field.right, field.bottom);
      DeleteObject(SelectObject(dc, prevPen));
      SelectObject(dc, prev);
      DeleteObject(fill);
      SetTextColor(dc, RGB(235, 240, 250));
      std::wstring value = g_pacsPanel.editValues[i];
      if (i == g_pacsPanel.editField) value += L"|";
      TextOutW(dc, field.left + 6, field.top + 20, value.c_str(),
               static_cast<int>(value.size()));
    }
    button(g_pacsPanel.saveRect, L"Сохранить", ui_tokens::kEmeraldFill, ui_tokens::kEmeraldRing, ui_tokens::kTintMeasure);
    button(g_pacsPanel.cancelRect, L"Отмена", ui_tokens::kSurfacePill, ui_tokens::kBorderHairline, ui_tokens::kTextSecondary);
    button(g_pacsPanel.deleteRect, L"Удалить узел", ui_tokens::kRoseFill, ui_tokens::kRoseRing, ui_tokens::kTintModules);
    return;
  }

  for (std::size_t i = 0; i < g_pacsPanel.nodes.size() && i < 8; ++i) {
    const RECT& row = g_pacsPanel.rows[i];
    const bool selected = static_cast<int>(i) == g_pacsPanel.selected;
    const bool target = static_cast<int>(i) == g_pacsPanel.target;
    if (selected || target) {
      HBRUSH fill = CreateSolidBrush(target ? RGB(44, 96, 76) : RGB(44, 72, 112));
      HGDIOBJ prev = SelectObject(dc, fill);
      HGDIOBJ prevPen = SelectObject(dc, GetStockObject(NULL_PEN));
      Rectangle(dc, row.left, row.top, row.right, row.bottom);
      SelectObject(dc, prevPen);
      SelectObject(dc, prev);
      DeleteObject(fill);
    }
    const pet::PacsNode& node = g_pacsPanel.nodes[i];
    std::wstring label = widen(node.aeTitle) + L"  " + widen(node.host) + L":" +
                         std::to_wstring(node.port);
    if (target) label += L"  <-";
    SetTextColor(dc, RGB(210, 218, 232));
    TextOutW(dc, row.left + 6, row.top + 7, label.c_str(), static_cast<int>(label.size()));
  }
  button(g_pacsPanel.echoRect, L"Проверить", ui_tokens::kAccentActiveFill, ui_tokens::kAccent, ui_tokens::kAccentBright);
  button(g_pacsPanel.sendRect, L"Отправить", ui_tokens::kAccentActiveFill, ui_tokens::kAccent, ui_tokens::kAccentBright);
  button(g_pacsPanel.addRect, L"+ Узел", ui_tokens::kEmeraldFill, ui_tokens::kEmeraldRing, ui_tokens::kTintMeasure);
  button(g_pacsPanel.editRect, L"Изменить", ui_tokens::kSurfacePill, ui_tokens::kBorderHairline, ui_tokens::kTextPrimary);
  std::wstring status = widen(pacsStatus());
  if (g_pacsBusy.load()) {
    status += L"  " + std::to_wstring(g_pacsSent.load()) + L"/" +
              std::to_wstring(g_pacsTotal.load());
  }
  SetTextColor(dc, RGB(176, 190, 210));
  RECT statusRect{box.left + 10, box.bottom - 32, box.right - 10, box.bottom - 4};
  DrawTextW(dc, status.c_str(), -1, &statusRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

inline void pacsEchoAsync(int index) {
  if (g_pacsBusy.load() || index < 0 || index >= static_cast<int>(g_pacsPanel.nodes.size())) return;
  const pet::PacsNode node = g_pacsPanel.nodes[static_cast<std::size_t>(index)];
  const std::string local = narrow(g_pacsPanel.localAe);
  g_pacsBusy.store(true);
  setPacsStatus("C-ECHO " + node.aeTitle + " ...");
  std::thread([node, local]() {
    std::string error;
    const bool ok = pet::PacsClient(local).echo(node, error);
    setPacsStatus(ok ? "C-ECHO ok: " + node.aeTitle : "C-ECHO: " + error);
    g_pacsBusy.store(false);
  }).detach();
}

inline void pacsSendAsync() {
  if (g_pacsBusy.load()) return;
  const int index = g_pacsPanel.target >= 0 ? g_pacsPanel.target : g_pacsPanel.selected;
  if (index < 0 || index >= static_cast<int>(g_pacsPanel.nodes.size())) return;
  const pet::PacsNode node = g_pacsPanel.nodes[static_cast<std::size_t>(index)];
  const std::string local = narrow(g_pacsPanel.localAe);
  std::vector<std::filesystem::path> files;
  for (const pet::DicomSlice& slice : g_state.series.slices) {
    files.push_back(std::filesystem::u8path(slice.path));
  }
  if (files.empty()) {
    setPacsStatus("нет открытой серии");
    return;
  }
  g_pacsBusy.store(true);
  g_pacsSent.store(0);
  g_pacsTotal.store(static_cast<int>(files.size()));
  setPacsStatus("C-STORE " + node.aeTitle + " ...");
  std::thread([node, local, files]() {
    int sent = 0;
    std::string lastError;
    pet::PacsClient client(local);
    for (const auto& file : files) {
      std::string error;
      if (client.store(node, file, error)) {
        ++sent;
      } else {
        lastError = error;
      }
      g_pacsSent.store(sent);
      if (sent % 8 == 0) setPacsStatus("C-STORE " + node.aeTitle + " ...");
    }
    setPacsStatus(lastError.empty()
                      ? "отправлено " + std::to_string(sent) + "/" + std::to_string(files.size())
                      : "ошибка: " + lastError + " (" + std::to_string(sent) + "/" +
                            std::to_string(files.size()) + ")");
    g_pacsBusy.store(false);
  }).detach();
}

// Ввод в форму: печатные символы, backspace, Enter — сохранить, Esc — отмена.
inline bool pacsPanelChar(wchar_t character) {
  if (!g_pacsPanel.visible || !g_pacsPanel.editing) return false;
  if (character == L'\r') {
    pacsCommitEdit();
    return true;
  }
  if (character == L'\x1b') {
    g_pacsPanel.editing = false;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (character == L'\b') {
    std::wstring& value = g_pacsPanel.editValues[g_pacsPanel.editField];
    if (!value.empty()) value.pop_back();
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (character == L'\t') {
    g_pacsPanel.editField = (g_pacsPanel.editField + 1) % 4;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (character < 32) return true;
  std::wstring& value = g_pacsPanel.editValues[g_pacsPanel.editField];
  if ((g_pacsPanel.editField == 2 && character >= L'0' && character <= L'9') ||
      (g_pacsPanel.editField != 2 && value.size() < 64)) {
    value.push_back(character);
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
  }
  return true;
}

inline bool pacsPanelClick(int x, int y, bool right = false) {
  if (!g_pacsPanel.visible) return false;
  RECT client{};
  GetClientRect(g_state.window, &client);
  pacsPanelGeometry(client.right - client.left, client.bottom - client.top);
  POINT point{x, y};
  if (PtInRect(&g_pacsPanel.bounds, point) == FALSE) return false;
  if (!right && PtInRect(&g_pacsPanel.closeRect, point) != FALSE) {
    togglePacsPanel();
    return true;
  }
  if (g_pacsPanel.editing) {
    for (int i = 0; i < 4; ++i) {
      if (PtInRect(&g_pacsPanel.fieldRects[i], point) != FALSE) {
        g_pacsPanel.editField = i;
        g_state.sliceDirty = true;
        InvalidateRect(g_state.window, nullptr, FALSE);
        return true;
      }
    }
    if (!right && PtInRect(&g_pacsPanel.saveRect, point) != FALSE) {
      pacsCommitEdit();
      return true;
    }
    if (!right && PtInRect(&g_pacsPanel.cancelRect, point) != FALSE) {
      g_pacsPanel.editing = false;
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
      return true;
    }
    if (!right && PtInRect(&g_pacsPanel.deleteRect, point) != FALSE) {
      pacsDeleteNode();
      return true;
    }
    return true;
  }
  if (!right && PtInRect(&g_pacsPanel.echoRect, point) != FALSE) {
    pacsEchoAsync(g_pacsPanel.selected);
    return true;
  }
  if (!right && PtInRect(&g_pacsPanel.sendRect, point) != FALSE) {
    pacsSendAsync();
    return true;
  }
  if (!right && PtInRect(&g_pacsPanel.addRect, point) != FALSE) {
    pacsBeginEdit(-1);
    return true;
  }
  if (!right && PtInRect(&g_pacsPanel.editRect, point) != FALSE) {
    pacsBeginEdit(g_pacsPanel.selected);
    return true;
  }
  for (std::size_t i = 0; i < g_pacsPanel.nodes.size() && i < 8; ++i) {
    if (PtInRect(&g_pacsPanel.rows[i], point) == FALSE) continue;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (right || shift) g_pacsPanel.target = static_cast<int>(i);
    else g_pacsPanel.selected = static_cast<int>(i);
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  return true;
}
