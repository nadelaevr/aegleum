#pragma once
// Самодостаточный формат сохранения и повторного открытия результатов любого
// модуля pet-viewer.
//
// Структура папки результата:
//   <chosen_dir>/<module_id>-<YYYYMMDD-HHMMSS>/
//     pet-viewer-result.json   — манифест (UTF-8 JSON, format_version = 1)
//     files/                   — копии всех артефактов (.nii.gz, .nii, .csv,
//                                .html, .pdf), чтобы результат не зависел от
//                                временных папок tool-results.
//
// Заголовочный модуль без внешних зависимостей: свой JSON-писатель и
// рекурсивный JSON-парсер (UTF-8, экранирование, \uXXXX).

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pet {

inline constexpr int kModuleResultBundleFormatVersion = 1;
inline constexpr const char* kModuleResultManifestFilename = "pet-viewer-result.json";

struct BundleBaseSeries {
  std::string uid;
  std::string description;
  std::string folder;
  std::string patientName;
  std::string studyDate;
  std::string bundledPath;   // files/base_anatomy.nii.gz (самодостаточная подложка)
  std::string modality;      // MR / CT / PT / ...
  double windowWidth = 0.0;  // 0 = не задано
  double windowLevel = 0.0;
};

struct BundleDynPetThresholds {
  bool present = false;
  double tbr = 2.0;
  double sul = 2.0;
  double deltaTbr = 0.3;
  int minClusterSize = 45;
  double sigTimeFrom = 0.0;
  int maskMetric = 0;   // 0=peak, 1=voxel
  int curveMetric = 0;  // 0=tbrmax, 1=tbrpeak, 2=sulmax
  bool showClassMask[3] = {true, true, true};
};

struct BundleOverlay {
  std::string path;  // при сохранении: исходный путь; в JSON: files/...; при чтении: абсолютный UTF-8
  std::string label;
  std::string palette = "hot";
  double threshold = 0.0;
  double upper = 0.0;
  double defaultThreshold = 0.0;
  double defaultUpper = 0.0;
  double opacity = 1.0;
  bool visible = true;
  bool smooth = true;
};

struct BundleMask {
  std::string path;     // актуальная (отредактированная/эродированная) маска
  std::string rawPath;  // исходная (до эрозии) маска, если отличается
  std::string label;
  std::uint32_t contourBgra = 0x0030E0B4;
  std::uint32_t fillBgra = 0x0024B896;
  double opacity = 1.0;
  bool visible = true;
  int erosionVoxels = 0;
  bool manuallyEdited = false;
};

struct BundleScalar {
  std::string label;
  double value = 0.0;
  std::string unit;
};

struct BundleTable {
  std::string path;
  std::string label;
};

struct BundleCurve {
  std::string label;
  std::vector<std::pair<double, double>> points;
};

struct ModuleResultBundle {
  int formatVersion = kModuleResultBundleFormatVersion;
  std::string moduleId;
  std::string moduleName;
  std::string createdAt;

  BundleBaseSeries baseSeries;

  std::vector<BundleOverlay> overlays;
  int activeOverlayIndex = 0;
  bool compareMode = false;
  int compareLeftIndex = 0;
  int compareRightIndex = 1;
  bool showMap = true;

  std::vector<BundleMask> masks;
  bool showMasks = true;
  bool maskFill = true;
  int savedErosion = 0;
  bool postProcModified = false;
  bool masksManuallyEdited = false;

  std::vector<BundleScalar> scalars;
  std::vector<BundleScalar> originalScalars;
  std::vector<BundleTable> tables;
  BundleCurve curve;

  std::string reportText;
  std::string reportHtmlPath;
  std::string pdfPath;
  bool showReportPanel = true;

  // Нативные интерактивные панели (DynPET, МР-спектроскопия).
  std::string dynPetViewPath;
  std::string dynPetTbr4dPath;
  std::string dynPetBrainMaskPath;
  BundleDynPetThresholds dynPetThresholds;
  std::string mrsViewPath;
  // fmri_view.json внутри files/fmri_view/ (рядом лежат z/t/атласы по относительным путям).
  std::string fmriViewPath;

  // Заполняется при сохранении и загрузке: полный путь к pet-viewer-result.json.
  std::string manifestPath;
};

inline std::string bundlePathToUtf8(const std::filesystem::path& path) {
  const std::u8string u8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline std::filesystem::path bundleUtf8ToPath(const std::string& utf8) {
  const std::u8string u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
  return std::filesystem::path(u8);
}

inline std::string bundleNowIso8601() {
  const std::time_t now = std::time(nullptr);
  std::tm tmBuf{};
#ifdef _WIN32
  localtime_s(&tmBuf, &now);
#else
  localtime_r(&now, &tmBuf);
#endif
  char buf[80];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d",
                tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
  return std::string(buf);
}

inline std::string bundleNowCompact() {
  const std::time_t now = std::time(nullptr);
  std::tm tmBuf{};
#ifdef _WIN32
  localtime_s(&tmBuf, &now);
#else
  localtime_r(&now, &tmBuf);
#endif
  char buf[80];
  std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
                tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
  return std::string(buf);
}

inline std::string makeBundleFolderName(const std::string& moduleId,
                                        const std::string& timestampCompact = {}) {
  std::string slug;
  for (unsigned char ch : moduleId) {
    if (std::isalnum(ch) || ch == '-' || ch == '_') {
      slug.push_back(static_cast<char>(ch));
    } else if (ch == ' ' || ch == '.') {
      slug.push_back('-');
    }
  }
  if (slug.empty()) slug = "module-result";
  const std::string ts = timestampCompact.empty() ? bundleNowCompact() : timestampCompact;
  return slug + "-" + ts;
}

inline bool isModuleResultPath(const std::filesystem::path& p) {
  std::error_code ec;
  if (std::filesystem::is_directory(p, ec)) {
    return std::filesystem::is_regular_file(p / kModuleResultManifestFilename, ec);
  }
  if (!std::filesystem::is_regular_file(p, ec)) return false;
  std::string name = bundlePathToUtf8(p.filename());
  std::transform(name.begin(), name.end(), name.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (name == kModuleResultManifestFilename) return true;
  const std::string suffix = ".pvres.json";
  return name.size() >= suffix.size() &&
         name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

namespace bundle_detail {

inline std::string jsonEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char hex[8];
          std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(c));
          out += hex;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

inline std::string jsonNumber(double v) {
  if (!std::isfinite(v)) return "0";
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.12g", v);
  return std::string(buf);
}

inline std::string jsonHexColor(std::uint32_t bgra) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "#%06X", static_cast<unsigned>(bgra & 0x00FFFFFFu));
  return jsonEscape(std::string(buf));
}

inline bool parseHexColor(const std::string& s, std::uint32_t& out) {
  std::size_t pos = 0;
  if (!s.empty() && s[0] == '#') pos = 1;
  else if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) pos = 2;
  if (pos >= s.size()) return false;
  char* endPtr = nullptr;
  const unsigned long val = std::strtoul(s.c_str() + pos, &endPtr, 16);
  if (endPtr == s.c_str() + pos) return false;
  out = static_cast<std::uint32_t>(val & 0x00FFFFFFu);
  return true;
}

inline std::string lowerAscii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

inline std::string artifactExtension(const std::filesystem::path& p) {
  const std::string fname = lowerAscii(bundlePathToUtf8(p.filename()));
  if (fname.size() > 7 && fname.compare(fname.size() - 7, 7, ".nii.gz") == 0) {
    return ".nii.gz";
  }
  const std::string ext = bundlePathToUtf8(p.extension());
  return ext;
}

inline bool copyArtifactToFilesDir(const std::filesystem::path& srcPath,
                                   const std::filesystem::path& bundleDir,
                                   const std::string& prefix,
                                   int& counter,
                                   std::map<std::string, std::string>& copiedMap,
                                   std::string& outRelPath,
                                   std::string& error) {
  outRelPath.clear();
  if (srcPath.empty()) return true;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(srcPath, ec)) {
    return true;
  }

  const std::filesystem::path filesDir = bundleDir / "files";
  std::filesystem::create_directories(filesDir, ec);
  if (ec) {
    error = "не удалось создать папку files: " + ec.message();
    return false;
  }

  const std::filesystem::path absSrc = std::filesystem::weakly_canonical(srcPath, ec);
  const std::string key = bundlePathToUtf8(ec ? srcPath : absSrc);
  if (auto it = copiedMap.find(key); it != copiedMap.end()) {
    outRelPath = it->second;
    return true;
  }

  // Если файл уже лежит внутри bundleDir/files — не копируем сам в себя.
  const std::filesystem::path absFiles = std::filesystem::weakly_canonical(filesDir, ec);
  if (!ec) {
    const std::string srcStr = bundlePathToUtf8(absSrc);
    const std::string filesStr = bundlePathToUtf8(absFiles);
    if (srcStr.size() > filesStr.size() &&
        srcStr.compare(0, filesStr.size(), filesStr) == 0 &&
        (srcStr[filesStr.size()] == '/' || srcStr[filesStr.size()] == '\\')) {
      std::string rel = "files/" + srcStr.substr(filesStr.size() + 1);
      std::replace(rel.begin(), rel.end(), '\\', '/');
      copiedMap[key] = rel;
      outRelPath = rel;
      return true;
    }
  }

  const std::string ext = artifactExtension(srcPath);
  const std::string destName = prefix + "_" + std::to_string(counter++) + ext;
  const std::filesystem::path destPath = filesDir / bundleUtf8ToPath(destName);

  ec.clear();
  std::filesystem::copy_file(srcPath, destPath, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    error = "не удалось скопировать артефакт " + bundlePathToUtf8(srcPath) + ": " + ec.message();
    return false;
  }
  outRelPath = "files/" + destName;
  copiedMap[key] = outRelPath;
  return true;
}

