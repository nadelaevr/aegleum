#pragma once

#include "platform.hpp"
#include "i18n.hpp"

constexpr int IDOK = 1, IDCANCEL = 2, IDYES = 6, IDNO = 7;
constexpr UINT MB_OK = 0, MB_YESNO = 1, MB_YESNOCANCEL = 2, MB_ICONINFORMATION = 4,
               MB_ICONWARNING = 8, MB_ICONERROR = 16, MB_ICONQUESTION = 32;
inline int MessageBoxW(HWND owner, const wchar_t* text, const wchar_t* title, UINT flags) {
  const auto type = flags & MB_ICONERROR ? GTK_MESSAGE_ERROR :
                    flags & MB_ICONWARNING ? GTK_MESSAGE_WARNING :
                    flags & MB_ICONQUESTION ? GTK_MESSAGE_QUESTION : GTK_MESSAGE_INFO;
  const bool choice = flags & (MB_YESNO | MB_YESNOCANCEL);
  auto* dialog = gtk_message_dialog_new(owner ? GTK_WINDOW(owner) : nullptr, GTK_DIALOG_MODAL,
      type, choice ? GTK_BUTTONS_NONE : GTK_BUTTONS_OK, "%s", linuxUtf8(text).c_str());
  gtk_window_set_title(GTK_WINDOW(dialog), linuxUtf8(title).c_str());
  if (choice) {
    if (flags & MB_YESNOCANCEL) gtk_dialog_add_button(GTK_DIALOG(dialog), i18n::trU8("Отмена"), IDCANCEL);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), i18n::trU8("Нет"), IDNO, i18n::trU8("Да"), IDYES, nullptr);
  }
  const int response = gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
  if (response == GTK_RESPONSE_OK) return IDOK;
  return response > 0 ? response : IDCANCEL;
}

constexpr UINT OFN_ALLOWMULTISELECT = 1, OFN_OVERWRITEPROMPT = 2, OFN_FILEMUSTEXIST = 4,
               OFN_PATHMUSTEXIST = 8, OFN_EXPLORER = 16, OFN_NOCHANGEDIR = 32;
struct OPENFILENAMEW {
  DWORD lStructSize, nMaxFile, Flags;
  HWND hwndOwner;
  wchar_t* lpstrFile;
  const wchar_t *lpstrFilter, *lpstrTitle, *lpstrDefExt;
  const wchar_t *lpstrInitialDir;
};

inline void linuxFilters(GtkFileChooser* chooser, const wchar_t* filter) {
  while (filter && *filter) {
    auto* item = gtk_file_filter_new();
    gtk_file_filter_set_name(item, i18n::trU8(linuxUtf8(filter).c_str()));
    filter += std::wcslen(filter) + 1;
    const auto patterns = linuxUtf8(filter);
    filter += std::wcslen(filter) + 1;
    gchar** parts = g_strsplit(patterns.c_str(), ";", -1);
    for (auto** p = parts; *p; ++p) {
      // GTK globs are case-sensitive; DICOM files often use .DCM or .IMA.
      std::string pattern;
      for (char c : std::string_view(*p)) {
        if (g_ascii_isalpha(c)) {
          pattern += '[';
          pattern += g_ascii_tolower(c);
          pattern += g_ascii_toupper(c);
          pattern += ']';
        } else pattern += c;
      }
      gtk_file_filter_add_pattern(item, pattern == "*.*" ? "*" : pattern.c_str());
    }
    g_strfreev(parts);
    gtk_file_chooser_add_filter(chooser, item);
  }
}

inline bool linuxChooseFile(OPENFILENAMEW* info, GtkFileChooserAction action) {
  const bool save = action == GTK_FILE_CHOOSER_ACTION_SAVE;
  const bool multi = info->Flags & OFN_ALLOWMULTISELECT;
  const auto title = info->lpstrTitle ? linuxUtf8(i18n::trW(info->lpstrTitle)) : save ? i18n::trU8("Сохранить") : i18n::trU8("Открыть");
  auto* dialog = gtk_file_chooser_dialog_new(title.c_str(),
      info->hwndOwner ? GTK_WINDOW(info->hwndOwner) : nullptr, action, i18n::trU8("Отмена"), GTK_RESPONSE_CANCEL,
      save ? i18n::trU8("Сохранить") : i18n::trU8("Открыть"), GTK_RESPONSE_ACCEPT, nullptr);
  auto* chooser = GTK_FILE_CHOOSER(dialog);
  gtk_file_chooser_set_select_multiple(chooser, multi);
  if (info->lpstrInitialDir && *info->lpstrInitialDir) {
    const auto initial = nativePath(info->lpstrInitialDir);
    std::error_code ec;
    if (std::filesystem::is_directory(initial, ec)) {
      GFile* file = g_file_new_for_path(initial.c_str());
      gtk_file_chooser_set_current_folder_file(chooser, file, nullptr);
      g_object_unref(file);
    }
  }
  linuxFilters(chooser, info->lpstrFilter);
  if (save && *info->lpstrFile)
    gtk_file_chooser_set_current_name(chooser, nativePath(info->lpstrFile).filename().c_str());
  bool ok = false;
  while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
    auto* files = gtk_file_chooser_get_filenames(chooser);
    if (!files) continue;
    std::filesystem::path path(static_cast<const char*>(files->data));
    if (save && info->lpstrDefExt && !path.has_extension())
      path += "." + linuxUtf8(info->lpstrDefExt);
    // Multi-select uses a directory followed by NUL-separated basenames.
    std::wstring result = widePath(path);
    if (multi && files->next) {
      result = widePath(path.parent_path());
      for (auto* item = files; item; item = item->next) {
        result.push_back(0);
        result += widePath(std::filesystem::path(static_cast<char*>(item->data)).filename());
      }
    }
    g_slist_free_full(files, g_free);
    if (save && (info->Flags & OFN_OVERWRITEPROMPT) && g_file_test(path.c_str(), G_FILE_TEST_EXISTS) &&
        MessageBoxW(dialog, (L"Заменить файл?\n" + widePath(path)).c_str(), L"Сохранить",
                    MB_YESNO | MB_ICONWARNING) != IDYES) continue;
    if (multi) result.push_back(0);
    if (result.size() >= info->nMaxFile) {
      MessageBoxW(dialog, L"Слишком длинный путь или выбрано слишком много файлов.",
                  L"PET/CT Viewer", MB_ICONERROR);
      continue;
    }
    linuxCopyString(result, info->lpstrFile, info->nMaxFile);
    ok = true;
    break;
  }
  gtk_widget_destroy(dialog);
  return ok;
}
inline bool GetOpenFileNameW(OPENFILENAMEW* info) { return linuxChooseFile(info, GTK_FILE_CHOOSER_ACTION_OPEN); }
inline bool GetSaveFileNameW(OPENFILENAMEW* info) { return linuxChooseFile(info, GTK_FILE_CHOOSER_ACTION_SAVE); }

