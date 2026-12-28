#pragma once
// Лёгкая локализация интерфейса Aegleum: EN / RU.
//
// Все строки интерфейса в коде остаются русскими (как были). При выводе
// (DrawTextW / TextOutW / подписи окон и контролов / меню / диалоги) они
// проходят через i18n::tr(), который в английском режиме подставляет перевод
// из таблицы core/include/i18n_strings.hpp. Русский режим ничего не меняет.
//
// Выбор языка хранится в ui-lang.txt рядом с остальными настройками
// (Windows: %LOCALAPPDATA%\pet-viewer, Linux: ~/.config/pet-viewer).
// Если файла нет, язык берётся из языка системы: русский → RU, иначе → EN.

#include "i18n_strings.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <clocale>
#endif

namespace i18n {

enum class UiLang { En, Ru };

namespace detail {

inline std::string wideToUtf8(const wchar_t* text, int count) {
  std::string out;
  if (!text) return out;
  for (int i = 0; count < 0 ? text[i] != 0 : i < count; ++i) {
    char32_t cp = static_cast<char32_t>(text[i]);
    if constexpr (sizeof(wchar_t) == 2) {
      if (cp >= 0xD800 && cp <= 0xDBFF && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
        cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<char32_t>(text[i + 1]) - 0xDC00);
        ++i;
      }
    }
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  return out;
}

inline std::wstring utf8ToWide(const std::string& text) {
  std::wstring out;
  std::size_t i = 0;
  while (i < text.size()) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    char32_t cp = c;
    int extra = 0;
    if (c >= 0xF0) { cp = c & 0x07; extra = 3; }
    else if (c >= 0xE0) { cp = c & 0x0F; extra = 2; }
    else if (c >= 0xC0) { cp = c & 0x1F; extra = 1; }
    ++i;
    for (int k = 0; k < extra && i < text.size(); ++k, ++i) {
      cp = (cp << 6) | (static_cast<unsigned char>(text[i]) & 0x3F);
    }
    if constexpr (sizeof(wchar_t) == 2) {
      if (cp >= 0x10000) {
        cp -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        continue;
      }
    }
    out.push_back(static_cast<wchar_t>(cp));
  }
  return out;
}

inline bool isLetter(char32_t cp) {
  if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z')) return true;
  if (cp >= 0x0400 && cp <= 0x052F) return true;  // кириллица
  return false;
}

inline char32_t decodeAt(const std::string& s, std::size_t i, std::size_t& len) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) { len = 1; return c; }
  if ((c >> 5) == 0x6 && i + 1 < s.size()) { len = 2; return ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); }
  if ((c >> 4) == 0xE && i + 2 < s.size()) {
    len = 3;
    return ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
  }
  if ((c >> 3) == 0x1E && i + 3 < s.size()) {
    len = 4;
    return ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
  }
  len = 1;
  return c;
}

inline char32_t decodeBefore(const std::string& s, std::size_t end) {
  if (end == 0) return 0;
  std::size_t i = end - 1;
  while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
  std::size_t len = 0;
  return decodeAt(s, i, len);
}

inline int cyrillicLetters(const std::string& s) {
  int n = 0;
  for (std::size_t i = 0; i < s.size();) {
    std::size_t len = 0;
    const char32_t cp = decodeAt(s, i, len);
    if (cp >= 0x0400 && cp <= 0x052F) ++n;
    i += len;
  }
  return n;
}

inline bool hasCyrillic(const std::string& s) { return cyrillicLetters(s) > 0; }

struct FormatPattern {
  std::vector<std::string> literals;  // literals.size() == specs.size() + 1
  std::vector<char> specs;            // тип спецификатора: d, f, s ...
  const char* en = nullptr;
  int cyr = 0;
};

struct Tables {
  std::unordered_map<std::string, const char*> ruToEn;
  std::unordered_map<std::string, const char*> enToRu;
  std::vector<std::pair<std::string, const char*>> fragments;     // ru → en, длинные первыми
  std::vector<std::pair<std::string, const char*>> fragmentsRev;  // en → ru
  std::vector<FormatPattern> formats;
  std::vector<FormatPattern> formatsRev;