inline bool copyNamedArtifactToFilesDir(const std::filesystem::path& srcPath,
                                        const std::filesystem::path& bundleDir,
                                        const std::string& baseNameNoExt,
                                        std::map<std::string, std::string>& copiedMap,
                                        std::string& outRelPath,
                                        std::string& error) {
  outRelPath.clear();
  if (srcPath.empty()) return true;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(srcPath, ec)) {
    return true;
  }

  const std::filesystem::path filesDir = bundleDir / "files";
  std::filesystem::create_directories(filesDir, ec);
  if (ec) {
    error = "не удалось создать папку files: " + ec.message();
    return false;
  }

  const std::filesystem::path absSrc = std::filesystem::weakly_canonical(srcPath, ec);
  const std::string key = bundlePathToUtf8(ec ? srcPath : absSrc);
  if (auto it = copiedMap.find(key); it != copiedMap.end()) {
    outRelPath = it->second;
    return true;
  }

  const std::filesystem::path absFiles = std::filesystem::weakly_canonical(filesDir, ec);
  if (!ec) {
    const std::string srcStr = bundlePathToUtf8(absSrc);
    const std::string filesStr = bundlePathToUtf8(absFiles);
    if (srcStr.size() > filesStr.size() &&
        srcStr.compare(0, filesStr.size(), filesStr) == 0 &&
        (srcStr[filesStr.size()] == '/' || srcStr[filesStr.size()] == '\\')) {
      std::string rel = "files/" + srcStr.substr(filesStr.size() + 1);
      std::replace(rel.begin(), rel.end(), '\\', '/');
      copiedMap[key] = rel;
      outRelPath = rel;
      return true;
    }
  }

  const std::string ext = artifactExtension(srcPath);
  const std::string destName = baseNameNoExt + ext;
  const std::filesystem::path destPath = filesDir / bundleUtf8ToPath(destName);

  ec.clear();
  std::filesystem::copy_file(srcPath, destPath, std::filesystem::copy_options::overwrite_existing, ec);
  if (ec) {
    error = "не удалось скопировать артефакт " + bundlePathToUtf8(srcPath) + ": " + ec.message();
    return false;
  }
  outRelPath = "files/" + destName;
  copiedMap[key] = outRelPath;
  return true;
}

