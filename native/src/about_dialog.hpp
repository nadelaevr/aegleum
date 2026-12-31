// about_dialog.hpp — extracted from native/src/main.cpp (Sprint Phase 2 modular refactor).
// Application icon and the About dialog.
//
// Included verbatim, in the original order, from native/src/main.cpp. It relies on the
// declarations that precede the #include there (same translation unit), so it is not a
// standalone header. Keep the include position unchanged.
#pragma once

// Иконка приложения Aegleum: на Windows из встроенного ресурса ICO (ID 1),
// на Linux из встроенного 128x128 PNG.
#ifndef _WIN32
GdkPixbuf* createAppIcon(int size) {
  GdkPixbufLoader* loader = gdk_pixbuf_loader_new_with_type("png", nullptr);
  if (!loader) return nullptr;
  GdkPixbuf* result = nullptr;
  if (gdk_pixbuf_loader_write(loader, kAegleumIconPng128, kAegleumIconPng128Size, nullptr) &&
      gdk_pixbuf_loader_close(loader, nullptr)) {
    if (GdkPixbuf* loaded = gdk_pixbuf_loader_get_pixbuf(loader)) {
      if (size > 0 && (gdk_pixbuf_get_width(loaded) != size || gdk_pixbuf_get_height(loaded) != size)) {
        result = gdk_pixbuf_scale_simple(loaded, size, size, GDK_INTERP_BILINEAR);
      } else {
        result = static_cast<GdkPixbuf*>(g_object_ref(loaded));
      }
    }
  }
  g_object_unref(loader);
  return result;
}
#else
HICON createAppIcon(int size) {
  return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                       size, size, LR_DEFAULTCOLOR));
}
#endif


// ---------------------------------------------------------------------------
// Тихая проверка обновлений (GitHub Releases). Любая ошибка — молча, без окон.
// ---------------------------------------------------------------------------
#include "update_check.hpp"
#ifdef _WIN32
#include <winhttp.h>
#endif

inline constexpr const char* kAegleumVersion = "1.4.0";

enum class UpdateCheckStatus { NotChecked, Checking, Done, Failed };

struct UpdateCheckState {
  std::mutex mutex;
  UpdateCheckStatus status = UpdateCheckStatus::NotChecked;
  bool newer = false;
  std::string latestVersion;  // без "v"
  std::string htmlUrl;
  std::atomic<HWND> notifyWindow{nullptr};
  std::atomic<bool> started{false};
} g_updateCheck;

struct UpdateCheckSnapshot {
  UpdateCheckStatus status = UpdateCheckStatus::NotChecked;
  bool newer = false;
  std::string latestVersion;
  std::string htmlUrl;
};

UpdateCheckSnapshot updateCheckSnapshot() {
  std::lock_guard<std::mutex> lock(g_updateCheck.mutex);
  return {g_updateCheck.status, g_updateCheck.newer, g_updateCheck.latestVersion, g_updateCheck.htmlUrl};
}

bool updateAvailable() {
  std::lock_guard<std::mutex> lock(g_updateCheck.mutex);
  return g_updateCheck.newer;
}

// HTTPS GET последнего релиза. Пустая строка — любая ошибка (нет сети, файрвол, не 200).
std::string fetchLatestReleaseJson() {
  std::string body;
#ifdef _WIN32
  const std::wstring agent = L"Aegleum/" + std::wstring(kAegleumVersion, kAegleumVersion + std::strlen(kAegleumVersion));
  HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return {};
  WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
  HINTERNET connect = WinHttpConnect(session, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET request = nullptr;
  if (connect) {
    request = WinHttpOpenRequest(connect, L"GET", L"/repos/nadelaevr/aegleum/releases/latest", nullptr,
                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
  }
  bool ok = false;
  if (request) {
    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    ok = WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
         WinHttpReceiveResponse(request, nullptr);
  }
  if (ok) {
    DWORD status = 0;
    DWORD size = sizeof(status);
    ok = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) &&
         status == 200;
  }
  while (ok) {
    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request, &available)) { ok = false; break; }
    if (available == 0) break;
    std::string chunk(available, '\0');
    DWORD read = 0;
    if (!WinHttpReadData(request, chunk.data(), available, &read)) { ok = false; break; }
    body.append(chunk.data(), read);
    if (body.size() > 4u * 1024u * 1024u) { ok = false; break; }
  }
  if (request) WinHttpCloseHandle(request);
  if (connect) WinHttpCloseHandle(connect);
  WinHttpCloseHandle(session);
  if (!ok) return {};
