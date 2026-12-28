#pragma once
// Разбор зависимостей Python-модуля для авто-setup (.venv + pip) в установщике
// модулей. Чистая логика без запуска процессов: её проверяют юнит-тесты.

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace pet::pyenv {

inline std::string trimAscii(std::string text) {
  const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
  while (!text.empty() && space(static_cast<unsigned char>(text.front()))) text.erase(text.begin());
  while (!text.empty() && space(static_cast<unsigned char>(text.back()))) text.pop_back();
  return text;
}

// PEP 503: имя дистрибутива без учёта регистра, -_. эквивалентны.
inline std::string normalizeDistName(const std::string& name) {
  std::string out;
  bool sep = false;
  for (unsigned char c : name) {
    if (c == '-' || c == '_' || c == '.') {
      if (!sep) out.push_back('-');
      sep = true;
    } else {
      out.push_back(static_cast<char>(std::tolower(c)));
      sep = false;
    }
  }
  return out;
}

// Имя пакета из строки требования: "antspyx>=0.4 ; python_version<'3.12'" → "antspyx",
// "foo[extra]==1" → "foo". Пусто для опций (-r, --index-url), URL, путей и комментариев.
inline std::string requirementName(std::string line) {
  const auto hash = line.find(" #");
  if (hash != std::string::npos) line = line.substr(0, hash);
  if (!line.empty() && line[0] == '#') return {};
  line = trimAscii(line);
  if (line.empty() || line[0] == '-' || line[0] == '#') return {};
  if (line.find("://") != std::string::npos) return {};
  if (line.rfind("./", 0) == 0 || line.rfind("../", 0) == 0 || line[0] == '.') return {};
  std::string name;
  for (char c : line) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') name.push_back(c);
    else break;
  }
  return name;
}

// Имена пакетов из requirements.txt. Если задана версия Python (major >= 0),
// строки с маркером python_version/python_full_version, не подходящим этой
// версии, пропускаются (например, antspyx ; python_version < "3.12").
inline std::vector<std::string> parseRequirementsTxt(const std::string& text, int major = -1,
                                                     int minor = 0);

// "-r other.txt" / "--requirement other.txt" → other.txt
inline std::vector<std::string> parseRequirementIncludes(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    line = trimAscii(line);
    for (const char* key : {"-r ", "-r\t", "--requirement ", "--requirement="}) {
      const std::string k = key;
      if (line.rfind(k, 0) == 0) {
        std::string rest = trimAscii(line.substr(k.size()));
        if (!rest.empty()) out.push_back(rest);
      }
    }
  }
  return out;
}

// Зависимости из pyproject.toml: [project] dependencies = [...] и
// [tool.poetry.dependencies] (без python).
inline std::vector<std::string> parsePyprojectDeps(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  std::string section;
  bool inDepsArray = false;
  while (std::getline(in, line)) {
    const std::string t = trimAscii(line);
    if (!inDepsArray && !t.empty() && t[0] == '[') {
      section = t;
      continue;
    }
    if (section == "[tool.poetry.dependencies]" && !t.empty() && t[0] != '#') {
      const auto eq = t.find('=');
      if (eq != std::string::npos) {
        std::string name = trimAscii(t.substr(0, eq));
        if (!name.empty() && (name.front() == '"' || name.front() == '\'')) name = name.substr(1, name.size() - 2);
        if (normalizeDistName(name) != "python" && !name.empty()) out.push_back(name);
      }
      continue;
    }
    if (section != "[project]") continue;
    std::string scan = t;
    if (!inDepsArray) {
      if (t.rfind("dependencies", 0) != 0) continue;
      const auto eq = t.find('=');
      if (eq == std::string::npos) continue;
      scan = t.substr(eq + 1);
      inDepsArray = true;
    }
    // Собираем строковые литералы до закрывающей ].
    for (std::size_t i = 0; i < scan.size(); ++i) {
      const char q = scan[i];
      if (q == '#') break;
      if (q == ']') { inDepsArray = false; break; }
      if (q != '"' && q != '\'') continue;
      const auto end = scan.find(q, i + 1);
      if (end == std::string::npos) break;
      const std::string name = requirementName(scan.substr(i + 1, end - i - 1));
      if (!name.empty()) out.push_back(name);
      i = end;
    }
  }
  return out;
}