constexpr UINT BIF_RETURNONLYFSDIRS = 1, BIF_NEWDIALOGSTYLE = 2;
struct BROWSEINFOW { HWND hwndOwner; const wchar_t* lpszTitle; UINT ulFlags; const wchar_t* initialDir; };
using LPITEMIDLIST = std::wstring*;
inline LPITEMIDLIST SHBrowseForFolderW(const BROWSEINFOW* info) {
  wchar_t path[MAX_PATH]{};
  OPENFILENAMEW chooser{};
  chooser.hwndOwner = info->hwndOwner;
  chooser.lpstrFile = path;
  chooser.nMaxFile = MAX_PATH;
  chooser.lpstrTitle = info->lpszTitle;
  chooser.lpstrInitialDir = info->initialDir;
  return linuxChooseFile(&chooser, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER) ? new std::wstring(path) : nullptr;
}
inline bool SHGetPathFromIDListW(LPITEMIDLIST item, wchar_t* path) {
  return item && linuxCopyString(*item, path, MAX_PATH) < MAX_PATH;
}
inline void ILFree(LPITEMIDLIST item) { delete item; }
inline void CoTaskMemFree(LPITEMIDLIST item) { delete item; }

inline HINSTANCE ShellExecuteW(HWND, const wchar_t*, const wchar_t* target,
                               std::nullptr_t, std::nullptr_t, int) {
  const auto path = linuxUtf8(target);
  auto* file = g_file_new_for_commandline_arg(path.c_str());
  auto* uri = g_file_get_uri(file);
  const bool opened = g_app_info_launch_default_for_uri(uri, nullptr, nullptr);
  g_free(uri);
  g_object_unref(file);
  return opened ? reinterpret_cast<HINSTANCE>(33) : nullptr;
}

constexpr UINT MF_STRING = 0, MF_CHECKED = 1, MF_SEPARATOR = 2;
constexpr UINT TPM_RETURNCMD = 1, TPM_RIGHTBUTTON = 2, TPM_NONOTIFY = 4;
using HMENU = GtkWidget*;
inline HMENU CreatePopupMenu() { return GTK_WIDGET(g_object_ref_sink(gtk_menu_new())); }
inline void AppendMenuW(HMENU menu, UINT flags, UINT command, const wchar_t* text) {
  auto* item = flags & MF_SEPARATOR ? gtk_separator_menu_item_new() :
      gtk_menu_item_new_with_label(((flags & MF_CHECKED ? "✓ " : "") + linuxUtf8(text)).c_str());
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
  g_signal_connect(item, "activate", G_CALLBACK(+[](GtkWidget* item, gpointer id) {
    g_object_set_data(G_OBJECT(gtk_widget_get_parent(item)), "command", id);
  }), GUINT_TO_POINTER(command));
}
inline int TrackPopupMenu(HMENU menu, UINT, int x, int y, int, HWND owner, std::nullptr_t) {
  auto* loop = g_main_loop_new(nullptr, FALSE);
  g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(g_main_loop_quit), loop);
  gtk_widget_show_all(menu);
  GdkWindow* window = gtk_widget_get_window(owner);
  int left = 0, top = 0;
  gdk_window_get_origin(window, &left, &top);
  GdkRectangle rect{x - left, y - top, 1, 1};
  gtk_menu_popup_at_rect(GTK_MENU(menu), window, &rect, GDK_GRAVITY_SOUTH_WEST,
                         GDK_GRAVITY_NORTH_WEST, nullptr);
  if (gtk_widget_get_mapped(menu)) g_main_loop_run(loop);
  g_signal_handlers_disconnect_by_data(menu, loop);
  g_main_loop_unref(loop);
  return GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(menu), "command"));
}
inline void DestroyMenu(HMENU menu) {
  gtk_widget_destroy(menu);
  g_object_unref(menu);
}
