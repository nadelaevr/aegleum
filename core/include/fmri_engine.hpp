#pragma once
// Нативный движок интерактивного просмотра клинической фМРТ (fmri_view.v1).
// Повторяет логику webui/session.py + make_maps.py пайплайна фМРТ.
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "nifti.hpp"

namespace pet::fmri {

struct Json {
  enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
  bool b = false;
  double num = 0.0;
  std::string str;
  std::vector<Json> arr;
  std::vector<std::pair<std::string, Json>> obj;

  const Json* get(const std::string& k) const {
    if (kind != Obj) return nullptr;
    for (const auto& kv : obj) {
      if (kv.first == k) return &kv.second;
    }
    return nullptr;
  }
  std::string asStr(const std::string& k, const std::string& def = "") const {
    const Json* v = get(k);
    if (!v) return def;
    if (v->kind == Str) return v->str;
    if (v->kind == Num) {
      char buf[64];
      std::snprintf(buf, sizeof(buf), "%g", v->num);
      return buf;
    }
    return def;
  }
  double asNum(const std::string& k, double def) const {
    const Json* v = get(k);
    if (!v) return def;
    if (v->kind == Num) return v->num;
    if (v->kind == Bool) return v->b ? 1.0 : 0.0;
    if (v->kind == Str) {
      try {
        return std::stod(v->str);
      } catch (...) {
      }
    }
    return def;
  }
};

class JsonReader {
 public:
  explicit JsonReader(const std::string& s) : s_(s) {}
  bool parse(Json& out) {
    skip();
    if (!value(out, 0)) return false;
    skip();
    return true;
  }