// requires = numpy, scipy, TotalSegmentator, torch   (манифест module.txt)
inline std::vector<std::string> parseRequiresField(const std::string& field) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : field + ",") {
    if (c == ',') {
      const std::string name = requirementName(cur);
      if (!name.empty()) out.push_back(name);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  return out;
}

// requires = … из текста module.txt
inline std::string requiresFieldFromManifest(const std::string& manifest) {
  std::istringstream in(manifest);
  std::string line;
  while (std::getline(in, line)) {
    std::string t = trimAscii(line);
    std::string lower = t;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.rfind("requires", 0) == 0 || lower.rfind("deps", 0) == 0) {
      const auto eq = t.find('=');
      if (eq != std::string::npos) return trimAscii(t.substr(eq + 1));
    }
  }
  return {};
}

inline void appendUnique(std::vector<std::string>& out, const std::vector<std::string>& add) {
  std::set<std::string> seen;
  for (const auto& n : out) seen.insert(normalizeDistName(n));
  for (const auto& n : add) {
    if (seen.insert(normalizeDistName(n)).second) out.push_back(n);
  }
}

// Вывод скрипта проверки: строки "MISSING <name>".
inline std::vector<std::string> parseMissingReport(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    line = trimAscii(line);
    if (line.rfind("MISSING ", 0) == 0) {
      const std::string name = trimAscii(line.substr(8));
      if (!name.empty()) out.push_back(name);
    }
  }
  return out;
}

inline bool containsName(const std::vector<std::string>& list, const std::string& name) {
  const std::string key = normalizeDistName(name);
  for (const auto& n : list) {
    if (normalizeDistName(n) == key) return true;
  }
  return false;
}


// --- версия Python: требования модуля и выбор интерпретатора ----------------

// "3.12" → 3, 12; "3" → 3, 0; "3.12.1" → 3, 12. Пусто/мусор → 0, 0.
inline void parsePythonVersion(const std::string& text, int& major, int& minor) {
  major = 0;
  minor = 0;
  std::size_t i = 0;
  while (i < text.size() && !std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
  while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
    major = major * 10 + (text[i] - '0');
    ++i;
  }
  if (i < text.size() && text[i] == '.') {
    ++i;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
      minor = minor * 10 + (text[i] - '0');
      ++i;
    }
  }
}

inline int comparePythonVersion(int major, int minor, int otherMajor, int otherMinor) {
  if (major != otherMajor) return major < otherMajor ? -1 : 1;
  if (minor != otherMinor) return minor < otherMinor ? -1 : 1;
  return 0;
}

// Удовлетворяет ли Python major.minor спецификации в духе PEP 440:
// ">=3.10,<3.13", "==3.11.*", "~=3.12", "3.11", "!=3.14". Пустая спецификация
// подходит любой версии; нераспознанный мусор игнорируется.
inline bool pythonVersionMatches(int major, int minor, const std::string& spec) {
  std::size_t i = 0;
  bool any = false;
  while (i < spec.size()) {
    while (i < spec.size() &&
           (std::isspace(static_cast<unsigned char>(spec[i])) || spec[i] == ',' || spec[i] == ';')) {
      ++i;
    }
    if (i >= spec.size()) break;
    std::string op;
    for (const char* candidate : {"==", "!=", ">=", "<=", "~=", ">", "<", "="}) {
      const std::string c = candidate;
      if (spec.compare(i, c.size(), c) == 0) {
        op = c;
        i += c.size();
        break;
      }
    }
    if (op.empty()) op = "==";
    while (i < spec.size() && std::isspace(static_cast<unsigned char>(spec[i]))) ++i;
    int tMajor = 0, tMinor = 0;
    while (i < spec.size() && std::isdigit(static_cast<unsigned char>(spec[i]))) {
      tMajor = tMajor * 10 + (spec[i] - '0');
      ++i;
    }
    bool hasMinor = false;
    if (i < spec.size() && spec[i] == '.') {
      ++i;
      if (i < spec.size() && std::isdigit(static_cast<unsigned char>(spec[i]))) {
        hasMinor = true;
        while (i < spec.size() && std::isdigit(static_cast<unsigned char>(spec[i]))) {
          tMinor = tMinor * 10 + (spec[i] - '0');
          ++i;
        }
      } else if (i < spec.size() && spec[i] == '*') {
        ++i;
        hasMinor = false;
        op = (op == "==" || op == "=") ? "==" : op;
      }
    }
    bool wildcard = false;
    if (i + 1 < spec.size() && spec[i] == '.' && spec[i + 1] == '*') {
      wildcard = true;
      i += 2;
    }
    while (i < spec.size() && !std::isspace(static_cast<unsigned char>(spec[i])) && spec[i] != ',') ++i;
    any = true;
    const int cmp = comparePythonVersion(major, minor, tMajor, tMinor);
    bool ok = true;
    if (op == "==" || op == "=") {
      ok = wildcard ? (major == tMajor && (!hasMinor || minor == tMinor)) : cmp == 0;
    } else if (op == "!=") {
      ok = wildcard ? !(major == tMajor && (!hasMinor || minor == tMinor)) : cmp != 0;
    } else if (op == ">=") {
      ok = cmp >= 0;
    } else if (op == ">") {
      ok = cmp > 0;
    } else if (op == "<=") {
      ok = cmp <= 0;
    } else if (op == "<") {
      ok = cmp < 0;
    } else if (op == "~=") {
      ok = major == tMajor && minor >= tMinor;
    }
    if (!ok) return false;
  }
  (void)any;
  return true;
}

