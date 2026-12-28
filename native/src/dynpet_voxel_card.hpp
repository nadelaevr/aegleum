#pragma once
// Нативный экспорт светлой научной PNG-карточки вокселя DynPET
// (срез с оверлеем и прицелом, таблица метрик, график в окне анализа с OLS-трендом,
// полная кривая с болюсом и строка порогов). Кроссплатформенно: Win32 GDI + Linux Cairo/Pango.

#include "colour_map.hpp"
#include "image_png.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace dynpet_export {

struct VoxelCardInput {
  std::string modalityLabel = "MRI";  // "MRI", "CT", "PET"
  int voxI = 0;
  int voxJ = 0;
  int voxK = 0;
  std::string planeLabel = "аксиальная";
  int sliceNumber1Based = 1;
  std::string studyLabel;
  std::string overlayCaption;  // e.g. "tbrmax · аксиальная" or "кластеры · корональная"

  // Top-down BGRA (0xAARRGGBB) square or rectangular slice image (underlay + active overlay).
  int sliceW = 0;
  int sliceH = 0;
  std::vector<std::uint32_t> sliceBgra;
  double crossNormX = 0.5;
  double crossNormY = 0.5;
  bool hasCrosshair = true;

  // Voxel / curve metrics
  std::string curveClass = "none";  // "falling", "plateau", "rising", "none"
  std::string metricLabel = "TBRmax";
  double slope = 0.0;
  double tbrMax = 0.0;
  double tbrPeak = 0.0;
  bool hasSul = false;
  double sulMax = 0.0;
  bool hasTtp = false;
  double ttpMin = 0.0;
  int inBrain = -1;  // -1 unknown, 0 no, 1 yes
  double sigTimeFromMin = 0.0;

  // Full timeline curve
  std::vector<double> timesMin;
  std::vector<double> values;

  // Active live thresholds (for footer)
  bool hasThrSul = false;
  double thrSul = 0.0;
  double thrTbr = 1.5;
  bool thrUsePeak = true;
  double thrDelta = 0.3;
  int thrMinCluster = 45;
  double peakVolumeMl = 1.0;
  double peakRadiusMm = 6.2;
};

