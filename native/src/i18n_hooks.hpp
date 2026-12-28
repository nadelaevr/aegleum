#pragma once
// Перехват вывода текста Win32 / Linux-шима: все подписи проходят через i18n::trW.
// Подключается в native/src/main.cpp после системных заголовков и шимов Linux.

#include "i18n.hpp"

#ifdef _WIN32
using UINT_PTR_T = UINT_PTR;
#else
using UINT_PTR_T = UINT;
#endif

namespace i18n_hooks {

inline int DrawTextW_(HDC dc, const wchar_t* text, int count, RECT* rect, UINT flags) {
  if (text && i18n::isEnglish()) {
    const wchar_t* translated = i18n::trW(text, count);
    if (translated != text) {
      // Длина переведённой строки другая — пусть API считает её сам.
      return ::DrawTextW(dc, translated, -1, rect, flags);
    }
  }
  return ::DrawTextW(dc, text, count, rect, flags);
}

inline BOOL TextOutW_(HDC dc, int x, int y, const wchar_t* text, int count) {
  if (text && i18n::isEnglish()) {
    const wchar_t* translated = i18n::trW(text, count);
    if (translated != text) return ::TextOutW(dc, x, y, translated, static_cast<int>(std::wcslen(translated)));
  }
  return ::TextOutW(dc, x, y, text, count);
}

inline BOOL GetTextExtentPoint32W_(HDC dc, const wchar_t* text, int count, SIZE* size) {
  if (text && i18n::isEnglish()) {
    const wchar_t* translated = i18n::trW(text, count);
    if (translated != text) {
      return ::GetTextExtentPoint32W(dc, translated, static_cast<int>(std::wcslen(translated)), size);
    }
  }
  return ::GetTextExtentPoint32W(dc, text, count, size);
}

inline int MessageBoxW_(HWND owner, const wchar_t* text, const wchar_t* title, UINT flags) {
  const wchar_t* t = i18n::trW(text);
  const std::wstring textCopy = t ? t : L"";
  const wchar_t* c = i18n::trW(title);
  return ::MessageBoxW(owner, text ? textCopy.c_str() : nullptr, c, flags);
}

inline BOOL SetWindowTextW_(HWND hwnd, const wchar_t* text) {
  return ::SetWindowTextW(hwnd, i18n::trW(text));
}

inline HWND CreateWindowExW_(DWORD exStyle, const wchar_t* cls, const wchar_t* title, DWORD style,
                             int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst,
                             void* param) {
  return ::CreateWindowExW(exStyle, cls, i18n::trW(title), style, x, y, w, h, parent, menu, inst, param);
}

inline BOOL AppendMenuW_(HMENU menu, UINT flags, UINT_PTR_T id, const wchar_t* text) {
  if ((flags & MF_SEPARATOR) || !text) ::AppendMenuW(menu, flags, id, text);
  else ::AppendMenuW(menu, flags, id, i18n::trW(text));
  return TRUE;
}

inline BOOL GetOpenFileNameW_(OPENFILENAMEW* info) {
  if (!info) return ::GetOpenFileNameW(info);
  OPENFILENAMEW copy = *info;
  copy.lpstrTitle = i18n::trW(info->lpstrTitle);
  const std::wstring title = copy.lpstrTitle ? copy.lpstrTitle : L"";
  copy.lpstrTitle = info->lpstrTitle ? title.c_str() : nullptr;
  copy.lpstrFilter = i18n::trFilterW(info->lpstrFilter);
  return ::GetOpenFileNameW(&copy);
}

inline BOOL GetSaveFileNameW_(OPENFILENAMEW* info) {
  if (!info) return ::GetSaveFileNameW(info);
  OPENFILENAMEW copy = *info;
  copy.lpstrTitle = i18n::trW(info->lpstrTitle);
  const std::wstring title = copy.lpstrTitle ? copy.lpstrTitle : L"";
  copy.lpstrTitle = info->lpstrTitle ? title.c_str() : nullptr;
  copy.lpstrFilter = i18n::trFilterW(info->lpstrFilter);
  return ::GetSaveFileNameW(&copy);
}

#ifdef _WIN32
inline LPITEMIDLIST SHBrowseForFolderW_(BROWSEINFOW* info) {
  if (!info) return ::SHBrowseForFolderW(info);
  BROWSEINFOW copy = *info;
  copy.lpszTitle = i18n::trW(info->lpszTitle);
  return ::SHBrowseForFolderW(&copy);
}

inline LRESULT SendMessageW_(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
  if (l && (msg == CB_ADDSTRING || msg == LB_ADDSTRING || msg == CB_INSERTSTRING || msg == LB_INSERTSTRING)) {
    wchar_t cls[32] = {0};
    GetClassNameW(hwnd, cls, 32);
    if (_wcsicmp(cls, L"ComboBox") == 0 || _wcsicmp(cls, L"ListBox") == 0) {
      return ::SendMessageW(hwnd, msg, w, reinterpret_cast<LPARAM>(i18n::trW(reinterpret_cast<const wchar_t*>(l))));
    }
  }
  if (l && msg == LVM_INSERTCOLUMNW) {
    auto* col = reinterpret_cast<LVCOLUMNW*>(l);
    if ((col->mask & LVCF_TEXT) && col->pszText) {
      LVCOLUMNW copy = *col;
      copy.pszText = const_cast<wchar_t*>(i18n::trW(col->pszText));
      return ::SendMessageW(hwnd, msg, w, reinterpret_cast<LPARAM>(&copy));
    }
  }
  return ::SendMessageW(hwnd, msg, w, l);
}
#endif

// --- смена языка на лету: переподписать уже созданные окна и контролы ------

#ifdef _WIN32
inline std::wstring windowText(HWND hwnd) {
  const int n = GetWindowTextLengthW(hwnd);
  if (n <= 0) return {};
  std::wstring text(static_cast<std::size_t>(n) + 1, L'\0');
  const int got = GetWindowTextW(hwnd, text.data(), n + 1);
  text.resize(static_cast<std::size_t>(std::max(got, 0)));
  return text;
}

inline void retranslateWindowCaption(HWND hwnd) {
  const std::wstring text = windowText(hwnd);
  if (text.empty()) return;
  const std::string utf8 = i18n::detail::wideToUtf8(text.c_str(), -1);
  const std::string next = i18n::retranslate(utf8);
  if (next != utf8) {
    const std::wstring wide = i18n::detail::utf8ToWide(next);
    ::SetWindowTextW(hwnd, wide.c_str());
  }
}

inline BOOL CALLBACK retranslateChild(HWND child, LPARAM) {
  wchar_t cls[64] = {0};
  GetClassNameW(child, cls, 64);
  if (_wcsicmp(cls, L"Edit") == 0) return TRUE;  // пользовательский ввод не трогаем
  if (_wcsicmp(cls, WC_LISTVIEWW) == 0) {
    HWND header = ListView_GetHeader(child);
    const int cols = header ? Header_GetItemCount(header) : 0;
    for (int i = 0; i < cols; ++i) {
      wchar_t buf[256] = {0};
      LVCOLUMNW col{};
      col.mask = LVCF_TEXT;
      col.pszText = buf;
      col.cchTextMax = 255;
      if (!ListView_GetColumn(child, i, &col)) continue;
      const std::string utf8 = i18n::detail::wideToUtf8(buf, -1);
      const std::string next = i18n::retranslate(utf8);
      if (next == utf8) continue;
      std::wstring wide = i18n::detail::utf8ToWide(next);
      LVCOLUMNW set{};
      set.mask = LVCF_TEXT;
      set.pszText = wide.data();
      ListView_SetColumn(child, i, &set);
    }
    return TRUE;
  }
  if (_wcsicmp(cls, L"ComboBox") == 0) {
    const LRESULT count = ::SendMessageW(child, CB_GETCOUNT, 0, 0);
    const LRESULT sel = ::SendMessageW(child, CB_GETCURSEL, 0, 0);
    for (LRESULT i = 0; i < count; ++i) {
      const LRESULT len = ::SendMessageW(child, CB_GETLBTEXTLEN, static_cast<WPARAM>(i), 0);
      if (len <= 0) continue;
      std::wstring text(static_cast<std::size_t>(len) + 1, L'\0');
      ::SendMessageW(child, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(text.data()));
      text.resize(static_cast<std::size_t>(len));
      const std::string utf8 = i18n::detail::wideToUtf8(text.c_str(), -1);
      const std::string next = i18n::retranslate(utf8);
      if (next == utf8) continue;
      const std::wstring wide = i18n::detail::utf8ToWide(next);
      ::SendMessageW(child, CB_DELETESTRING, static_cast<WPARAM>(i), 0);
      ::SendMessageW(child, CB_INSERTSTRING, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(wide.c_str()));
    }
    if (sel != CB_ERR) ::SendMessageW(child, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);
    return TRUE;
  }
  retranslateWindowCaption(child);
  return TRUE;
}

inline BOOL CALLBACK retranslateTop(HWND hwnd, LPARAM) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid != GetCurrentProcessId()) return TRUE;
  retranslateWindowCaption(hwnd);
  EnumChildWindows(hwnd, retranslateChild, 0);
  return TRUE;
}