// Минимальный DOM для разбора JSON.
struct JsonVal {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool boolVal = false;
  double numVal = 0.0;
  std::string strVal;
  std::vector<JsonVal> arrVal;
  std::map<std::string, JsonVal> objVal;

  const JsonVal* get(const std::string& key) const {
    if (type != Type::Object) return nullptr;
    auto it = objVal.find(key);
    return it == objVal.end() ? nullptr : &it->second;
  }
  std::string asString(const std::string& fallback = {}) const {
    return type == Type::String ? strVal : fallback;
  }
  double asNumber(double fallback = 0.0) const {
    return type == Type::Number ? numVal : fallback;
  }
  int asInt(int fallback = 0) const {
    return type == Type::Number ? static_cast<int>(std::llround(numVal)) : fallback;
  }
  bool asBool(bool fallback = false) const {
    if (type == Type::Bool) return boolVal;
    if (type == Type::Number) return numVal != 0.0;
    return fallback;
  }
};

class JsonParser {
 public:
  explicit JsonParser(const std::string& src) : s_(src) {}

  bool parse(JsonVal& out, std::string& err) {
    skipWs();
    if (!parseValue(out, err)) return false;
    skipWs();
    if (pos_ != s_.size()) {
      err = "лишние символы в конце JSON на позиции " + std::to_string(pos_);
      return false;
    }
    return true;
  }

 private:
  const std::string& s_;
  std::size_t pos_ = 0;

  void skipWs() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
      ++pos_;
    }
  }

  static void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
      out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }

  bool parseHex4(std::uint32_t& out) {
    if (pos_ + 4 > s_.size()) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = s_[pos_++];
      out <<= 4;
      if (c >= '0' && c <= '9') out |= static_cast<std::uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint32_t>(c - 'A' + 10);
      else return false;
    }
    return true;
  }

  bool parseString(std::string& out, std::string& err) {
    if (pos_ >= s_.size() || s_[pos_] != '"') {
      err = "ожидалась строка JSON";
      return false;
    }
    ++pos_;
    out.clear();
    while (pos_ < s_.size()) {
      const char c = s_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= s_.size()) {
          err = "обрыв escape-последовательности в JSON";
          return false;
        }
        const char e = s_[pos_++];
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
            std::uint32_t cp = 0;
            if (!parseHex4(cp)) {
              err = "некорректный \\uXXXX в JSON";
              return false;
            }
            if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 2 <= s_.size() &&
                s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
              pos_ += 2;
              std::uint32_t low = 0;
              if (!parseHex4(low)) {
                err = "некорректная суррогатная пара в JSON";
                return false;
              }
              cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
            }
            appendUtf8(out, cp);
            break;
          }
          default:
            err = "неизвестная escape-последовательность в JSON";
            return false;
        }
      } else {
        out.push_back(c);
      }
    }
    err = "незакрытая строка в JSON";
    return false;
  }

  bool parseNumber(double& out, std::string& err) {
    const std::size_t start = pos_;
    if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
    if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      err = "некорректное число в JSON";
      return false;
    }
    while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    const std::string token = s_.substr(start, pos_ - start);
    char* endPtr = nullptr;
    out = std::strtod(token.c_str(), &endPtr);
    if (endPtr != token.c_str() + token.size()) {
      err = "ошибка разбора числа в JSON: " + token;
      return false;
    }
    return true;
  }

  bool parseArray(JsonVal& out, std::string& err) {
    out.type = JsonVal::Type::Array;
    ++pos_;  // '['
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (pos_ < s_.size()) {
      JsonVal elem;
      skipWs();
      if (!parseValue(elem, err)) return false;
      out.arrVal.push_back(std::move(elem));
      skipWs();
      if (pos_ < s_.size() && s_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < s_.size() && s_[pos_] == ']') {
        ++pos_;
        return true;
      }
      err = "ожидалась ',' или ']' в массиве JSON";
      return false;
    }
    err = "незакрытый массив в JSON";
    return false;
  }

  bool parseObject(JsonVal& out, std::string& err) {
    out.type = JsonVal::Type::Object;
    ++pos_;  // '{'
    skipWs();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (pos_ < s_.size()) {
      skipWs();
      std::string key;
      if (!parseString(key, err)) return false;
      skipWs();
      if (pos_ >= s_.size() || s_[pos_] != ':') {
        err = "ожидалось ':' после ключа JSON";
        return false;
      }
      ++pos_;
      skipWs();
      JsonVal val;
      if (!parseValue(val, err)) return false;
      out.objVal[std::move(key)] = std::move(val);
      skipWs();
      if (pos_ < s_.size() && s_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < s_.size() && s_[pos_] == '}') {
        ++pos_;
        return true;
      }
      err = "ожидалась ',' или '}' в объекте JSON";
      return false;
    }
    err = "незакрытый объект в JSON";
    return false;
  }

  bool parseValue(JsonVal& out, std::string& err) {
    skipWs();
    if (pos_ >= s_.size()) {
      err = "неожиданный конец JSON";
      return false;
    }
    const char c = s_[pos_];
    if (c == '{') return parseObject(out, err);
    if (c == '[') return parseArray(out, err);
    if (c == '"') {
      out.type = JsonVal::Type::String;
      return parseString(out.strVal, err);
    }
    if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
      out.type = JsonVal::Type::Bool;
      out.boolVal = true;
      pos_ += 4;
      return true;
    }
    if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
      out.type = JsonVal::Type::Bool;
      out.boolVal = false;
      pos_ += 5;
      return true;
    }
    if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
      out.type = JsonVal::Type::Null;
      pos_ += 4;
      return true;
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      out.type = JsonVal::Type::Number;
      return parseNumber(out.numVal, err);
    }
    err = std::string("неожиданный символ в JSON: '") + c + "'";
    return false;
  }
};