#else
  const std::string command = std::string("curl -fsSL --max-time 5 -A \"Aegleum/") + kAegleumVersion +
                              "\" -H \"Accept: application/vnd.github+json\" " +
                              aegleum::update::kLatestReleaseApiUrl + " 2>/dev/null";
  FILE* pipe = popen(command.c_str(), "r");
  if (!pipe) return {};
  char buffer[4096];
  while (std::size_t n = std::fread(buffer, 1, sizeof(buffer), pipe)) {
    body.append(buffer, n);
    if (body.size() > 4u * 1024u * 1024u) break;
  }
  const int rc = pclose(pipe);
  if (rc != 0 || body.empty()) return {};
#endif
  return body;
}

void runUpdateCheckOnce() {
  {
    std::lock_guard<std::mutex> lock(g_updateCheck.mutex);
    if (g_updateCheck.status == UpdateCheckStatus::Checking) return;
    g_updateCheck.status = UpdateCheckStatus::Checking;
  }
  const std::string json = fetchLatestReleaseJson();
  const aegleum::update::ReleaseInfo info = aegleum::update::parseGithubLatestReleaseJson(json);
  {
    std::lock_guard<std::mutex> lock(g_updateCheck.mutex);
    if (info.ok) {
      g_updateCheck.status = UpdateCheckStatus::Done;
      g_updateCheck.latestVersion = info.version;
      g_updateCheck.htmlUrl = info.htmlUrl;
      g_updateCheck.newer = aegleum::update::isNewerVersion(kAegleumVersion, info.version);
    } else {
      g_updateCheck.status = UpdateCheckStatus::Failed;
    }
  }
  if (HWND target = g_updateCheck.notifyWindow.load()) {
    PostMessageW(target, kMsgUpdateCheckDone, 0, 0);
  }
}

// Запускает проверку в фоне. Повторный вызов во время проверки ничего не делает.
void startUpdateCheck(HWND window, bool again) {
  g_updateCheck.notifyWindow.store(window);
  {
    std::lock_guard<std::mutex> lock(g_updateCheck.mutex);
    if (g_updateCheck.status == UpdateCheckStatus::Checking) return;
    if (!again && g_updateCheck.started.load()) return;
  }
  g_updateCheck.started.store(true);
  std::thread(runUpdateCheckOnce).detach();
}

std::wstring updateUtf8ToWide(const std::string& s) {
  std::wstring out;
  for (std::size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    char32_t cp = c;
    std::size_t len = 1;
    if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
    for (std::size_t k = 1; k < len && i + k < s.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    i += len;
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
      out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
    } else {
      out.push_back(static_cast<wchar_t>(cp));
    }
  }
  return out;
}

// Подпись кнопки «О приложении» в строке состояния: при обновлении добавляется уведомление.
std::wstring g_aboutButtonLabel;

void refreshAboutButtonLabel() {
  const UpdateCheckSnapshot snap = updateCheckSnapshot();
  for (int i = 0; i < kActionCount; ++i) {
    if (g_panelButtons[i].action != kActionAbout) continue;
    if (snap.newer) {
      g_aboutButtonLabel = L"О приложении (Aegleum 1.4.0) · Доступно обновление Aegleum v" +
                           updateUtf8ToWide(snap.latestVersion);
      g_panelButtons[i].label = g_aboutButtonLabel.c_str();
    } else {
      g_panelButtons[i].label = L"О приложении (Aegleum 1.4.0)";
    }
  }
}

// Вызывается в оконной процедуре главного окна по завершении фоновой проверки.
void onUpdateCheckDone(HWND window) {
  refreshAboutButtonLabel();
  g_state.panelSignature.clear();
  InvalidateRect(window, nullptr, FALSE);
}

