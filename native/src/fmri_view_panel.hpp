#pragma once
// Нативная научная панель результатов фМРТ внутри Aegleum (1:1 с webui/ пайплайна).
// Активируется артефактом kind = "fmri_view" (fmri_view.json).
// Блоки: контраст/парадигма (+мульти-наложение), «Под курсором» (AAL, BA, z/t),
// «Результат» (KPI, LI, таблица кластеров с переходом к пику), «Пороги» (живой
// пересчёт в C++), «Атлас» (AAL/BA, контур/заливка, прозрачность).

#include "fmri_engine.hpp"
#include "mrs_view_panel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace fmri_ui {

struct FmriHit {
  RECT rect{0, 0, 0, 0};
  int kind = 0;
  // 1 contrast select, 2 multi toggle, 3 multi include, 10 cluster row,
  // 20 p-/+, 21 t-/+, 22 z-/+, 23 pct-/+, 24 cluster-/+, 25 keepN-/+, 26 margin-/+,
  // 30 hemi, 31 reset, 32 save, 33 coords toggle, 34 keepBy,
  // 40..45 coord -/+ pairs (xmin,xmax,ymin,ymax,zmin,zmax), 46 clear coords
  // 50 atlas mode, 51 atlas style, 52 opacity -/+ , 60 warnings
  // 70 preset (index 0..3), 71 mode (0 p, 1 t, 2 z), 72 threshold slider, 73 threshold -/+, 74 cluster slider,
  // 75 advanced toggle, 80 copy protocol
  int index = 0;
  std::wstring tip;
};

struct FmriViewState {
  bool loaded = false;
  pet::fmri::Engine engine;
  std::string jsonPath;
  int active = 0;
  pet::fmri::Thresholds thr;
  std::vector<pet::fmri::Thresholds> thrByContrast;  // живые пороги каждого контраста отдельно
  pet::fmri::Evaluation eval;
  bool evalValid = false;
  int evalContrast = -1;

  bool multi = false;
  std::vector<char> multiOn;  // какие контрасты показывать в мульти-наложении

  pet::fmri::AtlasMode atlasMode = pet::fmri::AtlasMode::None;
  pet::fmri::AtlasStyle atlasStyle = pet::fmri::AtlasStyle::Contour;
  double atlasOpacity = 0.45;

  bool showCoords = false;
  bool showAdvanced = false;
  int dragSlider = 0;  // 0 нет, 1 порог, 2 кластер
  RECT thrSlider{0, 0, 0, 0};
  RECT clusterSlider{0, 0, 0, 0};
  unsigned long long copiedUntil = 0;
  bool showWarnings = false;
  int clusterScroll = 0;
  int selectedCluster = -1;
  std::string saveTag;
  std::wstring statusLine;

  // Проба: курсор мыши над срезом имеет приоритет над 3D-курсором.
  bool hoverValid = false;
  double hoverLps[3] = {0.0, 0.0, 0.0};
  bool hoverMouseKnown = false;
  int hoverMouseX = 0, hoverMouseY = 0;
  int hoverMouseW = 0, hoverMouseH = 0;
  pet::fmri::Probe probe;

  int overlayRevision = 0;
  RECT panelRect{0, 0, 0, 0};
  RECT clusterViewport{0, 0, 0, 0};
  std::vector<FmriHit> hits;
  int hoverX = -1, hoverY = -1;
  int scrollY = 0;
  int maxScroll = 0;
};

inline COLORREF parseHexColor(const std::string& hex, COLORREF fallback = RGB(249, 115, 22)) {
  std::string h = hex;
  if (!h.empty() && h[0] == '#') h = h.substr(1);
  if (h.size() < 6) return fallback;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
  };
  return RGB(nib(h[0]) * 16 + nib(h[1]), nib(h[2]) * 16 + nib(h[3]), nib(h[4]) * 16 + nib(h[5]));
}

inline bool loadFmriViewJson(const std::string& path, FmriViewState& st) {
  st = FmriViewState{};
  std::string err;
  if (!st.engine.load(path, err)) return false;
  st.loaded = true;
  st.jsonPath = path;
  st.active = 0;
  st.thr = st.engine.view.contrasts[0].defaults;
  st.thrByContrast.clear();
  for (const auto& c : st.engine.view.contrasts) st.thrByContrast.push_back(c.defaults);
  st.multiOn.assign(st.engine.view.contrasts.size(), 1);
  return true;
}

inline void fmriRecompute(FmriViewState& st) {
  if (!st.loaded) return;
  st.eval = st.engine.evaluate(st.active, st.thr);
  st.evalValid = st.eval.ok;
  st.evalContrast = st.active;
  ++st.overlayRevision;
}

inline std::wstring fmtNum(double v, int digits = 2) {
  if (!std::isfinite(v)) return L"—";
  wchar_t b[64];
  swprintf(b, 64, L"%.*f", digits, v);
  return b;
}