inline std::string resolveBundlePath(const std::filesystem::path& baseDir,
                                     const std::string& maybeRel) {
  if (maybeRel.empty()) return {};
  const std::filesystem::path p = bundleUtf8ToPath(maybeRel);
  if (p.is_absolute()) return bundlePathToUtf8(p);
  return bundlePathToUtf8(baseDir / p);
}

}  // namespace bundle_detail

inline std::string serializeModuleResultBundleJson(const ModuleResultBundle& b) {
  using namespace bundle_detail;
  std::ostringstream os;
  os << "{\n";
  os << "  \"format_version\": " << b.formatVersion << ",\n";
  os << "  \"module_id\": " << jsonEscape(b.moduleId) << ",\n";
  os << "  \"module_name\": " << jsonEscape(b.moduleName) << ",\n";
  os << "  \"created_at\": " << jsonEscape(b.createdAt) << ",\n";

  os << "  \"base_series\": {\n";
  os << "    \"uid\": " << jsonEscape(b.baseSeries.uid) << ",\n";
  os << "    \"description\": " << jsonEscape(b.baseSeries.description) << ",\n";
  os << "    \"folder\": " << jsonEscape(b.baseSeries.folder) << ",\n";
  os << "    \"patient_name\": " << jsonEscape(b.baseSeries.patientName) << ",\n";
  os << "    \"study_date\": " << jsonEscape(b.baseSeries.studyDate);
  if (!b.baseSeries.bundledPath.empty()) {
    os << ",\n    \"bundled_path\": " << jsonEscape(b.baseSeries.bundledPath);
  }
  if (!b.baseSeries.modality.empty()) {
    os << ",\n    \"modality\": " << jsonEscape(b.baseSeries.modality);
  }
  if (b.baseSeries.windowWidth > 0.0) {
    os << ",\n    \"window_width\": " << jsonNumber(b.baseSeries.windowWidth);
    os << ",\n    \"window_level\": " << jsonNumber(b.baseSeries.windowLevel);
  }
  os << "\n  },\n";

  os << "  \"active_overlay_index\": " << b.activeOverlayIndex << ",\n";
  os << "  \"compare_mode\": " << (b.compareMode ? "true" : "false") << ",\n";
  os << "  \"compare_left_index\": " << b.compareLeftIndex << ",\n";
  os << "  \"compare_right_index\": " << b.compareRightIndex << ",\n";
  os << "  \"show_map\": " << (b.showMap ? "true" : "false") << ",\n";

  os << "  \"overlays\": [\n";
  for (std::size_t i = 0; i < b.overlays.size(); ++i) {
    const BundleOverlay& o = b.overlays[i];
    os << "    {\n";
    os << "      \"path\": " << jsonEscape(o.path) << ",\n";
    os << "      \"label\": " << jsonEscape(o.label) << ",\n";
    os << "      \"palette\": " << jsonEscape(o.palette) << ",\n";
    os << "      \"threshold\": " << jsonNumber(o.threshold) << ",\n";
    os << "      \"upper\": " << jsonNumber(o.upper) << ",\n";
    os << "      \"default_threshold\": " << jsonNumber(o.defaultThreshold) << ",\n";
    os << "      \"default_upper\": " << jsonNumber(o.defaultUpper) << ",\n";
    os << "      \"opacity\": " << jsonNumber(o.opacity) << ",\n";
    os << "      \"visible\": " << (o.visible ? "true" : "false") << ",\n";
    os << "      \"smooth\": " << (o.smooth ? "true" : "false") << "\n";
    os << "    }" << (i + 1 < b.overlays.size() ? "," : "") << "\n";
  }
  os << "  ],\n";

  os << "  \"show_masks\": " << (b.showMasks ? "true" : "false") << ",\n";
  os << "  \"mask_fill\": " << (b.maskFill ? "true" : "false") << ",\n";
  os << "  \"saved_erosion\": " << b.savedErosion << ",\n";
  os << "  \"post_proc_modified\": " << (b.postProcModified ? "true" : "false") << ",\n";
  os << "  \"masks_manually_edited\": " << (b.masksManuallyEdited ? "true" : "false") << ",\n";

  os << "  \"masks\": [\n";
  for (std::size_t i = 0; i < b.masks.size(); ++i) {
    const BundleMask& m = b.masks[i];
    os << "    {\n";
    os << "      \"path\": " << jsonEscape(m.path) << ",\n";
    os << "      \"raw_path\": " << jsonEscape(m.rawPath) << ",\n";
    os << "      \"label\": " << jsonEscape(m.label) << ",\n";
    os << "      \"color\": " << jsonHexColor(m.contourBgra) << ",\n";
    os << "      \"fill_color\": " << jsonHexColor(m.fillBgra) << ",\n";
    os << "      \"opacity\": " << jsonNumber(m.opacity) << ",\n";
    os << "      \"visible\": " << (m.visible ? "true" : "false") << ",\n";
    os << "      \"erosion_voxels\": " << m.erosionVoxels << ",\n";
    os << "      \"manually_edited\": " << (m.manuallyEdited ? "true" : "false") << "\n";
    os << "    }" << (i + 1 < b.masks.size() ? "," : "") << "\n";
  }
  os << "  ],\n";

  auto writeScalars = [&](const char* key, const std::vector<BundleScalar>& list) {
    os << "  \"" << key << "\": [\n";
    for (std::size_t i = 0; i < list.size(); ++i) {
      const BundleScalar& sc = list[i];
      os << "    {\"label\": " << jsonEscape(sc.label)
         << ", \"value\": " << jsonNumber(sc.value)
         << ", \"unit\": " << jsonEscape(sc.unit) << "}"
         << (i + 1 < list.size() ? "," : "") << "\n";
    }
    os << "  ],\n";
  };
  writeScalars("scalars", b.scalars);
  writeScalars("original_scalars", b.originalScalars);

  os << "  \"tables\": [\n";
  for (std::size_t i = 0; i < b.tables.size(); ++i) {
    const BundleTable& t = b.tables[i];
    os << "    {\"path\": " << jsonEscape(t.path)
       << ", \"label\": " << jsonEscape(t.label) << "}"
       << (i + 1 < b.tables.size() ? "," : "") << "\n";
  }
  os << "  ],\n";

  os << "  \"curve\": {\n";
  os << "    \"label\": " << jsonEscape(b.curve.label) << ",\n";
  os << "    \"points\": [";
  for (std::size_t i = 0; i < b.curve.points.size(); ++i) {
    if (i > 0) os << ", ";
    os << "[" << jsonNumber(b.curve.points[i].first) << ", "
       << jsonNumber(b.curve.points[i].second) << "]";
  }
  os << "]\n";
  os << "  },\n";

  os << "  \"report_text\": " << jsonEscape(b.reportText) << ",\n";
  os << "  \"report_html_path\": " << jsonEscape(b.reportHtmlPath) << ",\n";
  os << "  \"pdf_path\": " << jsonEscape(b.pdfPath) << ",\n";
  os << "  \"show_report_panel\": " << (b.showReportPanel ? "true" : "false");
  if (!b.fmriViewPath.empty()) {
    os << ",\n  \"fmri_view_path\": " << jsonEscape(b.fmriViewPath);
  }
  if (!b.dynPetViewPath.empty()) {
    os << ",\n  \"dynpet_view_path\": " << jsonEscape(b.dynPetViewPath);
  }
  if (!b.dynPetTbr4dPath.empty()) {
    os << ",\n  \"dynpet_tbr_4d_path\": " << jsonEscape(b.dynPetTbr4dPath);
  }
  if (!b.dynPetBrainMaskPath.empty()) {
    os << ",\n  \"dynpet_brain_mask_path\": " << jsonEscape(b.dynPetBrainMaskPath);
  }
  if (b.dynPetThresholds.present) {
    const auto& th = b.dynPetThresholds;
    os << ",\n  \"dynpet_thresholds\": {\n";
    os << "    \"tbr\": " << jsonNumber(th.tbr) << ",\n";
    os << "    \"sul\": " << jsonNumber(th.sul) << ",\n";
    os << "    \"delta_tbr\": " << jsonNumber(th.deltaTbr) << ",\n";
    os << "    \"min_cluster_size\": " << th.minClusterSize << ",\n";
    os << "    \"sig_time_from\": " << jsonNumber(th.sigTimeFrom) << ",\n";
    os << "    \"mask_metric\": " << th.maskMetric << ",\n";
    os << "    \"curve_metric\": " << th.curveMetric << ",\n";
    os << "    \"show_class_mask\": ["
       << (th.showClassMask[0] ? "true" : "false") << ", "
       << (th.showClassMask[1] ? "true" : "false") << ", "
       << (th.showClassMask[2] ? "true" : "false") << "]\n";
    os << "  }";
  }
  if (!b.mrsViewPath.empty()) {
    os << ",\n  \"mrs_view_path\": " << jsonEscape(b.mrsViewPath);
  }
  os << "\n}\n";
  return os.str();
}