// Насколько версия Python дружелюбна к готовым бинарным колёсам (numpy, scipy,
// antspyx, torch…): 3.12/3.11 — самое надёжное, 3.14+ — колёса ещё не у всех.
// Больше — лучше. Используется для выбора интерпретатора и пересоздания .venv.
inline int pythonWheelScore(int major, int minor) {
  if (major != 3) return 10;
  switch (minor) {
    case 12: return 100;
    case 11: return 96;
    case 13: return 92;
    case 10: return 86;
    case 9: return 80;
    case 8: return 70;
    case 14: return 45;
    default: return minor > 14 ? 30 : 60;
  }
}

// Требование к Python из манифеста module.txt: строка "python = 3.11" или
// "python = >=3.10,<3.13". Пусто, если поля нет.
inline std::string pythonSpecFromManifest(const std::string& manifest) {
  std::istringstream in(manifest);
  std::string line;
  while (std::getline(in, line)) {
    const std::string t = trimAscii(line);
    std::string lower = t;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.rfind("python", 0) != 0) continue;
    if (t.size() > 6 && (std::isalnum(static_cast<unsigned char>(t[6])) || t[6] == '_')) continue;
    const auto eq = t.find('=');
    if (eq == std::string::npos) continue;
    std::string value = trimAscii(t.substr(eq + 1));
    if (value.size() >= 2 &&
        ((value.front() == '"' && value.back() == '"') ||
         (value.front() == '\'' && value.back() == '\''))) {
      value = trimAscii(value.substr(1, value.size() - 2));
    }
    if (!value.empty() && value.front() == '^') value = ">=" + value.substr(1);
    if (!value.empty()) return value;
  }
  return {};
}

// requires-python из pyproject.toml ([project] requires-python = ">=3.10,<3.13").
inline std::string requiresPythonFromPyproject(const std::string& text) {
  std::istringstream in(text);
  std::string line;
  std::string section;
  while (std::getline(in, line)) {
    const std::string t = trimAscii(line);
    if (!t.empty() && t[0] == '[') {
      section = t;
      continue;
    }
    if (section.find("[project]") == std::string::npos) continue;
    if (t.rfind("requires-python", 0) != 0) continue;
    const auto eq = t.find('=');
    if (eq == std::string::npos) continue;
    std::string value = trimAscii(t.substr(eq + 1));
    if (value.size() >= 2 &&
        ((value.front() == '"' && value.back() == '"') ||
         (value.front() == '\'' && value.back() == '\''))) {
      value = trimAscii(value.substr(1, value.size() - 2));
    }
    if (!value.empty()) return value;
  }
  return {};
}