inline void drawSmallBtn(HDC dc, RECT r, const wchar_t* text, bool active, HFONT font) {
  HBRUSH b = CreateSolidBrush(active ? ui_tokens::kAccentActiveFill : ui_tokens::kSurfacePill);
  HPEN p = CreatePen(PS_SOLID, 1, active ? RGB(96, 165, 250) : RGB(58, 72, 96));
  HGDIOBJ ob = SelectObject(dc, b);
  HGDIOBJ op = SelectObject(dc, p);
  RoundRect(dc, r.left, r.top, r.right, r.bottom, 5, 5);
  SelectObject(dc, op);
  SelectObject(dc, ob);
  DeleteObject(b);
  DeleteObject(p);
  HGDIOBJ of = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, active ? RGB(235, 244, 255) : RGB(196, 208, 226));
  RECT t = r;
  DrawTextW(dc, text, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  SelectObject(dc, of);
}

inline void drawText(HDC dc, const std::wstring& s, RECT r, COLORREF c, HFONT f, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
  HGDIOBJ of = SelectObject(dc, f);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, c);
  DrawTextW(dc, s.c_str(), -1, &r, flags | DT_NOPREFIX);
  SelectObject(dc, of);
}

inline void fillRc(HDC dc, RECT r, COLORREF c) {
  HBRUSH b = CreateSolidBrush(c);
  FillRect(dc, &r, b);
  DeleteObject(b);
}