inline bool parseModuleResultBundleJson(const std::string& json, ModuleResultBundle& out,
                                        std::string& error) {
  using namespace bundle_detail;
  out = ModuleResultBundle{};
  JsonVal root;
  JsonParser parser(json);
  if (!parser.parse(root, error)) return false;
  if (root.type != JsonVal::Type::Object) {
    error = "корень JSON должен быть объектом";
    return false;
  }

  const JsonVal* fv = root.get("format_version");
  if (!fv || fv->type != JsonVal::Type::Number) {
    error = "в манифесте отсутствует format_version";
    return false;
  }
  out.formatVersion = fv->asInt(0);
  if (out.formatVersion != kModuleResultBundleFormatVersion) {
    error = "неподдерживаемая версия формата результата: " + std::to_string(out.formatVersion);
    return false;
  }

  if (const auto* v = root.get("module_id")) out.moduleId = v->asString();
  if (const auto* v = root.get("module_name")) out.moduleName = v->asString();
  if (const auto* v = root.get("created_at")) out.createdAt = v->asString();

  if (const auto* bs = root.get("base_series"); bs && bs->type == JsonVal::Type::Object) {
    if (const auto* v = bs->get("uid")) out.baseSeries.uid = v->asString();
    if (const auto* v = bs->get("description")) out.baseSeries.description = v->asString();
    if (const auto* v = bs->get("folder")) out.baseSeries.folder = v->asString();
    if (const auto* v = bs->get("patient_name")) out.baseSeries.patientName = v->asString();
    if (const auto* v = bs->get("study_date")) out.baseSeries.studyDate = v->asString();
    if (const auto* v = bs->get("bundled_path")) out.baseSeries.bundledPath = v->asString();
    if (const auto* v = bs->get("modality")) out.baseSeries.modality = v->asString();
    if (const auto* v = bs->get("window_width")) out.baseSeries.windowWidth = v->asNumber(0.0);
    if (const auto* v = bs->get("window_level")) out.baseSeries.windowLevel = v->asNumber(0.0);
  }

  if (const auto* v = root.get("active_overlay_index")) out.activeOverlayIndex = v->asInt(0);
  if (const auto* v = root.get("compare_mode")) out.compareMode = v->asBool(false);
  if (const auto* v = root.get("compare_left_index")) out.compareLeftIndex = v->asInt(0);
  if (const auto* v = root.get("compare_right_index")) out.compareRightIndex = v->asInt(1);
  if (const auto* v = root.get("show_map")) out.showMap = v->asBool(true);

  if (const auto* ovs = root.get("overlays"); ovs && ovs->type == JsonVal::Type::Array) {
    for (const JsonVal& item : ovs->arrVal) {
      if (item.type != JsonVal::Type::Object) continue;
      BundleOverlay o;
      if (const auto* v = item.get("path")) o.path = v->asString();
      if (const auto* v = item.get("label")) o.label = v->asString();
      if (const auto* v = item.get("palette")) o.palette = v->asString("hot");
      if (const auto* v = item.get("threshold")) o.threshold = v->asNumber(0.0);
      if (const auto* v = item.get("upper")) o.upper = v->asNumber(0.0);
      if (const auto* v = item.get("default_threshold")) o.defaultThreshold = v->asNumber(o.threshold);
      if (const auto* v = item.get("default_upper")) o.defaultUpper = v->asNumber(o.upper);
      if (const auto* v = item.get("opacity")) o.opacity = v->asNumber(1.0);
      if (const auto* v = item.get("visible")) o.visible = v->asBool(true);
      if (const auto* v = item.get("smooth")) o.smooth = v->asBool(true);
      out.overlays.push_back(std::move(o));
    }
  }

  if (const auto* v = root.get("show_masks")) out.showMasks = v->asBool(true);
  if (const auto* v = root.get("mask_fill")) out.maskFill = v->asBool(true);
  if (const auto* v = root.get("saved_erosion")) out.savedErosion = v->asInt(0);
  if (const auto* v = root.get("post_proc_modified")) out.postProcModified = v->asBool(false);
  if (const auto* v = root.get("masks_manually_edited")) out.masksManuallyEdited = v->asBool(false);

  if (const auto* mks = root.get("masks"); mks && mks->type == JsonVal::Type::Array) {
    for (const JsonVal& item : mks->arrVal) {
      if (item.type != JsonVal::Type::Object) continue;
      BundleMask m;
      if (const auto* v = item.get("path")) m.path = v->asString();
      if (const auto* v = item.get("raw_path")) m.rawPath = v->asString();
      if (const auto* v = item.get("label")) m.label = v->asString();
      if (const auto* v = item.get("color")) {
        if (v->type == JsonVal::Type::String) parseHexColor(v->strVal, m.contourBgra);
        else if (v->type == JsonVal::Type::Number) m.contourBgra = static_cast<std::uint32_t>(v->numVal);
      }
      if (const auto* v = item.get("fill_color")) {
        if (v->type == JsonVal::Type::String) parseHexColor(v->strVal, m.fillBgra);
        else if (v->type == JsonVal::Type::Number) m.fillBgra = static_cast<std::uint32_t>(v->numVal);
      }
      if (const auto* v = item.get("opacity")) m.opacity = v->asNumber(1.0);
      if (const auto* v = item.get("visible")) m.visible = v->asBool(true);
      if (const auto* v = item.get("erosion_voxels")) m.erosionVoxels = v->asInt(0);
      if (const auto* v = item.get("manually_edited")) m.manuallyEdited = v->asBool(false);
      out.masks.push_back(std::move(m));
    }
  }

  auto readScalars = [&](const char* key, std::vector<BundleScalar>& dst) {
    if (const auto* arr = root.get(key); arr && arr->type == JsonVal::Type::Array) {
      for (const JsonVal& item : arr->arrVal) {
        if (item.type != JsonVal::Type::Object) continue;
        BundleScalar sc;
        if (const auto* v = item.get("label")) sc.label = v->asString();
        if (const auto* v = item.get("value")) sc.value = v->asNumber(0.0);
        if (const auto* v = item.get("unit")) sc.unit = v->asString();
        dst.push_back(std::move(sc));
      }
    }
  };
  readScalars("scalars", out.scalars);
  readScalars("original_scalars", out.originalScalars);

  if (const auto* tbls = root.get("tables"); tbls && tbls->type == JsonVal::Type::Array) {
    for (const JsonVal& item : tbls->arrVal) {
      if (item.type != JsonVal::Type::Object) continue;
      BundleTable t;
      if (const auto* v = item.get("path")) t.path = v->asString();
      if (const auto* v = item.get("label")) t.label = v->asString();
      out.tables.push_back(std::move(t));
    }
  }

  if (const auto* crv = root.get("curve"); crv && crv->type == JsonVal::Type::Object) {
    if (const auto* v = crv->get("label")) out.curve.label = v->asString();
    if (const auto* pts = crv->get("points"); pts && pts->type == JsonVal::Type::Array) {
      for (const JsonVal& pt : pts->arrVal) {
        if (pt.type == JsonVal::Type::Array && pt.arrVal.size() >= 2) {
          out.curve.points.emplace_back(pt.arrVal[0].asNumber(0.0), pt.arrVal[1].asNumber(0.0));
        }
      }
    }
  }

  if (const auto* v = root.get("report_text")) out.reportText = v->asString();
  if (const auto* v = root.get("report_html_path")) out.reportHtmlPath = v->asString();
  if (const auto* v = root.get("pdf_path")) out.pdfPath = v->asString();
  if (const auto* v = root.get("show_report_panel")) out.showReportPanel = v->asBool(true);
  if (const auto* v = root.get("fmri_view_path")) out.fmriViewPath = v->asString();
  if (const auto* v = root.get("dynpet_view_path")) out.dynPetViewPath = v->asString();
  if (const auto* v = root.get("dynpet_tbr_4d_path")) out.dynPetTbr4dPath = v->asString();
  if (const auto* v = root.get("dynpet_brain_mask_path")) out.dynPetBrainMaskPath = v->asString();
  if (const auto* th = root.get("dynpet_thresholds"); th && th->type == JsonVal::Type::Object) {
    out.dynPetThresholds.present = true;
    if (const auto* v = th->get("tbr")) out.dynPetThresholds.tbr = v->asNumber(2.0);
    if (const auto* v = th->get("sul")) out.dynPetThresholds.sul = v->asNumber(2.0);
    if (const auto* v = th->get("delta_tbr")) out.dynPetThresholds.deltaTbr = v->asNumber(0.3);
    if (const auto* v = th->get("min_cluster_size")) out.dynPetThresholds.minClusterSize = v->asInt(45);
    if (const auto* v = th->get("sig_time_from")) out.dynPetThresholds.sigTimeFrom = v->asNumber(0.0);
    if (const auto* v = th->get("mask_metric")) out.dynPetThresholds.maskMetric = v->asInt(0);
    if (const auto* v = th->get("curve_metric")) out.dynPetThresholds.curveMetric = v->asInt(0);
    if (const auto* arr = th->get("show_class_mask"); arr && arr->type == JsonVal::Type::Array) {
      for (std::size_t i = 0; i < 3 && i < arr->arrVal.size(); ++i) {
        out.dynPetThresholds.showClassMask[i] = arr->arrVal[i].asBool(true);
      }
    }
  }
  if (const auto* v = root.get("mrs_view_path")) out.mrsViewPath = v->asString();
  return true;
}