// Применима ли строка требования при данной версии Python: смотрим на маркер
// после ';' — только условия python_version / python_full_version. Условия про
// платформу (sys_platform и т.п.) не учитываем (как и раньше — ставим всё).
inline bool requirementAppliesToPython(const std::string& line, int major, int minor) {
  const auto semi = line.find(';');
  if (semi == std::string::npos) return true;
  const std::string marker = line.substr(semi + 1);
  for (const char* key : {"python_full_version", "python_version"}) {
    std::size_t pos = 0;
    const std::string k = key;
    while ((pos = marker.find(k, pos)) != std::string::npos) {
      std::size_t i = pos + k.size();
      while (i < marker.size() && std::isspace(static_cast<unsigned char>(marker[i]))) ++i;
      std::string op;
      for (const char* candidate : {"==", "!=", ">=", "<=", ">", "<"}) {
        if (marker.compare(i, 2, candidate) == 0) { op = candidate; i += 2; break; }
      }
      if (op.empty()) {
        for (const char* candidate : {">", "<"}) {
          if (i < marker.size() && marker[i] == candidate[0]) { op = candidate; i += 1; break; }
        }
      }
      if (op.empty()) { pos = i; continue; }
      while (i < marker.size() && std::isspace(static_cast<unsigned char>(marker[i]))) ++i;
      if (i >= marker.size() || (marker[i] != '"' && marker[i] != '\'')) { pos = i; continue; }
      const char quote = marker[i++];
      const auto end = marker.find(quote, i);
      if (end == std::string::npos) break;
      const std::string version = marker.substr(i, end - i);
      int tMajor = 0, tMinor = 0;
      parsePythonVersion(version, tMajor, tMinor);
      const int cmp = comparePythonVersion(major, minor, tMajor, tMinor);
      bool ok = true;
      if (op == "==") ok = cmp == 0;
      else if (op == "!=") ok = cmp != 0;
      else if (op == ">=") ok = cmp >= 0;
      else if (op == ">") ok = cmp > 0;
      else if (op == "<=") ok = cmp <= 0;
      else if (op == "<") ok = cmp < 0;
      if (!ok) return false;
      pos = end + 1;
    }
  }
  return true;
}

// Полная версия parseRequirementsTxt с фильтром по версии Python.
inline std::vector<std::string> parseRequirementsTxt(const std::string& text, int major,
                                                     int minor) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\\') line.pop_back();
    if (major >= 0 && !requirementAppliesToPython(line, major, minor)) continue;
    const std::string name = requirementName(line);
    if (!name.empty()) out.push_back(name);
  }
  return out;
}

// Скрипт проверки установленных дистрибутивов. Имена передаются аргументами.
// install_requires = [...] из setup.py (простой разбор строковых литералов).
inline std::vector<std::string> parseSetupPyDeps(const std::string& text) {
  std::vector<std::string> out;
  const std::size_t keyPos = text.find("install_requires");
  if (keyPos == std::string::npos) return out;
  const std::size_t lb = text.find('[', keyPos);
  if (lb == std::string::npos) return out;
  const std::size_t rb = text.find(']', lb + 1);
  if (rb == std::string::npos) return out;
  const std::string body = text.substr(lb + 1, rb - lb - 1);
  std::size_t i = 0;
  while (i < body.size()) {
    if (body[i] == '"' || body[i] == '\'') {
      const char q = body[i++];
      const std::size_t start = i;
      while (i < body.size() && body[i] != q) ++i;
      const std::string item = body.substr(start, i - start);
      const std::string name = requirementName(item);
      if (!name.empty()) out.push_back(name);
      if (i < body.size()) ++i;
    } else {
      ++i;
    }
  }
  return out;
}

inline const char* missingCheckCode() {
  return "import sys, importlib.metadata as m\n"
         "alias = {\n"
         "    'ants': ('antspyx', 'ants'),\n"
         "    'antspyx': ('antspyx', 'ants'),\n"
         "    'totalsegmentator': ('TotalSegmentator', 'totalsegmentator'),\n"
         "    'simpleitk': ('SimpleITK', 'simpleitk'),\n"
         "    'pil': ('Pillow', 'PIL'),\n"
         "    'cv2': ('opencv-python', 'opencv-python-headless', 'cv2'),\n"
         "    'sklearn': ('scikit-learn', 'sklearn'),\n"
         "    'yaml': ('PyYAML', 'yaml'),\n"
         "}\n"
         "for n in sys.argv[1:]:\n"
         "    ok = False\n"
         "    for c in alias.get(n.lower(), (n,)):\n"
         "        try:\n"
         "            m.distribution(c); ok = True; break\n"
         "        except Exception:\n"
         "            pass\n"
         "    if not ok:\n"
         "        print('MISSING', n)\n"
         "print('CHECK_DONE')\n";
}

// Проверка, что найденный python — настоящий Python 3 (не заглушка Microsoft Store).
inline const char* pythonProbeCode() {
  return "import sys; print('PYOK', sys.version_info[0], sys.version_info[1], sys.executable)";
}

inline bool pythonProbeOk(const std::string& output, int exitCode) {
  if (exitCode != 0) return false;
  const auto pos = output.find("PYOK ");
  if (pos == std::string::npos) return false;
  int major = 0;
  std::size_t i = pos + 5;
  while (i < output.size() && std::isdigit(static_cast<unsigned char>(output[i]))) {
    major = major * 10 + (output[i] - '0');
    ++i;
  }
  return major >= 3;
}

}  // namespace pet::pyenv
