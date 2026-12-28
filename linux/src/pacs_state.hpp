// PACS configuration loader and persistent search state for native Linux pet-viewer.
// Reuses core/include/dicom_net.hpp directly and preserves search filters, selected node,
// study list, selected row, scroll offset, and series list across closing/reopening the PACS modal.
//
// Node list: persisted in ~/.config/pet-viewer/pacs_servers.json. On first start (file missing or
// empty) the same defaults as the Windows pet-viewer are used (native/src/pacs_dialog.hpp fallback
// list == packaging/pacs-nodes.txt); if a legacy pacs-nodes.txt exists it is imported instead.

#pragma once

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "dicom_net.hpp"

namespace pvpacs {

// ---------------------------------------------------------------- tiny JSON helpers
namespace js {
inline void skipWs(const std::string& s, std::size_t& i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
}
inline bool parseString(const std::string& s, std::size_t& i, std::string& out) {
  skipWs(s, i);
  if (i >= s.size() || s[i] != '"') return false;
  ++i;
  out.clear();
  while (i < s.size() && s[i] != '"') {
    if (s[i] == '\\' && i + 1 < s.size()) {
      const char e = s[i + 1];
      if (e == 'n') out.push_back('\n');
      else if (e == 't') out.push_back('\t');
      else if (e == 'u') { i += 4; }  // non-ASCII escapes are not used by PACS configs
      else out.push_back(e);
      i += 2;
    } else {
      out.push_back(s[i++]);
    }
  }
  if (i >= s.size()) return false;
  ++i;
  return true;
}
inline std::string escape(const std::string& v) {
  std::string o;
  for (char c : v) {
    if (c == '"' || c == '\\') o.push_back('\\');
    o.push_back(c);
  }
  return o;
}
// Finds "key" at top level-ish and returns the position right after ':'.
inline bool findKey(const std::string& s, const std::string& key, std::size_t& pos) {
  const std::string k = "\"" + key + "\"";
  std::size_t at = s.find(k);
  if (at == std::string::npos) return false;
  at += k.size();
  skipWs(s, at);
  if (at >= s.size() || s[at] != ':') return false;
  pos = at + 1;
  return true;
}
}  // namespace js

struct PacsUiState {
  bool open = false;
  std::string localAe = "PETVIEWER";
  std::uint16_t localPort = 104;
  std::vector<pet::PacsNode> nodes;
  int selectedNode = 0;
  std::string configPath;
  std::string configSource;

  // Persistent search filters & results (preserved when closing/reopening PACS dialog).
  std::string datePreset = "Сегодня";  // Сегодня, Вчера, 7 дней, 30 дней, Все
  std::string modalityFilter = "";     // "", CT, PT, MR
  std::string patientQuery = "";
  std::string patientIdQuery = "";
  int activeField = 0;                 // 0 = none, 1 = patientQuery (ФИО), 2 = patientIdQuery (ID)
  int seriesScrollOffset = 0;
  std::vector<pet::PacsStudy> studies;
  int selectedStudy = -1;
  int scrollOffset = 0;
  std::vector<pet::PacsSeries> series;
  int selectedSeries = -1;
  std::string statusLine = "Выберите сервер PACS и нажмите «Поиск»";

  // Same fallback list as Windows native/src/pacs_dialog.hpp (example node, RFC 5737 address).
  static std::vector<pet::PacsNode> defaultNodes() {
    return {
        {"PACS_EXAMPLE", "192.0.2.10", 4242},
    };
  }