namespace detail {

inline std::wstring utf8ToWide(const std::string& s) {
  std::wstring out;
  out.reserve(s.size());
  std::size_t i = 0;
  const std::size_t n = s.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    std::uint32_t cp = 0;
    if (c < 0x80u) {
      cp = c;
      ++i;
    } else if ((c & 0xE0u) == 0xC0u && i + 1 < n) {
      cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
      i += 2;
    } else if ((c & 0xF0u) == 0xE0u && i + 2 < n) {
      cp = ((c & 0x0Fu) << 12) |
           ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
           (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
      i += 3;
    } else if ((c & 0xF8u) == 0xF0u && i + 3 < n) {
      cp = ((c & 0x07u) << 18) |
           ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
           ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
           (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
      i += 4;
    } else {
      ++i;
      continue;
    }
#ifdef _WIN32
    if (cp <= 0xFFFFu) {
      out.push_back(static_cast<wchar_t>(cp));
    } else {
      cp -= 0x10000u;
      out.push_back(static_cast<wchar_t>(0xD800u | (cp >> 10)));
      out.push_back(static_cast<wchar_t>(0xDC00u | (cp & 0x3FFu)));
    }
#else
    out.push_back(static_cast<wchar_t>(cp));
#endif
  }
  return out;
}

inline std::wstring fmtNum(double v, int decimals) {
  if (!std::isfinite(v)) return L"—";
  if (std::fabs(v) < 1e-9) v = 0.0;
  wchar_t buf[64];
  if (decimals <= 0) {
    std::swprintf(buf, 64, L"%.0f", v);
  } else if (decimals == 1) {
    std::swprintf(buf, 64, L"%.1f", v);
  } else if (decimals == 2) {
    std::swprintf(buf, 64, L"%.2f", v);
  } else if (decimals == 3) {
    std::swprintf(buf, 64, L"%.3f", v);
  } else {
    std::swprintf(buf, 64, L"%.4f", v);
  }
  return buf;
}

inline double niceStep(double span, int targetTicks) {
  if (!(span > 0.0) || !std::isfinite(span)) return 1.0;
  const double raw = span / static_cast<double>(std::max(1, targetTicks));
  const double mag = std::pow(10.0, std::floor(std::log10(raw)));
  const double norm = raw / mag;
  double mult = 1.0;
  if (norm <= 1.5) mult = 1.0;
  else if (norm <= 3.0) mult = 2.0;
  else if (norm <= 7.0) mult = 5.0;
  else mult = 10.0;
  return mult * mag;
}

inline void drawDashedLine(HDC dc, double x0, double y0, double x1, double y1,
                           double dashLen, double gapLen, COLORREF color, int width) {
  const double dx = x1 - x0;
  const double dy = y1 - y0;
  const double len = std::hypot(dx, dy);
  if (len < 1e-3) return;
  const double ux = dx / len;
  const double uy = dy / len;
  HPEN pen = CreatePen(PS_SOLID, std::max(1, width), color);
  HGDIOBJ oldP = SelectObject(dc, pen);
  for (double pos = 0.0; pos < len; pos += dashLen + gapLen) {
    const double segEnd = std::min(len, pos + dashLen);
    const int ax = static_cast<int>(std::lround(x0 + ux * pos));
    const int ay = static_cast<int>(std::lround(y0 + uy * pos));
    const int bx = static_cast<int>(std::lround(x0 + ux * segEnd));
    const int by = static_cast<int>(std::lround(y0 + uy * segEnd));
    MoveToEx(dc, ax, ay, nullptr);
    LineTo(dc, bx, by);
  }
  SelectObject(dc, oldP);
  DeleteObject(pen);
}

inline void blitScaledBgra(std::uint32_t* dst, int dstW, int dstH,
                           int dstX, int dstY, int drawW, int drawH,
                           const std::uint32_t* src, int srcW, int srcH) {
  if (!dst || !src || srcW <= 0 || srcH <= 0 || drawW <= 0 || drawH <= 0) return;
  for (int y = 0; y < drawH; ++y) {
    const int dy = dstY + y;
    if (dy < 0 || dy >= dstH) continue;
    const double syF = (static_cast<double>(y) + 0.5) * static_cast<double>(srcH) /
                       static_cast<double>(drawH) - 0.5;
    const int sy0 = std::clamp(static_cast<int>(std::floor(syF)), 0, srcH - 1);
    const int sy1 = std::min(srcH - 1, sy0 + 1);
    const double fy = std::clamp(syF - static_cast<double>(sy0), 0.0, 1.0);
    std::uint32_t* outRow = dst + static_cast<std::size_t>(dy) * static_cast<std::size_t>(dstW);
    const std::uint32_t* r0 = src + static_cast<std::size_t>(sy0) * static_cast<std::size_t>(srcW);
    const std::uint32_t* r1 = src + static_cast<std::size_t>(sy1) * static_cast<std::size_t>(srcW);
    for (int x = 0; x < drawW; ++x) {
      const int dx = dstX + x;
      if (dx < 0 || dx >= dstW) continue;
      const double sxF = (static_cast<double>(x) + 0.5) * static_cast<double>(srcW) /
                         static_cast<double>(drawW) - 0.5;
      const int sx0 = std::clamp(static_cast<int>(std::floor(sxF)), 0, srcW - 1);
      const int sx1 = std::min(srcW - 1, sx0 + 1);
      const double fx = std::clamp(sxF - static_cast<double>(sx0), 0.0, 1.0);
      const std::uint32_t p00 = r0[sx0];
      const std::uint32_t p10 = r0[sx1];
      const std::uint32_t p01 = r1[sx0];
      const std::uint32_t p11 = r1[sx1];
      auto lerpCh = [&](int shift) -> std::uint32_t {
        const double c00 = static_cast<double>((p00 >> shift) & 0xFFu);
        const double c10 = static_cast<double>((p10 >> shift) & 0xFFu);
        const double c01 = static_cast<double>((p01 >> shift) & 0xFFu);
        const double c11 = static_cast<double>((p11 >> shift) & 0xFFu);
        const double top = c00 + (c10 - c00) * fx;
        const double bot = c01 + (c11 - c01) * fx;
        const int val = std::clamp(static_cast<int>(std::lround(top + (bot - top) * fy)), 0, 255);
        return static_cast<std::uint32_t>(val) << shift;
      };
      outRow[dx] = 0xFF000000u | lerpCh(16) | lerpCh(8) | lerpCh(0);
    }
  }
}

struct ChartOpts {
  std::wstring title;
  double xMin = 0.0;
  double xMax = 60.0;
  double floorY = 1.2;
  bool drawTrend = false;
  bool drawDots = true;
  bool drawValueLabels = false;
  int dotRadius = 4;
  int lineWidth = 2;
  bool hasMarkFrom = false;
  double markFromMin = 0.0;
  COLORREF curveColor = RGB(217, 66, 53);
  COLORREF fillColor = RGB(253, 237, 235);
};

inline void drawChartCard(HDC dc, RECT box,
                          const std::vector<double>& times,
                          const std::vector<double>& vals,
                          const ChartOpts& opts,
                          HFONT fTitle, HFONT fAxis) {
  // White card background + subtle border
  HBRUSH whiteBr = CreateSolidBrush(RGB(255, 255, 255));
  FillRect(dc, &box, whiteBr);
  DeleteObject(whiteBr);

  const int w = box.right - box.left;
  const int h = box.bottom - box.top;
  const int padL = 62;
  const int padR = 24;
  const int padT = 44;
  const int padB = 36;
  const int plotX = box.left + padL;
  const int plotY = box.top + padT;
  const int plotW = std::max(20, w - padL - padR);
  const int plotH = std::max(20, h - padT - padB);

  // Title
  SetBkMode(dc, TRANSPARENT);
  if (!opts.title.empty()) {
    HGDIOBJ oldF = SelectObject(dc, fTitle);
    SetTextColor(dc, RGB(31, 41, 51));
    TextOutW(dc, plotX, box.top + 12, opts.title.c_str(), static_cast<int>(opts.title.size()));
    SelectObject(dc, oldF);
  }

  const std::size_t n = std::min(times.size(), vals.size());
  if (n == 0) {
    HPEN border = CreatePen(PS_SOLID, 1, RGB(213, 220, 227));
    HGDIOBJ oldP = SelectObject(dc, border);
    HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, box.left, box.top, box.right, box.bottom);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(border);
    return;
  }

  double peakY = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    if (std::isfinite(vals[i])) peakY = std::max(peakY, vals[i]);
  }
  const double yMax = std::max(opts.floorY, peakY * (opts.drawValueLabels ? 1.26 : 1.15));
  const double xSpan = std::max(opts.xMax - opts.xMin, 1e-6);

