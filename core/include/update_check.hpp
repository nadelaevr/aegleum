#pragma once
// Тихая проверка обновлений Aegleum по последнему релизу на GitHub.
//
// Здесь только разбор версий и JSON ответа GitHub — без сети, поэтому эти
// функции проверяются тестом update_check_test. Сам сетевой запрос
// (WinHTTP на Windows, curl через popen на Linux) живёт в native/src/about_dialog.hpp
// и всегда завершается молча при любой ошибке.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace aegleum::update {

inline constexpr const char* kLatestReleaseApiUrl =
    "https://api.github.com/repos/nadelaevr/aegleum/releases/latest";
inline constexpr const char* kReleaseUrlPrefix = "https://github.com/nadelaevr/aegleum/releases/";

struct SemVer {
  bool valid = false;
  long long major = 0;
  long long minor = 0;
  long long patch = 0;
  std::vector<std::string> pre;  // идентификаторы предрелиза (пусто — обычный релиз)
};

namespace detail {

inline bool isDigit(char c) { return c >= '0' && c <= '9'; }

inline bool isIdentChar(char c) {
  return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
}

inline bool parseNumber(std::string_view s, long long& out) {
  if (s.empty() || s.size() > 9) return false;
  long long value = 0;
  for (char c : s) {
    if (!isDigit(c)) return false;
    value = value * 10 + (c - '0');
  }
  out = value;
  return true;
}

inline bool numericIdent(const std::string& s) {
  if (s.empty()) return false;
  for (char c : s) {
    if (!isDigit(c)) return false;
  }
  return true;
}

// Сравнение идентификаторов предрелиза по правилам SemVer 2.0 (п. 11).
inline int comparePre(const std::vector<std::string>& a, const std::vector<std::string>& b) {
  const std::size_t n = a.size() < b.size() ? a.size() : b.size();
  for (std::size_t i = 0; i < n; ++i) {
    const bool an = numericIdent(a[i]);
    const bool bn = numericIdent(b[i]);
    if (an && bn) {
      // Числовые идентификаторы: сравниваем как числа (без ведущих нулей).
      std::string_view x = a[i];
      std::string_view y = b[i];
      while (x.size() > 1 && x.front() == '0') x.remove_prefix(1);
      while (y.size() > 1 && y.front() == '0') y.remove_prefix(1);
      if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
      if (x != y) return x < y ? -1 : 1;
    } else if (an != bn) {
      return an ? -1 : 1;  // числовой идентификатор меньше буквенного
    } else if (a[i] != b[i]) {
      return a[i] < b[i] ? -1 : 1;
    }
  }
  if (a.size() == b.size()) return 0;
  return a.size() < b.size() ? -1 : 1;
}

}  // namespace detail

// Разбирает "[v]MAJOR.MINOR[.PATCH][-pre][+build]". Недостающие minor/patch = 0.
inline SemVer parseSemVer(std::string_view text) {
  SemVer v;
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
                           text.back() == '\n')) {
    text.remove_suffix(1);
  }
  if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);

  // Метаданные сборки не участвуют в сравнении.
  if (const std::size_t plus = text.find('+'); plus != std::string_view::npos) {
    const std::string_view build = text.substr(plus + 1);
    if (build.empty()) return v;
    for (char c : build) {
      if (!detail::isIdentChar(c) && c != '.') return v;
    }
    text = text.substr(0, plus);
  }

  std::string_view core = text;
  std::string_view pre;
  bool hasPre = false;
  if (const std::size_t dash = text.find('-'); dash != std::string_view::npos) {
    core = text.substr(0, dash);
    pre = text.substr(dash + 1);
    hasPre = true;
  }

  long long parts[3] = {0, 0, 0};
  int count = 0;
  std::size_t start = 0;
  while (true) {
    if (count == 3) return v;
    const std::size_t dot = core.find('.', start);
    const std::string_view piece = core.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
    if (!detail::parseNumber(piece, parts[count])) return v;
    ++count;
    if (dot == std::string_view::npos) break;
    start = dot + 1;
  }
  if (count == 0) return v;

  if (hasPre) {
    if (pre.empty()) return v;
    start = 0;
    while (true) {
      const std::size_t dot = pre.find('.', start);
      const std::string_view piece = pre.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
      if (piece.empty()) return v;
      for (char c : piece) {
        if (!detail::isIdentChar(c)) return v;
      }
      v.pre.emplace_back(piece);
      if (dot == std::string_view::npos) break;
      start = dot + 1;
    }
  }

  v.major = parts[0];
  v.minor = parts[1];
  v.patch = parts[2];
  v.valid = true;
  return v;
}

// <0 если a < b, 0 если равны, >0 если a > b. Невалидная версия считается меньше любой валидной.
inline int compareSemVer(const SemVer& a, const SemVer& b) {
  if (a.valid != b.valid) return a.valid ? 1 : -1;
  if (!a.valid) return 0;
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  if (a.pre.empty() && b.pre.empty()) return 0;
  if (a.pre.empty()) return 1;   // релиз новее своего предрелиза
  if (b.pre.empty()) return -1;
  return detail::comparePre(a.pre, b.pre);
}

