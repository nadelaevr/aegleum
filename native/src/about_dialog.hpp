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

// Окно «О приложении» (Aegleum 1.1.8), одинаково работает на Windows и Linux.
void showAboutDialog(HWND parent) {
#ifndef _WIN32
  GtkWidget* dlg = gtk_about_dialog_new();
  if (parent && GTK_IS_WINDOW(parent)) {
    gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(parent));
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
  }
  gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(dlg), "Aegleum");
  gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(dlg), "1.3.3");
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
  gtk_dialog_run(GTK_DIALOG(dlg));
  gtk_widget_destroy(dlg);
#else
  constexpr int kAboutGitHubId = 1001;
  constexpr int kAboutCloseId = 1002;
  struct AboutState {
    bool done = false;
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

  const int w = 480, h = 340;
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
  addStatic(L"Aegleum 1.3.3", 104, 22, 350, 28, st.titleFont);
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
                               22, 246, 160, 30, dlg,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAboutGitHubId)),
                               inst, nullptr);
  HWND btnOk = CreateWindowExW(0, L"BUTTON", L"Закрыть",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                               348, 246, 104, 30, dlg,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAboutCloseId)),
                               inst, nullptr);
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
  if (st.icon) DestroyIcon(st.icon);
#endif
}