// Строка порога: подпись, −, значение, +.
inline void drawStepper(HDC dc, FmriViewState& st, int x, int y, int w, const wchar_t* label,
                        const std::wstring& value, int kindMinus, HFONT f, HFONT fb) {
  drawText(dc, label, RECT{x, y, x + w - 104, y + 22}, RGB(196, 208, 226), f);
  RECT minus{x + w - 102, y + 1, x + w - 82, y + 21};
  RECT val{x + w - 80, y + 1, x + w - 22, y + 21};
  RECT plus{x + w - 20, y + 1, x + w, y + 21};
  drawSmallBtn(dc, minus, L"−", false, fb);
  fillRc(dc, val, RGB(24, 30, 42));
  drawText(dc, value, val, RGB(255, 214, 96), fb, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  drawSmallBtn(dc, plus, L"+", false, fb);
  st.hits.push_back({minus, kindMinus, -1, L""});
  st.hits.push_back({plus, kindMinus, +1, L""});
}

inline const wchar_t* hemiLabel(const std::string& h) {
  if (h == "contra") return L"Контра";
  if (h == "ipsi") return L"Ипси";
  if (h == "left") return L"Лев";
  if (h == "right") return L"Прав";
  return L"Оба";
}


// Активный режим порога: 0 = p <, 1 = t ≥, 2 = z ≥.
inline int fmriThrMode(const pet::fmri::Thresholds& t) {
  if (t.tThr > 0.0) return 1;
  if (t.zThr > 0.0) return 2;
  return 0;
}

inline void fmriStoreThr(FmriViewState& st) {
  if (st.active >= 0 && st.active < static_cast<int>(st.thrByContrast.size())) {
    st.thrByContrast[static_cast<std::size_t>(st.active)] = st.thr;
  }
}

inline void fmriSelectContrast(FmriViewState& st, int index) {
  fmriStoreThr(st);
  st.active = index;
  if (index >= 0 && index < static_cast<int>(st.thrByContrast.size())) st.thr = st.thrByContrast[static_cast<std::size_t>(index)];
  else st.thr = st.engine.view.contrasts[static_cast<std::size_t>(index)].defaults;
}

inline double fmriPToSlider(double p) {
  p = std::clamp(p, 1e-6, 0.05);
  return (std::log10(0.05) - std::log10(p)) / (std::log10(0.05) - std::log10(1e-6));  // строже — правее
}
inline double fmriSliderToP(double f) {
  f = std::clamp(f, 0.0, 1.0);
  const double lp = std::log10(0.05) - f * (std::log10(0.05) - std::log10(1e-6));
  double p = std::pow(10.0, lp);
  const double stops[] = {0.05, 0.01, 0.005, 0.001, 0.0005, 0.0001, 0.00001, 0.000001};
  for (double s : stops) if (std::fabs(std::log10(p) - std::log10(s)) < 0.06) return s;
  const double m = std::pow(10.0, std::floor(std::log10(p)));
  return std::round(p / m * 10.0) / 10.0 * m;
}

// Применить позицию слайдера (доля 0..1) к текущему режиму. true, если значение изменилось.
inline bool fmriSetSliderFraction(FmriViewState& st, int which, double f) {
  f = std::clamp(f, 0.0, 1.0);
  auto& t = st.thr;
  if (which == 2) {
    const int v = static_cast<int>(std::lround(f * 50.0));
    if (v == t.cluster) return false;
    t.cluster = v;
    fmriStoreThr(st);
    return true;
  }
  const int mode = fmriThrMode(t);
  if (mode == 0) {
    const double p = fmriSliderToP(f);
    if (std::fabs(p - t.pUnc) < 1e-12) return false;
    t.pUnc = p;
  } else if (mode == 1) {
    const double v = std::round((1.5 + f * (12.0 - 1.5)) / 0.25) * 0.25;
    if (std::fabs(v - t.tThr) < 1e-9) return false;
    t.tThr = v;
  } else {
    const double v = std::round((1.5 + f * (10.0 - 1.5)) / 0.1) * 0.1;
    if (std::fabs(v - t.zThr) < 1e-9) return false;
    t.zThr = v;
  }
  fmriStoreThr(st);
  return true;
}

inline double fmriSliderFraction(const FmriViewState& st, int which) {
  const auto& t = st.thr;
  if (which == 2) return std::clamp(t.cluster / 50.0, 0.0, 1.0);
  const int mode = fmriThrMode(t);
  if (mode == 0) return fmriPToSlider(t.pUnc);
  if (mode == 1) return std::clamp((t.tThr - 1.5) / (12.0 - 1.5), 0.0, 1.0);
  return std::clamp((t.zThr - 1.5) / (10.0 - 1.5), 0.0, 1.0);
}

inline void drawSlider(HDC dc, RECT track, double f) {
  const int cy = (track.top + track.bottom) / 2;
  fillRc(dc, RECT{track.left, cy - 2, track.right, cy + 2}, RGB(40, 50, 70));
  const int kx = track.left + static_cast<int>(std::lround(f * (track.right - track.left)));
  fillRc(dc, RECT{track.left, cy - 2, kx, cy + 2}, RGB(96, 165, 250));
  HBRUSH b = CreateSolidBrush(RGB(226, 236, 250));
  HPEN p = CreatePen(PS_SOLID, 1, RGB(96, 165, 250));
  HGDIOBJ ob = SelectObject(dc, b);
  HGDIOBJ op = SelectObject(dc, p);
  Ellipse(dc, kx - 6, cy - 6, kx + 7, cy + 7);
  SelectObject(dc, op);
  SelectObject(dc, ob);
  DeleteObject(b);
  DeleteObject(p);
}

inline std::wstring fmriThrValueLabel(const pet::fmri::Thresholds& t) {
  wchar_t b[48];
  const int mode = fmriThrMode(t);
  if (mode == 0) {
    if (t.pUnc < 0.001) swprintf(b, 48, L"p < %.4g", t.pUnc);
    else swprintf(b, 48, L"p < %.3g", t.pUnc);
  } else if (mode == 1) swprintf(b, 48, L"t ≥ %.2f", t.tThr);
  else swprintf(b, 48, L"z ≥ %.1f", t.zThr);
  return b;
}

inline void drawFmriPanel(HDC dc, FmriViewState& st, int left, int top, int panelW, int height) {
  st.hits.clear();
  st.panelRect = RECT{left, top, left + panelW, height};
  fillRc(dc, st.panelRect, ui_tokens::kSurfaceElevated);
  HPEN divPen = CreatePen(PS_SOLID, 1, ui_tokens::kBorderHairline);
  HGDIOBJ oldP = SelectObject(dc, divPen);
  MoveToEx(dc, left, top, nullptr);
  LineTo(dc, left, height);
  SelectObject(dc, oldP);
  DeleteObject(divPen);

  HFONT fTitle = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fBody = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fBold = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
  HFONT fSmall = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

  const auto& view = st.engine.view;
  const int pad = 10;
  const int x0 = left + pad;
  const int x1 = left + panelW - pad;
  const int W = x1 - x0;
  const int savedDc = SaveDC(dc);
  IntersectClipRect(dc, left, top, left + panelW, height);
  int y = top + 8 - st.scrollY;

  // ── Заголовок и выбор контраста ──
  drawText(dc, L"фМРТ · клиническое картирование", RECT{x0, y, x1 - 90, y + 20}, RGB(226, 234, 246), fTitle);
  {
    const bool copied = st.copiedUntil != 0 && GetTickCount64() < st.copiedUntil;
    RECT cb{x1 - 26, y, x1, y + 20};
    if (copied) {
      cb = RECT{x1 - 92, y, x1, y + 20};
      drawSmallBtn(dc, cb, L"✓ Скопировано", true, fSmall);
    } else {
      drawSmallBtn(dc, cb, L"⧉", false, fBold);
    }
    st.hits.push_back({cb, 80, 0, L"Копировать текст для протокола"});
  }
  if (!view.warnings.empty() || view.status == "partial") {
    const bool copied = st.copiedUntil != 0 && GetTickCount64() < st.copiedUntil;
    const int wr = copied ? x1 - 96 : x1 - 30;
    RECT wb{wr - 54, y, wr, y + 20};
    drawSmallBtn(dc, wb, (L"⚠ " + std::to_wstring(std::max<std::size_t>(view.warnings.size(), 1))).c_str(), st.showWarnings, fSmall);
    st.hits.push_back({wb, 60, 0, L"Предупреждения обработки (например, частичная регистрация)"});
  }
  y += 24;
  {
    int x = x0;
    int rowY = y;
    for (std::size_t i = 0; i < view.contrasts.size(); ++i) {
      const auto& c = view.contrasts[i];
      std::wstring label = widen(c.title.empty() ? c.key : c.title);
      if (label.size() > 26) label = label.substr(0, 25) + L"…";
      const int w = std::clamp(static_cast<int>(label.size()) * 7 + 22, 60, 220);
      if (x + w > x1 - 34 && x > x0) { x = x0; rowY += 24; }
      RECT r{x, rowY, x + w, rowY + 21};
      const bool on = st.multi ? (i < st.multiOn.size() && st.multiOn[i]) : static_cast<int>(i) == st.active;
      mrs_ui::drawChipBtn(dc, r, label, on, parseHexColor(c.color), fSmall);
      // цветная точка парадигмы
      RECT dot{r.left + 5, r.top + 7, r.left + 12, r.top + 14};
      fillRc(dc, dot, parseHexColor(c.color));
      st.hits.push_back({r, st.multi ? 3 : 1, static_cast<int>(i),
                         st.multi ? L"Показать/скрыть этот контраст в мульти-наложении" : L"Выбрать контраст"});
      x += w + 4;
    }
    RECT rm{x1 - 30, y, x1, y + 21};
    if (x + 34 > x1) { rowY += 24; }
    rm = RECT{x1 - 30, rowY, x1, rowY + 21};
    drawSmallBtn(dc, rm, L"Σ", st.multi, fBold);
    st.hits.push_back({rm, 2, 0, L"Мульти-наложение: несколько парадигм одновременно своими цветами на T1"});
    y = rowY + 26;
  }
  if (st.showWarnings && (!view.warnings.empty() || view.status == "partial")) {
    const int n = std::min<int>(static_cast<int>(view.warnings.size()), 4);
    RECT box{x0, y, x1, y + 6 + std::max(1, n) * 16};
    fillRc(dc, box, RGB(48, 36, 20));
    int wy = y + 3;
    if (view.warnings.empty()) {
      drawText(dc, L"Статус: " + widen(view.status), RECT{x0 + 6, wy, x1 - 6, wy + 16}, RGB(250, 204, 120), fSmall);
      wy += 16;
    }
    for (int i = 0; i < n; ++i) {
      drawText(dc, L"• " + widen(view.warnings[static_cast<std::size_t>(i)]), RECT{x0 + 6, wy, x1 - 6, wy + 16},
               RGB(250, 204, 120), fSmall);
      wy += 16;
    }
    y = box.bottom + 6;
  }

  // ── Под курсором ──
  {
    const int h = 70;
    RECT box{x0, y, x1, y + h};
    fillRc(dc, box, RGB(20, 26, 38));
    drawText(dc, st.hoverValid ? L"Под курсором (мышь)" : L"Под курсором", RECT{x0 + 8, y + 3, x1 - 8, y + 18},
             RGB(140, 156, 180), fSmall);
    const auto& p = st.probe;
    if (!p.valid) {
      drawText(dc, L"Наведите или кликните по срезу T1", RECT{x0 + 8, y + 20, x1 - 8, y + 40}, RGB(170, 182, 200), fBody);
    } else {
      const std::wstring aal = p.aal.empty() ? L"вне атласа AAL" : widen(p.aal);
      drawText(dc, aal, RECT{x0 + 8, y + 18, x1 - 8, y + 36}, RGB(120, 220, 255), fBold);
      const std::wstring ba = p.ba.empty() ? L"BA —" : widen(p.ba);
      drawText(dc, ba, RECT{x0 + 8, y + 36, x0 + W / 2, y + 52}, RGB(255, 190, 110), fBody);
      std::wstring vals = L"z=" + fmtNum(p.z) + L"  t=" + fmtNum(p.t);
      if (p.clusterId > 0) vals += L"  кластер " + std::to_wstring(p.clusterId);
      drawText(dc, vals, RECT{x0 + W / 2, y + 36, x1 - 8, y + 52}, RGB(230, 236, 246), fBody);
      wchar_t co[96];
      swprintf(co, 96, L"LPS %.1f, %.1f, %.1f   воксель %d %d %d", p.lps[0], p.lps[1], p.lps[2], p.ijk[0], p.ijk[1], p.ijk[2]);
      drawText(dc, co, RECT{x0 + 8, y + 52, x1 - 8, y + 68}, RGB(140, 156, 180), fSmall);
    }
    y += h + 6;
  }

  const auto& c = view.contrasts[static_cast<std::size_t>(std::clamp(st.active, 0, static_cast<int>(view.contrasts.size()) - 1))];
  const auto& ev = st.eval;

  // ── Результат ──
  drawText(dc, L"Результат", RECT{x0, y, x1, y + 18}, RGB(150, 170, 200), fBold);
  y += 18;
  drawText(dc, widen(c.title), RECT{x0, y, x1, y + 18}, parseHexColor(c.color, RGB(230, 236, 246)), fBold);
  y += 18;
  {
    std::wstring sub = widen(c.run + " · " + c.paradigm);
    if (!c.side.empty()) sub += L" · сторона " + widen(c.side);
    if (!c.registrationStatus.empty()) sub += L" · регистрация: " + widen(c.registrationStatus);
    drawText(dc, sub, RECT{x0, y, x1, y + 16}, RGB(140, 156, 180), fSmall);
    y += 17;
  }
  drawText(dc, widen(ev.how) + L", кластер ≥ " + std::to_wstring(ev.minClusterVoxels) + L" вокс. T1",
           RECT{x0, y, x1, y + 16}, RGB(200, 210, 226), fSmall);
  y += 20;
  {
    const int gap = 6;
    const int cw = (W - 3 * gap) / 4;
    const int ch = 40;
    struct K { std::wstring v; std::wstring l; };
    std::wstring liText = L"—";
    std::wstring liLabel = L"LI (L−R)/(L+R)";
    if (ev.laterality.hasRegional) {
      liText = (ev.laterality.regional >= 0 ? L"+" : L"") + fmtNum(ev.laterality.regional);
      liLabel = L"LI региональный";
    } else if (ev.laterality.hasWhole) {
      liText = (ev.laterality.whole >= 0 ? L"+" : L"") + fmtNum(ev.laterality.whole);
      liLabel = L"LI весь мозг";
    }
    std::wstring peak = fmtNum(ev.hasPeak ? ev.peakZ : NAN);
    if (ev.hasPeak && std::isfinite(ev.peakT)) peak += L" / " + fmtNum(ev.peakT, 1);
    K ks[4] = {{fmtNum(ev.volumeCm3), L"объём, см³"}, {peak, L"пик z / t"},
               {std::to_wstring(ev.clusters.size()), L"кластеров"}, {liText, liLabel}};
    for (int i = 0; i < 4; ++i) {
      RECT r{x0 + i * (cw + gap), y, x0 + i * (cw + gap) + cw, y + ch};
      fillRc(dc, r, RGB(22, 28, 40));
      drawText(dc, ks[i].v, RECT{r.left + 2, r.top + 2, r.right - 2, r.top + 22}, RGB(255, 214, 96), fBold,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      drawText(dc, ks[i].l, RECT{r.left + 2, r.top + 22, r.right - 2, r.bottom - 1}, RGB(140, 156, 180), fSmall,
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    y += ch + 4;
    if (!ev.laterality.regionName.empty()) {
      std::wstring rn = widen(ev.laterality.regionName);
      if (ev.laterality.hasWhole && ev.laterality.hasRegional) {
        rn += L" · весь мозг " + std::wstring(ev.laterality.whole >= 0 ? L"+" : L"") + fmtNum(ev.laterality.whole);
      }
      drawText(dc, rn, RECT{x0, y, x1, y + 15}, RGB(140, 156, 180), fSmall);
      y += 16;
    }
  }
  // Таблица кластеров
  {
    const int rowH = 18;
    const int reservedBelow = 250 + (st.showCoords ? 70 : 0);
    const int avail = std::max(rowH * 2, height - reservedBelow - (y + rowH));
    const int rows = std::max(1, std::min<int>(static_cast<int>(ev.clusters.size()), avail / rowH));
    const int cols[6] = {0, 28, 78, 150, 200, 262};
    drawText(dc, L"#", RECT{x0 + cols[0], y, x0 + cols[1], y + rowH}, RGB(140, 156, 180), fSmall);
    drawText(dc, L"вокс.", RECT{x0 + cols[1], y, x0 + cols[2], y + rowH}, RGB(140, 156, 180), fSmall);
    drawText(dc, L"мм³", RECT{x0 + cols[2], y, x0 + cols[3], y + rowH}, RGB(140, 156, 180), fSmall);
    drawText(dc, L"пик z", RECT{x0 + cols[3], y, x0 + cols[4], y + rowH}, RGB(140, 156, 180), fSmall);
    drawText(dc, L"LPS x y z", RECT{x0 + cols[4], y, x0 + cols[5], y + rowH}, RGB(140, 156, 180), fSmall);
    drawText(dc, L"AAL · BA", RECT{x0 + cols[5], y, x1, y + rowH}, RGB(140, 156, 180), fSmall);
    y += rowH;
    st.clusterViewport = RECT{x0, y, x1, y + rows * rowH};
    const int maxScroll = std::max(0, static_cast<int>(ev.clusters.size()) - rows);
    st.clusterScroll = std::clamp(st.clusterScroll, 0, maxScroll);
    if (ev.clusters.empty()) {
      drawText(dc, ev.ok ? L"нет кластеров при этих порогах" : L"z-карта не загружена", RECT{x0, y, x1, y + rowH},
               RGB(170, 182, 200), fSmall);
      y += rowH;
    }
    for (int r = 0; r < rows && !ev.clusters.empty(); ++r) {
      const int idx = st.clusterScroll + r;
      if (idx >= static_cast<int>(ev.clusters.size())) break;
      const auto& cl = ev.clusters[static_cast<std::size_t>(idx)];
      RECT rr{x0, y, x1, y + rowH};
      if (idx == st.selectedCluster) fillRc(dc, rr, RGB(40, 56, 78));
      else if (r % 2) fillRc(dc, rr, RGB(18, 23, 34));
      drawText(dc, std::to_wstring(cl.id), RECT{x0 + cols[0], y, x0 + cols[1], y + rowH}, RGB(220, 228, 240), fSmall);
      drawText(dc, std::to_wstring(cl.voxels), RECT{x0 + cols[1], y, x0 + cols[2], y + rowH}, RGB(220, 228, 240), fSmall);
      drawText(dc, fmtNum(cl.volumeMm3, 0), RECT{x0 + cols[2], y, x0 + cols[3], y + rowH}, RGB(220, 228, 240), fSmall);
      drawText(dc, fmtNum(cl.peakZ), RECT{x0 + cols[3], y, x0 + cols[4], y + rowH}, RGB(255, 214, 96), fSmall);
      wchar_t co[64];
      swprintf(co, 64, L"%.0f %.0f %.0f", cl.peakLps[0], cl.peakLps[1], cl.peakLps[2]);
      drawText(dc, co, RECT{x0 + cols[4], y, x0 + cols[5], y + rowH}, RGB(200, 210, 226), fSmall);
      std::wstring lab = widen(cl.ba);
      if (!cl.aal.empty()) lab += (lab.empty() ? L"" : L" · ") + widen(cl.aal);
      drawText(dc, lab, RECT{x0 + cols[5], y, x1, y + rowH}, RGB(180, 210, 240), fSmall);
      st.hits.push_back({rr, 10, idx, L"Перейти 3D-курсором и срезами AX/COR/SAG к пику кластера"});
      y += rowH;
    }
    y += 6;
  }

  // ── Пороги ──
  {
    drawText(dc, L"Пороги", RECT{x0, y, x1, y + 18}, RGB(150, 170, 200), fBold);
    RECT reset{x1 - 50, y - 1, x1 - 27, y + 19};
    RECT save{x1 - 24, y - 1, x1, y + 19};
    drawSmallBtn(dc, reset, L"↺", false, fBold);
    drawSmallBtn(dc, save, L"⤓", false, fBold);
    st.hits.push_back({reset, 31, 0, L"Сброс порогов этого контраста к значениям из результата"});
    st.hits.push_back({save, 32, 0, L"Сохранить в maps/: mask.nii.gz, z.nii.gz, clusters.csv, params.json"});
    y += 23;

    // Быстрые пресеты
    {
      const wchar_t* names[4] = {L"p<0,001", L"p<0,01", L"t≥5", L"z≥3,1"};
      const int mode = fmriThrMode(st.thr);
      const bool match[4] = {
          mode == 0 && std::fabs(st.thr.pUnc - 0.001) < 1e-9,
          mode == 0 && std::fabs(st.thr.pUnc - 0.01) < 1e-9,
          mode == 1 && std::fabs(st.thr.tThr - 5.0) < 1e-9,
          mode == 2 && std::fabs(st.thr.zThr - 3.1) < 1e-9};
      const int gap = 4;
      const int bw = (W - 3 * gap) / 4;
      for (int i = 0; i < 4; ++i) {
        RECT r{x0 + i * (bw + gap), y, x0 + i * (bw + gap) + bw, y + 22};
        drawSmallBtn(dc, r, names[i], match[i], fSmall);
        st.hits.push_back({r, 70, i, L"Быстрый порог: применить и пересчитать"});
      }
      y += 26;
    }

    // Режим порога
    {
      const wchar_t* names[3] = {L"p <", L"t ≥", L"z ≥"};
      const wchar_t* tips[3] = {L"Порог по p (некорректированный): пересчёт в z", L"Порог по t-карте", L"Порог по z-карте"};
      const int mode = fmriThrMode(st.thr);
      const int bw = 52;
      for (int i = 0; i < 3; ++i) {
        RECT r{x0 + i * (bw + 4), y, x0 + i * (bw + 4) + bw, y + 22};
        drawSmallBtn(dc, r, names[i], mode == i, fBold);
        st.hits.push_back({r, 71, i, tips[i]});
      }
      drawText(dc, fmriThrValueLabel(st.thr), RECT{x0 + 3 * (bw + 4) + 6, y, x1, y + 22}, RGB(255, 214, 96), fBold,
               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
      y += 26;
    }

    // Слайдер порога + точная подстройка
    {
      RECT minus{x0, y, x0 + 20, y + 20};
      RECT plus{x1 - 20, y, x1, y + 20};
      drawSmallBtn(dc, minus, L"−", false, fBold);
      drawSmallBtn(dc, plus, L"+", false, fBold);
      st.hits.push_back({minus, 73, -1, L"Чуть строже / мягче"});
      st.hits.push_back({plus, 73, +1, L"Чуть строже / мягче"});
      RECT track{x0 + 30, y, x1 - 30, y + 20};
      st.thrSlider = track;
      drawSlider(dc, RECT{track.left + 6, track.top, track.right - 6, track.bottom}, fmriSliderFraction(st, 1));
      st.hits.push_back({track, 72, 0, L"Потяните, чтобы изменить порог"});
      y += 24;
    }

    // Кластер
    {
      drawText(dc, L"Кластер, вокс.", RECT{x0, y, x0 + 92, y + 20}, RGB(196, 208, 226), fBody);
      RECT minus{x0 + 94, y, x0 + 114, y + 20};
      RECT plus{x1 - 46, y, x1 - 26, y + 20};
      drawSmallBtn(dc, minus, L"−", false, fBold);
      drawSmallBtn(dc, plus, L"+", false, fBold);
      st.hits.push_back({minus, 24, -1, L"Минимальный размер кластера (эквиваленты вокселей EPI)"});
      st.hits.push_back({plus, 24, +1, L"Минимальный размер кластера (эквиваленты вокселей EPI)"});
      RECT track{x0 + 122, y, x1 - 54, y + 20};
      st.clusterSlider = track;
      drawSlider(dc, RECT{track.left + 6, track.top, track.right - 6, track.bottom}, fmriSliderFraction(st, 2));
      st.hits.push_back({track, 74, 0, L"Потяните, чтобы изменить минимальный кластер"});
      drawText(dc, std::to_wstring(st.thr.cluster), RECT{x1 - 24, y, x1, y + 20}, RGB(255, 214, 96), fBold,
               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
      y += 24;
    }

    drawText(dc, L"Полушарие", RECT{x0, y, x0 + 70, y + 21}, RGB(196, 208, 226), fBody);
    const char* hs[5] = {"both", "contra", "ipsi", "left", "right"};
    int hx = x0 + 72;
    const int hw = std::max(40, (x1 - hx - 4 * 3) / 5);
    for (int i = 0; i < 5; ++i) {
      RECT r{hx, y, hx + hw, y + 21};
      drawSmallBtn(dc, r, hemiLabel(hs[i]), st.thr.hemi == hs[i], fSmall);
      st.hits.push_back({r, 30, i, L"Полушарие: оба / контрлатеральное / ипсилатеральное / левое / правое"});
      hx += hw + 3;
    }
    y += 25;

    RECT adv{x0, y, x0 + 130, y + 20};
    drawSmallBtn(dc, adv, st.showAdvanced ? L"Дополнительно ▾" : L"Дополнительно ▸", st.showAdvanced, fSmall);
    st.hits.push_back({adv, 75, 0, L"% пика, топ N кластеров, обрезка по координатам x/y/z"});
    y += 24;
    if (st.showAdvanced) {
      const int colW = (W - 12) / 2;
      const int xr = x0 + colW + 12;
      wchar_t b[32];
      swprintf(b, 32, L"%g%%", st.thr.pctMax);
      drawStepper(dc, st, x0, y, colW, L"% пика", b, 23, fBody, fBold);
      drawStepper(dc, st, xr, y, colW, L"топ N", st.thr.keepNClusters > 0 ? std::to_wstring(st.thr.keepNClusters) : L"все", 25, fBody, fBold);
      y += 24;
      const wchar_t* names[6] = {L"x от", L"x до", L"y от", L"y до", L"z от", L"z до"};
      const int cw3 = (W - 30 - 12) / 3;
      for (int i = 0; i < 6; ++i) {
        const int cx = x0 + (i % 3) * (cw3 + 6);
        const int cy = y + (i / 3) * 23;
        drawStepper(dc, st, cx, cy, cw3, names[i], std::isfinite(st.thr.world[i]) ? fmtNum(st.thr.world[i], 0) : L"—",
                    40 + i, fSmall, fSmall);
      }
      RECT clr{x1 - 26, y, x1, y + 44};
      drawSmallBtn(dc, clr, L"∅", false, fBold);
      st.hits.push_back({clr, 46, 0, L"Убрать обрезку по координатам"});
      y += 48;
    }
    if (!st.statusLine.empty()) {
      drawText(dc, st.statusLine, RECT{x0, y, x1, y + 16}, RGB(134, 239, 172), fSmall);
      y += 17;
    }
  }

  // ── Атлас ──
  {
    y += 2;
    drawText(dc, L"Атлас", RECT{x0, y, x0 + 50, y + 21}, RGB(150, 170, 200), fBold);
    const wchar_t* modes[4] = {L"Нет", L"AAL", L"BA", L"Оба"};
    int ax = x0 + 52;
    for (int i = 0; i < 4; ++i) {
      RECT r{ax, y, ax + 40, y + 21};
      drawSmallBtn(dc, r, modes[i], static_cast<int>(st.atlasMode) == i, fSmall);
      st.hits.push_back({r, 50, i, L"Слой атласа поверх T1: нет / извилины AAL / зоны Бродмана / оба"});
      ax += 43;
    }
    ax += 8;
    RECT rc{ax, y, ax + 58, y + 21};
    drawSmallBtn(dc, rc, L"Контур", st.atlasStyle == pet::fmri::AtlasStyle::Contour, fSmall);
    st.hits.push_back({rc, 51, 0, L"Контур: границы областей, не закрывает активацию"});
    RECT rf{ax + 61, y, ax + 122, y + 21};
    drawSmallBtn(dc, rf, L"Заливка", st.atlasStyle == pet::fmri::AtlasStyle::Fill, fSmall);
    st.hits.push_back({rf, 51, 1, L"Заливка: вся извилина приглушённым цветом"});
    y += 24;
    wchar_t op[32];
    swprintf(op, 32, L"%d%%", static_cast<int>(std::lround(st.atlasOpacity * 100.0)));
    drawStepper(dc, st, x0, y, std::min(W, 240), L"прозрачность атласа", op, 52, fBody, fBold);
    y += 24;
    if (!st.engine.hasAtlas(pet::fmri::AtlasMode::Both)) {
      drawText(dc, L"Атласы AAL/BA не найдены в результате", RECT{x0, y, x1, y + 16}, RGB(140, 156, 180), fSmall);
    }
  }

  RestoreDC(dc, savedDc);
  {
    const int contentH = (y + st.scrollY) - top + 8;
    const int visH = height - top;
    st.maxScroll = std::max(0, contentH - visH);
    if (st.scrollY > st.maxScroll) st.scrollY = st.maxScroll;
    // Элементы, ушедшие за край панели, не должны ловить клики.
    st.hits.erase(std::remove_if(st.hits.begin(), st.hits.end(), [&](const FmriHit& h) {
                    return h.rect.bottom <= top || h.rect.top >= height;
                  }),
                  st.hits.end());
    if (st.maxScroll > 0) {
      const int trackH = visH - 8;
      const int thumbH = std::max(24, static_cast<int>(static_cast<double>(trackH) * visH / std::max(1, contentH)));
      const int thumbTop = top + 4 + static_cast<int>(static_cast<double>(trackH - thumbH) * st.scrollY / st.maxScroll);
      fillRc(dc, RECT{left + panelW - 5, thumbTop, left + panelW - 2, thumbTop + thumbH}, RGB(70, 90, 125));
    }
  }

  // Тултип
  if (st.hoverX >= 0) {
    for (const auto& h : st.hits) {
      if (h.tip.empty()) continue;
      if (st.hoverX >= h.rect.left && st.hoverX < h.rect.right && st.hoverY >= h.rect.top && st.hoverY < h.rect.bottom) {
        SIZE sz{};
        HGDIOBJ of = SelectObject(dc, fSmall);
        GetTextExtentPoint32W(dc, h.tip.c_str(), static_cast<int>(h.tip.size()), &sz);
        SelectObject(dc, of);
        const int tw = std::min<int>(sz.cx + 14, panelW - 8);
        int tl = std::clamp<int>(h.rect.left, left + 4, left + panelW - tw - 4);
        int tt = h.rect.bottom + 3;
        if (tt + 20 > height) tt = h.rect.top - 22;
        RECT tr{tl, tt, tl + tw, tt + 20};
        fillRc(dc, tr, RGB(14, 18, 26));
        drawText(dc, h.tip, RECT{tr.left + 6, tr.top, tr.right - 4, tr.bottom}, RGB(236, 242, 250), fSmall);
        break;
      }
    }
  }

  DeleteObject(fTitle);
  DeleteObject(fBody);
  DeleteObject(fBold);
  DeleteObject(fSmall);
}

// Изменение порога по кнопке. Возвращает true, если нужен пересчёт.
inline bool fmriApplyHit(FmriViewState& st, const FmriHit& h) {
  auto step = [&](double& v, double s, double lo, double hi, int dir) {
    v = std::clamp(std::round((v + dir * s) * 10000.0) / 10000.0, lo, hi);
  };
  switch (h.kind) {
    case 20: step(st.thr.pUnc, st.thr.pUnc < 0.0015 ? 0.0005 : 0.001, 0.0001, 0.5, h.index); return true;
    case 21: step(st.thr.tThr, 0.1, 0.0, 20.0, h.index); return true;
    case 22: step(st.thr.zThr, 0.1, 0.0, 20.0, h.index); return true;
    case 23: step(st.thr.pctMax, 5.0, 0.0, 99.0, h.index); return true;
    case 24: st.thr.cluster = std::clamp(st.thr.cluster + h.index, 0, 500); fmriStoreThr(st); return true;
    case 25: st.thr.keepNClusters = std::clamp(st.thr.keepNClusters + h.index, 0, 200); return true;
    case 31:
      st.thr = st.engine.view.contrasts[static_cast<std::size_t>(st.active)].defaults;
      fmriStoreThr(st);
      return true;
    case 70: {
      auto& t = st.thr;
      if (h.index == 0) { t.pUnc = 0.001; t.tThr = 0; t.zThr = 0; }
      else if (h.index == 1) { t.pUnc = 0.01; t.tThr = 0; t.zThr = 0; }
      else if (h.index == 2) { t.tThr = 5.0; t.zThr = 0; }
      else { t.zThr = 3.1; t.tThr = 0; }
      fmriStoreThr(st);
      return true;
    }
    case 71: {
      auto& t = st.thr;
      const int cur = fmriThrMode(t);
      if (h.index == cur) return false;
      if (h.index == 0) { t.tThr = 0; t.zThr = 0; }
      else if (h.index == 1) {
        double seed = cur == 2 ? t.zThr : pet::fmri::zFromP(t.pUnc);
        if (!std::isfinite(seed) || seed <= 0) seed = 3.5;
        t.tThr = std::clamp(std::round(seed * 4.0) / 4.0, 1.5, 12.0);
        t.zThr = 0;
      } else {
        double seed = cur == 1 ? t.tThr : pet::fmri::zFromP(t.pUnc);
        if (!std::isfinite(seed) || seed <= 0) seed = 3.1;
        t.zThr = std::clamp(std::round(seed * 10.0) / 10.0, 1.5, 10.0);
        t.tThr = 0;
      }
      fmriStoreThr(st);
      return true;
    }
    case 73: {
      auto& t = st.thr;
      const int mode = fmriThrMode(t);
      // «+» делает порог строже.
      if (mode == 0) {
        const double f = 1.25;
        t.pUnc = std::clamp(h.index > 0 ? t.pUnc / f : t.pUnc * f, 1e-6, 0.05);
        t.pUnc = std::round(t.pUnc * 1e7) / 1e7;
      } else if (mode == 1) t.tThr = std::clamp(t.tThr + h.index * 0.25, 0.25, 20.0);
      else t.zThr = std::clamp(t.zThr + h.index * 0.1, 0.1, 20.0);
      fmriStoreThr(st);
      return true;
    }
    case 75: st.showAdvanced = !st.showAdvanced; return false;
    case 33: st.showCoords = !st.showCoords; return false;
    case 40: case 41: case 42: case 43: case 44: case 45: {
      double& v = st.thr.world[h.kind - 40];
      if (!std::isfinite(v)) v = 0.0;
      v += h.index * 5.0;
      return true;
    }
    case 46:
      for (double& v : st.thr.world) v = NAN;
      return true;
    case 50: st.atlasMode = static_cast<pet::fmri::AtlasMode>(h.index); ++st.overlayRevision; return false;
    case 51: st.atlasStyle = h.index == 1 ? pet::fmri::AtlasStyle::Fill : pet::fmri::AtlasStyle::Contour; ++st.overlayRevision; return false;
    case 52: st.atlasOpacity = std::clamp(st.atlasOpacity + h.index * 0.05, 0.15, 0.90); ++st.overlayRevision; return false;
    case 60: st.showWarnings = !st.showWarnings; return false;
    default: return false;
  }
}

}  // namespace fmri_ui