  static void parseFormat(const std::string& text, std::vector<std::string>& literals,
                          std::vector<char>& specs) {
    std::string lit;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] != '%') { lit.push_back(text[i]); continue; }
      if (i + 1 < text.size() && text[i + 1] == '%') { lit.push_back('%'); ++i; continue; }
      std::size_t j = i + 1;
      while (j < text.size() && std::string("-+ #0123456789.").find(text[j]) != std::string::npos) ++j;
      if (j < text.size() && text[j] == 'l') ++j;
      if (j < text.size() && std::string("diufFeEgGxXsc").find(text[j]) != std::string::npos) {
        literals.push_back(lit);
        lit.clear();
        specs.push_back(text[j]);
        i = j;
      } else {
        lit.push_back('%');
      }
    }
    literals.push_back(lit);
  }

  Tables() {
    for (const TranslationEntry& e : kTranslations) {
      ruToEn.emplace(e.ru, e.en);
      // Обратный перевод: первый вариант выигрывает.
      enToRu.emplace(e.en, e.ru);
    }
    for (const TranslationEntry& e : kTranslations) {
      const std::string ru = e.ru;
      const std::string en = e.en;
      if (ru.find('%') != std::string::npos) {
        FormatPattern p;
        parseFormat(ru, p.literals, p.specs);
        if (!p.specs.empty()) {
          p.en = e.en;
          p.cyr = cyrillicLetters(ru);
          if (p.cyr >= 1) formats.push_back(p);
        }
        FormatPattern r;
        parseFormat(en, r.literals, r.specs);
        if (!r.specs.empty() && r.specs == p.specs) {
          r.en = e.ru;
          r.cyr = cyrillicLetters(ru);
          if (p.cyr >= 1) formatsRev.push_back(r);
        }
        continue;
      }
      const int cyr = cyrillicLetters(ru);
      if (cyr < 2) continue;
      // Совсем короткие куски («да», «нет») — только точное совпадение всей строки.
      std::string trimmed = ru;
      while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\n')) trimmed.erase(trimmed.begin());
      while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\n')) trimmed.pop_back();
      if (cyr <= 3 && trimmed.size() == ru.size() && cyr == static_cast<int>(0) + cyrillicLetters(trimmed) &&
          trimmed.find(' ') == std::string::npos && cyr < 3) {
        continue;
      }
      fragments.emplace_back(ru, e.en);
      if (en != ru && cyrillicLetters(en) == 0) fragmentsRev.emplace_back(en, e.ru);
    }
    const auto longer = [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); };
    std::sort(fragments.begin(), fragments.end(), longer);
    std::sort(fragmentsRev.begin(), fragmentsRev.end(), longer);
    const auto moreCyr = [](const FormatPattern& a, const FormatPattern& b) { return a.cyr > b.cyr; };
    std::sort(formats.begin(), formats.end(), moreCyr);
    std::sort(formatsRev.begin(), formatsRev.end(), moreCyr);
  }
};

inline const Tables& tables() {
  static const Tables t;
  return t;
}

inline bool boundaryBefore(const std::string& s, std::size_t pos, const std::string& key) {
  if (pos == 0) return true;
  std::size_t len = 0;
  const char32_t first = decodeAt(key, 0, len);
  if (!isLetter(first)) return true;
  return !isLetter(decodeBefore(s, pos));
}

inline bool boundaryAfter(const std::string& s, std::size_t end, const std::string& key) {
  if (end >= s.size()) return true;
  const char32_t last = decodeBefore(key, key.size());
  if (!isLetter(last)) return true;
  std::size_t len = 0;
  return !isLetter(decodeAt(s, end, len));
}

// Сопоставление строки с шаблоном формата: literals[0] spec literals[1] ...
inline bool matchFormat(const std::string& s, const FormatPattern& p, std::vector<std::string>& args) {
  args.clear();
  if (s.compare(0, p.literals[0].size(), p.literals[0]) != 0) return false;
  std::size_t pos = p.literals[0].size();
  for (std::size_t k = 0; k < p.specs.size(); ++k) {
    const char spec = p.specs[k];
    const std::string& next = p.literals[k + 1];
    const bool last = k + 1 == p.specs.size();
    std::size_t start = pos;
    if (spec == 's' || spec == 'c') {
      if (next.empty()) {
        if (!last) return false;
        args.push_back(s.substr(pos));
        pos = s.size();
        continue;
      }
      const std::size_t found = s.find(next, pos);
      if (found == std::string::npos) return false;
      args.push_back(s.substr(pos, found - pos));
      pos = found;
    } else {
      std::size_t j = pos;
      if (j < s.size() && (s[j] == '-' || s[j] == '+')) ++j;
      bool digits = false;
      while (j < s.size() && ((s[j] >= '0' && s[j] <= '9') || s[j] == '.')) { digits = true; ++j; }
      if (!digits) return false;
      args.push_back(s.substr(start, j - start));
      pos = j;
    }
    if (s.compare(pos, next.size(), next) != 0) return false;
    pos += next.size();
  }
  return pos == s.size();
}

