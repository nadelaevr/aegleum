#pragma once
// Нативная интерактивная панель МР-спектроскопии (GE PROBE-SV / CSI) внутри Aegleum.
// Автоматически активируется при получении артефакта kind = "mrs_view" (mrs_view.json).
// Работает одинаково на Windows (Win32 GDI) и Linux (GTK3/Cairo compat shim).

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace mrs_ui {

// --- Минимальный рекурсивный JSON-парсер без внешних зависимостей ---
struct JsonVal {
  enum Kind { Null, Bool, Num, Str, Arr, Obj };
  Kind kind = Null;
  bool b = false;
  double num = 0.0;
  std::string str;
  std::vector<JsonVal> arr;
  std::map<std::string, JsonVal> obj;

  const JsonVal* get(const std::string& k) const {
    if (kind != Obj) return nullptr;
    auto it = obj.find(k);
    return (it == obj.end()) ? nullptr : &it->second;
  }
  std::string asStr(const std::string& k, const std::string& def = "") const {
    const JsonVal* v = get(k);
    return (v && v->kind == Str) ? v->str : def;
  }
  double asNum(const std::string& k, double def = 0.0) const {
    const JsonVal* v = get(k);
    return (v && v->kind == Num) ? v->num : def;
  }
  bool hasNum(const std::string& k) const {
    const JsonVal* v = get(k);
    return v && v->kind == Num;
  }
  bool asBool(const std::string& k, bool def = false) const {
    const JsonVal* v = get(k);
    return (v && v->kind == Bool) ? v->b : def;
  }
};

struct JsonParser {
  const std::string& s;
  std::size_t i = 0;

  void skipWs() {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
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
  bool parseString(std::string& out) {
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
      char c = s[i++];
      if (c == '"') return true;
      if (c == '\\' && i < s.size()) {
        char e = s[i++];
        if (e == '"' || e == '\\' || e == '/') out.push_back(e);
        else if (e == 'n') out.push_back('\n');
        else if (e == 'r') out.push_back('\r');
        else if (e == 't') out.push_back('\t');
        else if (e == 'u' && i + 4 <= s.size()) {
          unsigned cp = 0;
          for (int k = 0; k < 4; ++k) {
            char h = s[i++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
            else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
          }
          appendUtf8(out, cp);
        }
      } else {
        out.push_back(c);
      }
    }
    return false;
  }
  bool parseValue(JsonVal& out) {
    skipWs();
    if (i >= s.size()) return false;
    char c = s[i];
    if (c == '"') {
      out.kind = JsonVal::Str;
      return parseString(out.str);
    }
    if (c == '{') {
      ++i;
      out.kind = JsonVal::Obj;
      skipWs();
      if (i < s.size() && s[i] == '}') { ++i; return true; }
      while (i < s.size()) {
        skipWs();
        std::string key;
        if (!parseString(key)) return false;
        skipWs();
        if (i >= s.size() || s[i] != ':') return false;
        ++i;
        JsonVal val;
        if (!parseValue(val)) return false;
        out.obj[std::move(key)] = std::move(val);
        skipWs();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == '}') { ++i; return true; }
        return false;
      }
      return false;
    }
    if (c == '[') {
      ++i;
      out.kind = JsonVal::Arr;
      skipWs();
      if (i < s.size() && s[i] == ']') { ++i; return true; }
      while (i < s.size()) {
        JsonVal val;
        if (!parseValue(val)) return false;
        out.arr.push_back(std::move(val));
        skipWs();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == ']') { ++i; return true; }
        return false;
      }
      return false;
    }
    if (s.compare(i, 4, "true") == 0) { i += 4; out.kind = JsonVal::Bool; out.b = true; return true; }
    if (s.compare(i, 5, "false") == 0) { i += 5; out.kind = JsonVal::Bool; out.b = false; return true; }
    if (s.compare(i, 4, "null") == 0) { i += 4; out.kind = JsonVal::Null; return true; }
    const char* start = s.c_str() + i;
    char* end = nullptr;
    double v = std::strtod(start, &end);
    if (end == start) return false;
    i = static_cast<std::size_t>(end - s.c_str());
    out.kind = JsonVal::Num;
    out.num = v;
    return true;
  }
};

inline COLORREF parseHexColor(const std::string& hex, COLORREF fallback) {
  if (hex.size() == 7 && hex[0] == '#') {
    unsigned rv = 0, gv = 0, bv = 0;
    if (std::sscanf(hex.c_str() + 1, "%02x%02x%02x", &rv, &gv, &bv) == 3) {
      return RGB(rv, gv, bv);
    }
  }
  return fallback;
}