// Окно «О приложении» (Aegleum 1.1.8), одинаково работает на Windows и Linux.
void showAboutDialog(HWND parent) {
#ifndef _WIN32
  GtkWidget* dlg = gtk_about_dialog_new();
  if (parent && GTK_IS_WINDOW(parent)) {
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(parent));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
  }
  gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(dlg), "Aegleum");
  gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(dlg), "1.4.0");
  gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(dlg),
      i18n::trU8("Native PET/CT & MRI DICOM Viewer\nМосква, 2026\n"
                "Только для исследовательских и учебных целей. Не является медицинским изделием "
                "и не предназначено для клинической диагностики.\n"
                "Лицензия: GNU GPL v3.0"));
  gtk_about_dialog_set_copyright(GTK_ABOUT_DIALOG(dlg),
      "\xc2\xa9 2026 Rostislav Nadelyaev");
  gtk_about_dialog_set_license_type(GTK_ABOUT_DIALOG(dlg), GTK_LICENSE_GPL_3_0);
  const gchar* authors[] = {"Rostislav Nadelyaev", nullptr};
  gtk_about_dialog_set_authors(GTK_ABOUT_DIALOG(dlg), authors);
  gtk_about_dialog_set_website(GTK_ABOUT_DIALOG(dlg), "https://github.com/nadelaevr/aegleum");
  gtk_about_dialog_set_website_label(GTK_ABOUT_DIALOG(dlg), "github.com/nadelaevr/aegleum");
  if (GdkPixbuf* logo = createAppIcon(96)) {
    gtk_about_dialog_set_logo(GTK_ABOUT_DIALOG(dlg), logo);
    g_object_unref(logo);
  }
  // Строка состояния обновлений: ссылка на новый релиз, «актуальная версия»
  // или кнопка ручной проверки. Обновляется таймером, пока окно открыто.
  struct GtkUpdateRow {
    GtkWidget* status = nullptr;
    GtkWidget* link = nullptr;
    GtkWidget* check = nullptr;
    std::string shownUrl;
    guint timer = 0;
  } row;
  {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    row.status = gtk_label_new("");
    row.link = gtk_link_button_new("https://github.com/nadelaevr/aegleum/releases");
    row.check = gtk_button_new_with_label(i18n::trU8("Проверить обновления"));
    gtk_box_pack_start(GTK_BOX(box), row.status, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row.link, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row.check, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), box, FALSE, FALSE, 4);
    gtk_widget_show_all(box);
    auto refresh = [](GtkUpdateRow* r) {
      const UpdateCheckSnapshot snap = updateCheckSnapshot();
      gtk_widget_set_visible(r->link, FALSE);
      gtk_widget_set_visible(r->check, FALSE);
      std::string text;
      if (snap.newer) {
        const std::string label = std::string(i18n::trU8("Доступна версия v")) +
                                  snap.latestVersion + i18n::trU8(" — скачать");
        gtk_button_set_label(GTK_BUTTON(r->link), label.c_str());
        if (r->shownUrl != snap.htmlUrl) {
          gtk_link_button_set_uri(GTK_LINK_BUTTON(r->link), snap.htmlUrl.c_str());
          r->shownUrl = snap.htmlUrl;
        }
        gtk_widget_set_visible(r->link, TRUE);
      } else if (snap.status == UpdateCheckStatus::Done) {
        text = i18n::trU8("Установлена актуальная версия");
      } else if (snap.status == UpdateCheckStatus::Checking) {
        text = i18n::trU8("Проверка обновлений…");
      } else {
        gtk_widget_set_visible(r->check, TRUE);
      }
      gtk_label_set_text(GTK_LABEL(r->status), text.c_str());
      gtk_widget_set_visible(r->status, !text.empty());
    };
    g_signal_connect_swapped(row.check, "clicked", G_CALLBACK(+[](GtkUpdateRow* r) {
      startUpdateCheck(g_state.window, true);
    }), &row);
    refresh(&row);
    row.timer = g_timeout_add(400, +[](gpointer data) -> gboolean {
      auto* r = static_cast<GtkUpdateRow*>(data);
      const UpdateCheckSnapshot snap = updateCheckSnapshot();
      const UpdateCheckStatus st = snap.status;
      static thread_local int lastKey = -1;
      const int key = static_cast<int>(st) * 2 + (snap.newer ? 1 : 0) + (i18n::isEnglish() ? 100 : 0);
      if (key != lastKey) {
        lastKey = key;
      }
      // Перерисовываем всегда: состояние маленькое, а смена языка на лету тоже должна отразиться.
      const UpdateCheckSnapshot s2 = snap;
      (void)s2;
      // refresh через сохранённый указатель
      gtk_widget_set_visible(r->link, FALSE);
      gtk_widget_set_visible(r->check, FALSE);
      std::string text;
      if (s2.newer) {
        const std::string label = std::string(i18n::trU8("Доступна версия v")) +
                                  s2.latestVersion + i18n::trU8(" — скачать");
        gtk_button_set_label(GTK_BUTTON(r->link), label.c_str());
        if (r->shownUrl != s2.htmlUrl) {
          gtk_link_button_set_uri(GTK_LINK_BUTTON(r->link), s2.htmlUrl.c_str());
          r->shownUrl = s2.htmlUrl;
        }
        gtk_widget_set_visible(r->link, TRUE);
      } else if (s2.status == UpdateCheckStatus::Done) {
        text = i18n::trU8("Установлена актуальная версия");
      } else if (s2.status == UpdateCheckStatus::Checking) {
        text = i18n::trU8("Проверка обновлений…");
      } else {
        gtk_widget_set_visible(r->check, TRUE);
      }
      gtk_label_set_text(GTK_LABEL(r->status), text.c_str());
      gtk_widget_set_visible(r->status, !text.empty());
      return G_SOURCE_CONTINUE;
    }, &row);
  }
  gtk_dialog_run(GTK_DIALOG(dlg));
  if (row.timer) g_source_remove(row.timer);
  gtk_widget_destroy(dlg);