inline std::string fillFormat(const char* format, const std::vector<std::string>& args) {
  std::string out;
  std::size_t arg = 0;
  const std::string f = format;
  for (std::size_t i = 0; i < f.size(); ++i) {
    if (f[i] != '%') { out.push_back(f[i]); continue; }
    if (i + 1 < f.size() && f[i + 1] == '%') { out.push_back('%'); ++i; continue; }
    std::size_t j = i + 1;
    while (j < f.size() && std::string("-+ #0123456789.").find(f[j]) != std::string::npos) ++j;
    if (j < f.size() && f[j] == 'l') ++j;
    if (j < f.size() && std::string("diufFeEgGxXsc").find(f[j]) != std::string::npos) {
      if (arg < args.size()) out += args[arg++];
      i = j;
    } else {
      out.push_back('%');
    }
  }
  return out;
}

inline std::string replaceFragments(std::string s,
                                    const std::vector<std::pair<std::string, const char*>>& frags,
                                    bool reverse) {
  for (const auto& [key, value] : frags) {
    if (key.empty()) continue;
    std::size_t pos = 0;
    while ((pos = s.find(key, pos)) != std::string::npos) {
      const std::size_t end = pos + key.size();
      bool ok = boundaryBefore(s, pos, key) && boundaryAfter(s, end, key);
      if (reverse) {
        // Обратный перевод только достаточно длинных английских кусков.
        if (key.size() < 4) ok = false;
      }
      if (!ok) { pos = end; continue; }
      const std::string rep = value;
      s.replace(pos, key.size(), rep);
      pos += rep.size();
    }
    if (!reverse && !hasCyrillic(s)) break;
  }
  return s;
}

inline std::string translateToEnglish(const std::string& s) {
  const Tables& t = tables();
  const auto exact = t.ruToEn.find(s);
  if (exact != t.ruToEn.end()) return exact->second;
  if (!hasCyrillic(s)) return s;
  // Многострочный текст: переводим построчно, сохраняя переводы строк.
  if (s.find('\n') != std::string::npos && s.find('%') == std::string::npos) {
    std::string out;
    std::size_t start = 0;
    bool changed = false;
    while (start <= s.size()) {
      std::size_t nl = s.find('\n', start);
      const bool hasNl = nl != std::string::npos;
      if (!hasNl) nl = s.size();
      std::string line = s.substr(start, nl - start);
      std::string cr;
      if (!line.empty() && line.back() == '\r') { cr = "\r"; line.pop_back(); }
      const std::string translated = line.empty() ? line : translateToEnglish(line);
      if (translated != line) changed = true;
      out += translated + cr;
      if (hasNl) out += '\n';
      if (!hasNl) break;
      start = nl + 1;
    }
    if (changed && !hasCyrillic(out)) return out;
    if (changed) {
      // Остаток кириллицы добьём фрагментами ниже, но уже по переведённому тексту.
      return replaceFragments(out, t.fragments, false);
    }
  }
  std::vector<std::string> args;
  for (const FormatPattern& p : t.formats) {
    if (matchFormat(s, p, args)) {
      std::string filled = fillFormat(p.en, args);
      // Аргументы %s могут быть русскими подписями.
      if (hasCyrillic(filled)) filled = replaceFragments(filled, t.fragments, false);
      return filled;
    }
  }
  return replaceFragments(s, t.fragments, false);
}

inline std::string translateToRussian(const std::string& s) {
  const Tables& t = tables();
  if (hasCyrillic(s)) return s;
  const auto exact = t.enToRu.find(s);
  if (exact != t.enToRu.end()) return exact->second;
  if (s.find('\n') != std::string::npos) {
    std::string out;
    std::size_t start = 0;
    while (start <= s.size()) {
      std::size_t nl = s.find('\n', start);
      const bool hasNl = nl != std::string::npos;
      if (!hasNl) nl = s.size();
      std::string line = s.substr(start, nl - start);
      std::string cr;
      if (!line.empty() && line.back() == '\r') { cr = "\r"; line.pop_back(); }
      out += line.empty() ? line : translateToRussian(line);
      out += cr;
      if (hasNl) out += '\n';
      if (!hasNl) break;
      start = nl + 1;
    }
    return out;
  }
  std::vector<std::string> args;
  for (const FormatPattern& p : t.formatsRev) {
    if (matchFormat(s, p, args)) return fillFormat(p.en, args);
  }
  return replaceFragments(s, t.fragmentsRev, true);
}

inline std::filesystem::path settingsDir() {
#ifdef _WIN32
  wchar_t buf[32768] = {0};
  DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768);
  if (n == 0 || n >= 32768) n = GetEnvironmentVariableW(L"APPDATA", buf, 32768);
  if (n == 0 || n >= 32768) return std::filesystem::current_path();
  return std::filesystem::path(buf) / L"pet-viewer";
#else
  if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
    return std::filesystem::path(xdg) / "pet-viewer";
  }
  if (const char* home = std::getenv("HOME"); home && *home) {
    return std::filesystem::path(home) / ".config" / "pet-viewer";
  }
  return std::filesystem::current_path();
#endif
}