  auto sx = [&](double t) -> double {
    return static_cast<double>(plotX) + ((t - opts.xMin) / xSpan) * static_cast<double>(plotW);
  };
  auto sy = [&](double v) -> double {
    const double clamped = std::clamp(v, 0.0, yMax);
    return static_cast<double>(plotY + plotH) - (clamped / yMax) * static_cast<double>(plotH);
  };

  // 1. Soft tinted area fill under curve (drawn before grid so grid stays crisp!)
  if (n >= 2) {
    std::vector<POINT> poly;
    poly.reserve(n + 2);
    for (std::size_t i = 0; i < n; ++i) {
      poly.push_back({static_cast<LONG>(std::lround(sx(times[i]))),
                      static_cast<LONG>(std::lround(sy(vals[i])))});
    }
    poly.push_back({static_cast<LONG>(std::lround(sx(times[n - 1]))),
                    static_cast<LONG>(plotY + plotH)});
    poly.push_back({static_cast<LONG>(std::lround(sx(times[0]))),
                    static_cast<LONG>(plotY + plotH)});
    HBRUSH fillBr = CreateSolidBrush(opts.fillColor);
    HGDIOBJ oldB = SelectObject(dc, fillBr);
    HGDIOBJ oldP = SelectObject(dc, GetStockObject(NULL_PEN));
    Polygon(dc, poly.data(), static_cast<int>(poly.size()));
    SelectObject(dc, oldP);
    SelectObject(dc, oldB);
    DeleteObject(fillBr);
  }

  // 2. Light gray grid + axis labels
  HPEN gridPen = CreatePen(PS_SOLID, 1, RGB(230, 235, 240));
  HGDIOBJ oldP = SelectObject(dc, gridPen);
  HGDIOBJ oldF = SelectObject(dc, fAxis);
  SetTextColor(dc, RGB(102, 114, 127));

  const double xStep = niceStep(xSpan, std::max(2, plotW / 110));
  const double xStart = std::ceil((opts.xMin - 1e-9) / xStep) * xStep;
  for (double t = xStart; t <= opts.xMax + 1e-6; t += xStep) {
    const int gx = static_cast<int>(std::lround(sx(t)));
    MoveToEx(dc, gx, plotY, nullptr);
    LineTo(dc, gx, plotY + plotH);
    const std::wstring lbl = fmtNum(t, 0);
    SIZE sz{};
    GetTextExtentPoint32W(dc, lbl.c_str(), static_cast<int>(lbl.size()), &sz);
    TextOutW(dc, gx - sz.cx / 2, plotY + plotH + 8, lbl.c_str(), static_cast<int>(lbl.size()));
  }

  const double yStep = niceStep(yMax, 4);
  for (double v = 0.0; v <= yMax + 1e-6; v += yStep) {
    const int gy = static_cast<int>(std::lround(sy(v)));
    MoveToEx(dc, plotX, gy, nullptr);
    LineTo(dc, plotX + plotW, gy);
    const std::wstring lbl = fmtNum(v, v >= 10.0 ? 0 : 1);
    SIZE sz{};
    GetTextExtentPoint32W(dc, lbl.c_str(), static_cast<int>(lbl.size()), &sz);
    TextOutW(dc, plotX - 10 - sz.cx, gy - sz.cy / 2, lbl.c_str(), static_cast<int>(lbl.size()));
  }

  SelectObject(dc, oldF);
  SelectObject(dc, oldP);
  DeleteObject(gridPen);

  // 3. Optional vertical dashed marker (slope window start)
  if (opts.hasMarkFrom && opts.markFromMin > opts.xMin + 1e-6 && opts.markFromMin < opts.xMax) {
    const double mx = sx(opts.markFromMin);
    drawDashedLine(dc, mx, static_cast<double>(plotY), mx, static_cast<double>(plotY + plotH),
                   5.0, 5.0, RGB(224, 168, 0), 2);
  }

