#include "tool_host.hpp"
#include "i18n.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>
#include <cwctype>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <poll.h>
#include <spawn.h>
#include <string_view>
#endif
#endif

namespace pet {
namespace {

#ifdef _WIN32
// Окружение дочернего Python: UTF-8 для stdout/stderr (PYTHONUTF8=1,
// PYTHONIOENCODING=utf-8). Без этого Python на Windows пишет в канал в ANSI
// (cp1251) и падает с UnicodeEncodeError на «×», «≥», «█» и т.п.
// Остальное окружение родителя сохраняется; уже заданные значения этих двух
// переменных заменяются.
std::vector<wchar_t> childEnvironmentUtf8() {
  std::vector<wchar_t> block;
  LPWCH strings = GetEnvironmentStringsW();
  if (strings != nullptr) {
    for (LPWCH cur = strings; *cur != L'\0';) {
      const std::wstring entry(cur);
      cur += entry.size() + 1;
      std::wstring upper = entry.substr(0, entry.find(L'=', entry[0] == L'=' ? 1 : 0));
      for (wchar_t& c : upper) c = static_cast<wchar_t>(towupper(c));
      if (upper == L"PYTHONUTF8" || upper == L"PYTHONIOENCODING") continue;
      block.insert(block.end(), entry.begin(), entry.end());
      block.push_back(L'\0');
    }
    FreeEnvironmentStringsW(strings);
  }
  for (const wchar_t* add : {L"PYTHONUTF8=1", L"PYTHONIOENCODING=utf-8"}) {
    block.insert(block.end(), add, add + wcslen(add));
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return block;
}
#elif defined(__linux__)
// В многопоточном GUI нельзя выделять память в дочернем процессе после fork().
// posix_spawnp также сообщает об ошибках chdir/exec прямо при запуске.
bool spawnModule(const std::vector<std::string>& argv, const std::string& workdir,
                 pid_t& pid, int& output, std::string& error) {
  if (argv.empty() || argv.front().empty()) {
    error = "не задана команда";
    return false;
  }
  std::vector<char*> args;
  for (const auto& arg : argv) args.push_back(const_cast<char*>(arg.c_str()));
  args.push_back(nullptr);
  std::vector<char*> env;
  for (char** p = environ; *p; ++p) {
    std::string_view entry(*p);
    if (!entry.starts_with("PYTHONUTF8=") && !entry.starts_with("PYTHONIOENCODING=") &&
        !entry.starts_with("PYTHONUNBUFFERED=")) env.push_back(*p);
  }
  char utf8[] = "PYTHONUTF8=1", io[] = "PYTHONIOENCODING=utf-8", live[] = "PYTHONUNBUFFERED=1";
  env.insert(env.end(), {utf8, io, live, nullptr});

  int fds[2];
  if (::pipe2(fds, O_CLOEXEC) != 0) {
    error = std::string("pipe: ") + std::strerror(errno);
    return false;
  }
  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attr;
  int rc = posix_spawn_file_actions_init(&actions);
  const bool haveActions = !rc;
  if (!rc) rc = posix_spawnattr_init(&attr);
  const bool haveAttr = !rc;
  if (!rc) rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
  if (!rc) rc = posix_spawnattr_setpgroup(&attr, 0);
  if (!rc && !workdir.empty()) rc = posix_spawn_file_actions_addchdir_np(&actions, workdir.c_str());
  if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, fds[1], STDERR_FILENO);
  if (!rc) rc = posix_spawnp(&pid, args.front(), &actions, &attr, args.data(), env.data());
  if (haveAttr) posix_spawnattr_destroy(&attr);
  if (haveActions) posix_spawn_file_actions_destroy(&actions);
  ::close(fds[1]);
  if (rc) {
    ::close(fds[0]);
    error = argv.front() + (workdir.empty() ? "" : " (" + workdir + ")") + ": " + std::strerror(rc);
    return false;
  }
  output = fds[0];
  return true;
}

int reapModule(pid_t pid) {
  int status = 0;
  pid_t waited;
  do { waited = ::waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
  return waited == pid && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
#endif


std::string trim(const std::string& text) {
  std::size_t a = 0, b = text.size();
  while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
  return text.substr(a, b - a);
}

std::vector<std::string> splitArgs(const std::string& text) {
  std::vector<std::string> out;
  std::string current;
  char quote = 0;
  for (char c : text) {
    if (quote) {
      if (c == quote) quote = 0;
      else current += c;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      if (!current.empty()) { out.push_back(current); current.clear(); }
    } else {
      current += c;
    }
  }
  if (!current.empty()) out.push_back(current);
  return out;
}

std::string lower(std::string text) {
  for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

std::string jsonEscape(const std::string& value) {
  std::string out;
  for (unsigned char c : value) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
          out += buffer;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

// Минимальный разбор плоского JSON-объёкта: строковые и числовые значения,
// без вложенных массивов/объектов. Протокол намеренно плоский.
struct FlatJson {
  std::vector<std::pair<std::string, std::string>> fields;
  const std::string* get(const std::string& key) const {
    for (const auto& field : fields) if (field.first == key) return &field.second;
    return nullptr;
  }
};

void appendUtf8(std::string& out, unsigned int codepoint) {
  if (codepoint < 0x80) {
    out += static_cast<char>(codepoint);
  } else if (codepoint < 0x800) {
    out += static_cast<char>(0xc0 | (codepoint >> 6));
    out += static_cast<char>(0x80 | (codepoint & 0x3f));
  } else if (codepoint < 0x10000) {
    out += static_cast<char>(0xe0 | (codepoint >> 12));
    out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (codepoint & 0x3f));
  } else {
    out += static_cast<char>(0xf0 | (codepoint >> 18));
    out += static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f));
    out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (codepoint & 0x3f));
  }
}

bool parseString(const std::string& text, std::size_t& pos, std::string& out,
                 std::string& error) {
  if (pos >= text.size() || text[pos] != '"') { error = "ожидалась строка"; return false; }
  ++pos;
  out.clear();
  while (pos < text.size()) {
    const char c = text[pos++];
    if (c == '"') return true;
    if (c != '\\') { out += c; continue; }
    if (pos >= text.size()) break;
    const char esc = text[pos++];
    switch (esc) {
      case '"': out += '"'; break;
      case '\\': out += '\\'; break;
      case '/': out += '/'; break;
      case 'n': out += '\n'; break;
      case 'r': out += '\r'; break;
      case 't': out += '\t'; break;
      case 'b': out += '\b'; break;
      case 'f': out += '\f'; break;
      case 'u': {
        if (pos + 4 > text.size()) { error = "обрезанный \\u"; return false; }
        unsigned int cp = 0;
        for (int i = 0; i < 4; ++i) {
          const char h = text[pos++];
          cp <<= 4;
          if (h >= '0' && h <= '9') cp |= static_cast<unsigned int>(h - '0');
          else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned int>(h - 'a' + 10);
          else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned int>(h - 'A' + 10);
          else { error = "плохой \\u"; return false; }
        }
        appendUtf8(out, cp);
        break;
      }
      default: error = "неизвестный escape"; return false;
    }
  }
  error = "незакрытая строка";
  return false;
}

bool parseFlatJson(const std::string& text, FlatJson& out, std::string& error) {
  std::size_t pos = 0;
  auto skip = [&]() {
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
  };
  skip();
  if (pos >= text.size() || text[pos] != '{') { error = "ожидался объект"; return false; }
  ++pos;
  for (;;) {
    skip();
    if (pos < text.size() && text[pos] == '}') { ++pos; break; }
    std::string key;
    if (!parseString(text, pos, key, error)) return false;
    skip();
    if (pos >= text.size() || text[pos] != ':') { error = "ожидалось ':'"; return false; }
    ++pos;
    skip();
    std::string value;
    if (pos < text.size() && text[pos] == '"') {
      if (!parseString(text, pos, value, error)) return false;
    } else {
      const std::size_t start = pos;
      while (pos < text.size() && text[pos] != ',' && text[pos] != '}' &&
             !std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
      value = text.substr(start, pos - start);
      if (value.empty()) { error = "пустое значение"; return false; }
    }
    out.fields.emplace_back(key, value);
    skip();
    if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
    if (pos < text.size() && text[pos] == '}') { ++pos; break; }
    error = "ожидалась ',' или '}'";
    return false;
  }
  skip();
  return pos == text.size();
}

double asNumber(const FlatJson& json, const char* key, double fallback = 0.0) {
  const std::string* text = json.get(key);
  if (!text) return fallback;
  char* end = nullptr;
  const double value = std::strtod(text->c_str(), &end);
  return end == text->c_str() ? fallback : value;
}

std::string asText(const FlatJson& json, const char* key) {
  const std::string* text = json.get(key);
  return text ? *text : std::string();
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& text) {
  if (text.empty()) return std::wstring();
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                       static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                      out.data(), size);
  return out;
}
#endif

std::string quoteArg(const std::string& arg) {
  if (!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos) return arg;
  // Правила CommandLineToArgvW: перед кавычкой удваиваем предшествующие
  // обратные слэши и экранируем саму кавычку; хвостовые слэши перед
  // закрывающей кавычкой тоже удваиваются. Иначе вложенный JSON
  // (series_assignments с путями Windows) приходит в модуль битым.
  std::string out = "\"";
  std::size_t slashes = 0;
  for (char c : arg) {
    if (c == '\\') { ++slashes; continue; }
    if (c == '"') {
      out.append(slashes * 2 + 1, '\\');
      out += '"';
      slashes = 0;
      continue;
    }
    out.append(slashes, '\\');
    slashes = 0;
    out += c;
  }
  out.append(slashes * 2, '\\');
  out += '"';
  return out;
}

}  // namespace

const ToolManifest* ToolDirectory::find(const std::string& id) const {
  for (const ToolManifest& tool : tools) if (tool.id == id) return &tool;
  return nullptr;
}

bool ToolDirectory::add(const ToolManifest& tool, std::string& error) {
  if (tool.id.empty() || tool.command.empty()) {
    error = "у инструмента нет id или command";
    return false;
  }
  if (find(tool.id)) { error = "дубликат id: " + tool.id; return false; }
  tools.push_back(tool);
  return true;
}

bool ToolDirectory::upsert(const ToolManifest& tool, std::string& error) {
  if (tool.id.empty() || tool.command.empty()) {
    error = "у инструмента нет id или command";
    return false;
  }
  for (ToolManifest& existing : tools) {
    if (existing.id == tool.id) {
      existing = tool;
      return true;
    }
  }
  tools.push_back(tool);
  return true;
}

namespace {

std::vector<std::string> splitBars(const std::string& text) {
  std::vector<std::string> out;
  std::string current;
  for (char c : text) {
    if (c == '|') {
      out.push_back(trim(current));
      current.clear();
    } else {
      current += c;
    }
  }
  out.push_back(trim(current));
  return out;
}

std::vector<std::string> splitCommas(const std::string& text) {
  std::vector<std::string> out;
  std::string current;
  for (char c : text) {
    if (c == ',') {
      const std::string value = trim(current);
      if (!value.empty()) out.push_back(value);
      current.clear();
    } else {
      current += c;
    }
  }
  const std::string value = trim(current);
  if (!value.empty()) out.push_back(value);
  return out;
}

bool toDouble(const std::string& text, double& value) {
  try {
    std::size_t used = 0;
    const double parsed = std::stod(trim(text), &used);
    if (used == 0) return false;
    value = parsed;
    return true;
  } catch (...) {
    return false;
  }
}

std::string formatNumber(double value, double step) {
  char buffer[48];
  int decimals = 0;
  if (step > 0.0 && std::isfinite(step)) {
    double s = step;
    while (decimals < 6 && std::fabs(s - std::round(s)) > 1e-9 * std::max(1.0, std::fabs(s))) {
      s *= 10.0;
      ++decimals;
    }
  }
  // Значение может быть точнее шага (например 0.0078 при шаге 0.001).
  for (int d = decimals; d < 6; ++d) {
    const double scaled = value * std::pow(10.0, d);
    if (std::fabs(scaled - std::round(scaled)) < 1e-6 * std::max(1.0, std::fabs(scaled))) { decimals = d; break; }
    if (d == 5) decimals = 6;
  }
  std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
  std::string out = buffer;
  if (out.find('.') != std::string::npos) {
    while (!out.empty() && out.back() == '0') out.pop_back();
    if (!out.empty() && out.back() == '.') out.pop_back();
  }
  if (out == "-0") out = "0";
  return out;
}

}  // namespace

void ToolParam::adjust(int steps) {
  if (steps == 0) return;
  switch (type) {
    case ToolParamType::Bool:
      value = value > 0.5 ? 0.0 : 1.0;
      break;
    case ToolParamType::Choice: {
      if (options.empty()) break;
      int index = 0;
      for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i] == selected) index = static_cast<int>(i);
      }
      index += steps;
      const int count = static_cast<int>(options.size());
      index = ((index % count) + count) % count;
      selected = options[static_cast<std::size_t>(index)];
      value = index;
      break;
    }
    case ToolParamType::Number:
    default: {
      const double low = std::min(min, max);
      const double high = std::max(min, max);
      const double stepValue = std::fabs(step) > 1e-12 ? std::fabs(step) : 0.1;
      value = std::clamp(value + steps * stepValue, low, high);
      break;
    }
  }
}