#else
  constexpr int kAboutGitHubId = 1001;
  constexpr int kAboutCloseId = 1002;
  constexpr int kAboutUpdateLinkId = 1003;
  constexpr int kAboutUpdateCheckId = 1004;
  constexpr UINT_PTR kAboutUpdateTimer = 41;
  struct AboutState {
    bool done = false;
    HWND updateStatus = nullptr;
    HWND updateLink = nullptr;
    HWND updateCheck = nullptr;
    std::wstring updateUrl;
    int updateShownKey = -1;
    HFONT titleFont = nullptr;
    HFONT bodyFont = nullptr;
    HFONT smallFont = nullptr;
    HICON icon = nullptr;
  } st{};

  static bool registered = false;
  auto proc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
    auto* s = reinterpret_cast<AboutState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    if (msg == WM_COMMAND && s) {
      const int id = LOWORD(wp);
      if (id == kAboutUpdateLinkId && HIWORD(wp) == STN_CLICKED) {
        if (!s->updateUrl.empty()) {
          ShellExecuteW(hwnd, L"open", s->updateUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return 0;
      }
      if (id == kAboutUpdateCheckId) {
        startUpdateCheck(g_state.window, true);
        s->updateShownKey = -1;
        return 0;
      }
      if (id == kAboutGitHubId) {
        ShellExecuteW(hwnd, L"open", L"https://github.com/nadelaevr/aegleum",
                      nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
      }
      if (id == kAboutCloseId || id == IDOK || id == IDCANCEL) {
        s->done = true;
        DestroyWindow(hwnd);
        return 0;
      }
    }
    if (msg == WM_CTLCOLORSTATIC && s && reinterpret_cast<HWND>(lp) == s->updateLink) {
      HDC dc = reinterpret_cast<HDC>(wp);
      SetTextColor(dc, RGB(0, 102, 204));
      SetBkMode(dc, TRANSPARENT);
      return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    if (msg == WM_SETCURSOR && s && reinterpret_cast<HWND>(wp) == s->updateLink) {
      SetCursor(LoadCursorW(nullptr, IDC_HAND));
      return TRUE;
    }
    if (msg == WM_TIMER && s && wp == kAboutUpdateTimer) {
      const UpdateCheckSnapshot snap = updateCheckSnapshot();
      const int key = static_cast<int>(snap.status) * 2 + (snap.newer ? 1 : 0) + (i18n::isEnglish() ? 100 : 0);
      if (key != s->updateShownKey) {
        s->updateShownKey = key;
        std::wstring status;
        bool showLink = false;
        bool showCheck = false;
        if (snap.newer) {
          status = std::wstring(i18n::trW(L"Доступна версия v")) + updateUtf8ToWide(snap.latestVersion) +
                   i18n::trW(L" — скачать");
          s->updateUrl = updateUtf8ToWide(snap.htmlUrl);
          showLink = true;
        } else if (snap.status == UpdateCheckStatus::Done) {
          status = i18n::trW(L"Установлена актуальная версия");
        } else if (snap.status == UpdateCheckStatus::Checking) {
          status = i18n::trW(L"Проверка обновлений…");
        } else {
          showCheck = true;
        }
        if (showLink) {
          SetWindowTextW(s->updateLink, status.c_str());
        } else {
          SetWindowTextW(s->updateStatus, status.c_str());
        }
        ShowWindow(s->updateLink, showLink ? SW_SHOW : SW_HIDE);
        ShowWindow(s->updateStatus, (!showLink && !status.empty()) ? SW_SHOW : SW_HIDE);
        ShowWindow(s->updateCheck, showCheck ? SW_SHOW : SW_HIDE);
      }
      return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && s) {
      s->done = true;
      DestroyWindow(hwnd);
      return 0;
    }
    if (msg == WM_CLOSE && s) {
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
    wc.hIcon = createAppIcon(GetSystemMetrics(SM_CXICON));
    wc.hIconSm = createAppIcon(GetSystemMetrics(SM_CXSMICON));
    wc.lpszClassName = L"AegleumAboutDialog";
    RegisterClassExW(&wc);
    registered = true;
  }

  const int w = 480, h = 372;
  int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
  RECT pr{};
  if (parent && GetWindowRect(parent, &pr)) {
    x = pr.left + ((pr.right - pr.left) - w) / 2;
    y = pr.top + ((pr.bottom - pr.top) - h) / 2;
  }

  HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"AegleumAboutDialog",
                             L"О приложении — Aegleum",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                             x, y, w, h, parent, nullptr, inst, &st);
  if (!dlg) return;

  st.titleFont = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  st.bodyFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  st.smallFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  st.icon = createAppIcon(64);

  auto addStatic = [&](const wchar_t* text, int lx, int ly, int lw, int lh, HFONT font) {
    HWND ctrl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                                lx, ly, lw, lh, dlg, nullptr, inst, nullptr);
    if (ctrl && font) SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
  };

  if (st.icon) {
    HWND ic = CreateWindowExW(0, L"STATIC", nullptr, WS_CHILD | WS_VISIBLE | SS_ICON | SS_REALSIZEIMAGE,
                              22, 22, 64, 64, dlg, nullptr, inst, nullptr);
    if (ic) SendMessageW(ic, STM_SETICON, reinterpret_cast<WPARAM>(st.icon), 0);
  }
  addStatic(L"Aegleum 1.4.0", 104, 22, 350, 28, st.titleFont);
  addStatic(L"Native PET/CT & MRI DICOM Viewer", 104, 52, 350, 20, st.bodyFont);
  addStatic(L"Разработчик: Rostislav Nadelyaev", 104, 82, 350, 20, st.bodyFont);
  addStatic(L"Москва, 2026", 104, 104, 350, 20, st.bodyFont);
  addStatic(L"https://github.com/nadelaevr/aegleum", 104, 128, 350, 20, st.smallFont);
  addStatic(L"\u00A9 2026 Rostislav Nadelyaev \u00B7 Лицензия: GNU GPL v3.0",
            22, 158, 436, 20, st.smallFont);
  addStatic(L"Только для исследовательских и учебных целей. Не является медицинским изделием "
            L"и не предназначено для клинической диагностики.",
            22, 180, 436, 48, st.smallFont);

  HWND btnGh = CreateWindowExW(0, L"BUTTON", L"Открыть GitHub",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                               22, 278, 160, 30, dlg,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAboutGitHubId)),
                               inst, nullptr);
  HWND btnOk = CreateWindowExW(0, L"BUTTON", L"Закрыть",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                               348, 278, 104, 30, dlg,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAboutCloseId)),
                               inst, nullptr);
  // Строка обновлений между описанием и кнопками.
  st.updateStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT,
                                    22, 240, 280, 22, dlg, nullptr, inst, nullptr);
  st.updateLink = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT | SS_NOTIFY,
                                  22, 240, 300, 22, dlg,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAboutUpdateLinkId)),
                                  inst, nullptr);
  st.updateCheck = CreateWindowExW(0, L"BUTTON", L"Проверить обновления",
                                   WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                                   22, 236, 190, 28, dlg,
                                   reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAboutUpdateCheckId)),
                                   inst, nullptr);
  HFONT linkFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, TRUE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  if (st.updateStatus) SendMessageW(st.updateStatus, WM_SETFONT, reinterpret_cast<WPARAM>(st.bodyFont), TRUE);
  if (st.updateLink && linkFont) SendMessageW(st.updateLink, WM_SETFONT, reinterpret_cast<WPARAM>(linkFont), TRUE);
  if (st.updateCheck) SendMessageW(st.updateCheck, WM_SETFONT, reinterpret_cast<WPARAM>(st.bodyFont), TRUE);
  SetTimer(dlg, kAboutUpdateTimer, 300, nullptr);
  SendMessageW(dlg, WM_TIMER, kAboutUpdateTimer, 0);

  if (btnGh) SendMessageW(btnGh, WM_SETFONT, reinterpret_cast<WPARAM>(st.bodyFont), TRUE);
  if (btnOk) SendMessageW(btnOk, WM_SETFONT, reinterpret_cast<WPARAM>(st.bodyFont), TRUE);

  if (parent) EnableWindow(parent, FALSE);
  ShowWindow(dlg, SW_SHOW);
  UpdateWindow(dlg);

  MSG msg{};
  while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(dlg, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (parent) {
    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
  }
  if (st.titleFont) DeleteObject(st.titleFont);
  if (st.bodyFont) DeleteObject(st.bodyFont);
  if (st.smallFont) DeleteObject(st.smallFont);
  if (linkFont) DeleteObject(linkFont);
  if (st.icon) DestroyIcon(st.icon);
#endif
}