  // 4. Optional OLS linear regression trend line
  if (opts.drawTrend && n >= 2) {
    double sumT = 0.0, sumV = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      sumT += times[i];
      sumV += vals[i];
    }
    const double meanT = sumT / static_cast<double>(n);
    const double meanV = sumV / static_cast<double>(n);
    double num = 0.0, den = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      const double dt = times[i] - meanT;
      num += dt * (vals[i] - meanV);
      den += dt * dt;
    }
    if (den > 1e-12) {
      const double sl = num / den;
      const double t0 = times.front();
      const double t1 = times.back();
      const double v0 = meanV + sl * (t0 - meanT);
      const double v1 = meanV + sl * (t1 - meanT);
      drawDashedLine(dc, sx(t0), sy(v0), sx(t1), sy(v1), 7.0, 5.0, RGB(127, 140, 150), 2);
    }
  }

  // 5. Curve polyline
  if (n >= 2) {
    std::vector<POINT> pts;
    pts.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
      pts.push_back({static_cast<LONG>(std::lround(sx(times[i]))),
                     static_cast<LONG>(std::lround(sy(vals[i])))});
    }
    HPEN curvePen = CreatePen(PS_SOLID, std::max(1, opts.lineWidth), opts.curveColor);
    HGDIOBJ oldCp = SelectObject(dc, curvePen);
    Polyline(dc, pts.data(), static_cast<int>(pts.size()));
    SelectObject(dc, oldCp);
    DeleteObject(curvePen);
  }

  // 6. Frame circular markers
  if (opts.drawDots) {
    HBRUSH dotBr = CreateSolidBrush(opts.curveColor);
    HGDIOBJ oldDb = SelectObject(dc, dotBr);
    HGDIOBJ oldDp = SelectObject(dc, GetStockObject(NULL_PEN));
    const int r = opts.dotRadius;
    for (std::size_t i = 0; i < n; ++i) {
      const int cx = static_cast<int>(std::lround(sx(times[i])));
      const int cy = static_cast<int>(std::lround(sy(vals[i])));
      Ellipse(dc, cx - r, cy - r, cx + r + 1, cy + r + 1);
    }
    SelectObject(dc, oldDp);
    SelectObject(dc, oldDb);
    DeleteObject(dotBr);
  }

  // 6b. Dynamic voxel value annotations on key frames (peak, first, last, + evenly spaced)
  if (opts.drawValueLabels && n >= 1) {
    std::size_t peakIdx = 0;
    double bestVal = -1e30;
    for (std::size_t i = 0; i < n; ++i) {
      if (std::isfinite(vals[i]) && vals[i] > bestVal) {
        bestVal = vals[i];
        peakIdx = i;
      }
    }
    std::vector<std::size_t> candidates;
    auto addCand = [&](std::size_t idx) {
      if (idx >= n || !std::isfinite(vals[idx])) return;
      if (std::find(candidates.begin(), candidates.end(), idx) == candidates.end()) {
        candidates.push_back(idx);
      }
    };
    addCand(peakIdx);
    addCand(0);
    addCand(n - 1);
    if (n >= 5) {
      const int intermediateCount = 4;
      for (int k = 1; k <= intermediateCount; ++k) {
        const double targetT = opts.xMin + (xSpan * static_cast<double>(k)) /
                               static_cast<double>(intermediateCount + 1);
        std::size_t closest = 0;
        double bestDist = 1e30;
        for (std::size_t i = 0; i < n; ++i) {
          const double d = std::fabs(times[i] - targetT);
          if (d < bestDist) {
            bestDist = d;
            closest = i;
          }
        }
        addCand(closest);
      }
    }

    HFONT fVal = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ oldVf = SelectObject(dc, fVal ? fVal : fAxis);
    std::vector<RECT> placed;
    for (std::size_t idx : candidates) {
      const std::wstring lbl = fmtNum(vals[idx], 2);
      SIZE sz{};
      GetTextExtentPoint32W(dc, lbl.c_str(), static_cast<int>(lbl.size()), &sz);
      const int cx = static_cast<int>(std::lround(sx(times[idx])));
      const int cy = static_cast<int>(std::lround(sy(vals[idx])));
      int lx = cx - sz.cx / 2;
      lx = std::clamp(lx, plotX + 2, std::max(plotX + 2, static_cast<int>(plotX + plotW - sz.cx - 2)));
      int ly = cy - opts.dotRadius - sz.cy - 5;
      if (ly < plotY + 2) {
        ly = cy + opts.dotRadius + 4;
      }
      if (ly + sz.cy > plotY + plotH - 2) {
        ly = plotY + plotH - sz.cy - 2;
      }
      RECT boxR{lx - 3, ly - 1, lx + sz.cx + 3, ly + sz.cy + 1};
      bool overlaps = false;
      for (const RECT& prev : placed) {
        if (boxR.left < prev.right + 6 && boxR.right + 6 > prev.left &&
            boxR.top < prev.bottom + 3 && boxR.bottom + 3 > prev.top) {
          overlaps = true;
          break;
        }
      }
      if (overlaps) continue;
      placed.push_back(boxR);

      HBRUSH pillBr = CreateSolidBrush(RGB(255, 255, 255));
      FillRect(dc, &boxR, pillBr);
      DeleteObject(pillBr);
      SetTextColor(dc, idx == peakIdx ? RGB(185, 42, 32) : RGB(45, 55, 72));
      TextOutW(dc, lx, ly, lbl.c_str(), static_cast<int>(lbl.size()));
    }
    SelectObject(dc, oldVf);
    if (fVal) DeleteObject(fVal);
  }

  // 7. Outer card border
  HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(213, 220, 227));
  HGDIOBJ oldBp = SelectObject(dc, borderPen);
  HGDIOBJ oldBb = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Rectangle(dc, box.left, box.top, box.right, box.bottom);
  SelectObject(dc, oldBb);
  SelectObject(dc, oldBp);
  DeleteObject(borderPen);
}

}  // namespace detail