std::string ToolParam::display() const {
  switch (type) {
    case ToolParamType::Bool:
      return value > 0.5 ? "вкл" : "выкл";
    case ToolParamType::Choice: {
      const std::string value = selected.empty() && !options.empty() ? options.front() : selected;
      for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i] == value) return optionLabel(i);
      }
      return value;
    }
    case ToolParamType::Number:
    default:
      return formatNumber(value, step);
  }
}

std::string ToolParam::optionLabel(std::size_t index) const {
  if (index < optionLabels.size() && !optionLabels[index].empty()) return optionLabels[index];
  return index < options.size() ? options[index] : std::string();
}

double ToolParam::numeric() const {
  if (type == ToolParamType::Choice) {
    for (std::size_t i = 0; i < options.size(); ++i) {
      if (options[i] == selected) return static_cast<double>(i);
    }
    return value;
  }
  return value;
}

bool parseToolInputs(const std::string& text, std::vector<ToolInputRole>& inputs,
                     std::string& error) {
  inputs.clear();
  const std::vector<std::string> parts = splitCommas(text);
  if (parts.empty()) {
    error = "inputs: пустой список ролей";
    return false;
  }
  for (std::string part : parts) {
    part = trim(part);
    if (part.empty()) continue;
    ToolInputRole role;
    role.required = true;
    role.multi = false;
    while (!part.empty() && (part.back() == '?' || part.back() == '+' || part.back() == '*')) {
      const char suf = part.back();
      if (suf == '?') role.required = false;
      else if (suf == '+') role.multi = true;
      else if (suf == '*') { role.multi = true; role.required = false; }
      part.pop_back();
      part = trim(part);
    }
    const std::size_t sep = part.find(':');
    if (sep != std::string::npos) {
      std::string flag = lower(trim(part.substr(sep + 1)));
      part = trim(part.substr(0, sep));
      while (!flag.empty() && (flag.back() == '?' || flag.back() == '+')) {
        if (flag.back() == '?') role.required = false;
        else if (flag.back() == '+') role.multi = true;
        flag.pop_back();
        flag = trim(flag);
      }
      if (flag == "optional" || flag == "opt" || flag == "?") {
        role.required = false;
      } else if (flag == "required" || flag == "req" || flag == "*") {
        role.required = true;
      } else if (!flag.empty()) {
        std::string cur;
        auto flushFmt = [&]() {
          cur = trim(cur);
          if (!cur.empty()) role.formats.push_back(lower(cur));
          cur.clear();
        };
        for (char ch : flag) {
          if (ch == '|' || ch == ',') flushFmt();
          else cur.push_back(ch);
        }
        flushFmt();
        if (role.formats.empty()) {
          error = "inputs: пустой список форматов у роли";
          return false;
        }
      }
    } else {
      const std::size_t pipe = part.find('|');
      if (pipe != std::string::npos) {
        const std::string flag = lower(trim(part.substr(pipe + 1)));
        part = trim(part.substr(0, pipe));
        if (flag == "optional" || flag == "opt" || flag == "?") role.required = false;
        else if (flag == "required" || flag == "req" || flag == "*") role.required = true;
        else {
          error = "inputs: неизвестный флаг " + flag;
          return false;
        }
      }
    }
    part = trim(part);
    if (!part.empty() && part.back() == '*') part.pop_back();
    part = trim(part);
    if (part.empty()) {
      error = "inputs: пустая роль";
      return false;
    }
    role.role = lower(part);
    inputs.push_back(role);
  }
  if (inputs.empty()) {
    error = "inputs: пустой список ролей";
    return false;
  }
  return true;
}