// true, только если обе версии разобраны и latest строго новее current.
inline bool isNewerVersion(std::string_view current, std::string_view latest) {
  const SemVer c = parseSemVer(current);
  const SemVer l = parseSemVer(latest);
  if (!c.valid || !l.valid) return false;
  return compareSemVer(l, c) > 0;
}

struct ReleaseInfo {
  bool ok = false;
  std::string tag;      // как в ответе, например "v1.4.0"
  std::string version;  // без ведущей "v": "1.4.0"
  std::string htmlUrl;
};

namespace detail {

// Минимальный разбор JSON: достаточно, чтобы достать строковые поля верхнего уровня.
struct JsonReader {
  std::string_view s;
  std::size_t i = 0;
  bool failed = false;

  void skipWs() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
  }

  static void appendUtf8(std::string& out, unsigned cp) {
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

  bool hex4(unsigned& out) {
    if (i + 4 > s.size()) return false;
    out = 0;
    for (int k = 0; k < 4; ++k) {
      const char c = s[i + k];
      out <<= 4;
      if (c >= '0' && c <= '9') out |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') out |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') out |= static_cast<unsigned>(c - 'A' + 10);
      else return false;
    }
    i += 4;
    return true;
  }

  bool parseString(std::string& out) {
    out.clear();
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    while (i < s.size()) {
      const unsigned char c = static_cast<unsigned char>(s[i++]);
      if (c == '"') return true;
      if (c < 0x20) return false;
      if (c != '\\') {
        out.push_back(static_cast<char>(c));
        continue;
      }
      if (i >= s.size()) return false;
      const char e = s[i++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          unsigned cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
            const std::size_t save = i;
            i += 2;
            unsigned low = 0;
            if (hex4(low) && low >= 0xDC00 && low <= 0xDFFF) {
              cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            } else {
              i = save;
            }
          }
          appendUtf8(out, cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }

  bool parseValue(int depth) {
    if (depth > 64) return false;
    skipWs();
    if (i >= s.size()) return false;
    const char c = s[i];
    if (c == '"') {
      std::string tmp;
      return parseString(tmp);
    }
    if (c == '{') return parseObject(depth + 1, nullptr, nullptr);
    if (c == '[') {
      ++i;
      skipWs();
      if (i < s.size() && s[i] == ']') { ++i; return true; }
      while (true) {
        if (!parseValue(depth + 1)) return false;
        skipWs();
        if (i >= s.size()) return false;
        if (s[i] == ',') { ++i; continue; }
        if (s[i] == ']') { ++i; return true; }
        return false;
      }
    }
    for (std::string_view lit : {std::string_view("true"), std::string_view("false"), std::string_view("null")}) {
      if (s.substr(i, lit.size()) == lit) { i += lit.size(); return true; }
    }
    // число
    const std::size_t start = i;
    if (s[i] == '-') ++i;
    while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' ||
                            s[i] == '+' || s[i] == '-')) {
      ++i;
    }
    return i > start && !(i == start + 1 && s[start] == '-');
  }

  // Если top != nullptr, сохраняет строковые поля верхнего уровня tag_name / html_url.
  bool parseObject(int depth, std::string* tag, std::string* url) {
    if (i >= s.size() || s[i] != '{') return false;
    ++i;
    skipWs();
    if (i < s.size() && s[i] == '}') { ++i; return true; }
    while (true) {
      skipWs();
      std::string key;
      if (!parseString(key)) return false;
      skipWs();
      if (i >= s.size() || s[i] != ':') return false;
      ++i;
      skipWs();
      if (tag && url && i < s.size() && s[i] == '"' && (key == "tag_name" || key == "html_url")) {
        std::string value;
        if (!parseString(value)) return false;
        (key == "tag_name" ? *tag : *url) = value;
      } else if (!parseValue(depth)) {
        return false;
      }
      skipWs();
      if (i >= s.size()) return false;
      if (s[i] == ',') { ++i; continue; }
      if (s[i] == '}') { ++i; return true; }
      return false;
    }
  }
};

}  // namespace detail

// Достаёт tag_name и html_url из ответа /releases/latest.
// ok = true только если JSON корректен, тег — версия, а html_url ведёт на релизы nadelaevr/aegleum.
inline ReleaseInfo parseGithubLatestReleaseJson(std::string_view json) {
  ReleaseInfo info;
  detail::JsonReader r{json};
  r.skipWs();
  std::string tag;
  std::string url;
  if (!r.parseObject(0, &tag, &url)) return info;
  r.skipWs();
  if (r.i != json.size()) return info;  // мусор после объекта
  const SemVer v = parseSemVer(tag);
  if (!v.valid) return info;
  const std::string_view prefix = kReleaseUrlPrefix;
  if (url.size() <= prefix.size() || std::string_view(url).substr(0, prefix.size()) != prefix) return info;
  for (unsigned char c : url) {
    // Никаких кавычек/пробелов/управляющих символов: ссылка открывается в браузере как есть.
    if (c <= 0x20 || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\') return info;
  }
  info.tag = tag;
  info.version = (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? tag.substr(1) : tag;
  info.htmlUrl = url;
  info.ok = true;
  return info;
}

}  // namespace aegleum::update