inline void retranslateAllWindows() { EnumWindows(retranslateTop, 0); }
#endif

}  // namespace i18n_hooks

#define DrawTextW i18n_hooks::DrawTextW_
#define TextOutW i18n_hooks::TextOutW_
#define GetTextExtentPoint32W i18n_hooks::GetTextExtentPoint32W_
#define SetWindowTextW i18n_hooks::SetWindowTextW_
#define CreateWindowExW i18n_hooks::CreateWindowExW_
#define AppendMenuW i18n_hooks::AppendMenuW_
#define GetOpenFileNameW i18n_hooks::GetOpenFileNameW_
#define GetSaveFileNameW i18n_hooks::GetSaveFileNameW_
#define MessageBoxW i18n_hooks::MessageBoxW_
#ifdef _WIN32
#define SHBrowseForFolderW i18n_hooks::SHBrowseForFolderW_
#define SendMessageW i18n_hooks::SendMessageW_
#endif

#ifndef _WIN32
// GTK-диалоги Linux (PACS и т.п.): подписи тоже переводятся при создании.
namespace i18n_hooks {
inline GtkWidget* gtk_label_new_(const char* text) { return ::gtk_label_new(i18n::trU8(text)); }
inline void gtk_label_set_text_(GtkLabel* l, const char* text) { ::gtk_label_set_text(l, i18n::trU8(text)); }
inline GtkWidget* gtk_button_new_with_label_(const char* text) { return ::gtk_button_new_with_label(i18n::trU8(text)); }
inline void gtk_button_set_label_(GtkButton* b, const char* text) { ::gtk_button_set_label(b, i18n::trU8(text)); }
inline void gtk_window_set_title_(GtkWindow* w, const char* text) { ::gtk_window_set_title(w, i18n::trU8(text)); }
inline void gtk_entry_set_placeholder_text_(GtkEntry* e, const char* text) { ::gtk_entry_set_placeholder_text(e, i18n::trU8(text)); }
inline void gtk_widget_set_tooltip_text_(GtkWidget* w, const char* text) { ::gtk_widget_set_tooltip_text(w, i18n::trU8(text)); }
inline GtkTreeViewColumn* gtk_tree_view_column_new_with_attributes_(const char* title, GtkCellRenderer* r, const gchar* attr, gint col, ...) {
  va_list ap;
  va_start(ap, col);
  // Сигнатура заканчивается NULL; у нас всегда одна пара attr/col.
  va_end(ap);
  return ::gtk_tree_view_column_new_with_attributes(i18n::trU8(title), r, attr, col, nullptr);
}
inline void gtk_combo_box_text_append_text_(GtkComboBoxText* c, const char* text) { ::gtk_combo_box_text_append_text(c, i18n::trU8(text)); }
inline void gtk_combo_box_text_append_(GtkComboBoxText* c, const char* id, const char* text) { ::gtk_combo_box_text_append(c, id, i18n::trU8(text)); }
inline GtkWidget* gtk_menu_item_new_with_label_(const char* text) { return ::gtk_menu_item_new_with_label(i18n::trU8(text)); }

// Смена языка на лету: обойти все виджеты открытых окон.
inline void retranslateGtkWidget(GtkWidget* w) {
  if (!w) return;
  auto fix = [](const char* text) -> std::string { return text ? i18n::retranslate(text) : std::string(); };
  if (GTK_IS_LABEL(w)) {
    const char* t = gtk_label_get_text(GTK_LABEL(w));
    const std::string n = fix(t);
    if (t && n != t) ::gtk_label_set_text(GTK_LABEL(w), n.c_str());
  } else if (GTK_IS_BUTTON(w) && !GTK_IS_COMBO_BOX(w)) {
    const char* t = gtk_button_get_label(GTK_BUTTON(w));
    const std::string n = fix(t);
    if (t && n != t) ::gtk_button_set_label(GTK_BUTTON(w), n.c_str());
  }
  if (GTK_IS_ENTRY(w)) {
    const char* t = gtk_entry_get_placeholder_text(GTK_ENTRY(w));
    const std::string n = fix(t);
    if (t && n != t) ::gtk_entry_set_placeholder_text(GTK_ENTRY(w), n.c_str());
  }
  if (GTK_IS_TREE_VIEW(w)) {
    GList* cols = gtk_tree_view_get_columns(GTK_TREE_VIEW(w));
    for (GList* it = cols; it; it = it->next) {
      auto* col = GTK_TREE_VIEW_COLUMN(it->data);
      const char* t = gtk_tree_view_column_get_title(col);
      const std::string n = fix(t);
      if (t && n != t) gtk_tree_view_column_set_title(col, n.c_str());
    }
    g_list_free(cols);
  }
  const char* tip = gtk_widget_get_tooltip_text(w);
  if (tip) {
    const std::string n = fix(tip);
    if (n != tip) ::gtk_widget_set_tooltip_text(w, n.c_str());
    g_free(const_cast<char*>(tip));
  }
  if (GTK_IS_CONTAINER(w)) {
    GList* kids = gtk_container_get_children(GTK_CONTAINER(w));
    for (GList* it = kids; it; it = it->next) retranslateGtkWidget(GTK_WIDGET(it->data));
    g_list_free(kids);
  }
}

inline void retranslateAllWindows() {
  GList* tops = gtk_window_list_toplevels();
  for (GList* it = tops; it; it = it->next) {
    auto* win = GTK_WINDOW(it->data);
    const char* t = gtk_window_get_title(win);
    if (t) {
      const std::string n = i18n::retranslate(t);
      if (n != t) ::gtk_window_set_title(win, n.c_str());
    }
    retranslateGtkWidget(GTK_WIDGET(win));
  }
  g_list_free(tops);
}
}  // namespace i18n_hooks

#define gtk_label_new i18n_hooks::gtk_label_new_
#define gtk_label_set_text i18n_hooks::gtk_label_set_text_
#define gtk_button_new_with_label i18n_hooks::gtk_button_new_with_label_
#define gtk_button_set_label i18n_hooks::gtk_button_set_label_
#define gtk_window_set_title i18n_hooks::gtk_window_set_title_
#define gtk_entry_set_placeholder_text i18n_hooks::gtk_entry_set_placeholder_text_
#define gtk_widget_set_tooltip_text i18n_hooks::gtk_widget_set_tooltip_text_
#define gtk_tree_view_column_new_with_attributes i18n_hooks::gtk_tree_view_column_new_with_attributes_
#define gtk_combo_box_text_append_text i18n_hooks::gtk_combo_box_text_append_text_
#define gtk_combo_box_text_append i18n_hooks::gtk_combo_box_text_append_
#define gtk_menu_item_new_with_label i18n_hooks::gtk_menu_item_new_with_label_
#endif