bool parseToolParam(const std::string& text, ToolParam& param, std::string& error) {
  const std::vector<std::string> fields = splitBars(text);
  if (fields.size() < 3) {
    error = "param: нужно минимум id|подпись|тип";
    return false;
  }
  ToolParam parsed;
  parsed.id = fields[0];
  parsed.label = fields[1];
  if (parsed.id.empty()) {
    error = "param: пустой id";
    return false;
  }
  const std::string type = lower(fields[2]);
  if (type == "bool" || type == "check" || type == "checkbox") {
    parsed.type = ToolParamType::Bool;
    parsed.value = (fields.size() > 3 && (fields[3] == "1" || lower(fields[3]) == "true")) ? 1.0 : 0.0;
  } else if (type == "choice" || type == "list") {
    parsed.type = ToolParamType::Choice;
    if (fields.size() < 5) {
      error = "param " + parsed.id + ": нужен список вариантов";
      return false;
    }
    for (std::string opt : splitCommas(fields[4])) {
      opt = trim(opt);
      if (opt.empty()) continue;
      // value:label — в UI показывается label, в request.json уходит value.
      const std::size_t colon = opt.find(':');
      if (colon != std::string::npos && colon > 0) {
        parsed.options.push_back(trim(opt.substr(0, colon)));
        const std::string label = trim(opt.substr(colon + 1));
        parsed.optionLabels.push_back(label.empty() ? parsed.options.back() : label);
      } else {
        parsed.options.push_back(opt);
        parsed.optionLabels.push_back(opt);
      }
    }
    if (parsed.options.empty()) {
      error = "param " + parsed.id + ": пустой список вариантов";
      return false;
    }
    parsed.selected = trim(fields[3]);
    if (std::find(parsed.options.begin(), parsed.options.end(), parsed.selected) == parsed.options.end()) {
      const std::size_t colon = parsed.selected.find(':');
      if (colon != std::string::npos) parsed.selected = trim(parsed.selected.substr(0, colon));
    }
    if (std::find(parsed.options.begin(), parsed.options.end(), parsed.selected) ==
        parsed.options.end()) {
      parsed.selected = parsed.options.front();
    }
    for (std::size_t i = 0; i < parsed.options.size(); ++i) {
      if (parsed.options[i] == parsed.selected) parsed.value = static_cast<double>(i);
    }
  } else if (type == "number" || type == "float" || type == "int") {
    parsed.type = ToolParamType::Number;
    if (fields.size() > 3 && !toDouble(fields[3], parsed.value)) {
      error = "param " + parsed.id + ": значение не число";
      return false;
    }
    if (fields.size() > 4 && !toDouble(fields[4], parsed.min)) {
      error = "param " + parsed.id + ": минимум не число";
      return false;
    }
    if (fields.size() > 5 && !toDouble(fields[5], parsed.max)) {
      error = "param " + parsed.id + ": максимум не число";
      return false;
    }
    if (fields.size() > 6 && !toDouble(fields[6], parsed.step)) {
      error = "param " + parsed.id + ": шаг не число";
      return false;
    }
    if (fields.size() <= 5) parsed.max = std::max(parsed.max, parsed.value);
    parsed.step = std::fabs(parsed.step) > 1e-12 ? std::fabs(parsed.step) : 0.1;
  } else {
    error = "param " + parsed.id + ": неизвестный тип " + fields[2];
    return false;
  }
  if (parsed.label.empty()) parsed.label = parsed.id;
  param = parsed;
  return true;
}