 private:
  const std::string& s_;
  std::size_t i_ = 0;
  void skip() {
    while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
  }
  static void utf8(std::string& out, unsigned cp) {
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
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  bool hex4(unsigned& cp) {
    if (i_ + 4 > s_.size()) return false;
    cp = 0;
    for (int k = 0; k < 4; ++k) {
      const char c = s_[i_++];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= static_cast<unsigned>(c - 'A' + 10);
      else return false;
    }
    return true;
  }
  bool string(std::string& out) {
    if (i_ >= s_.size() || s_[i_] != '"') return false;
    ++i_;
    out.clear();
    while (i_ < s_.size()) {
      const char c = s_[i_++];
      if (c == '"') return true;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (i_ >= s_.size()) return false;
      const char e = s_[i_++];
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
          if (cp >= 0xD800 && cp <= 0xDBFF && i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
            i_ += 2;
            unsigned lo = 0;
            if (!hex4(lo)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          utf8(out, cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  bool value(Json& out, int depth) {
    if (depth > 64) return false;
    skip();
    if (i_ >= s_.size()) return false;
    const char c = s_[i_];
    if (c == '{') {
      ++i_;
      out.kind = Json::Obj;
      skip();
      if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
      for (;;) {
        skip();
        std::string key;
        if (!string(key)) return false;
        skip();
        if (i_ >= s_.size() || s_[i_] != ':') return false;
        ++i_;
        Json v;
        if (!value(v, depth + 1)) return false;
        out.obj.emplace_back(std::move(key), std::move(v));
        skip();
        if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
        if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
        return false;
      }
    }
    if (c == '[') {
      ++i_;
      out.kind = Json::Arr;
      skip();
      if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
      for (;;) {
        Json v;
        if (!value(v, depth + 1)) return false;
        out.arr.push_back(std::move(v));
        skip();
        if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
        if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
        return false;
      }
    }
    if (c == '"') {
      out.kind = Json::Str;
      return string(out.str);
    }
    if (s_.compare(i_, 4, "true") == 0) { out.kind = Json::Bool; out.b = true; i_ += 4; return true; }
    if (s_.compare(i_, 5, "false") == 0) { out.kind = Json::Bool; out.b = false; i_ += 5; return true; }
    if (s_.compare(i_, 4, "null") == 0) { out.kind = Json::Null; i_ += 4; return true; }
    if (s_.compare(i_, 3, "NaN") == 0) { out.kind = Json::Num; out.num = std::numeric_limits<double>::quiet_NaN(); i_ += 3; return true; }
    char* end = nullptr;
    const double d = std::strtod(s_.c_str() + i_, &end);
    if (end == s_.c_str() + i_) return false;
    out.kind = Json::Num;
    out.num = d;
    i_ = static_cast<std::size_t>(end - s_.c_str());
    return true;
  }
};

inline std::string jsonEscape(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out += "\"";
  return out;
}


struct Thresholds {
  double pUnc = 0.001;
  double tThr = 0.0;   // > 0 важнее p (по t-карте)
  double zThr = 0.0;   // > 0 по z-карте
  double pctMax = 0.0; // 0..100
  int cluster = 10;    // эквиваленты вокселей EPI
  double clusterMm3 = 0.0;
  std::string hemi = "both";  // both | contra | ipsi | left | right
  double midlineMargin = 8.0;
  int keepNClusters = 0;
  std::string keepBy = "peak";  // peak | size
  double world[6] = {NAN, NAN, NAN, NAN, NAN, NAN};  // xmin xmax ymin ymax zmin zmax (RAS, как в webui)
};

struct Cluster {
  int id = 0;
  int voxels = 0;
  double volumeMm3 = 0.0;
  double peakZ = 0.0;
  double peakT = NAN;
  double peakLps[3] = {0.0, 0.0, 0.0};
  int peakIjk[3] = {0, 0, 0};
  std::string aal;
  std::string ba;
};

struct Laterality {
  bool hasWhole = false;
  double whole = 0.0;
  bool hasRegional = false;
  double regional = 0.0;
  std::string regionName;
  int leftVoxels = 0;
  int rightVoxels = 0;
};

struct Contrast {
  std::string key, run, paradigm, contrast, title, color;
  std::string zPath, tPath, maskPath, thresholdedZPath, mapDir;
  double df = 0.0;
  bool hasDf = false;
  double voxelMm3 = 1.0;
  double funcVoxelMm3 = 1.0;
  std::string side;  // L / R / ""
  std::string registrationStatus;
  Thresholds defaults;
  Laterality savedLaterality;
  std::vector<Cluster> savedClusters;
};

struct AtlasInfo {
  std::string path;  // абсолютный
  std::map<int, std::string> labels;
};

struct View {
  bool loaded = false;
  std::string jsonPath;
  std::string baseDir;
  std::string anatomyPath;
  std::string anatomySeriesUid;
  std::string anatomySourcePath;
  std::string patientName, patientId, patientDate;
  AtlasInfo aal, ba;
  std::vector<Contrast> contrasts;
  std::vector<std::string> warnings;
  std::string status;
  std::string mapsDir;
};

inline std::string pathToUtf8(const std::filesystem::path& p) {
  const std::u8string u = p.u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}
inline std::filesystem::path utf8ToPath(const std::string& s) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

inline std::string resolveRelative(const std::string& baseDir, const std::string& rel) {
  if (rel.empty()) return {};
  std::string norm = rel;
  for (char& c : norm) {
    if (c == '\\') c = '/';
  }
  std::filesystem::path p = utf8ToPath(norm);
  if (p.is_absolute()) return norm;
  return pathToUtf8((utf8ToPath(baseDir) / p).lexically_normal());
}

inline bool readFileText(const std::string& path, std::string& out) {
  std::ifstream in(utf8ToPath(path), std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
      static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF) {
    out.erase(0, 3);
  }
  return true;
}

inline Thresholds parseThresholds(const Json* d) {
  Thresholds t;
  if (!d || d->kind != Json::Obj) return t;
  t.pUnc = d->asNum("p_unc", 0.001);
  t.tThr = d->asNum("t_thr", 0.0);
  t.zThr = d->asNum("z_thr", 0.0);
  t.pctMax = d->asNum("pct_max", 0.0);
  if (t.pctMax > 0.0 && t.pctMax <= 1.0) t.pctMax *= 100.0;
  t.cluster = static_cast<int>(std::lround(d->asNum("cluster", 10)));
  if (t.cluster < 1) t.cluster = 1;
  t.clusterMm3 = d->asNum("cluster_mm3", 0.0);
  t.hemi = d->asStr("hemi", "both");
  if (t.hemi.empty()) t.hemi = "both";
  t.midlineMargin = d->asNum("midline_margin", 8.0);
  t.keepNClusters = static_cast<int>(std::lround(d->asNum("keep_n_clusters", 0)));
  t.keepBy = d->asStr("keep_by", "peak");
  const char* keys[6] = {"world_xmin", "world_xmax", "world_ymin", "world_ymax", "world_zmin", "world_zmax"};
  for (int k = 0; k < 6; ++k) t.world[k] = d->asNum(keys[k], NAN);
  return t;
}

inline bool parseViewJson(const std::string& path, View& v, std::string& error) {
  v = View{};
  std::string text;
  if (!readFileText(path, text)) {
    error = "не удалось прочитать " + path;
    return false;
  }
  Json root;
  JsonReader reader(text);
  if (!reader.parse(root) || root.kind != Json::Obj) {
    error = "битый JSON: " + path;
    return false;
  }
  const std::string schema = root.asStr("schema");
  if (!schema.empty() && schema != "fmri_view.v1") {
    error = "неизвестная схема " + schema;
    return false;
  }
  v.jsonPath = path;
  v.baseDir = pathToUtf8(utf8ToPath(path).parent_path());
  v.anatomyPath = resolveRelative(v.baseDir, root.asStr("anatomy_path"));
  v.anatomySeriesUid = root.asStr("anatomy_series_uid");
  v.anatomySourcePath = root.asStr("anatomy_source_path");
  if (const Json* p = root.get("patient"); p && p->kind == Json::Obj) {
    v.patientName = p->asStr("name");
    v.patientId = p->asStr("id");
    v.patientDate = p->asStr("date");
  }
  if (const Json* a = root.get("atlases"); a && a->kind == Json::Obj) {
    for (const char* name : {"aal", "ba"}) {
      const Json* at = a->get(name);
      if (!at || at->kind != Json::Obj) continue;
      AtlasInfo& dst = std::string(name) == "aal" ? v.aal : v.ba;
      dst.path = resolveRelative(v.baseDir, at->asStr("path"));
      if (const Json* labels = at->get("labels"); labels && labels->kind == Json::Obj) {
        for (const auto& kv : labels->obj) {
          const int code = std::atoi(kv.first.c_str());
          if (kv.second.kind == Json::Str) dst.labels[code] = kv.second.str;
        }
      }
    }
  }
  if (const Json* cs = root.get("contrasts"); cs && cs->kind == Json::Arr) {
    for (const Json& c : cs->arr) {
      if (c.kind != Json::Obj) continue;
      Contrast k;
      k.key = c.asStr("key");
      k.run = c.asStr("run");
      k.paradigm = c.asStr("paradigm");
      k.contrast = c.asStr("contrast");
      k.title = c.asStr("title", k.contrast);
      k.color = c.asStr("color", "#f97316");
      k.zPath = resolveRelative(v.baseDir, c.asStr("z_path"));
      k.tPath = resolveRelative(v.baseDir, c.asStr("t_path"));
      k.maskPath = resolveRelative(v.baseDir, c.asStr("mask_path"));
      k.thresholdedZPath = resolveRelative(v.baseDir, c.asStr("thresholded_z_path"));
      k.mapDir = c.asStr("map_dir");
      const Json* df = c.get("df");
      if (df && df->kind == Json::Num) { k.df = df->num; k.hasDf = true; }
      k.voxelMm3 = c.asNum("voxel_mm3", 1.0);
      k.funcVoxelMm3 = c.asNum("func_voxel_mm3", k.voxelMm3);
      k.side = c.asStr("side");
      if (const Json* reg = c.get("registration"); reg && reg->kind == Json::Obj) {
        k.registrationStatus = reg->asStr("status");
      }
      k.defaults = parseThresholds(c.get("defaults"));
      if (const Json* lat = c.get("laterality"); lat && lat->kind == Json::Obj) {
        const Json* w = lat->get("whole_brain");
        if (w && w->kind == Json::Num) { k.savedLaterality.hasWhole = true; k.savedLaterality.whole = w->num; }
        const Json* r = lat->get("regional");
        if (r && r->kind == Json::Num) { k.savedLaterality.hasRegional = true; k.savedLaterality.regional = r->num; }
        k.savedLaterality.regionName = lat->asStr("region_name");
      }
      if (const Json* cl = c.get("clusters"); cl && cl->kind == Json::Arr) {
        for (const Json& cj : cl->arr) {
          if (cj.kind != Json::Obj) continue;
          Cluster cc;
          cc.id = static_cast<int>(cj.asNum("id", 0));
          cc.voxels = static_cast<int>(cj.asNum("voxels", 0));
          cc.volumeMm3 = cj.asNum("volume_mm3", 0);
          cc.peakZ = cj.asNum("peak_z", 0);
          cc.peakT = cj.asNum("peak_t", NAN);
          if (const Json* p = cj.get("peak_lps"); p && p->kind == Json::Arr && p->arr.size() >= 3) {
            for (int q = 0; q < 3; ++q) cc.peakLps[q] = p->arr[static_cast<std::size_t>(q)].num;
          }
          if (const Json* p = cj.get("peak_ijk"); p && p->kind == Json::Arr && p->arr.size() >= 3) {
            for (int q = 0; q < 3; ++q) cc.peakIjk[q] = static_cast<int>(p->arr[static_cast<std::size_t>(q)].num);
          }
          cc.aal = cj.asStr("aal");
          cc.ba = cj.asStr("ba");
          k.savedClusters.push_back(cc);
        }
      }
      v.contrasts.push_back(std::move(k));
    }
  }
  if (const Json* w = root.get("warnings"); w && w->kind == Json::Arr) {
    for (const Json& x : w->arr) {
      if (x.kind == Json::Str) v.warnings.push_back(x.str);
    }
  }
  v.status = root.asStr("status", "ok");
  v.mapsDir = resolveRelative(v.baseDir, root.asStr("maps_dir", "maps"));
  if (v.contrasts.empty()) {
    error = "в fmri_view.json нет контрастов";
    return false;
  }
  v.loaded = true;
  return true;
}

inline double invNormCdf(double p) {
  static const double a[] = {-3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
                             1.383577518672690e+02, -3.066479806614716e+01, 2.506628277459239e+00};
  static const double b[] = {-5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
                             6.680131188771972e+01, -1.328068155288572e+01};
  static const double c[] = {-7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
                             -2.549732539343734e+00, 4.374664141464968e+00, 2.938163982698783e+00};
  static const double d[] = {7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
                             3.754408661907416e+00};
  const double plow = 0.02425;
  if (p <= 0.0) return -std::numeric_limits<double>::infinity();
  if (p >= 1.0) return std::numeric_limits<double>::infinity();
  if (p < plow) {
    const double q = std::sqrt(-2.0 * std::log(p));
    return (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
           ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
  }
  if (p > 1.0 - plow) {
    const double q = std::sqrt(-2.0 * std::log(1.0 - p));
    return -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
           ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
  }
  const double q = p - 0.5;
  const double r = q * q;
  return (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
         (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
}

inline double zFromP(double p) { return std::fabs(invNormCdf(p)); }

inline double li(int left, int right) {
  const int total = left + right;
  return total ? static_cast<double>(left - right) / static_cast<double>(total) : NAN;
}

inline int minimumCluster(int cluster, double funcMm3, double gridMm3, double clusterMm3) {
  double target = 0.0;
  if (clusterMm3 > 0.0) target = clusterMm3;
  else target = std::max(cluster, 1) * (funcMm3 > 0.0 ? funcMm3 : gridMm3);
  if (!(gridMm3 > 0.0)) gridMm3 = 1.0;
  return std::max(1, static_cast<int>(std::ceil(target / gridMm3 - 1e-6)));
}

inline void voxelToLps(const NiftiVolume& v, const double ijk[3], double lps[3]) {
  for (int c = 0; c < 3; ++c) {
    double s = v.origin[c];
    for (int a = 0; a < 3; ++a) s += static_cast<double>(v.direction[a][c]) * v.spacing[a] * ijk[a];
    lps[c] = s;
  }
}

inline void lpsToVoxel(const NiftiVolume& v, const double lps[3], double ijk[3]) {
  for (int a = 0; a < 3; ++a) {
    const double sp = std::max(1e-6, static_cast<double>(v.spacing[a]));
    double along = 0.0;
    for (int c = 0; c < 3; ++c) along += (lps[c] - v.origin[c]) * v.direction[a][c];
    ijk[a] = along / sp;
  }
}

inline std::size_t idxOf(const NiftiVolume& v, int i, int j, int k) {
  return (static_cast<std::size_t>(k) * static_cast<std::size_t>(v.dim[1]) + static_cast<std::size_t>(j)) *
             static_cast<std::size_t>(v.dim[0]) +
         static_cast<std::size_t>(i);
}

inline bool sameGrid(const NiftiVolume& a, const NiftiVolume& b) {
  if (!a.valid() || !b.valid()) return false;
  for (int k = 0; k < 3; ++k) {
    if (a.dim[k] != b.dim[k]) return false;
    if (std::fabs(a.spacing[k] - b.spacing[k]) > 0.05f) return false;
    if (std::fabs(a.origin[k] - b.origin[k]) > 0.05f) return false;
  }
  for (int x = 0; x < 3; ++x)
    for (int y = 0; y < 3; ++y)
      if (std::fabs(a.direction[x][y] - b.direction[x][y]) > 0.01f) return false;
  return true;
}

inline std::vector<std::int32_t> labelsOnGrid(const NiftiVolume& atlas, const NiftiVolume& ref) {
  std::vector<std::int32_t> out(ref.voxelCount(), 0);
  if (!atlas.valid() || !ref.valid()) return out;
  const bool same = sameGrid(atlas, ref);
  for (int k = 0; k < ref.dim[2]; ++k) {
    for (int j = 0; j < ref.dim[1]; ++j) {
      for (int i = 0; i < ref.dim[0]; ++i) {
        int s[3] = {i, j, k};
        if (!same) {
          const double ijk[3] = {static_cast<double>(i), static_cast<double>(j), static_cast<double>(k)};
          double lps[3], a[3];
          voxelToLps(ref, ijk, lps);
          lpsToVoxel(atlas, lps, a);
          bool ok = true;
          for (int q = 0; q < 3; ++q) {
            s[q] = static_cast<int>(std::llround(a[q]));
            if (s[q] < 0 || s[q] >= atlas.dim[q]) ok = false;
          }
          if (!ok) continue;
        }
        const float val = atlas.values[idxOf(atlas, s[0], s[1], s[2])];
        if (std::isfinite(val)) out[idxOf(ref, i, j, k)] = static_cast<std::int32_t>(std::lround(val));
      }
    }
  }
  return out;
}

inline std::string lowerAscii(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

inline std::string stemSide(const std::string& name) {
  if (name.size() > 2 && name[name.size() - 2] == '_' && (name.back() == 'L' || name.back() == 'R')) {
    return name.substr(0, name.size() - 2);
  }
  return name;
}

inline std::string paradigmGroup(const std::string& paradigm, const std::string& contrast) {
  const std::string p = lowerAscii(paradigm);
  if (p == "verbs_12x25" || p == "broca" || p == "broka") return "broca";
  if (p == "words_12x25" || p == "wernicke_12x25" || p == "wernicke") return "wernicke";
  if (p == "phonemes" || p == "phonemes_12x25") return "wernicke";
  if (p == "rmhand" || p == "lmhand" || p == "hand" || p == "foot" || p == "lmfoot" || p == "rmfoot" ||
      p == "lips" || p == "tongue" || p == "motor_8x20" || p == "motor")
    return "motor";
  if (p == "visual") return "visual";
  if (p == "rest" || p == "resting") return "rest";
  if (p == "custom") return "custom";
  const std::string c = lowerAscii(contrast);
  if (c == "broca" || c == "toverbs") return "broca";
  if (c == "words_gt_tones" || c == "sentences_gt_tones" || c == "words_gt_phonemes" ||
      c == "sentences_gt_phonemes")
    return "wernicke";
  if (c == "motor") return "motor";
  if (c == "visual") return "visual";
  return "custom";
}

struct Evaluation {
  bool ok = false;
  int contrastIndex = -1;
  Thresholds thr;
  std::vector<std::uint8_t> binary;
  std::vector<std::int32_t> labeled;
  std::vector<Cluster> clusters;
  Laterality laterality;
  double floor = 0.0;
  std::string how;
  int voxels = 0;
  double volumeCm3 = 0.0;
  double peakZ = 0.0;
  double peakT = NAN;
  bool hasPeak = false;
  double peakLps[3] = {0.0, 0.0, 0.0};
  double vmax = 1.0;
  int minClusterVoxels = 1;
  NiftiVolume overlayZ;
};

struct Probe {
  bool valid = false;
  int ijk[3] = {0, 0, 0};
  double lps[3] = {0.0, 0.0, 0.0};
  int aalId = 0, baId = 0;
  std::string aal, ba;
  double z = NAN, t = NAN;
  int clusterId = 0;
  bool inMask = false;
};

enum class AtlasMode { None, Aal, Ba, Both };
enum class AtlasStyle { Contour, Fill };

inline void atlasLabelColor(int label, int salt, std::uint8_t rgb[3]) {
  std::uint32_t h = static_cast<std::uint32_t>(label) * 2654435761u + static_cast<std::uint32_t>(salt) * 40503u;
  h ^= h >> 15;
  h *= 2246822519u;
  h ^= h >> 13;
  const double hue = static_cast<double>(h % 360u);
  const double sat = 0.38 + 0.12 * static_cast<double>((h >> 9) % 100u) / 100.0;
  const double val = 0.82;
  const double cc = val * sat;
  const double x = cc * (1.0 - std::fabs(std::fmod(hue / 60.0, 2.0) - 1.0));
  const double m = val - cc;
  double r = 0, g = 0, b = 0;
  if (hue < 60) { r = cc; g = x; }
  else if (hue < 120) { r = x; g = cc; }
  else if (hue < 180) { g = cc; b = x; }
  else if (hue < 240) { g = x; b = cc; }
  else if (hue < 300) { r = x; b = cc; }
  else { r = cc; b = x; }
  rgb[0] = static_cast<std::uint8_t>(std::lround((r + m) * 255.0));
  rgb[1] = static_cast<std::uint8_t>(std::lround((g + m) * 255.0));
  rgb[2] = static_cast<std::uint8_t>(std::lround((b + m) * 255.0));
}

inline const char* baFunctionalRu(int code) {
  switch (code) {
    case 1: case 2: case 3: return "первичная соматосенсорная кора";
    case 4: return "первичная моторная кора";
    case 5: return "соматосенсорная ассоциативная кора";
    case 6: return "премоторная и дополнительная моторная кора";
    case 7: return "зрительно-моторная кора";
    case 8: return "фронтальное глазодвигательное поле";
    case 9: return "дорсолатеральная префронтальная кора";
    case 10: return "фронтополярная кора";
    case 11: return "орбитофронтальная кора";
    case 17: return "первичная зрительная кора";
    case 18: return "вторичная зрительная кора";
    case 19: return "ассоциативная зрительная кора";
    case 20: return "зрительное распознавание";
    case 21: return "семантическая ассоциативная кора";
    case 22: return "зона Вернике";
    case 23: case 24: case 31: case 33: return "лимбическая кора";
    case 25: return "регуляция настроения";
    case 26: case 29: case 30: return "пространственная память";
    case 27: return "обонятельная кора";
    case 28: return "память и обоняние";
    case 32: return "когнитивный контроль";
    case 34: return "память";
    case 35: case 36: return "память узнавания";
    case 37: return "распознавание лиц и слов";
    case 38: return "семантическая память";
    case 39: return "угловая извилина, зона Вернике";
    case 40: return "надкраевая извилина";
    case 41: return "первичная слуховая кора";
    case 42: return "вторичная слуховая кора";
    case 43: return "вкусовая кора";
    case 44: case 45: return "зона Брока";
    case 46: return "рабочая память";
    case 47: return "семантический контроль";
    case 48: return "декларативная память";
    case 52: return "пространственный слух";
    default: return "";
  }
}

class Engine {
 public:
  View view;

  bool load(const std::string& jsonPath, std::string& error) {
    cache_.clear();
    aalGrid_.clear();
    baGrid_.clear();
    atlasesLoaded_ = false;
    refIndex_ = -1;
    if (!parseViewJson(jsonPath, view, error)) return false;
    for (std::size_t i = 0; i < view.contrasts.size(); ++i) {
      if (zMap(static_cast<int>(i))) { refIndex_ = static_cast<int>(i); break; }
    }
    return true;
  }

  const NiftiVolume* reference() {
    if (refIndex_ < 0) return nullptr;
    return zMap(refIndex_);
  }

  const NiftiVolume* zMap(int ci) { return volumeFor(ci, false); }
  const NiftiVolume* tMap(int ci) { return volumeFor(ci, true); }

  bool hasAtlas(AtlasMode m) {
    ensureAtlases();
    if (m == AtlasMode::Aal) return !aalGrid_.empty();
    if (m == AtlasMode::Ba) return !baGrid_.empty();
    if (m == AtlasMode::Both) return !aalGrid_.empty() || !baGrid_.empty();
    return false;
  }

  std::string aalName(int code) const {
    if (code == 0) return {};
    auto it = view.aal.labels.find(code);
    if (it != view.aal.labels.end() && !it->second.empty()) return it->second;
    return "AAL " + std::to_string(code);
  }
  std::string baName(int code) const {
    if (code == 0) return {};
    std::string base;
    auto it = view.ba.labels.find(code);
    if (it != view.ba.labels.end() && !it->second.empty()) base = it->second;
    else base = "BA" + std::to_string(code);
    const char* ru = baFunctionalRu(code);
    if (ru && *ru && base.find(ru) == std::string::npos) base += std::string(" · ") + ru;
    return base;
  }

  const std::vector<std::int32_t>& atlasGrid(bool aal) {
    ensureAtlases();
    return aal ? aalGrid_ : baGrid_;
  }

  Evaluation evaluate(int ci, const Thresholds& thr) {
    Evaluation ev;
    ev.contrastIndex = ci;
    ev.thr = thr;
    if (ci < 0 || ci >= static_cast<int>(view.contrasts.size())) return ev;
    const Contrast& c = view.contrasts[static_cast<std::size_t>(ci)];
    const NiftiVolume* zp = zMap(ci);
    if (!zp) return ev;
    const NiftiVolume& zv = *zp;
    const NiftiVolume* tv = tMap(ci);
    const std::size_t n = zv.voxelCount();
    const float* z = zv.values.data();
    const float* t = tv && tv->voxelCount() == n ? tv->values.data() : nullptr;

    std::vector<std::uint8_t> base(n, 0);
    double floor = 0.0;
    std::string how;
    char buf[160];
    if (thr.tThr > 0.0 && t) {
      bool any = false;
      double mn = 0.0;
      for (std::size_t v = 0; v < n; ++v) {
        if (std::isfinite(t[v]) && t[v] >= thr.tThr) {
          base[v] = 1;
          if (std::isfinite(z[v]) && (!any || z[v] < mn)) { mn = z[v]; any = true; }
        }
      }
      floor = any ? mn : zFromP(0.001);
      std::snprintf(buf, sizeof(buf), "t≥%g", thr.tThr);
      how = buf;
    } else if (thr.zThr > 0.0) {
      for (std::size_t v = 0; v < n; ++v) base[v] = (std::isfinite(z[v]) && z[v] >= thr.zThr) ? 1 : 0;
      floor = thr.zThr;
      std::snprintf(buf, sizeof(buf), "z≥%g", thr.zThr);
      how = buf;
    } else {
      const double p = thr.pUnc > 0.0 ? thr.pUnc : 0.001;
      floor = zFromP(p);
      for (std::size_t v = 0; v < n; ++v) base[v] = (std::isfinite(z[v]) && z[v] >= floor) ? 1 : 0;
      std::snprintf(buf, sizeof(buf), "p<%g (z≥%.2f)", p, floor);
      how = buf;
    }
    double zmax = -std::numeric_limits<double>::infinity();
    for (std::size_t v = 0; v < n; ++v) if (std::isfinite(z[v]) && z[v] > zmax) zmax = z[v];
    if (!std::isfinite(zmax)) zmax = 0.0;
    double pct = thr.pctMax;
    if (pct > 1.0) pct = pct / 100.0;
    if (pct > 0.0) {
      const double zpct = pct * zmax;
      for (std::size_t v = 0; v < n; ++v) if (!(std::isfinite(z[v]) && z[v] >= zpct)) base[v] = 0;
      std::snprintf(buf, sizeof(buf), ", %.0f%% max (z≥%.2f)", pct * 100.0, zpct);
      how += buf;
      floor = std::max(floor, zpct);
    }
    ev.floor = floor;
    ev.how = how;
    ev.vmax = zmax > floor ? zmax : floor + 1.0;

    const double gridMm3 = c.voxelMm3 > 0.0 ? c.voxelMm3 : zv.voxelMm3();
    auto rasOf = [&](std::size_t v, double ras[3]) {
      const int i = static_cast<int>(v % static_cast<std::size_t>(zv.dim[0]));
      const int j = static_cast<int>((v / static_cast<std::size_t>(zv.dim[0])) % static_cast<std::size_t>(zv.dim[1]));
      const int k = static_cast<int>(v / (static_cast<std::size_t>(zv.dim[0]) * static_cast<std::size_t>(zv.dim[1])));
      const double ijk[3] = {static_cast<double>(i), static_cast<double>(j), static_cast<double>(k)};
      double lps[3];
      voxelToLps(zv, ijk, lps);
      ras[0] = -lps[0];
      ras[1] = -lps[1];
      ras[2] = lps[2];
    };
    bool anyBox = false;
    for (int k = 0; k < 6; ++k) if (std::isfinite(thr.world[k])) anyBox = true;
    if (anyBox) {
      for (std::size_t v = 0; v < n; ++v) {
        if (!base[v]) continue;
        double r[3];
        rasOf(v, r);
        if (std::isfinite(thr.world[0]) && r[0] < thr.world[0]) base[v] = 0;
        if (std::isfinite(thr.world[1]) && r[0] > thr.world[1]) base[v] = 0;
        if (std::isfinite(thr.world[2]) && r[1] < thr.world[2]) base[v] = 0;
        if (std::isfinite(thr.world[3]) && r[1] > thr.world[3]) base[v] = 0;
        if (std::isfinite(thr.world[4]) && r[2] < thr.world[4]) base[v] = 0;
        if (std::isfinite(thr.world[5]) && r[2] > thr.world[5]) base[v] = 0;
      }
    }

    const int minK = minimumCluster(thr.cluster, c.funcVoxelMm3, gridMm3, thr.clusterMm3);
    ev.minClusterVoxels = minK;

    std::vector<std::int32_t> labPre;
    std::vector<std::uint8_t> preHemi;
    clusterFilter(zv, base, z, minK, 0, thr.keepBy, preHemi, labPre, nullptr);
    computeLaterality(zv, c, preHemi, ev.laterality);

    std::string hemi = lowerAscii(thr.hemi);
    int keepRight = -1;
    const std::string side = c.side;
    if (hemi == "right" || hemi == "r") keepRight = 1;
    else if (hemi == "left" || hemi == "l") keepRight = 0;
    else if (hemi == "contra") {
      if (side == "L") keepRight = 1;
      else if (side == "R") keepRight = 0;
    } else if (hemi == "ipsi") {
      if (side == "L") keepRight = 0;
      else if (side == "R") keepRight = 1;
    }
    if (keepRight >= 0) {
      const double margin = std::fabs(thr.midlineMargin);
      for (std::size_t v = 0; v < n; ++v) {
        if (!base[v]) continue;
        double r[3];
        rasOf(v, r);
        if (keepRight == 1 ? !(r[0] >= -margin) : !(r[0] <= margin)) base[v] = 0;
      }
    }

    std::vector<std::tuple<int, int, double>> ranked;
    clusterFilter(zv, base, z, minK, thr.keepNClusters, thr.keepBy, ev.binary, ev.labeled, &ranked);

    ensureAtlases();
    ev.clusters.clear();
    double bestPeak = -std::numeric_limits<double>::infinity();
    for (const auto& rk : ranked) {
      const int rank = std::get<0>(rk);
      Cluster cl;
      cl.id = rank;
      cl.voxels = std::get<1>(rk);
      cl.volumeMm3 = cl.voxels * gridMm3;
      std::size_t best = n;
      double bz = -std::numeric_limits<double>::infinity();
      for (std::size_t v = 0; v < n; ++v) {
        if (ev.labeled[v] != rank) continue;
        if (std::isfinite(z[v]) && z[v] > bz) { bz = z[v]; best = v; }
      }
      if (best == n) continue;
      cl.peakZ = bz;
      cl.peakIjk[0] = static_cast<int>(best % static_cast<std::size_t>(zv.dim[0]));
      cl.peakIjk[1] = static_cast<int>((best / static_cast<std::size_t>(zv.dim[0])) % static_cast<std::size_t>(zv.dim[1]));
      cl.peakIjk[2] = static_cast<int>(best / (static_cast<std::size_t>(zv.dim[0]) * static_cast<std::size_t>(zv.dim[1])));
      const double ijk[3] = {static_cast<double>(cl.peakIjk[0]), static_cast<double>(cl.peakIjk[1]),
                             static_cast<double>(cl.peakIjk[2])};
      voxelToLps(zv, ijk, cl.peakLps);
      if (t && std::isfinite(t[best])) cl.peakT = t[best];
      if (!aalGrid_.empty()) {
        int code = best < aalGrid_.size() ? aalGrid_[best] : 0;
        if (code == 0) code = nearestAtlasLabel(aalGrid_, zv, cl.peakIjk[0], cl.peakIjk[1], cl.peakIjk[2], 8.0);
        cl.aal = aalName(code);
      }
      if (!baGrid_.empty()) {
        int code = best < baGrid_.size() ? baGrid_[best] : 0;
        if (code == 0) code = nearestAtlasLabel(baGrid_, zv, cl.peakIjk[0], cl.peakIjk[1], cl.peakIjk[2], 8.0);
        cl.ba = baName(code);
      }
      if (bz > bestPeak) {
        bestPeak = bz;
        ev.hasPeak = true;
        ev.peakZ = bz;
        ev.peakT = cl.peakT;
        for (int q = 0; q < 3; ++q) ev.peakLps[q] = cl.peakLps[q];
      }
      ev.clusters.push_back(std::move(cl));
    }
    ev.voxels = 0;
    for (std::uint8_t b : ev.binary) ev.voxels += b ? 1 : 0;
    ev.volumeCm3 = ev.voxels * gridMm3 / 1000.0;

    ev.overlayZ = zv;
    ev.overlayZ.frames = 1;
    ev.overlayZ.activeFrame = 0;
    ev.overlayZ.values.assign(n, std::numeric_limits<float>::quiet_NaN());
    float mn = std::numeric_limits<float>::infinity(), mx = -std::numeric_limits<float>::infinity();
    for (std::size_t v = 0; v < n; ++v) {
      if (ev.binary[v] && std::isfinite(z[v])) {
        ev.overlayZ.values[v] = z[v];
        mn = std::min(mn, z[v]);
        mx = std::max(mx, z[v]);
      }
    }
    ev.overlayZ.minValue = std::isfinite(mn) ? mn : 0.0f;
    ev.overlayZ.maxValue = std::isfinite(mx) ? mx : 1.0f;
    ev.ok = true;
    return ev;
  }


  int nearestAtlasLabel(const std::vector<std::int32_t>& grid, const NiftiVolume& ref, int i, int j, int k, double radiusMm) const {
    if (grid.empty()) return 0;
    const std::size_t v0 = idxOf(ref, i, j, k);
    if (v0 < grid.size() && grid[v0] != 0) return grid[v0];
    const double sx = std::max(1e-3, static_cast<double>(ref.spacing[0]));
    const double sy = std::max(1e-3, static_cast<double>(ref.spacing[1]));
    const double sz = std::max(1e-3, static_cast<double>(ref.spacing[2]));
    const int rx = std::max(1, static_cast<int>(std::ceil(radiusMm / sx)));
    const int ry = std::max(1, static_cast<int>(std::ceil(radiusMm / sy)));
    const int rz = std::max(1, static_cast<int>(std::ceil(radiusMm / sz)));
    int best = 0;
    double bestD = 1e18;
    for (int dk = -rz; dk <= rz; ++dk) {
      const int kk = k + dk;
      if (kk < 0 || kk >= ref.dim[2]) continue;
      for (int dj = -ry; dj <= ry; ++dj) {
        const int jj = j + dj;
        if (jj < 0 || jj >= ref.dim[1]) continue;
        for (int di = -rx; di <= rx; ++di) {
          const int ii = i + di;
          if (ii < 0 || ii >= ref.dim[0]) continue;
          const std::size_t u = idxOf(ref, ii, jj, kk);
          if (u >= grid.size() || grid[u] == 0) continue;
          const double d = (di * sx) * (di * sx) + (dj * sy) * (dj * sy) + (dk * sz) * (dk * sz);
          if (d < bestD && d <= radiusMm * radiusMm) { bestD = d; best = grid[u]; }
        }
      }
    }
    return best;
  }

  Probe probeLps(int ci, const double lps[3], const Evaluation* ev) {
    Probe p;
    const NiftiVolume* ref = ci >= 0 ? zMap(ci) : nullptr;
    if (!ref) ref = reference();
    if (!ref) return p;
    double ijk[3];
    lpsToVoxel(*ref, lps, ijk);
    int s[3];
    for (int q = 0; q < 3; ++q) {
      if (ijk[q] < -0.5 || ijk[q] > ref->dim[q] - 0.5) return p;
      s[q] = std::clamp(static_cast<int>(std::llround(ijk[q])), 0, ref->dim[q] - 1);
    }
    return probeVoxel(ci, s[0], s[1], s[2], ev);
  }

  Probe probeVoxel(int ci, int i, int j, int k, const Evaluation* ev) {
    Probe p;
    const NiftiVolume* ref = ci >= 0 ? zMap(ci) : nullptr;
    if (!ref) ref = reference();
    if (!ref) return p;
    if (i < 0 || j < 0 || k < 0 || i >= ref->dim[0] || j >= ref->dim[1] || k >= ref->dim[2]) return p;
    p.valid = true;
    p.ijk[0] = i; p.ijk[1] = j; p.ijk[2] = k;
    const double ijk[3] = {static_cast<double>(i), static_cast<double>(j), static_cast<double>(k)};
    voxelToLps(*ref, ijk, p.lps);
    const std::size_t v = idxOf(*ref, i, j, k);
    ensureAtlases();
    if (!aalGrid_.empty() && v < aalGrid_.size()) {
      p.aalId = aalGrid_[v];
      if (p.aalId == 0) p.aalId = nearestAtlasLabel(aalGrid_, *ref, i, j, k, 6.0);
      p.aal = aalName(p.aalId);
    }
    if (!baGrid_.empty() && v < baGrid_.size()) {
      p.baId = baGrid_[v];
      if (p.baId == 0) p.baId = nearestAtlasLabel(baGrid_, *ref, i, j, k, 6.0);
      p.ba = baName(p.baId);
    }
    if (ci >= 0) {
      if (const NiftiVolume* zz = zMap(ci)) if (v < zz->values.size()) p.z = zz->values[v];
      if (const NiftiVolume* tt = tMap(ci)) if (v < tt->values.size()) p.t = tt->values[v];
    }
    if (ev && ev->ok && ev->contrastIndex == ci && v < ev->labeled.size()) {
      p.clusterId = ev->labeled[v];
      p.inMask = ev->binary[v] != 0;
    }
    return p;
  }

  bool atlasVoxelColor(std::size_t v, AtlasMode mode, AtlasStyle style, std::uint8_t rgb[3]) {
    const std::vector<std::uint32_t>& colors = atlasColorVolume(mode, style);
    if (v >= colors.size() || colors[v] == 0) return false;
    rgb[0] = static_cast<std::uint8_t>((colors[v] >> 16) & 255);
    rgb[1] = static_cast<std::uint8_t>((colors[v] >> 8) & 255);
    rgb[2] = static_cast<std::uint8_t>(colors[v] & 255);
    return true;
  }

  // Предрасчитанный цвет атласа: 0 — прозрачно, иначе 0x00RRGGBB.
  // Считается один раз при смене режима/стиля, а не на каждый пиксель среза.
  const std::vector<std::uint32_t>& atlasColorVolume(AtlasMode mode, AtlasStyle style) {
    ensureAtlases();
    const int modeI = static_cast<int>(mode);
    const int styleI = static_cast<int>(style);
    if (atlasColorMode_ == modeI && atlasColorStyle_ == styleI && (mode == AtlasMode::None || !atlasColor_.empty())) return atlasColor_;
    atlasColorMode_ = modeI;
    atlasColorStyle_ = styleI;
    const NiftiVolume* ref = reference();
    if (!ref || mode == AtlasMode::None) {
      atlasColor_.clear();
      return atlasColor_;
    }
    const std::size_t n = ref->voxelCount();
    atlasColor_.assign(n, 0);
    const bool useAal = (mode == AtlasMode::Aal || mode == AtlasMode::Both) && !aalGrid_.empty();
    const bool useBa = (mode == AtlasMode::Ba || mode == AtlasMode::Both) && !baGrid_.empty();
    int maxA = 0, maxB = 0;
    if (useAal) for (int c : aalGrid_) if (c > maxA) maxA = c;
    if (useBa) for (int c : baGrid_) if (c > maxB) maxB = c;
    std::vector<std::uint32_t> lutA(static_cast<std::size_t>(maxA) + 1, 0);
    std::vector<std::uint32_t> lutB(static_cast<std::size_t>(maxB) + 1, 0);
    auto pack = [](const std::uint8_t rgb[3]) -> std::uint32_t {
      return (static_cast<std::uint32_t>(rgb[0]) << 16) | (static_cast<std::uint32_t>(rgb[1]) << 8) | rgb[2];
    };
    for (int c = 1; c <= maxA; ++c) {
      std::uint8_t rgb[3];
      atlasLabelColor(c, 1, rgb);
      lutA[static_cast<std::size_t>(c)] = pack(rgb);
    }
    for (int c = 1; c <= maxB; ++c) {
      std::uint8_t rgb[3];
      atlasLabelColor(c, 2, rgb);
      lutB[static_cast<std::size_t>(c)] = pack(rgb);
    }
    const int nx = ref->dim[0], ny = ref->dim[1], nz = ref->dim[2];
    const std::size_t sx = 1, sy = static_cast<std::size_t>(nx), sz = static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny);
    for (int k = 0; k < nz; ++k) {
      for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
          const std::size_t v = idxOf(*ref, i, j, k);
          const int la = useAal && v < aalGrid_.size() ? aalGrid_[v] : 0;
          const int lb = useBa && v < baGrid_.size() ? baGrid_[v] : 0;
          if (la == 0 && lb == 0) continue;
          if (style == AtlasStyle::Fill) {
            const std::uint32_t ca = (la > 0 && la <= maxA) ? lutA[static_cast<std::size_t>(la)] : 0;
            const std::uint32_t cb = (lb > 0 && lb <= maxB) ? lutB[static_cast<std::size_t>(lb)] : 0;
            if (la && lb) {
              const std::uint32_t rr = (((ca >> 16) & 255) + ((cb >> 16) & 255)) / 2;
              const std::uint32_t gg = (((ca >> 8) & 255) + ((cb >> 8) & 255)) / 2;
              const std::uint32_t bb = ((ca & 255) + (cb & 255)) / 2;
              atlasColor_[v] = (rr << 16) | (gg << 8) | bb;
            } else if (la) {
              atlasColor_[v] = ca;
            } else {
              atlasColor_[v] = cb;
            }
            continue;
          }
          bool edgeA = false, edgeB = false;
          const std::size_t nb[6] = {
              i > 0 ? v - sx : n, i + 1 < nx ? v + sx : n,
              j > 0 ? v - sy : n, j + 1 < ny ? v + sy : n,
              k > 0 ? v - sz : n, k + 1 < nz ? v + sz : n};
          for (std::size_t u : nb) {
            if (u >= n) continue;
            if (la && u < aalGrid_.size() && aalGrid_[u] != la) edgeA = true;
            if (lb && u < baGrid_.size() && baGrid_[u] != lb) edgeB = true;
          }
          if (!edgeA && !edgeB) continue;
          if (edgeA && edgeB) atlasColor_[v] = (235u << 16) | (235u << 8) | 245u;
          else if (edgeA) atlasColor_[v] = (120u << 16) | (220u << 8) | 255u;
          else atlasColor_[v] = (255u << 16) | (190u << 8) | 110u;
        }
      }
    }
    return atlasColor_;
  }

  bool saveMaps(int ci, const Evaluation& ev, const std::string& tag, std::string& outDir, std::string& error) {
    if (!ev.ok || ci < 0 || ci >= static_cast<int>(view.contrasts.size())) {
      error = "нет результата для сохранения";
      return false;
    }
    const Contrast& c = view.contrasts[static_cast<std::size_t>(ci)];
    std::string label = c.mapDir;
    if (!label.empty()) {
      const std::size_t slash = label.find_last_of("/\\");
      if (slash != std::string::npos) label = label.substr(slash + 1);
    }
    if (label.empty()) label = c.run + "_" + c.contrast;
    std::string cleanTag;
    for (unsigned char ch : tag) {
      if (std::isalnum(ch) || ch == '-' || ch == '_' || ch >= 0x80) cleanTag.push_back(static_cast<char>(ch));
    }
    if (!cleanTag.empty()) label += "_" + cleanTag;
    const std::filesystem::path dir = utf8ToPath(view.mapsDir) / utf8ToPath(label);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    outDir = pathToUtf8(dir);

    const NiftiVolume* zv = zMap(ci);
    if (!zv) { error = "нет z-карты"; return false; }
    NiftiVolume mask = *zv;
    mask.frames = 1;
    mask.values.assign(zv->voxelCount(), 0.0f);
    for (std::size_t v = 0; v < mask.values.size() && v < ev.binary.size(); ++v) mask.values[v] = ev.binary[v] ? 1.0f : 0.0f;
    mask.minValue = 0.0f;
    mask.maxValue = 1.0f;
    NiftiVolume zt = ev.overlayZ;
    for (float& x : zt.values) if (!std::isfinite(x)) x = 0.0f;
    zt.minValue = 0.0f;
    if (!saveNiftiGz(pathToUtf8(dir / "mask.nii.gz"), mask, error)) return false;
    if (!saveNiftiGz(pathToUtf8(dir / "z.nii.gz"), zt, error)) return false;

    std::ofstream csv(dir / "clusters.csv", std::ios::binary);
    csv << "cluster,voxels,volume_mm3,peak_z,peak_t,x_lps,y_lps,z_lps,i,j,k,aal,ba\n";
    for (const Cluster& cl : ev.clusters) {
      csv << cl.id << "," << cl.voxels << "," << cl.volumeMm3 << "," << cl.peakZ << ",";
      if (std::isfinite(cl.peakT)) csv << cl.peakT;
      csv << "," << cl.peakLps[0] << "," << cl.peakLps[1] << "," << cl.peakLps[2] << ","
          << cl.peakIjk[0] << "," << cl.peakIjk[1] << "," << cl.peakIjk[2] << ","
          << csvField(cl.aal) << "," << csvField(cl.ba) << "\n";
    }
    csv.close();

    const Thresholds& th = ev.thr;
    std::ofstream pj(dir / "params.json", std::ios::binary);
    auto num = [](double x) {
      if (!std::isfinite(x)) return std::string("null");
      char b[64];
      std::snprintf(b, sizeof(b), "%.6g", x);
      return std::string(b);
    };
    pj << "{\n  \"run\": " << jsonEscape(c.run) << ",\n  \"contrast\": " << jsonEscape(c.contrast)
       << ",\n  \"paradigm\": " << jsonEscape(c.paradigm) << ",\n  \"source\": \"Aegleum\",\n  \"params\": {\n"
       << "    \"p_unc\": " << num(th.pUnc) << ",\n"
       << "    \"t_thr\": " << (th.tThr > 0 ? num(th.tThr) : "null") << ",\n"
       << "    \"z_thr\": " << (th.zThr > 0 ? num(th.zThr) : "null") << ",\n"
       << "    \"pct_max\": " << (th.pctMax > 0 ? num(th.pctMax) : "null") << ",\n"
       << "    \"cluster\": " << th.cluster << ",\n"
       << "    \"cluster_mm3\": " << (th.clusterMm3 > 0 ? num(th.clusterMm3) : "null") << ",\n"
       << "    \"hemi\": " << jsonEscape(th.hemi) << ",\n"
       << "    \"midline_margin\": " << num(th.midlineMargin) << ",\n"
       << "    \"keep_n_clusters\": " << (th.keepNClusters > 0 ? std::to_string(th.keepNClusters) : "null") << ",\n"
       << "    \"keep_by\": " << jsonEscape(th.keepBy);
    const char* keys[6] = {"world_xmin", "world_xmax", "world_ymin", "world_ymax", "world_zmin", "world_zmax"};
    for (int k = 0; k < 6; ++k) pj << ",\n    \"" << keys[k] << "\": " << num(th.world[k]);
    pj << "\n  },\n  \"threshold_rule\": " << jsonEscape(ev.how) << ",\n  \"min_cluster_voxels\": " << ev.minClusterVoxels
       << ",\n  \"voxels\": " << ev.voxels << ",\n  \"volume_cm3\": " << num(ev.volumeCm3)
       << ",\n  \"laterality\": {\"whole_brain\": " << (ev.laterality.hasWhole ? num(ev.laterality.whole) : "null")
       << ", \"regional\": " << (ev.laterality.hasRegional ? num(ev.laterality.regional) : "null")
       << ", \"region_name\": " << jsonEscape(ev.laterality.regionName) << ", \"convention\": \"(L-R)/(L+R)\"}\n}\n";
    return true;
  }

  static bool saveNiftiGz(const std::string& path, const NiftiVolume& lpsVol, std::string& error) {
    NiftiVolume ras = lpsVol;
    niftiAffineRasToLps(ras);
    const std::string tmp = path + ".tmp.nii";
    if (!saveNiftiFile(tmp, ras, error)) return false;
    std::ifstream in(utf8ToPath(tmp), std::ios::binary);
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove(utf8ToPath(tmp), ec);
    std::vector<std::uint8_t> gz = gzipStored(data);
    std::ofstream out(utf8ToPath(path), std::ios::binary);
    if (!out) { error = "не удалось записать " + path; return false; }
    out.write(reinterpret_cast<const char*>(gz.data()), static_cast<std::streamsize>(gz.size()));
    return static_cast<bool>(out);
  }

  static std::vector<std::uint8_t> gzipStored(const std::vector<std::uint8_t>& raw) {
    std::vector<std::uint8_t> out = {0x1f, 0x8b, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0xff};
    std::size_t pos = 0;
    do {
      const std::size_t chunk = std::min<std::size_t>(65535, raw.size() - pos);
      const bool last = pos + chunk >= raw.size();
      out.push_back(last ? 1 : 0);
      out.push_back(static_cast<std::uint8_t>(chunk & 0xFF));
      out.push_back(static_cast<std::uint8_t>((chunk >> 8) & 0xFF));
      const std::uint16_t nlen = static_cast<std::uint16_t>(~chunk);
      out.push_back(static_cast<std::uint8_t>(nlen & 0xFF));
      out.push_back(static_cast<std::uint8_t>((nlen >> 8) & 0xFF));
      out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                 raw.begin() + static_cast<std::ptrdiff_t>(pos + chunk));
      pos += chunk;
    } while (pos < raw.size());
    const std::uint32_t crc = crc32(raw);
    const std::uint32_t size = static_cast<std::uint32_t>(raw.size());
    for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>((crc >> (8 * k)) & 0xFF));
    for (int k = 0; k < 4; ++k) out.push_back(static_cast<std::uint8_t>((size >> (8 * k)) & 0xFF));
    return out;
  }

 private:
  struct CacheEntry {
    NiftiVolume z;
    NiftiVolume t;
    bool zTried = false, tTried = false;
    bool zOk = false, tOk = false;
  };
  std::map<int, CacheEntry> cache_;
  std::vector<std::int32_t> aalGrid_, baGrid_;
  bool atlasesLoaded_ = false;
  std::vector<std::uint32_t> atlasColor_;
  int atlasColorMode_ = -1;
  int atlasColorStyle_ = -1;
  int refIndex_ = -1;

  static std::uint32_t crc32(const std::vector<std::uint8_t>& data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t b : data) {
      crc ^= b;
      for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
  }

  static std::string csvField(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) {
      if (c == '"') out += "\"\"";
      else out.push_back(c);
    }
    return out + "\"";
  }

  const NiftiVolume* volumeFor(int ci, bool tMapFlag) {
    if (ci < 0 || ci >= static_cast<int>(view.contrasts.size())) return nullptr;
    CacheEntry& e = cache_[ci];
    const Contrast& c = view.contrasts[static_cast<std::size_t>(ci)];
    if (!tMapFlag) {
      if (!e.zTried) {
        e.zTried = true;
        std::string err;
        if (!c.zPath.empty() && loadNiftiFile(c.zPath, e.z, err)) {
          niftiAffineRasToLps(e.z);
          e.zOk = e.z.valid();
        }
      }
      return e.zOk ? &e.z : nullptr;
    }
    if (!e.tTried) {
      e.tTried = true;
      std::string err;
      if (!c.tPath.empty() && loadNiftiFile(c.tPath, e.t, err)) {
        niftiAffineRasToLps(e.t);
        e.tOk = e.t.valid();
      }
    }
    return e.tOk ? &e.t : nullptr;
  }

  void ensureAtlases() {
    if (atlasesLoaded_) return;
    atlasesLoaded_ = true;
    const NiftiVolume* ref = reference();
    if (!ref) return;
    std::string err;
    NiftiVolume a;
    if (!view.aal.path.empty() && loadNiftiFile(view.aal.path, a, err)) {
      niftiAffineRasToLps(a);
      aalGrid_ = labelsOnGrid(a, *ref);
    }
    NiftiVolume b;
    if (!view.ba.path.empty() && loadNiftiFile(view.ba.path, b, err)) {
      niftiAffineRasToLps(b);
      baGrid_ = labelsOnGrid(b, *ref);
    }
  }

  static void clusterFilter(const NiftiVolume& vol, const std::vector<std::uint8_t>& binary, const float* z,
                            int minK, int keepN, const std::string& keepBy, std::vector<std::uint8_t>& outBinary,
                            std::vector<std::int32_t>& outLabeled,
                            std::vector<std::tuple<int, int, double>>* ranked) {
    const int nx = vol.dim[0], ny = vol.dim[1], nz = vol.dim[2];
    const std::size_t n = binary.size();
    std::vector<std::int32_t> lab(n, 0);
    int nlab = 0;
    std::vector<std::size_t> stack;
    const std::size_t sx = 1, sy = static_cast<std::size_t>(nx), sz = static_cast<std::size_t>(nx) * static_cast<std::size_t>(ny);
    for (std::size_t seed = 0; seed < n; ++seed) {
      if (!binary[seed] || lab[seed]) continue;
      ++nlab;
      lab[seed] = nlab;
      stack.clear();
      stack.push_back(seed);
      while (!stack.empty()) {
        const std::size_t v = stack.back();
        stack.pop_back();
        const int i = static_cast<int>(v % sy);
        const int j = static_cast<int>((v / sy) % static_cast<std::size_t>(ny));
        const int k = static_cast<int>(v / sz);
        const std::size_t nb[6] = {i > 0 ? v - sx : n, i + 1 < nx ? v + sx : n, j > 0 ? v - sy : n,
                                   j + 1 < ny ? v + sy : n, k > 0 ? v - sz : n, k + 1 < nz ? v + sz : n};
        for (std::size_t u : nb) {
          if (u >= n || !binary[u] || lab[u]) continue;
          lab[u] = nlab;
          stack.push_back(u);
        }
      }
    }
    std::vector<int> sizes(static_cast<std::size_t>(nlab) + 1, 0);
    std::vector<double> peaks(static_cast<std::size_t>(nlab) + 1, -std::numeric_limits<double>::infinity());
    for (std::size_t v = 0; v < n; ++v) {
      const std::int32_t l = lab[v];
      if (!l) continue;
      ++sizes[static_cast<std::size_t>(l)];
      if (std::isfinite(z[v]) && z[v] > peaks[static_cast<std::size_t>(l)]) peaks[static_cast<std::size_t>(l)] = z[v];
    }
    struct Item { int cid; int size; double peak; };
    std::vector<Item> keep;
    for (int cid = 1; cid <= nlab; ++cid) {
      if (sizes[static_cast<std::size_t>(cid)] >= std::max(1, minK)) {
        keep.push_back({cid, sizes[static_cast<std::size_t>(cid)], peaks[static_cast<std::size_t>(cid)]});
      }
    }
    const bool bySize = keepBy == "size";
    std::stable_sort(keep.begin(), keep.end(), [&](const Item& a, const Item& b) {
      return bySize ? a.size > b.size : a.peak > b.peak;
    });
    if (keepN > 0 && keep.size() > static_cast<std::size_t>(keepN)) keep.resize(static_cast<std::size_t>(keepN));
    std::vector<std::int32_t> lut(static_cast<std::size_t>(nlab) + 1, 0);
    if (ranked) ranked->clear();
    for (std::size_t r = 0; r < keep.size(); ++r) {
      lut[static_cast<std::size_t>(keep[r].cid)] = static_cast<std::int32_t>(r + 1);
      if (ranked) ranked->emplace_back(static_cast<int>(r + 1), keep[r].size, keep[r].peak);
    }
    outLabeled.assign(n, 0);
    outBinary.assign(n, 0);
    for (std::size_t v = 0; v < n; ++v) {
      const std::int32_t l = lab[v];
      if (!l) continue;
      const std::int32_t r = lut[static_cast<std::size_t>(l)];
      outLabeled[v] = r;
      outBinary[v] = r > 0 ? 1 : 0;
    }
  }

  void computeLaterality(const NiftiVolume& vol, const Contrast& c, const std::vector<std::uint8_t>& mask,
                         Laterality& out) {
    out = Laterality{};
    ensureAtlases();
    int left = 0, right = 0;
    std::vector<std::size_t> voxels;
    std::vector<std::array<double, 3>> ras;
    const std::size_t nx = static_cast<std::size_t>(vol.dim[0]);
    const std::size_t ny = static_cast<std::size_t>(vol.dim[1]);
    auto rasAt = [&](std::size_t v, double r[3]) {
      const double ijk[3] = {static_cast<double>(v % nx), static_cast<double>((v / nx) % ny),
                             static_cast<double>(v / (nx * ny))};
      double lps[3];
      voxelToLps(vol, ijk, lps);
      r[0] = -lps[0];
      r[1] = -lps[1];
      r[2] = lps[2];
    };
    for (std::size_t v = 0; v < mask.size(); ++v) {
      if (!mask[v]) continue;
      double r[3];
      rasAt(v, r);
      if (r[0] < 0) ++left;
      if (r[0] > 0) ++right;
      voxels.push_back(v);
      ras.push_back({r[0], r[1], r[2]});
    }
    if (left + right > 0) { out.hasWhole = true; out.whole = li(left, right); }
    out.leftVoxels = left;
    out.rightVoxels = right;
    const std::string group = paradigmGroup(c.paradigm, c.contrast);
    if (aalGrid_.empty() && baGrid_.empty()) return;
    auto aalIs = [&](std::size_t v, std::initializer_list<const char*> names) {
      if (aalGrid_.empty() || v >= aalGrid_.size() || aalGrid_[v] == 0) return false;
      const std::string nm = stemSide(aalName(aalGrid_[v]));
      for (const char* w : names) if (nm == w) return true;
      return false;
    };
    auto baIs = [&](std::size_t v, std::initializer_list<int> codes) {
      if (baGrid_.empty() || v >= baGrid_.size()) return false;
      for (int code : codes) if (baGrid_[v] == code) return true;
      return false;
    };
    std::vector<std::uint8_t> roi(voxels.size(), 0);
    if (group == "broca") {
      out.regionName = "Broca (BA44/45, IFG opercularis + triangularis)";
      for (std::size_t q = 0; q < voxels.size(); ++q) {
        roi[q] = (aalIs(voxels[q], {"Frontal_Inf_Oper", "Frontal_Inf_Tri", "Inferior Frontal Gyrus"}) ||
                  baIs(voxels[q], {44, 45})) ? 1 : 0;
      }
    } else if (group == "wernicke") {
      out.regionName = "Wernicke (posterior STG/MTG, angular + supramarginal)";
      double boundary[2] = {NAN, NAN};
      if (!aalGrid_.empty()) {
        double mn[2] = {INFINITY, INFINITY}, mx[2] = {-INFINITY, -INFINITY};
        for (std::size_t v = 0; v < aalGrid_.size(); ++v) {
          if (!aalIs(v, {"Temporal_Sup", "Temporal_Mid", "Superior Temporal Gyrus", "Middle Temporal Gyrus"})) continue;
          double r[3];
          rasAt(v, r);
          const int s = r[0] < 0 ? 0 : 1;
          mn[s] = std::min(mn[s], r[1]);
          mx[s] = std::max(mx[s], r[1]);
        }
        for (int s = 0; s < 2; ++s) if (std::isfinite(mn[s])) boundary[s] = (mn[s] + mx[s]) / 2.0;
      }
      for (std::size_t q = 0; q < voxels.size(); ++q) {
        const std::size_t v = voxels[q];
        const bool temporal = aalIs(v, {"Temporal_Sup", "Temporal_Mid", "Superior Temporal Gyrus", "Middle Temporal Gyrus"});
        const bool parietal = aalIs(v, {"Angular", "Supramarginal", "Angular Gyrus", "Supramarginal Gyrus"});
        const int s = ras[q][0] < 0 ? 0 : 1;
        bool post = false;
        if (temporal) {
          if (std::isfinite(boundary[s])) post = ras[q][1] <= boundary[s];
          else post = baIs(v, {22, 39, 40});
        }
        bool in = post || parietal;
        if (aalGrid_.empty()) in = in || baIs(v, {22, 39, 40});
        roi[q] = in ? 1 : 0;
      }
    } else if (group == "motor") {
      out.regionName = "Motor (precentral)";
      bool hasPrec = false;
      for (const auto& kv : view.aal.labels) {
        const std::string s = stemSide(kv.second);
        if (s == "Precentral" || s == "Precentral Gyrus") hasPrec = true;
      }
      for (std::size_t q = 0; q < voxels.size(); ++q) {
        bool in = aalIs(voxels[q], {"Precentral", "Precentral Gyrus"});
        if (!hasPrec) in = in || baIs(voxels[q], {4, 6});
        roi[q] = in ? 1 : 0;
      }
    } else if (group == "visual") {
      out.regionName = "Visual (occipital, BA17/18/19)";
      for (std::size_t q = 0; q < voxels.size(); ++q) {
        roi[q] = (aalIs(voxels[q], {"Occipital_Sup", "Occipital_Mid", "Occipital_Inf", "Calcarine", "Cuneus",
                                    "Superior Occipital Gyrus", "Middle Occipital Gyrus", "Inferior Occipital Gyrus"}) ||
                  baIs(voxels[q], {17, 18, 19})) ? 1 : 0;
      }
    } else {
      return;
    }
    int rl = 0, rr = 0;
    for (std::size_t q = 0; q < voxels.size(); ++q) {
      if (!roi[q]) continue;
      if (ras[q][0] < 0) ++rl;
      if (ras[q][0] > 0) ++rr;
    }
    out.leftVoxels = rl;
    out.rightVoxels = rr;
    if (rl + rr > 0) { out.hasRegional = true; out.regional = li(rl, rr); }
  }
};


// ───────────── Текст для протокола (клиническое описание фМРТ) ─────────────

// Русское название извилины по метке AAL (суффикс _L/_R отбрасывается).
inline std::string aalToRussian(const std::string& label) {
  std::string stem = label;
  // убрать пробелы по краям
  while (!stem.empty() && stem.front() == ' ') stem.erase(stem.begin());
  while (!stem.empty() && stem.back() == ' ') stem.pop_back();
  stem = stemSide(stem);
  static const std::map<std::string, std::string> table = {
      {"Precentral", "прецентральная извилина"},
      {"Postcentral", "постцентральная извилина"},
      {"Supp_Motor_Area", "дополнительная моторная кора (SMA)"},
      {"Paracentral_Lobule", "парацентральная долька"},
      {"Frontal_Inf_Tri", "нижняя лобная извилина, треугольная часть"},
      {"Frontal_Inf_Oper", "нижняя лобная извилина, оперкулярная часть"},
      {"Frontal_Inf_Orb", "нижняя лобная извилина, глазничная часть"},
      {"Frontal_Mid", "средняя лобная извилина"},
      {"Frontal_Mid_Orb", "средняя лобная извилина, глазничная часть"},
      {"Frontal_Sup", "верхняя лобная извилина"},
      {"Frontal_Sup_Orb", "верхняя лобная извилина, глазничная часть"},
      {"Frontal_Sup_Medial", "верхняя лобная извилина, медиальная часть"},
      {"Frontal_Mid_Orb_L", "средняя лобная извилина, глазничная часть"},
      {"Frontal_Med_Orb", "медиальная глазничная лобная кора"},
      {"Rectus", "прямая извилина"},
      {"Olfactory", "обонятельная кора"},
      {"Rolandic_Oper", "роландова покрышка"},
      {"Insula", "островок"},
      {"Cingulum_Ant", "передняя поясная кора"},
      {"Cingulum_Mid", "средняя поясная кора"},
      {"Cingulum_Post", "задняя поясная кора"},
      {"Hippocampus", "гиппокамп"},
      {"ParaHippocampal", "парагиппокампальная извилина"},
      {"Amygdala", "миндалина"},
      {"Calcarine", "шпорная борозда"},
      {"Cuneus", "клин"},
      {"Lingual", "язычная извилина"},
      {"Occipital_Sup", "верхняя затылочная извилина"},
      {"Occipital_Mid", "средняя затылочная извилина"},
      {"Occipital_Inf", "нижняя затылочная извилина"},
      {"Fusiform", "веретеновидная извилина"},
      {"Parietal_Sup", "верхняя теменная долька"},
      {"Parietal_Inf", "нижняя теменная долька"},
      {"SupraMarginal", "надкраевая извилина"},
      {"Angular", "угловая извилина"},
      {"Precuneus", "предклинье"},
      {"Temporal_Sup", "верхняя височная извилина"},
      {"Temporal_Mid", "средняя височная извилина"},
      {"Temporal_Inf", "нижняя височная извилина"},
      {"Temporal_Pole_Sup", "верхний височный полюс"},
      {"Temporal_Pole_Mid", "средний височный полюс"},
      {"Heschl", "извилина Гешля"},
      {"Caudate", "хвостатое ядро"},
      {"Putamen", "скорлупа"},
      {"Pallidum", "бледный шар"},
      {"Thalamus", "таламус"},
      {"Cerebelum_Crus1", "мозжечок (ножка I)"},
      {"Cerebelum_Crus2", "мозжечок (ножка II)"},
      {"Cerebelum_3", "мозжечок (долька III)"},
      {"Cerebelum_4_5", "мозжечок (дольки IV–V)"},
      {"Cerebelum_6", "мозжечок (долька VI)"},
      {"Cerebelum_7b", "мозжечок (долька VIIB)"},
      {"Cerebelum_8", "мозжечок (долька VIII)"},
      {"Cerebelum_9", "мозжечок (долька IX)"},
      {"Cerebelum_10", "мозжечок (долька X)"},
      {"Vermis_1_2", "червь мозжечка (I–II)"},
      {"Vermis_3", "червь мозжечка (III)"},
      {"Vermis_4_5", "червь мозжечка (IV–V)"},
      {"Vermis_6", "червь мозжечка (VI)"},
      {"Vermis_7", "червь мозжечка (VII)"},
      {"Vermis_8", "червь мозжечка (VIII)"},
      {"Vermis_9", "червь мозжечка (IX)"},
      {"Vermis_10", "червь мозжечка (X)"},
  };
  auto it = table.find(stem);
  if (it != table.end()) return it->second;
  // Варианты написания Cerebellum
  if (stem.rfind("Cerebellum", 0) == 0) {
    std::string alt = "Cerebelum" + stem.substr(10);
    it = table.find(alt);
    if (it != table.end()) return it->second;
  }
  return stem.empty() ? label : stem;
}

inline std::string baClean(std::string ba) {
  // "BA 45" / "Brodmann area 45" / "BA45" → "BA45"
  std::string digits;
  for (char c : ba) if (std::isdigit(static_cast<unsigned char>(c))) digits += c;
  if (digits.empty()) return ba;
  return "BA" + digits;
}

inline std::string ruDecimal(double v, int digits) {
  char b[48];
  std::snprintf(b, sizeof(b), "%.*f", digits, v);
  std::string s = b;
  if (s.find('.') != std::string::npos) {
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
  }
  for (char& c : s) if (c == '.') c = ',';
  return s;
}

inline std::string ruP(double p) {
  // 0.001 → 0,001 ; 0.01 → 0,01
  char b[48];
  std::snprintf(b, sizeof(b), "%.6f", p);
  std::string s = b;
  while (!s.empty() && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  for (char& c : s) if (c == '.') c = ',';
  return s;
}

// Строка порога контраста: t≥5 / z≥3,1 / p<0,001 (+ кластер, если отличается от defaults).
inline std::string thresholdTextRu(const Thresholds& thr, const Thresholds& defaults) {
  std::string s;
  if (thr.tThr > 0.0) s = "t≥" + ruDecimal(thr.tThr, 2);
  else if (thr.zThr > 0.0) s = "z≥" + ruDecimal(thr.zThr, 2);
  else s = "p<" + ruP(thr.pUnc);
  if (thr.cluster != defaults.cluster) s += ", кластер ≥ " + std::to_string(thr.cluster);
  return s;
}

struct ReportContrast {
  const Contrast* contrast = nullptr;
  Thresholds thr;
  const Evaluation* eval = nullptr;
};

namespace report_detail {

enum class Kind { Hand, Foot, Lips, Broca, Wernicke, Phonemes, Visual, Rest, Custom };

inline Kind kindOf(const Contrast& c) {
  const std::string p = lowerAscii(c.paradigm);
  const std::string ct = lowerAscii(c.contrast);
  if (p.find("foot") != std::string::npos) return Kind::Foot;
  if (p.find("hand") != std::string::npos) return Kind::Hand;
  if (p == "lips" || p == "tongue") return Kind::Lips;
  if (p.find("phonem") != std::string::npos) return Kind::Phonemes;
  if (p == "verbs_12x25" || p == "broca" || p == "broka") return Kind::Broca;
  if (p.find("wernicke") != std::string::npos || p == "words_12x25") return Kind::Wernicke;
  if (p == "visual") return Kind::Visual;
  if (p == "rest" || p == "resting") return Kind::Rest;
  if (p == "motor" || p == "motor_8x20") return Kind::Hand;
  if (ct == "broca" || ct == "toverbs") return Kind::Broca;
  if (ct.find("phonem") != std::string::npos && ct.find("gt") == std::string::npos) return Kind::Phonemes;
  if (ct.find("tones") != std::string::npos || ct.find("sentences") != std::string::npos || ct.find("words") != std::string::npos)
    return Kind::Wernicke;
  if (ct == "motor") return Kind::Hand;
  if (ct == "visual") return Kind::Visual;
  return Kind::Custom;
}

inline std::string sideOf(const Contrast& c) {
  if (c.side == "L" || c.side == "R") return c.side;
  const std::string p = lowerAscii(c.paradigm);
  if (p.rfind("lm", 0) == 0 || p.find("left") != std::string::npos) return "L";
  if (p.rfind("rm", 0) == 0 || p.find("right") != std::string::npos) return "R";
  return {};
}

// Короткое имя контраста для строки порогов.
inline std::string shortName(const Contrast& c) {
  switch (kindOf(c)) {
    case Kind::Hand: return "кисть";
    case Kind::Foot: return "стопа";
    case Kind::Lips: return "губы/язык";
    case Kind::Broca: return "Брока";
    case Kind::Wernicke: return "Вернике";
    case Kind::Phonemes: return "фонемы";
    case Kind::Visual: return "зрительная";
    case Kind::Rest: return "покой";
    default: return c.title.empty() ? c.key : c.title;
  }
}

inline std::string joinRu(const std::vector<std::string>& v, const std::string& sep, const std::string& lastSep) {
  std::string s;
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (i) s += (i + 1 == v.size()) ? lastSep : sep;
    s += v[i];
  }
  return s;
}

inline int hemiOf(const Cluster& cl) {  // +1 левое, -1 правое, 0 средняя линия (LPS: +X = левое)
  if (cl.peakLps[0] > 1.0) return 1;
  if (cl.peakLps[0] < -1.0) return -1;
  return 0;
}

inline bool isSma(const std::string& aal) { return stemSide(aal) == "Supp_Motor_Area"; }

inline std::string gyriList(const std::vector<const Cluster*>& cls, int hemi, bool& sma) {
  std::vector<std::string> names;
  for (const Cluster* cl : cls) {
    if (hemi != 0 && hemiOf(*cl) != hemi && hemiOf(*cl) != 0) continue;
    if (cl->aal.empty()) continue;
    if (isSma(cl->aal)) { sma = true; continue; }
    const std::string ru = aalToRussian(cl->aal);
    if (std::find(names.begin(), names.end(), ru) == names.end()) names.push_back(ru);
  }
  return joinRu(names, ", ", ", ");
}

inline std::string baList(const std::vector<const Cluster*>& cls, int hemi) {
  std::vector<int> nums;
  for (const Cluster* cl : cls) {
    if (hemi != 0 && hemiOf(*cl) != hemi && hemiOf(*cl) != 0) continue;
    if (cl->ba.empty()) continue;
    const std::string b = baClean(cl->ba);
    int n = std::atoi(b.c_str() + (b.rfind("BA", 0) == 0 ? 2 : 0));
    if (n > 0 && std::find(nums.begin(), nums.end(), n) == nums.end()) nums.push_back(n);
  }
  if (nums.empty()) return {};
  // Соседние номера объединяем через тире, если их два подряд и они отличаются на 1–2 (BA6–4).
  std::string s;
  for (std::size_t i = 0; i < nums.size(); ++i) {
    if (i) s += ", ";
    s += "BA" + std::to_string(nums[i]);
  }
  return s;
}

inline std::string place(const std::vector<const Cluster*>& cls, int hemi, bool& sma) {
  std::string g = gyriList(cls, hemi, sma);
  std::string b = baList(cls, hemi);
  if (g.empty()) return b;
  if (b.empty()) return g;
  return g + " / " + b;
}

}  // namespace report_detail

inline std::string generateFmriClinicalReport(const std::vector<ReportContrast>& items, bool hasAal, bool hasBa) {
  using namespace report_detail;
  std::string out;
  if (items.empty()) return out;

  // ── Парадигмы ──
  out += "Парадигмы\n";
  bool hasHand = false, hasFoot = false, hasLips = false, broca = false, wern = false, phon = false, visual = false;
  std::vector<std::string> others;
  for (const auto& it : items) {
    if (!it.contrast) continue;
    switch (kindOf(*it.contrast)) {
      case Kind::Hand: hasHand = true; break;
      case Kind::Foot: hasFoot = true; break;
      case Kind::Lips: hasLips = true; break;
      case Kind::Broca: broca = true; break;
      case Kind::Wernicke: wern = true; break;
      case Kind::Phonemes: phon = true; break;
      case Kind::Visual: visual = true; break;
      case Kind::Rest: others.push_back("Покой — состояние покоя (resting-state)."); break;
      default: {
        const std::string t = it.contrast->title.empty() ? it.contrast->paradigm : it.contrast->title;
        others.push_back(t + " — собственный дизайн.");
        break;
      }
    }
  }
  if (hasHand || hasFoot) {
    std::string who = hasHand && hasFoot ? "Кисть / стопа" : hasHand ? "Кисть" : "Стопа";
    out += who + " — блочный мотор: «делаем» 20 с, пауза 20 с, 4 блока.\n";
  }
  if (hasLips) out += "Губы / язык — блочный мотор: «делаем» 20 с, пауза 20 с, 4 блока.\n";
  if (broca) out += "Брока — генерация глаголов минус слушание слов и артикуляция без смысла («бубубу»).\n";
  if (wern) out += "Вернике — предложения против тонов. Тоны — акустический фон.\n";
  if (phon) out += "Фонемы — фонологический анализ (генерация слов на заданную букву / фонемы).\n";
  if (visual) out += "Зрительная — блочная зрительная стимуляция.\n";
  for (const auto& o : others) out += o + "\n";
  out += "\n";

  // ── Пороги ──
  {
    std::vector<std::string> order;
    std::map<std::string, std::vector<std::string>> groups;
    for (const auto& it : items) {
      if (!it.contrast) continue;
      const std::string t = thresholdTextRu(it.thr, it.contrast->defaults);
      if (!groups.count(t)) order.push_back(t);
      auto& names = groups[t];
      const std::string n = shortName(*it.contrast);
      if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
    }
    std::string line = "Пороги: ";
    for (std::size_t i = 0; i < order.size(); ++i) {
      if (i) line += "; ";
      line += joinRu(groups[order[i]], ", ", " и ") + " " + order[i];
    }
    out += line + ".\n";
  }
  if (hasAal && hasBa) out += "Подписи извилин и зон Бродмана — атласы AAL и Brodmann.\n";
  else if (hasAal) out += "Подписи извилин — атлас AAL.\n";
  else if (hasBa) out += "Подписи зон Бродмана — атлас Brodmann.\n";

  // ── Находки по контрастам ──
  for (const auto& it : items) {
    if (!it.contrast || !it.eval) continue;
    const Contrast& c = *it.contrast;
    const Evaluation& ev = *it.eval;
    const Kind k = kindOf(c);
    out += "\n";
    std::string title;
    const std::string side = sideOf(c);
    const std::string sideRu = side == "L" ? " (левая)" : side == "R" ? " (правая)" : "";
    switch (k) {
      case Kind::Hand: title = "Кисть" + sideRu + "."; break;
      case Kind::Foot: title = "Стопа" + sideRu + "."; break;
      case Kind::Lips: title = "Губы / язык."; break;
      case Kind::Broca: title = "Зона Брока."; break;
      case Kind::Wernicke:
        title = lowerAscii(c.contrast).find("phonem") != std::string::npos ? "Зона Вернике, предложения > фонемы."
                                                                          : "Зона Вернике, предложения > тоны.";
        break;
      case Kind::Phonemes: title = "Фонемы."; break;
      case Kind::Visual: title = "Зрительная кора."; break;
      case Kind::Rest: title = "Состояние покоя."; break;
      default: title = (c.title.empty() ? c.key : c.title) + "."; break;
    }
    if (!ev.ok || ev.clusters.empty()) {
      out += title + " Значимых кластеров активации при заданном пороге не выявлено.\n";
      continue;
    }
    std::vector<const Cluster*> cls;
    for (const auto& cl : ev.clusters) cls.push_back(&cl);
    // Главный кластер — с наибольшим пиком z.
    std::stable_sort(cls.begin(), cls.end(), [](const Cluster* a, const Cluster* b) { return a->peakZ > b->peakZ; });
    const Cluster* main = cls.front();
    int leftN = 0, rightN = 0, leftVox = 0, rightVox = 0;
    for (const Cluster* cl : cls) {
      if (hemiOf(*cl) > 0) { ++leftN; leftVox += cl->voxels; }
      else if (hemiOf(*cl) < 0) { ++rightN; rightVox += cl->voxels; }
    }
    const int mainHemi = hemiOf(*main);
    const bool bilateral = leftN > 0 && rightN > 0;
    bool sma = false;

    if (k == Kind::Hand || k == Kind::Foot || k == Kind::Lips) {
      std::string para = title + " ";
      const int movedSide = side == "L" ? 1 : side == "R" ? -1 : 0;  // сторона движения
      if (bilateral) {
        const int stronger = leftVox >= rightVox ? 1 : -1;
        para += "Активация двусторонняя, сильнее " + std::string(stronger > 0 ? "слева" : "справа");
        bool smaStrong = false;
        const std::string pl = place(cls, stronger, smaStrong);
        if (!pl.empty()) para += " (" + pl + (smaStrong ? ", есть SMA" : "") + ")";
        else if (smaStrong) para += " (есть SMA)";
        para += ". ";
        const int other = -stronger;
        bool smaOther = false;
        const std::string po = place(cls, other, smaOther);
        para += std::string(other > 0 ? "Слева" : "Справа") + " тоже есть кластер";
        if (!po.empty()) para += " в области: " + po;
        if (movedSide != 0) {
          const int contraHemi = -movedSide;  // контралатеральная движению кора
          if (other == contraHemi) para += " — ожидаемая контралатеральная зона";
          if (stronger == movedSide && other == contraHemi)
            para += ", но слабее ипсилатеральной. Возможны зеркальные движения или работа обеих сторон";
        }
        para += ".";
      } else {
        const int h = leftN > 0 ? 1 : rightN > 0 ? -1 : mainHemi;
        std::string where = h > 0 ? "слева" : h < 0 ? "справа" : "по средней линии";
        if (movedSide != 0 && h != 0) where += h == -movedSide ? " (контралатерально)" : " (ипсилатерально)";
        bool smaH = false;
        const std::string pl = place(cls, h, smaH);
        para += (cls.size() == 1 ? "Очаг активации " : "Активация ") + where;
        if (!pl.empty()) para += ", " + pl;
        if (smaH) para += ", есть SMA";
        para += ".";
        if (k == Kind::Foot && std::fabs(main->peakLps[0]) < 25.0) para += " Соответствует «ножному гомункулусу».";
      }
      out += para + "\n";
      continue;
    }

    // Речевые и прочие парадигмы
    std::string para = title + " ";
    if (bilateral) {
      const int stronger = leftVox >= rightVox ? 1 : -1;
      bool s1 = false;
      const std::string p1 = place(cls, stronger, s1);
      para += "Активация двусторонняя, преимущественно " + std::string(stronger > 0 ? "слева" : "справа");
      if (!p1.empty()) para += ": " + p1;
      para += ". ";
      bool s2 = false;
      const std::string p2 = place(cls, -stronger, s2);
      para += std::string(stronger > 0 ? "Справа" : "Слева") + " также есть кластеры";
      if (!p2.empty()) para += ": " + p2;
      para += ".";
    } else {
      const int h = leftN > 0 ? 1 : rightN > 0 ? -1 : mainHemi;
      bool s1 = false;
      const std::string p1 = place(cls, h, s1);
      para += std::string(h > 0 ? "Слева" : h < 0 ? "Справа" : "По средней линии") + ": ";
      para += p1.empty() ? "кластер без подписи атласа" : p1;
      para += ".";
    }
    if (ev.laterality.hasRegional || ev.laterality.hasWhole) {
      const double liV = ev.laterality.hasRegional ? ev.laterality.regional : ev.laterality.whole;
      if (std::isfinite(liV)) para += " LI=" + ruDecimal(liV, 2) + ".";
    }
    if (k == Kind::Broca && mainHemi >= 0) {
      const std::string stem = stemSide(main->aal);
      if (stem == "Frontal_Inf_Tri" || stem == "Frontal_Inf_Oper") para += " Типичная зона Брока.";
    }
    out += para + "\n";
  }
  return out;
}

}  // namespace pet::fmri