inline UiLang systemLang() {
#ifdef _WIN32
  return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN ? UiLang::Ru : UiLang::En;
#else
  for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
    const char* v = std::getenv(name);
    if (v && *v) {
      const std::string s(v);
      return (s.rfind("ru", 0) == 0) ? UiLang::Ru : UiLang::En;
    }
  }
  return UiLang::En;
#endif
}

inline std::filesystem::path settingsFile() { return settingsDir() / "ui-lang.txt"; }

inline UiLang loadSavedOrSystem() {
  std::ifstream in(settingsFile(), std::ios::binary);
  if (in) {
    std::string text;
    std::getline(in, text);
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) text.erase(0, 3);
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (text == "ru") return UiLang::Ru;
    if (text == "en") return UiLang::En;
  }
  return systemLang();
}

inline UiLang& currentRef() {
  static UiLang lang = loadSavedOrSystem();
  return lang;
}

}  // namespace detail

inline UiLang current() { return detail::currentRef(); }
inline bool isEnglish() { return current() == UiLang::En; }
inline const char* langCode() { return isEnglish() ? "en" : "ru"; }

inline bool save(UiLang lang) {
  std::error_code ec;
  std::filesystem::create_directories(detail::settingsDir(), ec);
  std::ofstream out(detail::settingsFile(), std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out << (lang == UiLang::Ru ? "ru" : "en") << "\n";
  return static_cast<bool>(out);
}

inline void setLanguage(UiLang lang, bool persist = true) {
  detail::currentRef() = lang;
  if (persist) save(lang);
}

inline UiLang toggle() {
  const UiLang next = isEnglish() ? UiLang::Ru : UiLang::En;
  setLanguage(next, true);
  return next;
}

// Перечитать ui-lang.txt (например, если язык сменили в другом окне вьюера).
inline void reload() { detail::currentRef() = detail::loadSavedOrSystem(); }

// Перевод русской строки интерфейса на текущий язык.
inline std::string tr(const std::string& ru) {
  if (!isEnglish() || ru.empty()) return ru;
  return detail::translateToEnglish(ru);
}
inline std::string tr(const char* ru) { return tr(std::string(ru ? ru : "")); }

// Текст, который мог быть уже переведён (подпись контрола), → текущий язык.
inline std::string retranslate(const std::string& text) {
  if (text.empty()) return text;
  const std::string ru = detail::translateToRussian(text);
  return isEnglish() ? detail::translateToEnglish(ru) : ru;
}

// Буфер результата перевода для указателей, которые живут до следующего вызова
// в том же потоке (аргументы DrawTextW и т.п.).
inline const std::wstring& keepWide(std::wstring value) {
  thread_local std::vector<std::wstring> ring(8);
  thread_local std::size_t next = 0;
  std::wstring& slot = ring[next];
  next = (next + 1) % ring.size();
  slot = std::move(value);
  return slot;
}
inline const std::string& keepUtf8(std::string value) {
  thread_local std::vector<std::string> ring(8);
  thread_local std::size_t next = 0;
  std::string& slot = ring[next];
  next = (next + 1) % ring.size();
  slot = std::move(value);
  return slot;
}

inline const wchar_t* trW(const wchar_t* text, int count = -1) {
  if (!text || !isEnglish()) return text;
  const std::string utf8 = detail::wideToUtf8(text, count);
  if (!detail::hasCyrillic(utf8)) return text;
  // Строки с нулями внутри — фильтры файловых диалогов: переводим по частям.
  return keepWide(detail::utf8ToWide(detail::translateToEnglish(utf8))).c_str();
}

inline const char* trU8(const char* text) {
  if (!text || !isEnglish()) return text;
  const std::string s(text);
  if (!detail::hasCyrillic(s)) return text;
  return keepUtf8(detail::translateToEnglish(s)).c_str();
}

// Фильтр OPENFILENAME: пары «описание\0шаблон\0», перевод только описаний.
inline const wchar_t* trFilterW(const wchar_t* filter) {
  if (!filter || !isEnglish()) return filter;
  std::wstring out;
  const wchar_t* p = filter;
  int index = 0;
  bool changed = false;
  while (*p) {
    const std::size_t len = std::wcslen(p);
    std::wstring part(p, len);
    if (index % 2 == 0) {
      const std::string utf8 = detail::wideToUtf8(part.c_str(), -1);
      if (detail::hasCyrillic(utf8)) {
        part = detail::utf8ToWide(detail::translateToEnglish(utf8));
        changed = true;
      }
    }
    out += part;
    out.push_back(L'\0');
    p += len + 1;
    ++index;
  }
  if (!changed) return filter;
  out.push_back(L'\0');
  std::wstring& slot = const_cast<std::wstring&>(keepWide(std::move(out)));
  return slot.c_str();
}

}  // namespace i18n