inline bool saveModuleResultBundle(const std::filesystem::path& bundleDir,
                                   const ModuleResultBundle& input,
                                   std::filesystem::path& outManifestPath,
                                   std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(bundleDir, ec);
  if (ec) {
    error = "не удалось создать папку результата: " + ec.message();
    return false;
  }

  ModuleResultBundle saved = input;
  saved.formatVersion = kModuleResultBundleFormatVersion;
  if (saved.createdAt.empty()) saved.createdAt = bundleNowIso8601();

  std::map<std::string, std::string> copiedMap;
  int ovIdx = 0;
  for (BundleOverlay& o : saved.overlays) {
    if (!o.path.empty()) {
      std::string rel;
      if (!bundle_detail::copyArtifactToFilesDir(bundleUtf8ToPath(o.path), bundleDir, "overlay",
                                                 ovIdx, copiedMap, rel, error)) {
        return false;
      }
      o.path = rel;
    }
  }

  int mkIdx = 0;
  for (BundleMask& m : saved.masks) {
    if (!m.path.empty()) {
      std::string rel;
      if (!bundle_detail::copyArtifactToFilesDir(bundleUtf8ToPath(m.path), bundleDir, "mask",
                                                 mkIdx, copiedMap, rel, error)) {
        return false;
      }
      m.path = rel;
    }
    if (!m.rawPath.empty()) {
      std::string rel;
      if (!bundle_detail::copyArtifactToFilesDir(bundleUtf8ToPath(m.rawPath), bundleDir, "mask_raw",
                                                 mkIdx, copiedMap, rel, error)) {
        return false;
      }
      m.rawPath = rel;
    }
  }

  int tblIdx = 0;
  for (BundleTable& t : saved.tables) {
    if (!t.path.empty()) {
      std::string rel;
      if (!bundle_detail::copyArtifactToFilesDir(bundleUtf8ToPath(t.path), bundleDir, "table",
                                                 tblIdx, copiedMap, rel, error)) {
        return false;
      }
      t.path = rel;
    }
  }

  int repIdx = 0;
  if (!saved.reportHtmlPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyArtifactToFilesDir(bundleUtf8ToPath(saved.reportHtmlPath), bundleDir,
                                               "report", repIdx, copiedMap, rel, error)) {
      return false;
    }
    saved.reportHtmlPath = rel;
  }
  if (!saved.pdfPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyArtifactToFilesDir(bundleUtf8ToPath(saved.pdfPath), bundleDir,
                                               "report_pdf", repIdx, copiedMap, rel, error)) {
      return false;
    }
    saved.pdfPath = rel;
  }
  if (!saved.baseSeries.bundledPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyNamedArtifactToFilesDir(
            bundleUtf8ToPath(saved.baseSeries.bundledPath), bundleDir, "base_anatomy", copiedMap,
            rel, error)) {
      return false;
    }
    saved.baseSeries.bundledPath = rel;
  }
  if (!saved.dynPetViewPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyNamedArtifactToFilesDir(bundleUtf8ToPath(saved.dynPetViewPath),
                                                    bundleDir, "dynpet_view", copiedMap, rel,
                                                    error)) {
      return false;
    }
    saved.dynPetViewPath = rel;
  }
  if (!saved.dynPetTbr4dPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyNamedArtifactToFilesDir(bundleUtf8ToPath(saved.dynPetTbr4dPath),
                                                    bundleDir, "dynpet_tbr_4d", copiedMap, rel,
                                                    error)) {
      return false;
    }
    saved.dynPetTbr4dPath = rel;
  }
  if (!saved.dynPetBrainMaskPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyNamedArtifactToFilesDir(bundleUtf8ToPath(saved.dynPetBrainMaskPath),
                                                    bundleDir, "dynpet_brain_mask", copiedMap, rel,
                                                    error)) {
      return false;
    }
    saved.dynPetBrainMaskPath = rel;
  }
  if (!saved.fmriViewPath.empty()) {
    const std::filesystem::path srcJson = bundleUtf8ToPath(saved.fmriViewPath);
    std::error_code fmriEc;
    if (std::filesystem::is_regular_file(srcJson, fmriEc)) {
      const std::filesystem::path srcDir = srcJson.parent_path();
      const std::filesystem::path dstDir = bundleDir / "files" / "fmri_view";
      std::filesystem::create_directories(dstDir, fmriEc);
      // Копируем всё дерево результата, чтобы относительные пути z/t/атласов остались валидны.
      for (auto it = std::filesystem::recursive_directory_iterator(srcDir, fmriEc);
           !fmriEc && it != std::filesystem::recursive_directory_iterator(); it.increment(fmriEc)) {
        const auto rel = std::filesystem::relative(it->path(), srcDir, fmriEc);
        const auto dst = dstDir / rel;
        if (it->is_directory(fmriEc)) {
          std::filesystem::create_directories(dst, fmriEc);
        } else if (it->is_regular_file(fmriEc)) {
          std::filesystem::create_directories(dst.parent_path(), fmriEc);
          std::filesystem::copy_file(it->path(), dst, std::filesystem::copy_options::overwrite_existing, fmriEc);
        }
      }
      saved.fmriViewPath = "files/fmri_view/" + bundlePathToUtf8(srcJson.filename());
    }
  }
  if (!saved.mrsViewPath.empty()) {
    std::string rel;
    if (!bundle_detail::copyNamedArtifactToFilesDir(bundleUtf8ToPath(saved.mrsViewPath),
                                                    bundleDir, "mrs_view", copiedMap, rel,
                                                    error)) {
      return false;
    }
    saved.mrsViewPath = rel;
  }

  const std::filesystem::path manifestPath = bundleDir / kModuleResultManifestFilename;
  const std::string json = serializeModuleResultBundleJson(saved);
  std::ofstream ofs(manifestPath, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) {
    error = "не удалось записать " + bundlePathToUtf8(manifestPath);
    return false;
  }
  ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
  ofs.close();
  if (!ofs) {
    error = "ошибка записи " + bundlePathToUtf8(manifestPath);
    return false;
  }

  outManifestPath = manifestPath;
  return true;
}