  static std::filesystem::path configDir() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
      return std::filesystem::path(xdg) / "pet-viewer";
    }
    if (const char* home = std::getenv("HOME")) {
      return std::filesystem::path(home) / ".config/pet-viewer";
    }
    return std::filesystem::path(".");
  }

  static std::string readFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  }

  bool parseJson(const std::string& text) {
    std::vector<pet::PacsNode> parsed;
    std::size_t pos = 0;
    std::string v;
    if (js::findKey(text, "localAe", pos) && js::parseString(text, pos, v) && !v.empty())
      localAe = v;
    if (js::findKey(text, "localPort", pos)) {
      js::skipWs(text, pos);
      const int port = std::atoi(text.c_str() + pos);
      if (port > 0 && port < 65536) localPort = static_cast<std::uint16_t>(port);
    }
    if (!js::findKey(text, "servers", pos)) return false;
    js::skipWs(text, pos);
    if (pos >= text.size() || text[pos] != '[') return false;
    ++pos;
    while (pos < text.size()) {
      js::skipWs(text, pos);
      if (pos < text.size() && text[pos] == ']') break;
      if (pos < text.size() && text[pos] == ',') {
        ++pos;
        continue;
      }
      if (pos >= text.size() || text[pos] != '{') break;
      const std::size_t end = text.find('}', pos);
      if (end == std::string::npos) break;
      const std::string obj = text.substr(pos, end - pos + 1);
      pos = end + 1;
      pet::PacsNode n;
      std::size_t p2 = 0;
      std::string f;
      if ((js::findKey(obj, "ae", p2) || js::findKey(obj, "aeTitle", p2)) &&
          js::parseString(obj, p2, f))
        n.aeTitle = f;
      if ((js::findKey(obj, "host", p2) || js::findKey(obj, "ip", p2)) &&
          js::parseString(obj, p2, f))
        n.host = f;
      int port = 104;
      if (js::findKey(obj, "port", p2)) {
        js::skipWs(obj, p2);
        if (p2 < obj.size() && obj[p2] == '"') {
          if (js::parseString(obj, p2, f)) port = std::atoi(f.c_str());
        } else {
          port = std::atoi(obj.c_str() + p2);
        }
      }
      if (port <= 0 || port > 65535) port = 104;
      n.port = static_cast<std::uint16_t>(port);
      if (!n.aeTitle.empty() && !n.host.empty()) parsed.push_back(n);
    }
    if (parsed.empty()) return false;
    nodes = std::move(parsed);
    return true;
  }

  // Legacy "AE|host|port" text format (packaging/pacs-nodes.txt, Windows pet-viewer).
  bool parseNodesTxt(const std::string& text) {
    std::vector<pet::PacsNode> parsed;
    std::istringstream in(text);
    std::string line;
    std::string lae = localAe;
    int lport = localPort;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty() || line[0] == '#') continue;
      std::stringstream ss(line);
      std::string a, b, c;
      if (!std::getline(ss, a, '|') || !std::getline(ss, b, '|')) continue;
      std::getline(ss, c, '|');
      const int port = std::atoi(c.c_str());
      if (a == "local") {
        if (!b.empty()) lae = b;
        if (port > 0 && port < 65536) lport = port;
        continue;
      }
      if (a.empty() || b.empty() || port <= 0 || port > 65535) continue;
      pet::PacsNode n;
      n.aeTitle = a;
      n.host = b;
      n.port = static_cast<std::uint16_t>(port);
      parsed.push_back(n);
    }
    if (parsed.empty()) return false;
    nodes = std::move(parsed);
    localAe = lae;
    localPort = static_cast<std::uint16_t>(lport);
    return true;
  }

  bool saveJson() const {
    std::error_code ec;
    std::filesystem::create_directories(configDir(), ec);
    const std::filesystem::path path = configDir() / "pacs_servers.json";
    const std::filesystem::path tmp = configDir() / "pacs_servers.json.tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << "{\n  \"localAe\": \"" << js::escape(localAe) << "\",\n  \"localPort\": " << localPort
        << ",\n  \"servers\": [\n";
    for (std::size_t i = 0; i < nodes.size(); ++i) {
      out << "    {\"ae\": \"" << js::escape(nodes[i].aeTitle) << "\", \"host\": \""
          << js::escape(nodes[i].host) << "\", \"port\": " << nodes[i].port << "}"
          << (i + 1 < nodes.size() ? "," : "") << "\n";
    }
    out << "  ]\n}\n";
    out.close();
    std::filesystem::rename(tmp, path, ec);
    return !ec;
  }

  void loadConfig() {
    nodes.clear();
    const std::filesystem::path jsonPath = configDir() / "pacs_servers.json";
    configPath = jsonPath.string();
    if (std::filesystem::exists(jsonPath) && parseJson(readFile(jsonPath))) {
      configSource = "json";
    } else {
      std::vector<std::filesystem::path> legacy;
      legacy.push_back(configDir() / "pacs-nodes.txt");
      char exe[4096] = {0};
      const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
      if (n > 0) legacy.push_back(std::filesystem::path(exe).parent_path() / "pacs-nodes.txt");
      legacy.push_back("pacs-nodes.txt");
      legacy.push_back("packaging/pacs-nodes.txt");
      if (const char* home = std::getenv("HOME")) {
        legacy.push_back(std::filesystem::path(home) / "Загрузки/pacs-nodes.txt");
        legacy.push_back(std::filesystem::path(home) / "Downloads/pacs-nodes.txt");
      }
      for (const auto& p : legacy) {
        if (std::filesystem::exists(p) && parseNodesTxt(readFile(p))) {
          configSource = "imported:" + p.string();
          break;
        }
      }
      if (nodes.empty()) {
        nodes = defaultNodes();
        localAe = "PETVIEWER";
        localPort = 104;
        configSource = "defaults";
      }
      saveJson();  // auto-create ~/.config/pet-viewer/pacs_servers.json
    }
    if (selectedNode < 0 || selectedNode >= static_cast<int>(nodes.size())) selectedNode = 0;
  }

  static std::string formatYmd(std::time_t t) {
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return std::string(buf);
  }

  static std::string formatDateQuery(const std::string& preset) {
    const std::time_t now = std::time(nullptr);
    if (preset == "Сегодня" || preset == "TODAY") return formatYmd(now);
    if (preset == "Вчера") return formatYmd(now - 86400);
    if (preset == "7 дней" || preset == "WEEK")
      return formatYmd(now - 7 * 86400) + "-" + formatYmd(now);
    if (preset == "30 дней") return formatYmd(now - 30 * 86400) + "-" + formatYmd(now);
    return {};
  }

  static void popUtf8Char(std::string& str) {
    if (str.empty()) return;
    while (!str.empty() && (static_cast<unsigned char>(str.back()) & 0xC0) == 0x80) {
      str.pop_back();
    }
    if (!str.empty()) str.pop_back();
  }

  bool validNode() const {
    return !nodes.empty() && selectedNode >= 0 && selectedNode < static_cast<int>(nodes.size());
  }

  void runEcho() {
    if (!validNode()) {
      statusLine = "Нет настроенных узлов PACS";
      return;
    }
    pet::PacsClient client(localAe);
    std::string err;
    if (client.echo(nodes[selectedNode], err)) {
      statusLine = "C-ECHO " + nodes[selectedNode].aeTitle + " (" + nodes[selectedNode].host +
                   "): OK";
    } else {
      statusLine = "C-ECHO " + nodes[selectedNode].aeTitle + ": ошибка — " + err;
    }
  }

  void runSearch() {
    if (!validNode()) {
      statusLine = "Нет настроенных узлов PACS";
      return;
    }
    pet::PacsClient client(localAe);
    pet::PacsQuery q;
    if (!patientQuery.empty()) q.patientName = "*" + patientQuery + "*";
    if (!patientIdQuery.empty()) q.patientId = "*" + patientIdQuery + "*";
    q.studyDate = formatDateQuery(datePreset);
    std::vector<pet::PacsStudy> raw;
    studies.clear();
    series.clear();
    selectedStudy = -1;
    selectedSeries = -1;
    scrollOffset = 0;
    std::string err;
    if (!client.findStudies(nodes[selectedNode], q, raw, err)) {
      statusLine = "Ошибка PACS (" + nodes[selectedNode].aeTitle + "): " + err;
      return;
    }
    for (const auto& s : raw) {
      if (!modalityFilter.empty() && s.modalities.find(modalityFilter) == std::string::npos) {
        continue;
      }
      studies.push_back(s);
    }
    statusLine = nodes[selectedNode].aeTitle + ": найдено исследований — " +
                 std::to_string(studies.size());
    if (!studies.empty()) {
      selectedStudy = 0;
      loadSeriesForSelected();
    }
  }

  void loadSeriesForSelected() {
    series.clear();
    selectedSeries = -1;
    seriesScrollOffset = 0;
    if (!validNode() || selectedStudy < 0 ||
        selectedStudy >= static_cast<int>(studies.size()))
      return;
    pet::PacsClient client(localAe);
    std::string err;
    client.findSeries(nodes[selectedNode], studies[selectedStudy].studyInstanceUid, series, err);
    if (!series.empty()) selectedSeries = 0;
  }
};

}  // namespace pvpacs