inline void readNumArray(const JsonVal* arr, std::vector<float>& out) {
  out.clear();
  if (!arr || arr->kind != JsonVal::Arr) return;
  out.reserve(arr->arr.size());
  for (const auto& el : arr->arr) {
    out.push_back(el.kind == JsonVal::Num ? static_cast<float>(el.num) : 0.0f);
  }
}

struct MrsSpectrum {
  int seriesNumber = 0;
  double teMs = 35.0;
  double crScale = 1.0;
  double waterScale = 1.0;
  bool hasWaterScale = false;
  std::vector<float> ppm;
  std::vector<float> corr;
  std::vector<float> raw;
  std::vector<float> baseline;
  std::vector<float> fit;
  std::vector<float> residual;

  double naaCr = -1.0, choCr = -1.0, choNaa = -1.0, miCr = -1.0, lacCr = 0.0;
  bool hasMiCr = false;
  double geNaaCr = -1.0, geChoCr = -1.0, geMiCr = -1.0, geH2o = -1.0;
  double naaH2o = -1.0, crH2o = -1.0, choH2o = -1.0, miH2o = -1.0;
  std::string choNaaGrade;
  COLORREF choNaaColor = RGB(148, 163, 184);

  double fwhmHz = -1.0, waterSuppPct = -1.0, snr = 0.0, r2 = 0.0;
  std::string qcGrade;
  COLORREF qcColor = RGB(34, 197, 94);
  bool lacInverted = false;
};

struct MrsLactateInfo {
  bool valid = false;
  std::string status;
  std::string severity;
  COLORREF color = RGB(34, 197, 94);
  std::string explanation;
  double lacPosTe35 = -1.0;
  double lacInvTe144 = -1.0;
  double lacInvSnr = -1.0;
  double lip09Te35 = -1.0;
  bool alanineDetected = false;
};

struct MrsVoxel {
  int id = 1;
  std::string label;
  std::string role;
  COLORREF color = RGB(249, 115, 22);
  std::string hemisphere;
  std::string hemisphereShort;
  bool hasCenter = false;
  double centerLps[3] = {0.0, 0.0, 0.0};
  double sizeMm[3] = {0.0, 0.0, 0.0};
  double volumeCm3 = 0.0;
  MrsLactateInfo lactate;
  std::vector<MrsSpectrum> spectra;
};

struct MrsComparison {
  int lesionId = 1;
  int normalId = 2;
  std::string lesionLabel;
  std::string normalLabel;
  double teMs = 35.0;
  double dNaaCr = 0.0, dChoCr = 0.0, dChoNaa = 0.0, dMiCr = 0.0;
  bool hasDMi = false;
  double dNaaH2o = 0.0, dCrH2o = 0.0, dChoH2o = 0.0, dH2o = 0.0;
  bool hasWaterD = false;
};

struct MrsFlag {
  std::string severity;
  COLORREF color = RGB(245, 158, 11);
  std::string title;
  std::string text;
};

struct MrsHitItem {
  RECT rect{0, 0, 0, 0};
  int action = 0;   // 1=vox, 2=jump, 3=overlay, 4=te, 5=pair, 6=norm, 7=layer, 8=resetZoom, 9=copyProto, 10=openHtml
  int param = 0;
  std::wstring tip;
};

struct MrsViewState {
  bool loaded = false;
  std::string jsonPath;
  std::string htmlReportPath;
  std::string anatomySeriesUid;
  std::string anatomyFolder;
  std::string anatomyDescription;
  std::vector<MrsVoxel> voxels;
  std::vector<MrsComparison> comparisons;
  std::vector<MrsFlag> flags;
  std::string protocolText;

  // Interactive UI state
  int selectedVoxel = 0;
  bool overlayVoxels = false;
  int selectedTe = 0;   // index into uniqueTes
  bool pairTeMode = false;
  int normMode = 0;     // 0=Cr, 1=H2O, 2=Raw
  bool showSpec = true;
  bool showFit = true;
  bool showBaseline = false;
  bool showResidual = false;
  bool showPeakLabels = true;

  double ppmMin = 0.25;
  double ppmMax = 4.20;