// Билинейно растеризует срез подложки (gray + палитра ColourMap) в квадрат dstSize x dstSize BGRA.
// ВАЖНО: для ColourMap::Gray pet::applyColourMap намеренно оставляет rgb пустым —
// в этом случае сэмплируем напрямую из gray, без обращения к пустому буферу rgb.
inline std::uint8_t windowLevelToGray(float rawValue, float ww, float wl) {
  const float lower = wl - ww * 0.5f;
  const float invW = 255.0f / std::max(ww, 1.0f);
  const float v = (rawValue - lower) * invW;
  return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 255.0f));
}

// Single-pass SRC_ALPHA / INV_SRC_ALPHA composite matching PSOverlay in main.cpp:
// map and all visible masks are rasterized into ONE shared ovBgra buffer (masks overwrite
// map pixels underneath, identical to drawActiveModuleOverlays), then blended once over dstBgra.
inline void compositeSinglePassOverlayBgra(std::vector<std::uint32_t>& dstBgra,
                                           const std::vector<std::uint32_t>& ovBgra) {
  const std::size_t n = std::min(dstBgra.size(), ovBgra.size());
  for (std::size_t i = 0; i < n; ++i) {
    const std::uint32_t s = ovBgra[i];
    const std::uint32_t a = (s >> 24) & 0xFFu;
    if (a == 0u) continue;
    const std::uint32_t d = dstBgra[i];
    const std::uint32_t invA = 255u - a;
    const std::uint32_t r = (((s >> 16) & 0xFFu) * a + ((d >> 16) & 0xFFu) * invA) / 255u;
    const std::uint32_t g = (((s >> 8) & 0xFFu) * a + ((d >> 8) & 0xFFu) * invA) / 255u;
    const std::uint32_t b = ((s & 0xFFu) * a + (d & 0xFFu) * invA) / 255u;
    dstBgra[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
  }
}

inline bool rasterizeUnderlaySliceBgra(const std::uint8_t* gray, int srcW, int srcH,
                                      pet::ColourMap map, double spacingU, double spacingV,
                                      int dstSize, std::vector<std::uint32_t>& outBgra,
                                      double& outScaleX, double& outScaleY,
                                      bool invertDisplay = false) {
  outScaleX = 1.0;
  outScaleY = 1.0;
  if (!gray || srcW <= 0 || srcH <= 0 || dstSize <= 0) return false;
  const std::size_t count = static_cast<std::size_t>(srcW) * static_cast<std::size_t>(srcH);
  std::vector<std::uint8_t> rgb;
  pet::applyColourMap(gray, count, map, rgb);
  const bool useRgb = (rgb.size() == count * 3u);

  const double physW = static_cast<double>(srcW) * std::max(0.01, spacingU);
  const double physH = static_cast<double>(srcH) * std::max(0.01, spacingV);
  if (physW >= physH) {
    outScaleY = physH / physW;
  } else {
    outScaleX = physW / physH;
  }

  outBgra.assign(static_cast<std::size_t>(dstSize) * static_cast<std::size_t>(dstSize), 0xFF05070Au);
  const double imgL = (0.5 - 0.5 * outScaleX) * dstSize;
  const double imgT = (0.5 - 0.5 * outScaleY) * dstSize;
  const double imgW = outScaleX * dstSize;
  const double imgH = outScaleY * dstSize;
  const int y0 = std::clamp(static_cast<int>(std::floor(imgT)), 0, dstSize);
  const int y1 = std::clamp(static_cast<int>(std::ceil(imgT + imgH)), 0, dstSize);
  const int x0 = std::clamp(static_cast<int>(std::floor(imgL)), 0, dstSize);
  const int x1 = std::clamp(static_cast<int>(std::ceil(imgL + imgW)), 0, dstSize);

  for (int sy = y0; sy < y1; ++sy) {
    const double fy = ((static_cast<double>(sy) + 0.5 - imgT) / std::max(imgH, 1.0)) * srcH - 0.5;
    const int r0 = std::clamp(static_cast<int>(std::floor(fy)), 0, srcH - 1);
    const int r1 = std::min(srcH - 1, r0 + 1);
    const double wy = std::clamp(fy - r0, 0.0, 1.0);
    std::uint32_t* dstRow = outBgra.data() + static_cast<std::size_t>(sy) * dstSize;
    for (int sx = x0; sx < x1; ++sx) {
      const double fx = ((static_cast<double>(sx) + 0.5 - imgL) / std::max(imgW, 1.0)) * srcW - 0.5;
      const int c0 = std::clamp(static_cast<int>(std::floor(fx)), 0, srcW - 1);
      const int c1 = std::min(srcW - 1, c0 + 1);
      const double wx = std::clamp(fx - c0, 0.0, 1.0);
      if (useRgb) {
        auto sampleRgb = [&](int ch) -> std::uint32_t {
          const double p00 = rgb[(static_cast<std::size_t>(r0) * srcW + c0) * 3u + ch];
          const double p10 = rgb[(static_cast<std::size_t>(r0) * srcW + c1) * 3u + ch];
          const double p01 = rgb[(static_cast<std::size_t>(r1) * srcW + c0) * 3u + ch];
          const double p11 = rgb[(static_cast<std::size_t>(r1) * srcW + c1) * 3u + ch];
          const double top = p00 + (p10 - p00) * wx;
          const double bot = p01 + (p11 - p01) * wx;
          return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(top + (bot - top) * wy)), 0, 255));
        };
        std::uint32_t cr = sampleRgb(0);
        std::uint32_t cg = sampleRgb(1);
        std::uint32_t cb = sampleRgb(2);
        if (invertDisplay) {
          cr = 255u - cr;
          cg = 255u - cg;
          cb = 255u - cb;
        }
        dstRow[sx] = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
      } else {
        const double p00 = gray[static_cast<std::size_t>(r0) * srcW + c0];
        const double p10 = gray[static_cast<std::size_t>(r0) * srcW + c1];
        const double p01 = gray[static_cast<std::size_t>(r1) * srcW + c0];
        const double p11 = gray[static_cast<std::size_t>(r1) * srcW + c1];
        const double top = p00 + (p10 - p00) * wx;
        const double bot = p01 + (p11 - p01) * wx;
        std::uint32_t g = static_cast<std::uint32_t>(
            std::clamp(static_cast<int>(std::lround(top + (bot - top) * wy)), 0, 255));
        if (invertDisplay) g = 255u - g;
        dstRow[sx] = 0xFF000000u | (g << 16) | (g << 8) | g;
      }
    }
  }
  return true;
}