std::string toolParamsJson(const std::vector<ToolParam>& params) {
  std::string out = "{";
  bool first = true;
  for (const ToolParam& param : params) {
    if (!first) out += ",";
    first = false;
    out += "\"" + jsonEscape(param.id) + "\":";
    if (param.type == ToolParamType::Choice) {
      const std::string selected =
          param.selected.empty() && !param.options.empty() ? param.options.front() : param.selected;
      out += "\"" + jsonEscape(selected) + "\"";
    } else if (param.type == ToolParamType::Bool) {
      out += param.value > 0.5 ? "1" : "0";
    } else {
      char buffer[64];
      std::snprintf(buffer, sizeof(buffer), "%.6g", param.value);
      out += buffer;
    }
  }
  out += "}";
  return out;
}

bool loadToolDirectory(const std::string& text, ToolDirectory& directory, std::string& error) {
  // Разбор идёт в отдельный список: при ошибке целевой каталог не меняется.
  ToolDirectory parsed;
  ToolManifest current;
  bool inBlock = false;
  auto flush = [&]() -> bool {
    if (!inBlock) return true;
    if (current.name.empty()) current.name = current.id;
    if (!parsed.add(current, error)) return false;
    current = ToolManifest();
    inBlock = false;
    return true;
  };

  std::istringstream stream(text);
  std::string raw;
  int lineNumber = 0;
  while (std::getline(stream, raw)) {
    ++lineNumber;
    std::string line = trim(raw);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#' || line.rfind("//", 0) == 0) continue;
    if (line.front() == '[') {
      if (!flush()) { error += " (строка " + std::to_string(lineNumber) + ")"; return false; }
      const std::string section = lower(trim(line));
      if (section != "[tool]" && section != "[module]") {
        error = "неизвестная секция в строке " + std::to_string(lineNumber);
        return false;
      }
      inBlock = true;
      continue;
    }
    const std::size_t eq = line.find('=');
    if (eq == std::string::npos || !inBlock) {
      error = "плохая строка " + std::to_string(lineNumber);
      return false;
    }
    const std::string key = lower(trim(line.substr(0, eq)));
    const std::string value = trim(line.substr(eq + 1));
    if (key == "id") current.id = value;
    else if (key == "name") current.name = value;
    else if (key == "version") current.version = value;
    else if (key == "command") current.command = value;
    else if (key == "workdir") current.workdir = value;
    else if (key == "deps" || key == "requires") current.deps = value;
    else if (key == "source") current.source = value;
    else if (key == "args") current.args = splitArgs(value);
    else if (key == "inputs" || key == "input") {
      std::vector<ToolInputRole> roles;
      std::string inputError;
      if (!parseToolInputs(value, roles, inputError)) {
        error = inputError + " (строка " + std::to_string(lineNumber) + ")";
        return false;
      }
      current.inputs.insert(current.inputs.end(), roles.begin(), roles.end());
    }
    else if (key == "outputs" || key == "output") {
      const std::vector<std::string> parts = splitCommas(value);
      for (std::string part : parts) {
        part = lower(trim(part));
        if (!part.empty()) current.outputs.push_back(part);
      }
    }
    else if (key == "autorun") {
      const std::string v = lower(value);
      current.autorun = !(v == "false" || v == "0" || v == "no" || v == "off");
    }
    else if (key == "paradigm_catalog") current.paradigmCatalog = value;
    else if (key == "paradigm_options") {
      current.paradigmOptions.clear();
      current.paradigmLabels.clear();
      for (std::string opt : splitCommas(value)) {
        opt = trim(opt);
        if (opt.empty()) continue;
        const std::size_t colon = opt.find(':');
        if (colon != std::string::npos && colon > 0) {
          current.paradigmOptions.push_back(trim(opt.substr(0, colon)));
          const std::string label = trim(opt.substr(colon + 1));
          current.paradigmLabels.push_back(label.empty() ? current.paradigmOptions.back() : label);
        } else {
          current.paradigmOptions.push_back(opt);
          current.paradigmLabels.push_back(opt);
        }
      }
    }
    else if (key == "param") {
      ToolParam param;
      std::string paramError;
      if (!parseToolParam(value, param, paramError)) {
        error = paramError + " (строка " + std::to_string(lineNumber) + ")";
        return false;
      }
      current.params.push_back(param);
    }
    // Неизвестные ключи игнорируются: манифест может развиваться.
  }
  if (!flush()) return false;
  if (parsed.tools.empty()) { error = "инструментов нет"; return false; }
  for (const ToolManifest& tool : parsed.tools) {
    if (!directory.add(tool, error)) return false;
  }
  return true;
}