  std::vector<double> uniqueTes;
  int scrollY = 0;
  int maxScrollY = 0;
  RECT plotRect{0, 0, 0, 0};
  RECT panelRect{0, 0, 0, 0};
  std::vector<MrsHitItem> hits;
  int hoverX = -1;
  int hoverY = -1;
  std::wstring copiedToast;
};

// Module results use UTF-8 paths. On Windows a narrow std::ifstream interprets
// its filename in the active ANSI code page, which breaks non-ASCII folders.
inline std::filesystem::path moduleViewPathFromUtf8(const std::string& utf8) {
  return std::filesystem::path(std::u8string(
      reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

inline bool loadMrsViewJson(const std::string& path, MrsViewState& st) {
  std::ifstream ifs(moduleViewPathFromUtf8(path), std::ios::binary);
  if (!ifs.is_open()) return false;
  std::ostringstream ss;
  ss << ifs.rdbuf();
  const std::string text = ss.str();

  JsonVal root;
  JsonParser parser{text, 0};
  if (!parser.parseValue(root) || root.kind != JsonVal::Obj) return false;

  st = MrsViewState{};
  st.jsonPath = path;
  st.htmlReportPath = root.asStr("html_report");
  st.anatomySeriesUid = root.asStr("anatomy_series_uid");
  st.anatomyFolder = root.asStr("anatomy_folder");
  st.anatomyDescription = root.asStr("anatomy_description");
  st.protocolText = root.asStr("protocol_text");

  if (const JsonVal* vArr = root.get("voxels"); vArr && vArr->kind == JsonVal::Arr) {
    for (const auto& vj : vArr->arr) {
      if (vj.kind != JsonVal::Obj) continue;
      MrsVoxel v;
      v.id = static_cast<int>(vj.asNum("id", 1));
      v.label = vj.asStr("label", "V1");
      v.role = vj.asStr("role");
      v.color = parseHexColor(vj.asStr("color"), RGB(249, 115, 22));
      v.hemisphere = vj.asStr("hemisphere");
      v.hemisphereShort = vj.asStr("hemisphere_short");
      v.volumeCm3 = vj.asNum("volume_cm3", 0.0);
      if (const JsonVal* c = vj.get("center_lps"); c && c->kind == JsonVal::Arr && c->arr.size() >= 3) {
        v.hasCenter = true;
        for (int k = 0; k < 3; ++k) v.centerLps[k] = c->arr[static_cast<std::size_t>(k)].num;
      }
      if (const JsonVal* sz = vj.get("size_mm"); sz && sz->kind == JsonVal::Arr && sz->arr.size() >= 3) {
        for (int k = 0; k < 3; ++k) v.sizeMm[k] = sz->arr[static_cast<std::size_t>(k)].num;
      }
      if (const JsonVal* lj = vj.get("lactate"); lj && lj->kind == JsonVal::Obj) {
        v.lactate.valid = true;
        v.lactate.status = lj->asStr("status");
        v.lactate.severity = lj->asStr("severity");
        v.lactate.color = parseHexColor(lj->asStr("color"), RGB(34, 197, 94));
        v.lactate.explanation = lj->asStr("explanation");
        v.lactate.lacPosTe35 = lj->asNum("lac_pos_te35_cr", -1.0);
        v.lactate.lacInvTe144 = lj->asNum("lac_inv_te144_cr", -1.0);
        v.lactate.lacInvSnr = lj->asNum("lac_inv_snr", -1.0);
        v.lactate.lip09Te35 = lj->asNum("lip09_te35_cr", -1.0);
        v.lactate.alanineDetected = lj->asBool("alanine_detected", false);
      }
      if (const JsonVal* sArr = vj.get("spectra"); sArr && sArr->kind == JsonVal::Arr) {
        for (const auto& sj : sArr->arr) {
          if (sj.kind != JsonVal::Obj) continue;
          MrsSpectrum sp;
          sp.seriesNumber = static_cast<int>(sj.asNum("series_number", 0));
          sp.teMs = sj.asNum("te_ms", 35.0);
          sp.crScale = std::max(1e-5, sj.asNum("cr_scale", 1.0));
          sp.hasWaterScale = sj.hasNum("water_scale");
          sp.waterScale = sp.hasWaterScale ? sj.asNum("water_scale", 1.0) : (1.0 / sp.crScale);
          readNumArray(sj.get("ppm"), sp.ppm);
          readNumArray(sj.get("corr"), sp.corr);
          readNumArray(sj.get("raw"), sp.raw);
          readNumArray(sj.get("baseline"), sp.baseline);
          readNumArray(sj.get("fit"), sp.fit);
          readNumArray(sj.get("residual"), sp.residual);
          if (const JsonVal* rj = sj.get("ratios"); rj && rj->kind == JsonVal::Obj) {
            sp.naaCr = rj->asNum("NAA/Cr", -1.0);
            sp.choCr = rj->asNum("Cho/Cr", -1.0);
            sp.choNaa = rj->asNum("Cho/NAA", -1.0);
            sp.hasMiCr = rj->hasNum("mI/Cr");
            sp.miCr = rj->asNum("mI/Cr", -1.0);
            sp.lacCr = rj->asNum("Lac/Cr", 0.0);
          }
          if (const JsonVal* gj = sj.get("ge_ratios"); gj && gj->kind == JsonVal::Obj) {
            sp.geNaaCr = gj->asNum("NAA/Cr", -1.0);
            sp.geChoCr = gj->asNum("Cho/Cr", -1.0);
            sp.geMiCr = gj->asNum("mI/Cr", -1.0);
            sp.geH2o = gj->asNum("H2O", -1.0);
          }
          if (const JsonVal* wj = sj.get("water_norm"); wj && wj->kind == JsonVal::Obj) {
            sp.naaH2o = wj->asNum("NAA/H2O", -1.0);
            sp.crH2o = wj->asNum("Cr/H2O", -1.0);
            sp.choH2o = wj->asNum("Cho/H2O", -1.0);
            sp.miH2o = wj->asNum("mI/H2O", -1.0);
          }
          sp.choNaaGrade = sj.asStr("cho_naa_grade");
          sp.choNaaColor = parseHexColor(sj.asStr("cho_naa_color"), RGB(148, 163, 184));
          if (const JsonVal* qj = sj.get("qc"); qj && qj->kind == JsonVal::Obj) {
            sp.fwhmHz = qj->asNum("fwhm_hz", -1.0);
            sp.waterSuppPct = qj->asNum("water_supp_pct", -1.0);
            sp.snr = qj->asNum("snr", 0.0);
            sp.r2 = qj->asNum("r2", 0.0);
            sp.qcGrade = qj->asStr("grade");
            sp.qcColor = parseHexColor(qj->asStr("color"), RGB(34, 197, 94));
          }
          sp.lacInverted = sj.asBool("lac_inverted", false);

          bool foundTe = false;
          for (double t : st.uniqueTes) {
            if (std::abs(t - sp.teMs) < 10.0) { foundTe = true; break; }
          }
          if (!foundTe) st.uniqueTes.push_back(sp.teMs);
          v.spectra.push_back(std::move(sp));
        }
      }
      st.voxels.push_back(std::move(v));
    }
  }
  std::sort(st.uniqueTes.begin(), st.uniqueTes.end());

  if (const JsonVal* cArr = root.get("comparisons"); cArr && cArr->kind == JsonVal::Arr) {
    for (const auto& cj : cArr->arr) {
      if (cj.kind != JsonVal::Obj) continue;
      MrsComparison c;
      c.lesionId = static_cast<int>(cj.asNum("lesion_id", 1));
      c.normalId = static_cast<int>(cj.asNum("normal_id", 2));
      c.lesionLabel = cj.asStr("lesion_label", "V1");
      c.normalLabel = cj.asStr("normal_label", "V2");
      c.teMs = cj.asNum("te_ms", 35.0);
      if (const JsonVal* rd = cj.get("ratio_deltas_pct"); rd && rd->kind == JsonVal::Obj) {
        c.dNaaCr = rd->asNum("NAA/Cr", 0.0);
        c.dChoCr = rd->asNum("Cho/Cr", 0.0);
        c.dChoNaa = rd->asNum("Cho/NAA", 0.0);
        c.hasDMi = rd->hasNum("mI/Cr");
        c.dMiCr = rd->asNum("mI/Cr", 0.0);
      }
      if (const JsonVal* wd = cj.get("water_deltas_pct"); wd && wd->kind == JsonVal::Obj) {
        c.hasWaterD = wd->hasNum("NAA/H2O");
        c.dNaaH2o = wd->asNum("NAA/H2O", 0.0);
        c.dCrH2o = wd->asNum("Cr/H2O", 0.0);
        c.dChoH2o = wd->asNum("Cho/H2O", 0.0);
      }
      c.dH2o = cj.asNum("h2o_delta_pct", 0.0);
      st.comparisons.push_back(std::move(c));
    }
  }

  if (const JsonVal* fArr = root.get("clinical_flags"); fArr && fArr->kind == JsonVal::Arr) {
    for (const auto& fj : fArr->arr) {
      if (fj.kind != JsonVal::Obj) continue;
      MrsFlag fl;
      fl.severity = fj.asStr("severity");
      fl.color = parseHexColor(fj.asStr("color"), RGB(245, 158, 11));
      fl.title = fj.asStr("title");
      fl.text = fj.asStr("text");
      st.flags.push_back(std::move(fl));
    }
  }

  st.loaded = !st.voxels.empty();
  return st.loaded;
}

inline const MrsSpectrum* findSpectrumForTe(const MrsVoxel& v, double targetTe) {
  const MrsSpectrum* best = nullptr;
  double bestDiff = 1e9;
  for (const auto& sp : v.spectra) {
    double d = std::abs(sp.teMs - targetTe);
    if (d < bestDiff) { bestDiff = d; best = &sp; }
  }
  return best;
}

inline double scaleForMode(const MrsSpectrum& sp, int normMode) {
  if (normMode == 0) return 1.0 / std::max(sp.crScale, 1e-5);
  if (normMode == 1 && sp.hasWaterScale) return sp.waterScale;
  return 1.0;
}

inline void copyUtf8ToClipboard(HWND hwnd, const std::string& utf8) {
#ifdef _WIN32
  const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
  if (wlen <= 0) return;
  if (!OpenClipboard(hwnd)) return;
  EmptyClipboard();
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<std::size_t>(wlen) * sizeof(wchar_t));
  if (hMem) {
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hMem));
    if (dst) {
      MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, dst, wlen);
      GlobalUnlock(hMem);
    }
    SetClipboardData(CF_UNICODETEXT, hMem);
  }
  CloseClipboard();