inline bool loadModuleResultBundle(const std::filesystem::path& manifestOrDir,
                                   ModuleResultBundle& out,
                                   std::string& error) {
  std::error_code ec;
  std::filesystem::path manifestPath = manifestOrDir;
  if (std::filesystem::is_directory(manifestPath, ec)) {
    manifestPath /= kModuleResultManifestFilename;
  }
  if (!std::filesystem::is_regular_file(manifestPath, ec)) {
    error = "файл результата не найден: " + bundlePathToUtf8(manifestPath);
    return false;
  }

  std::ifstream ifs(manifestPath, std::ios::binary);
  if (!ifs.is_open()) {
    error = "не удалось открыть " + bundlePathToUtf8(manifestPath);
    return false;
  }
  std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
      static_cast<unsigned char>(content[1]) == 0xBB &&
      static_cast<unsigned char>(content[2]) == 0xBF) {
    content.erase(0, 3);
  }

  if (!parseModuleResultBundleJson(content, out, error)) return false;

  const std::filesystem::path baseDir = manifestPath.parent_path();
  for (BundleOverlay& o : out.overlays) {
    o.path = bundle_detail::resolveBundlePath(baseDir, o.path);
  }
  for (BundleMask& m : out.masks) {
    m.path = bundle_detail::resolveBundlePath(baseDir, m.path);
    m.rawPath = bundle_detail::resolveBundlePath(baseDir, m.rawPath);
  }
  for (BundleTable& t : out.tables) {
    t.path = bundle_detail::resolveBundlePath(baseDir, t.path);
  }
  out.reportHtmlPath = bundle_detail::resolveBundlePath(baseDir, out.reportHtmlPath);
  out.pdfPath = bundle_detail::resolveBundlePath(baseDir, out.pdfPath);
  out.baseSeries.bundledPath = bundle_detail::resolveBundlePath(baseDir, out.baseSeries.bundledPath);
  if (out.baseSeries.bundledPath.empty()) {
    for (const char* cand : {"files/base_anatomy.nii.gz", "files/base_anatomy.nii"}) {
      const auto p = baseDir / cand;
      if (std::filesystem::is_regular_file(p, ec)) {
        out.baseSeries.bundledPath = bundlePathToUtf8(p);
        break;
      }
    }
  }
  out.fmriViewPath = bundle_detail::resolveBundlePath(baseDir, out.fmriViewPath);
  if (out.fmriViewPath.empty()) {
    const auto p = baseDir / "files" / "fmri_view" / "fmri_view.json";
    if (std::filesystem::is_regular_file(p, ec)) out.fmriViewPath = bundlePathToUtf8(p);
  }
  out.dynPetViewPath = bundle_detail::resolveBundlePath(baseDir, out.dynPetViewPath);
  if (out.dynPetViewPath.empty()) {
    const auto p = baseDir / "files" / "dynpet_view.json";
    if (std::filesystem::is_regular_file(p, ec)) out.dynPetViewPath = bundlePathToUtf8(p);
  }
  out.dynPetTbr4dPath = bundle_detail::resolveBundlePath(baseDir, out.dynPetTbr4dPath);
  if (out.dynPetTbr4dPath.empty()) {
    for (const char* cand : {"files/dynpet_tbr_4d.nii.gz", "files/dynpet_tbr_4d.nii"}) {
      const auto p = baseDir / cand;
      if (std::filesystem::is_regular_file(p, ec)) {
        out.dynPetTbr4dPath = bundlePathToUtf8(p);
        break;
      }
    }
  }
  out.dynPetBrainMaskPath = bundle_detail::resolveBundlePath(baseDir, out.dynPetBrainMaskPath);
  if (out.dynPetBrainMaskPath.empty()) {
    for (const char* cand : {"files/dynpet_brain_mask.nii.gz", "files/dynpet_brain_mask.nii"}) {
      const auto p = baseDir / cand;
      if (std::filesystem::is_regular_file(p, ec)) {
        out.dynPetBrainMaskPath = bundlePathToUtf8(p);
        break;
      }
    }
  }
  out.mrsViewPath = bundle_detail::resolveBundlePath(baseDir, out.mrsViewPath);
  if (out.mrsViewPath.empty()) {
    const auto p = baseDir / "files" / "mrs_view.json";
    if (std::filesystem::is_regular_file(p, ec)) out.mrsViewPath = bundlePathToUtf8(p);
  }
  out.manifestPath = bundlePathToUtf8(manifestPath);
  return true;
}

}  // namespace pet