bool parseToolEvent(const std::string& line, ToolEvent& event, std::string& error) {
  event = ToolEvent();
  const std::string text = trim(line);
  if (text.empty()) { error = "пустая строка"; return false; }
  if (text.front() != '{') {
    event.type = ToolEventType::Log;
    event.message = text;
    return true;
  }
  FlatJson json;
  if (!parseFlatJson(text, json, error)) return false;
  const std::string type = lower(asText(json, "type"));
  if (type == "hello") event.type = ToolEventType::Hello;
  else if (type == "progress") event.type = ToolEventType::Progress;
  else if (type == "result") event.type = ToolEventType::Result;
  else if (type == "log") event.type = ToolEventType::Log;
  else if (type == "done") event.type = ToolEventType::Done;
  else if (type == "error") event.type = ToolEventType::Error;
  else event.type = ToolEventType::Unknown;
  event.tool = asText(json, "tool");
  event.version = asText(json, "version");
  event.message = asText(json, "message");
  event.kind = asText(json, "kind");
  event.path = asText(json, "path");
  event.label = asText(json, "label");
  event.unit = asText(json, "unit");
  event.value = asNumber(json, "value");
  event.code = static_cast<int>(asNumber(json, "code"));
  if (event.type == ToolEventType::Done) event.code = static_cast<int>(asNumber(json, "code"));
  event.palette = lower(asText(json, "palette"));
  if (json.get("vmin") != nullptr) {
    event.vmin = asNumber(json, "vmin");
    event.hasVmin = true;
  }
  if (json.get("vmax") != nullptr) {
    event.vmax = asNumber(json, "vmax");
    event.hasVmax = true;
  }
  return true;
}