#else
  (void)hwnd;
  GtkClipboard* cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
  if (cb) {
    gtk_clipboard_set_text(cb, utf8.c_str(), static_cast<gint>(utf8.size()));
    gtk_clipboard_store(cb);
  }
#endif
}

inline void drawChipBtn(HDC dc, RECT r, const std::wstring& txt, bool active, COLORREF accent, HFONT font) {
  HBRUSH bg = CreateSolidBrush(active ? ui_tokens::kAccentActiveFill : ui_tokens::kSurfacePill);
  HPEN pen = CreatePen(PS_SOLID, 1, active ? accent : ui_tokens::kBorderSubtle);
  HGDIOBJ oldB = SelectObject(dc, bg);
  HGDIOBJ oldP = SelectObject(dc, pen);
  RoundRect(dc, r.left, r.top, r.right, r.bottom, 6, 6);
  SelectObject(dc, oldB);
  SelectObject(dc, oldP);
  DeleteObject(bg);
  DeleteObject(pen);
  HGDIOBJ oldF = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, active ? RGB(248, 250, 252) : RGB(180, 194, 212));
  DrawTextW(dc, txt.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(dc, oldF);
}

inline void drawIconChip(HDC dc, RECT r, int iconKind, bool active, COLORREF accent) {
  // iconKind: 1=crosshair, 2=layers/overlay, 3=copy, 4=html/external, 5=resetZoom
  HBRUSH bg = CreateSolidBrush(active ? ui_tokens::kAccentActiveFill : ui_tokens::kSurfacePill);
  HPEN pen = CreatePen(PS_SOLID, 1, active ? accent : ui_tokens::kBorderSubtle);
  HGDIOBJ oldB = SelectObject(dc, bg);
  HGDIOBJ oldP = SelectObject(dc, pen);
  RoundRect(dc, r.left, r.top, r.right, r.bottom, 6, 6);
  SelectObject(dc, oldB);
  SelectObject(dc, oldP);
  DeleteObject(bg);
  DeleteObject(pen);

  const int cx = (r.left + r.right) / 2;
  const int cy = (r.top + r.bottom) / 2;
  HPEN ip = CreatePen(PS_SOLID, 1, active ? accent : RGB(203, 213, 225));
  HGDIOBJ oldIp = SelectObject(dc, ip);
  HGDIOBJ oldNb = SelectObject(dc, GetStockObject(NULL_BRUSH));
  if (iconKind == 1) {
    // Crosshair target
    Ellipse(dc, cx - 5, cy - 5, cx + 6, cy + 6);
    MoveToEx(dc, cx - 7, cy, nullptr); LineTo(dc, cx - 2, cy);
    MoveToEx(dc, cx + 3, cy, nullptr); LineTo(dc, cx + 8, cy);
    MoveToEx(dc, cx, cy - 7, nullptr); LineTo(dc, cx, cy - 2);
    MoveToEx(dc, cx, cy + 3, nullptr); LineTo(dc, cx, cy + 8);
  } else if (iconKind == 2) {
    // Overlay compare (two overlapping waves)
    MoveToEx(dc, cx - 7, cy + 3, nullptr); LineTo(dc, cx - 3, cy - 4); LineTo(dc, cx + 1, cy + 3); LineTo(dc, cx + 7, cy + 3);
    MoveToEx(dc, cx - 7, cy + 1, nullptr); LineTo(dc, cx - 1, cy + 1); LineTo(dc, cx + 3, cy - 5); LineTo(dc, cx + 7, cy + 1);
  } else if (iconKind == 3) {
    // Copy clipboard
    RoundRect(dc, cx - 3, cy - 3, cx + 6, cy + 6, 2, 2);
    MoveToEx(dc, cx - 5, cy + 3, nullptr); LineTo(dc, cx - 5, cy - 6); LineTo(dc, cx + 3, cy - 6);
  } else if (iconKind == 4) {
    // External HTML
    RoundRect(dc, cx - 6, cy - 4, cx + 4, cy + 6, 2, 2);
    MoveToEx(dc, cx, cy, nullptr); LineTo(dc, cx + 6, cy - 6);
    MoveToEx(dc, cx + 2, cy - 6, nullptr); LineTo(dc, cx + 6, cy - 6); LineTo(dc, cx + 6, cy - 2);
  } else if (iconKind == 5) {
    // Reset zoom (1:1 box)
    MoveToEx(dc, cx - 6, cy - 2, nullptr); LineTo(dc, cx - 6, cy - 6); LineTo(dc, cx - 2, cy - 6);
    MoveToEx(dc, cx + 2, cy - 6, nullptr); LineTo(dc, cx + 6, cy - 6); LineTo(dc, cx + 6, cy - 2);
    MoveToEx(dc, cx - 6, cy + 2, nullptr); LineTo(dc, cx - 6, cy + 6); LineTo(dc, cx - 2, cy + 6);
    MoveToEx(dc, cx + 2, cy + 6, nullptr); LineTo(dc, cx + 6, cy + 6); LineTo(dc, cx + 6, cy + 2);
  } else if (iconKind == 6) {
    // Camera / PNG export
    RoundRect(dc, cx - 7, cy - 3, cx + 7, cy + 6, 2, 2);
    MoveToEx(dc, cx - 3, cy - 3, nullptr); LineTo(dc, cx - 2, cy - 6);
    LineTo(dc, cx + 2, cy - 6); LineTo(dc, cx + 3, cy - 3);
    Ellipse(dc, cx - 3, cy - 1, cx + 4, cy + 5);
  }
  SelectObject(dc, oldNb);
  SelectObject(dc, oldIp);
  DeleteObject(ip);
}