// Рендерит научную PNG-карточку вокселя (1650x1100, белый фон) и сохраняет в outPath.
inline bool renderVoxelCardPng(const VoxelCardInput& in, const std::string& outPath) {
  constexpr int kWidth = 1650;
  constexpr int kHeight = 1100;

  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) return false;

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = kWidth;
  bmi.bmiHeader.biHeight = -kHeight;  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!bmp || !bits) {
    if (bmp) DeleteObject(bmp);
    DeleteDC(dc);
    return false;
  }
  HGDIOBJ oldBmp = SelectObject(dc, bmp);

  // Fonts (crisp Segoe UI / sans-serif)
  HFONT fTitle = CreateFontW(-24, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fSub = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fClass = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fMetric = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fPlotTitle = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT fSmall = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

  // White canvas
  RECT fullRect{0, 0, kWidth, kHeight};
  HBRUSH whiteBr = CreateSolidBrush(RGB(255, 255, 255));
  FillRect(dc, &fullRect, whiteBr);
  DeleteObject(whiteBr);
  SetBkMode(dc, TRANSPARENT);

  const int padX = 42;

  // ── 1. Header ──
  const std::wstring modW = detail::utf8ToWide(in.modalityLabel.empty() ? "MRI" : in.modalityLabel);
  const std::wstring titleW = L"FET-PET/" + modW + L" · кривая вокселя";
  {
    HGDIOBJ oldF = SelectObject(dc, fTitle);
    SetTextColor(dc, RGB(31, 41, 51));
    TextOutW(dc, padX, 26, titleW.c_str(), static_cast<int>(titleW.size()));
    SelectObject(dc, oldF);
  }
  {
    std::wstring sub = L"воксель (" + std::to_wstring(in.voxI) + L", " +
                       std::to_wstring(in.voxJ) + L", " + std::to_wstring(in.voxK) + L") · " +
                       detail::utf8ToWide(in.planeLabel) + L", срез " +
                       std::to_wstring(std::max(1, in.sliceNumber1Based));
    if (!in.studyLabel.empty()) {
      sub += L" · " + detail::utf8ToWide(in.studyLabel);
    }
    HGDIOBJ oldF = SelectObject(dc, fSub);
    SetTextColor(dc, RGB(102, 114, 127));
    TextOutW(dc, padX, 60, sub.c_str(), static_cast<int>(sub.size()));
    SelectObject(dc, oldF);
  }

  // ── 2. Left column: square slice panel with crosshair ──
  const int panelX = padX;
  const int panelY = 112;
  const int panelSize = 660;
  RECT panelRect{panelX, panelY, panelX + panelSize, panelY + panelSize};
  {
    HBRUSH darkBr = CreateSolidBrush(RGB(5, 7, 10));
    FillRect(dc, &panelRect, darkBr);
    DeleteObject(darkBr);
  }

  int drawX = panelX;
  int drawY = panelY;
  int drawW = panelSize;
  int drawH = panelSize;
  if (in.sliceW > 0 && in.sliceH > 0 &&
      in.sliceBgra.size() >= static_cast<std::size_t>(in.sliceW) * static_cast<std::size_t>(in.sliceH)) {
    const double ratio = static_cast<double>(in.sliceW) / static_cast<double>(in.sliceH);
    if (ratio >= 1.0) {
      drawW = panelSize;
      drawH = std::max(1, static_cast<int>(std::lround(panelSize / ratio)));
    } else {
      drawH = panelSize;
      drawW = std::max(1, static_cast<int>(std::lround(panelSize * ratio)));
    }
    drawX = panelX + (panelSize - drawW) / 2;
    drawY = panelY + (panelSize - drawH) / 2;

    BITMAPINFO sbmi{};
    sbmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    sbmi.bmiHeader.biWidth = in.sliceW;
    sbmi.bmiHeader.biHeight = -in.sliceH;  // top-down
    sbmi.bmiHeader.biPlanes = 1;
    sbmi.bmiHeader.biBitCount = 32;
    sbmi.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, HALFTONE);
    StretchDIBits(dc, drawX, drawY, drawW, drawH, 0, 0, in.sliceW, in.sliceH,
                  in.sliceBgra.data(), &sbmi, DIB_RGB_COLORS, SRCCOPY);
  }

  // Yellow crosshair + target circle
  if (in.hasCrosshair) {
    const double cx = static_cast<double>(drawX) + std::clamp(in.crossNormX, 0.0, 1.0) * static_cast<double>(drawW);
    const double cy = static_cast<double>(drawY) + std::clamp(in.crossNormY, 0.0, 1.0) * static_cast<double>(drawH);
    const int ix = static_cast<int>(std::lround(cx));
    const int iy = static_cast<int>(std::lround(cy));
    HPEN crossPen = CreatePen(PS_SOLID, 2, RGB(255, 214, 0));
    HGDIOBJ oldP = SelectObject(dc, crossPen);
    HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
    MoveToEx(dc, drawX, iy, nullptr);
    LineTo(dc, drawX + drawW, iy);
    MoveToEx(dc, ix, drawY, nullptr);
    LineTo(dc, ix, drawY + drawH);
    const int rad = 10;
    Ellipse(dc, ix - rad, iy - rad, ix + rad + 1, iy + rad + 1);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(crossPen);
  }

  // Subtle gray border around slice panel
  {
    HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(213, 220, 227));
    HGDIOBJ oldP = SelectObject(dc, borderPen);
    HGDIOBJ oldB = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, panelRect.left, panelRect.top, panelRect.right, panelRect.bottom);
    SelectObject(dc, oldB);
    SelectObject(dc, oldP);
    DeleteObject(borderPen);
  }

  // Caption under slice
  {
    std::wstring cap = detail::utf8ToWide(
        in.overlayCaption.empty() ? ("кластеры · " + in.planeLabel) : in.overlayCaption);
    HGDIOBJ oldF = SelectObject(dc, fSmall);
    SetTextColor(dc, RGB(102, 114, 127));
    TextOutW(dc, panelX, panelY + panelSize + 12, cap.c_str(), static_cast<int>(cap.size()));
    SelectObject(dc, oldF);
  }

  // ── 3. Right column: class + metrics table ──
  const int colX = 758;
  const int colW = kWidth - colX - padX;

  COLORREF classColor = RGB(138, 149, 159);
  std::wstring className = L"—";
  if (in.curveClass == "falling") {
    classColor = RGB(224, 72, 72);
    className = L"вымывание (Тип III)";
  } else if (in.curveClass == "plateau") {
    classColor = RGB(230, 161, 0);
    className = L"плато (Тип II)";
  } else if (in.curveClass == "rising") {
    classColor = RGB(46, 134, 222);
    className = L"растёт (Тип I)";
  }

  {
    RECT bar{colX - 15, 114, colX - 8, 132};
    HBRUSH barBr = CreateSolidBrush(classColor);
    FillRect(dc, &bar, barBr);
    DeleteObject(barBr);

    const std::wstring hdr = L"Класс кривой: " + className;
    HGDIOBJ oldF = SelectObject(dc, fClass);
    SetTextColor(dc, RGB(31, 41, 51));
    TextOutW(dc, colX, 112, hdr.c_str(), static_cast<int>(hdr.size()));
    SelectObject(dc, oldF);
  }

  struct KvRow {
    std::wstring key;
    std::wstring val;
  };
  std::vector<KvRow> rows;
  rows.push_back({L"Кривая", detail::utf8ToWide(in.metricLabel.empty() ? "TBRmax" : in.metricLabel)});
  rows.push_back({L"slope", detail::fmtNum(in.slope, 4) + L" /мин"});
  rows.push_back({L"TBRmax", detail::fmtNum(in.tbrMax, 2)});
  rows.push_back({L"TBRpeak", detail::fmtNum(in.tbrPeak, 2)});
  if (in.hasSul) {
    rows.push_back({L"SULmax", detail::fmtNum(in.sulMax, 2)});
  }
  if (in.hasTtp) {
    rows.push_back({L"TTP", detail::fmtNum(in.ttpMin, 0) + L" мин"});
  }
  rows.push_back({L"маска мозга", in.inBrain < 0 ? L"—" : (in.inBrain > 0 ? L"да" : L"нет")});
  rows.push_back({L"окно slope",
                  in.sigTimeFromMin > 0.0 ? (L"с " + detail::fmtNum(in.sigTimeFromMin, 0) + L" мин")
                                          : L"все кадры"});

  {
    HGDIOBJ oldF = SelectObject(dc, fMetric);
    const int rowStep = 23;
    int ry = 148;
    for (const auto& r : rows) {
      SetTextColor(dc, RGB(102, 114, 127));
      TextOutW(dc, colX, ry, r.key.c_str(), static_cast<int>(r.key.size()));
      SetTextColor(dc, RGB(31, 41, 51));
      TextOutW(dc, colX + 150, ry, r.val.c_str(), static_cast<int>(r.val.size()));
      ry += rowStep;
    }
    SelectObject(dc, oldF);
  }

  // ── 4. Right column: windowed plot + full curve plot ──
  const std::size_t nPts = std::min(in.timesMin.size(), in.values.size());
  std::vector<double> winT, winV;
  for (std::size_t i = 0; i < nPts; ++i) {
    if (in.timesMin[i] >= in.sigTimeFromMin - 1e-6) {
      winT.push_back(in.timesMin[i]);
      winV.push_back(in.values[i]);
    }
  }
  if (winT.size() < 2) {
    winT.assign(in.timesMin.begin(), in.timesMin.begin() + static_cast<std::ptrdiff_t>(nPts));
    winV.assign(in.values.begin(), in.values.begin() + static_cast<std::ptrdiff_t>(nPts));
  }

  const int topPlotY = 352;
  const int topPlotH = 382;
  RECT topPlotRect{colX, topPlotY, colX + colW, topPlotY + topPlotH};
  {
    detail::ChartOpts opts;
    const double fromShown = winT.empty() ? in.sigTimeFromMin : winT.front();
    opts.title = detail::utf8ToWide(in.metricLabel.empty() ? "TBRmax" : in.metricLabel) +
                 L" по кадрам, окно с " + detail::fmtNum(fromShown, 0) + L" мин";
    opts.xMin = winT.empty() ? 0.0 : winT.front();
    opts.xMax = winT.empty() ? 60.0 : winT.back();
    opts.floorY = 1.2;
    opts.drawTrend = true;
    opts.drawDots = true;
    opts.drawValueLabels = true;
    opts.dotRadius = 4;
    opts.lineWidth = 2;
    opts.hasMarkFrom = false;
    detail::drawChartCard(dc, topPlotRect, winT, winV, opts, fPlotTitle, fSmall);
  }

  const int botPlotY = 764;
  const int botPlotH = 224;
  RECT botPlotRect{colX, botPlotY, colX + colW, botPlotY + botPlotH};
  {
    detail::ChartOpts opts;
    opts.title = L"вся кривая";
    opts.xMin = (nPts > 0) ? std::min(0.0, in.timesMin.front()) : 0.0;
    opts.xMax = (nPts > 0) ? in.timesMin[nPts - 1] : 60.0;
    opts.floorY = 0.4;
    opts.drawTrend = false;
    opts.drawDots = (nPts <= 45);
    opts.dotRadius = 3;
    opts.lineWidth = 2;
    opts.hasMarkFrom = (in.sigTimeFromMin > 0.0);
    opts.markFromMin = in.sigTimeFromMin;
    detail::drawChartCard(dc, botPlotRect, in.timesMin, in.values, opts, fPlotTitle, fSmall);
  }

  // ── 5. Footer ──
  {
    std::wstring line1;
    if (in.hasThrSul && in.thrSul > 0.0) {
      line1 += L"SULmax > " + detail::fmtNum(in.thrSul, 2) + L" · ";
    }
    line1 += L"TBR > " + detail::fmtNum(in.thrTbr, 2) +
             (in.thrUsePeak ? L" (сфера 1 см³)" : L" (воксель)") +
             L" · ΔTBR > " + detail::fmtNum(in.thrDelta, 2) +
             L" · кластер ≥ " + std::to_wstring(in.thrMinCluster) + L" вокс." +
             L" · slope с " + detail::fmtNum(in.sigTimeFromMin, 0) + L" мин";

    const double volMl = in.peakVolumeMl > 0.0 ? in.peakVolumeMl : 1.0;
    const double radMm = in.peakRadiusMm > 0.0
                             ? in.peakRadiusMm
                             : std::cbrt(3.0 * volMl * 1000.0 / (4.0 * 3.14159265358979323846));
    const std::wstring line2 = L"TBRpeak = максимум по моментам времени от среднего в сфере " +
                               detail::fmtNum(volMl, std::fabs(volMl - std::round(volMl)) < 1e-3 ? 0 : 1) +
                               L" мл (r ≈ " + detail::fmtNum(radMm, 1) + L" мм), как SULpeak";

    HGDIOBJ oldF = SelectObject(dc, fSmall);
    SetTextColor(dc, RGB(102, 114, 127));
    TextOutW(dc, padX, kHeight - 54, line1.c_str(), static_cast<int>(line1.size()));
    TextOutW(dc, padX, kHeight - 30, line2.c_str(), static_cast<int>(line2.size()));
    SelectObject(dc, oldF);
  }

  // Convert BGRA DIB -> RGBA and write PNG
  GdiFlush();
  const auto* bgra = static_cast<const std::uint8_t*>(bits);
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kWidth) * static_cast<std::size_t>(kHeight) * 4u);
  const std::size_t pxCount = static_cast<std::size_t>(kWidth) * static_cast<std::size_t>(kHeight);
  for (std::size_t i = 0; i < pxCount; ++i) {
    rgba[i * 4u + 0u] = bgra[i * 4u + 2u];
    rgba[i * 4u + 1u] = bgra[i * 4u + 1u];
    rgba[i * 4u + 2u] = bgra[i * 4u + 0u];
    rgba[i * 4u + 3u] = 255u;
  }

  SelectObject(dc, oldBmp);
  DeleteObject(fTitle);
  DeleteObject(fSub);
  DeleteObject(fClass);
  DeleteObject(fMetric);
  DeleteObject(fPlotTitle);
  DeleteObject(fSmall);
  DeleteObject(bmp);
  DeleteDC(dc);

  return pet::writePngRgba(outPath, kWidth, kHeight, rgba.data());
}

}  // namespace dynpet_export