std::string buildToolCommandLine(const ToolManifest& tool,
                                 const std::vector<std::string>& extraArgs) {
  std::string out = quoteArg(tool.command);
  for (const std::string& arg : tool.args) out += " " + quoteArg(arg);
  for (const std::string& arg : extraArgs) out += " " + quoteArg(arg);
  return out;
}

std::string toolRequestJson(const ToolRequest& request) {
  std::string out = "{";
  out += "\"type\":\"request\",";
  out += "\"lang\":\"";
  out += i18n::langCode();
  out += "\",";
  out += "\"study\":\"" + jsonEscape(request.study) + "\",";
  out += "\"root\":\"" + jsonEscape(request.root) + "\",";
  out += "\"fusion\":\"" + jsonEscape(request.fusion) + "\",";
  out += "\"series_uid\":\"" + jsonEscape(request.seriesUid) + "\",";
  out += "\"output\":\"" + jsonEscape(request.output) + "\",";
  out += "\"centre_mm\":[" + std::to_string(request.centreMm[0]) + "," +
         std::to_string(request.centreMm[1]) + "," + std::to_string(request.centreMm[2]) + "],";
  out += "\"radius_mm\":" + std::to_string(request.radiusMm) + ",";
  out += "\"threshold\":" + std::to_string(request.threshold) + ",";
  std::string paramsJson = toolParamsJson(request.params);
  if (!request.seriesAssignmentsJson.empty()) {
    // series_assignments — JSON-строка внутри params (так её читает host_adapter фМРТ).
    const std::string field =
        "\"series_assignments\":\"" + jsonEscape(request.seriesAssignmentsJson) + "\"";
    if (paramsJson.size() <= 2) paramsJson = "{" + field + "}";
    else paramsJson = paramsJson.substr(0, paramsJson.size() - 1) + "," + field + "}";
  }
  out += "\"params\":" + paramsJson + ",";
  out += "\"series\":[";
  for (std::size_t i = 0; i < request.series.size(); ++i) {
    if (i) out += ",";
    const ToolSeriesRef& ref = request.series[i];
    out += "{";
    out += "\"role\":\"" + jsonEscape(ref.role) + "\",";
    out += "\"folder\":\"" + jsonEscape(ref.folder) + "\",";
    out += "\"uid\":\"" + jsonEscape(ref.uid) + "\",";
    out += "\"modality\":\"" + jsonEscape(ref.modality) + "\",";
    out += "\"description\":\"" + jsonEscape(ref.description) + "\"";
    out += "}";
  }
  out += "]";
  if (!request.studySeries.empty()) {
    out += ",\"study_series\":[";
    for (std::size_t i = 0; i < request.studySeries.size(); ++i) {
      if (i) out += ",";
      const ToolStudySeriesEntry& e = request.studySeries[i];
      out += "{";
      out += "\"series_uid\":\"" + jsonEscape(e.seriesUid) + "\",";
      out += "\"study_uid\":\"" + jsonEscape(e.studyUid) + "\",";
      out += "\"series_number\":\"" + jsonEscape(e.seriesNumber) + "\",";
      out += "\"description\":\"" + jsonEscape(e.description) + "\",";
      out += "\"modality\":\"" + jsonEscape(e.modality) + "\",";
      out += "\"folder\":\"" + jsonEscape(e.folder) + "\",";
      out += "\"first_path\":\"" + jsonEscape(e.firstPath) + "\",";
      out += "\"slice_count\":" + std::to_string(e.sliceCount);
      out += "}";
    }
    out += "]";
  }
  out += "}";
  return out;
}