inline void drawSingleSpectrumCanvas(
    HDC dc,
    RECT pr,
    const MrsViewState& st,
    const std::vector<std::pair<const MrsVoxel*, const MrsSpectrum*>>& items,
    const std::wstring& title,
    HFONT fSmall,
    HFONT fTiny) {
  HBRUSH bg = CreateSolidBrush(RGB(9, 13, 20));
  FillRect(dc, &pr, bg);
  DeleteObject(bg);

  HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(36, 48, 68));
  HGDIOBJ oldP = SelectObject(dc, borderPen);
  HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Rectangle(dc, pr.left, pr.top, pr.right, pr.bottom);
  SelectObject(dc, oldB);
  SelectObject(dc, oldP);
  DeleteObject(borderPen);

  if (items.empty()) return;

  const int padL = 38, padR = 12, padT = 38, padB = 24;
  const int pw = std::max(40, static_cast<int>(pr.right - pr.left) - padL - padR);
  const int ph = std::max(40, static_cast<int>(pr.bottom - pr.top) - padT - padB);
  const int x0 = pr.left + padL;
  const int y0 = pr.top + padT;

  const double pMin = st.ppmMin;
  const double pMax = st.ppmMax;
  auto xOf = [&](double ppm) -> int {
    return x0 + static_cast<int>(std::lround(((pMax - ppm) / std::max(pMax - pMin, 0.05)) * pw));
  };

  // Compute y bounds across active items
  double ymin = -0.25, ymax = 1.4;
  for (const auto& it : items) {
    const MrsSpectrum& sp = *it.second;
    const double sc = scaleForMode(sp, st.normMode);
    const auto& arr = (st.normMode == 2 && st.showBaseline) ? sp.raw : sp.corr;
    for (std::size_t k = 0; k < sp.ppm.size() && k < arr.size(); ++k) {
      if (sp.ppm[k] < pMin || sp.ppm[k] > pMax) continue;
      const double v = static_cast<double>(arr[k]) * sc;
      if (v > ymax) ymax = v;
      if (v < ymin) ymin = v;
    }
  }
  const double ySpan = std::max(ymax - ymin, 0.1);
  ymax += ySpan * 0.22;
  ymin -= ySpan * 0.10;
  auto yOf = [&](double val) -> int {
    const double t = (val - ymin) / std::max(ymax - ymin, 1e-6);
    return y0 + static_cast<int>(std::lround((1.0 - t) * ph));
  };

  // Shaded Lactate zone (1.22..1.42 ppm)
  if (1.42 >= pMin && 1.22 <= pMax) {
    RECT lacR{
      std::max(x0, xOf(1.42)),
      y0,
      std::min(x0 + pw, xOf(1.22)),
      y0 + ph
    };
    if (lacR.right > lacR.left) {
      HBRUSH lacB = CreateSolidBrush(RGB(34, 18, 28));
      FillRect(dc, &lacR, lacB);
      DeleteObject(lacB);
    }
  }

  // Vertical ppm grid lines
  HPEN gridPen = CreatePen(PS_SOLID, 1, RGB(24, 34, 52));
  oldP = SelectObject(dc, gridPen);
  HGDIOBJ oldF = SelectObject(dc, fTiny);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(120, 138, 164));
  for (int p10 = 5; p10 <= 40; p10 += 5) {
    const double pv = p10 * 0.1;
    if (pv < pMin || pv > pMax) continue;
    const int gx = xOf(pv);
    MoveToEx(dc, gx, y0, nullptr);
    LineTo(dc, gx, y0 + ph);
    wchar_t buf[16];
    std::swprintf(buf, 16, L"%.1f", pv);
    RECT tr{gx - 18, y0 + ph + 2, gx + 18, y0 + ph + 18};
    DrawTextW(dc, buf, -1, &tr, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
  SelectObject(dc, oldP);
  DeleteObject(gridPen);

  // Zero line
  const int yZero = yOf(0.0);
  if (yZero >= y0 && yZero <= y0 + ph) {
    HPEN zPen = CreatePen(PS_DOT, 1, RGB(58, 74, 98));
    oldP = SelectObject(dc, zPen);
    MoveToEx(dc, x0, yZero, nullptr);
    LineTo(dc, x0 + pw, yZero);
    SelectObject(dc, oldP);
    DeleteObject(zPen);
  }

  // Peak reference guides + labels
  struct PeakRef { const wchar_t* name; double ppm; COLORREF col; bool shortOnly; };
  static const PeakRef kRefs[] = {
    {L"mI",  3.56, RGB(192, 132, 252), true},
    {L"Cho", 3.22, RGB(251, 113, 133), false},
    {L"Cr",  3.03, RGB(56, 189, 248),  false},
    {L"Glx", 2.35, RGB(251, 191, 36),  true},
    {L"NAA", 2.02, RGB(74, 222, 128),  false},
    {L"Lac", 1.33, RGB(244, 63, 94),   false},
    {L"Lip", 0.90, RGB(148, 163, 184), false},
  };
  bool allLongTe = true;
  for (const auto& it : items) if (it.second->teMs <= 60.0) allLongTe = false;

  if (st.showPeakLabels) {
    for (const auto& pk : kRefs) {
      if (pk.shortOnly && allLongTe) continue;
      if (pk.ppm < pMin || pk.ppm > pMax) continue;
      const int gx = xOf(pk.ppm);
      HPEN pp = CreatePen(PS_DOT, 1, RGB(42, 54, 74));
      oldP = SelectObject(dc, pp);
      MoveToEx(dc, gx, y0, nullptr);
      LineTo(dc, gx, y0 + ph);
      SelectObject(dc, oldP);
      DeleteObject(pp);

      SelectObject(dc, fSmall);
      SetTextColor(dc, pk.col);
      RECT lr{gx - 22, y0 - 16, gx + 22, y0 - 1};
      const wchar_t* lbl = (pk.ppm == 1.33 && allLongTe) ? L"Lac↓" : pk.name;
      DrawTextW(dc, lbl, -1, &lr, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
      SelectObject(dc, fTiny);
    }
  }

  auto plotSeries = [&](const std::vector<float>& ppmArr, const std::vector<float>& yArr,
                        double sc, COLORREF col, int widthPx, int style) {
    if (ppmArr.size() < 2 || yArr.size() < 2) return;
    HPEN pen = CreatePen(style, widthPx, col);
    oldP = SelectObject(dc, pen);
    bool started = false;
    const std::size_t n = std::min(ppmArr.size(), yArr.size());
    for (std::size_t k = 0; k < n; ++k) {
      if (ppmArr[k] < pMin || ppmArr[k] > pMax) continue;
      const int px = xOf(ppmArr[k]);
      const int py = std::max(y0, std::min(y0 + ph, yOf(static_cast<double>(yArr[k]) * sc)));
      if (!started) { MoveToEx(dc, px, py, nullptr); started = true; }
      else LineTo(dc, px, py);
    }
    SelectObject(dc, oldP);
    DeleteObject(pen);
  };

  const bool isCmp = items.size() > 1;
  for (const auto& it : items) {
    const MrsVoxel& v = *it.first;
    const MrsSpectrum& sp = *it.second;
    const double sc = scaleForMode(sp, st.normMode);
    if (st.showBaseline) plotSeries(sp.ppm, sp.baseline, sc, RGB(245, 158, 11), 1, PS_DOT);
    if (st.showResidual && !isCmp) plotSeries(sp.ppm, sp.residual, sc, RGB(100, 116, 139), 1, PS_SOLID);
    if (st.showSpec) plotSeries(sp.ppm, sp.corr, sc, isCmp ? v.color : RGB(226, 232, 240), isCmp ? 2 : 1, PS_SOLID);
    if (st.showFit) plotSeries(sp.ppm, sp.fit, sc, v.color, isCmp ? 1 : 2, isCmp ? PS_DOT : PS_SOLID);
  }

  // Title bar above peak labels (dedicated top strip, never overlaps mI/Cho/NAA)
  RECT hdrStrip{pr.left + 1, pr.top + 1, pr.right - 1, pr.top + 20};
  HBRUSH hdrBg = CreateSolidBrush(ui_tokens::kChromeBg);
  FillRect(dc, &hdrStrip, hdrBg);
  DeleteObject(hdrBg);
  SelectObject(dc, fSmall);
  SetTextColor(dc, RGB(236, 242, 252));
  RECT tr{pr.left + 8, pr.top + 3, pr.right - 138, pr.top + 19};
  DrawTextW(dc, title.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

  // Interactive hover crosshair
  if (st.hoverX >= x0 && st.hoverX <= x0 + pw && st.hoverY >= pr.top && st.hoverY <= pr.bottom) {
    HPEN cp = CreatePen(PS_SOLID, 1, RGB(148, 163, 184));
    oldP = SelectObject(dc, cp);
    MoveToEx(dc, st.hoverX, y0, nullptr);
    LineTo(dc, st.hoverX, y0 + ph);
    SelectObject(dc, oldP);
    DeleteObject(cp);

    const double hPpm = pMax - (static_cast<double>(st.hoverX - x0) / std::max(pw, 1)) * (pMax - pMin);
    const wchar_t* nearName = L"";
    double bestDist = 0.14;
    for (const auto& pk : kRefs) {
      double d = std::abs(pk.ppm - hPpm);
      if (d < bestDist) { bestDist = d; nearName = pk.name; }
    }
    wchar_t cbuf[64];
    if (nearName[0]) std::swprintf(cbuf, 64, L"%.2f ppm · %ls", hPpm, nearName);
    else std::swprintf(cbuf, 64, L"%.2f ppm", hPpm);
    RECT cr{pr.right - 132, pr.top + 4, pr.right - 6, pr.top + 20};
    HBRUSH cb = CreateSolidBrush(RGB(15, 23, 42));
    FillRect(dc, &cr, cb);
    DeleteObject(cb);
    SelectObject(dc, fTiny);
    SetTextColor(dc, RGB(248, 250, 252));
    DrawTextW(dc, cbuf, -1, &cr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }

  SelectObject(dc, oldF);
}

}  // namespace mrs_ui