#ifdef __linux__
bool runModuleCommand(const std::vector<std::string>& argv, const std::string& workdir,
                      unsigned timeoutMs, int& exitCode, std::string& output, std::string& error) {
  exitCode = -1;
  output.clear();
  error.clear();
  pid_t pid;
  int fd;
  if (!spawnModule(argv, workdir, pid, fd, error)) return false;
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
  pollfd pipe{fd, POLLIN, 0};
  char buffer[8192];
  constexpr std::size_t logLimit = 512 * 1024;
  for (;;) {
    if (timeoutMs && Clock::now() >= deadline) {
      error = "таймаут команды: " + argv.front();
      break;
    }
    if (pipe.fd < 0) {
      // stdout мог закрыться задолго до завершения процесса.
      int status = 0;
      const pid_t waited = ::waitpid(pid, &status, WNOHANG);
      if (waited == pid) {
        exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        return true;
      }
      if (waited < 0 && errno != EINTR) {
        error = std::strerror(errno);
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }
    const int ready = ::poll(&pipe, 1, 50);
    if (ready == 0 || (ready < 0 && errno == EINTR)) continue;
    const ssize_t n = ready < 0 ? -1 : ::read(fd, buffer, sizeof(buffer));
    if (n < 0) {
      if (errno == EINTR) continue;
      error = std::strerror(errno);
      break;
    }
    if (!n) {
      ::close(fd);
      pipe.fd = -1;
      continue;
    }
    // Дочитываем канал даже при длинном выводе pip; сохраняем конец с ошибкой.
    output.append(buffer, n);
    if (output.size() > logLimit) output.erase(0, output.size() - logLimit);
  }
  if (pipe.fd >= 0) ::close(fd);
  ::kill(-pid, SIGKILL);
  reapModule(pid);
  return false;
}
#endif

struct ToolHost::Impl {
  std::mutex mutex;
  std::vector<ToolEvent> events;
  std::size_t consumed = 0;
  std::string state = "idle";
  int code = 0;
  std::thread reader;
#ifdef _WIN32
  HANDLE process = nullptr;
  HANDLE outRead = nullptr;
#else
  pid_t pid = -1;
  int outRead = -1;
#endif

  void push(const ToolEvent& event) {
    std::lock_guard<std::mutex> lock(mutex);
    if (state == "cancelled") return;
    events.push_back(event);
    // done не означает EOF: дочитываем результаты и проверяем реальный код выхода.
    if (event.type == ToolEventType::Done && event.code != 0) {
      code = event.code;
    } else if (event.type == ToolEventType::Error) {
      code = event.code != 0 ? event.code : 1;
    }
  }

  void finish(int exitCode) {
    if (state == "running") {
      if (!code) code = exitCode;
      state = code == 0 ? "done" : "failed";
    }
  }
};

ToolHost::ToolHost() : impl_(std::make_unique<Impl>()) {}

ToolHost::~ToolHost() {
  cancel();
  if (impl_->reader.joinable()) impl_->reader.join();
#ifdef _WIN32
  if (impl_->process) CloseHandle(impl_->process);
  if (impl_->outRead) CloseHandle(impl_->outRead);
#else
  if (impl_->outRead >= 0) ::close(impl_->outRead);
#endif
}

bool ToolHost::start(const ToolManifest& tool, const std::vector<std::string>& extraArgs,
                     std::string& error) {
  if (running()) { error = "предыдущий инструмент ещё работает"; return false; }
  if (tool.command.empty()) { error = "не задан command"; return false; }

#ifdef _WIN32
  const std::string commandLine = buildToolCommandLine(tool, extraArgs);
#else
  std::vector<std::string> argv;
  argv.push_back(tool.command);
  for (const std::string& arg : tool.args) argv.push_back(arg);
  for (const std::string& arg : extraArgs) argv.push_back(arg);
#endif

  if (impl_->reader.joinable()) impl_->reader.join();

  // Состояние сбрасывается здесь же: cancel() мог оставить cancelled.
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->events.clear();
  impl_->consumed = 0;
  impl_->state = "running";
  impl_->code = 0;
#ifdef _WIN32
  if (impl_->process) { CloseHandle(impl_->process); impl_->process = nullptr; }
  if (impl_->outRead) { CloseHandle(impl_->outRead); impl_->outRead = nullptr; }
#else
  if (impl_->outRead >= 0) { ::close(impl_->outRead); impl_->outRead = -1; }
#endif

#ifdef _WIN32
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE outWrite = nullptr;
  if (!CreatePipe(&impl_->outRead, &outWrite, &sa, 0)) {
    error = "CreatePipe не удался";
    impl_->state = "failed";
    return false;
  }
  SetHandleInformation(impl_->outRead, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = outWrite;
  startup.hStdError = outWrite;
  PROCESS_INFORMATION info{};
  std::wstring wide = utf8ToWide(commandLine);
  const std::wstring workdir = utf8ToWide(tool.workdir);
  std::vector<wchar_t> environment = childEnvironmentUtf8();
  const bool ok = CreateProcessW(nullptr, wide.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(),
                                 workdir.empty() ? nullptr : workdir.c_str(),
                                 &startup, &info) != FALSE;
  CloseHandle(outWrite);
  if (!ok) {
    CloseHandle(impl_->outRead);
    impl_->outRead = nullptr;
    error = "CreateProcessW не удался: " + commandLine;
    impl_->state = "failed";
    return false;
  }
  CloseHandle(info.hThread);
  impl_->process = info.hProcess;
#elif defined(__linux__)
  if (!spawnModule(argv, tool.workdir, impl_->pid, impl_->outRead, error)) {
    impl_->state = "failed";
    impl_->code = 1;
    return false;
  }
#else
  int fds[2] = {-1, -1};
  if (::pipe(fds) != 0) {
    error = "pipe не удался";
    impl_->state = "failed";
    return false;
  }
  impl_->pid = ::fork();
  if (impl_->pid < 0) {
    ::close(fds[0]); ::close(fds[1]);
    error = "fork не удался";
    impl_->state = "failed";
    return false;
  }
  if (impl_->pid == 0) {
    ::dup2(fds[1], STDOUT_FILENO);
    ::dup2(fds[1], STDERR_FILENO);
    ::close(fds[0]);
    ::close(fds[1]);
    if (!tool.workdir.empty() && ::chdir(tool.workdir.c_str()) != 0) _exit(127);
    std::vector<char*> raw;
    for (std::string& arg : argv) raw.push_back(arg.data());
    raw.push_back(nullptr);
    ::execvp(raw[0], raw.data());
    _exit(127);
  }
  ::close(fds[1]);
  impl_->outRead = fds[0];
#endif
  impl_->reader = std::thread([this]() {
    std::string pending;
    char buffer[4096];
    for (;;) {
#ifdef _WIN32
      DWORD got = 0;
      const bool ok = ReadFile(impl_->outRead, buffer, sizeof(buffer), &got, nullptr) != FALSE;
      const std::size_t count = ok ? got : 0;
#else
      const ssize_t got = ::read(impl_->outRead, buffer, sizeof(buffer));
      if (got < 0 && errno == EINTR) continue;
      const std::size_t count = got > 0 ? static_cast<std::size_t>(got) : 0;
#endif
      if (count == 0) break;
      pending.append(buffer, count);
      std::size_t newline = std::string::npos;
      while ((newline = pending.find('\n')) != std::string::npos) {
        std::string line = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        ToolEvent event;
        std::string parseError;
        if (parseToolEvent(line, event, parseError)) impl_->push(event);
      }
    }
    if (!pending.empty()) {
      ToolEvent event;
      std::string parseError;
      if (parseToolEvent(pending, event, parseError)) impl_->push(event);
    }
    int exitCode = 0;
#ifdef _WIN32
    WaitForSingleObject(impl_->process, INFINITE);
    DWORD code = 0;
    if (GetExitCodeProcess(impl_->process, &code)) exitCode = static_cast<int>(code);
    std::lock_guard<std::mutex> lock(impl_->mutex);
#elif defined(__linux__)
    // До взятия mutex PID остаётся занят: cancel() не заденет чужую группу.
    siginfo_t info{};
    while (::waitid(P_PID, impl_->pid, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
    std::lock_guard<std::mutex> lock(impl_->mutex);
    exitCode = reapModule(impl_->pid);
    impl_->pid = -1;
    ::close(impl_->outRead);
    impl_->outRead = -1;
#else
    int status = 0;
    if (::waitpid(impl_->pid, &status, 0) == impl_->pid) {
      exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    } else {
      exitCode = 1;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
#endif
    impl_->finish(exitCode);
  });
  return true;
}

ToolJobSnapshot ToolHost::poll() {
  ToolJobSnapshot snapshot;
  std::lock_guard<std::mutex> lock(impl_->mutex);
  snapshot.state = impl_->state;
  snapshot.code = impl_->code;
  snapshot.total = impl_->events.size();
  if (impl_->consumed < impl_->events.size()) {
    snapshot.events.assign(impl_->events.begin() + static_cast<std::ptrdiff_t>(impl_->consumed),
                           impl_->events.end());
    impl_->consumed = impl_->events.size();
  }
  return snapshot;
}

bool ToolHost::running() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->state == "running";
}

bool ToolHost::cancel() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->state != "running") return false;
  impl_->state = "cancelled";
#ifdef _WIN32
  if (impl_->process) TerminateProcess(impl_->process, 1);
#elif defined(__linux__)
  // Пайплайн и его рабочие процессы могут держать stdout даже после выхода адаптера.
  if (impl_->pid > 0) ::kill(-impl_->pid, SIGKILL);
#else
  if (impl_->pid > 0) ::kill(impl_->pid, SIGTERM);
#endif
  return true;
}

std::string paradigmLabel(const ToolManifest& tool, const std::string& value) {
  for (std::size_t i = 0; i < tool.paradigmOptions.size(); ++i) {
    if (tool.paradigmOptions[i] == value) {
      return i < tool.paradigmLabels.size() ? tool.paradigmLabels[i] : value;
    }
  }
  return value;
}

}  // namespace pet
