#pragma once

// Obsidian Studio — clinical monochrome radiology darkroom design tokens
// for Aegleum (Win32 GDI + Linux Cairo shim).

namespace ui_tokens {

// --- Surfaces (neutral darkroom, zero color cast) ---
inline constexpr COLORREF kCanvasBg         = RGB(0, 0, 0);
inline constexpr COLORREF kChromeBg         = RGB(15, 17, 21);   // #0F1115
inline constexpr COLORREF kSurfaceElevated  = RGB(21, 24, 30);   // #15181E
inline constexpr COLORREF kSurfaceCard      = RGB(24, 28, 35);   // #181C23
inline constexpr COLORREF kSurfacePill      = RGB(27, 31, 39);   // #1B1F27
inline constexpr COLORREF kSurfaceHover     = RGB(36, 42, 52);   // #242A34
inline constexpr COLORREF kSurfacePress     = RGB(18, 22, 28);   // #12161C
inline constexpr COLORREF kSurfaceHudPill   = RGB(14, 17, 22);   // #0E1116
inline constexpr COLORREF kSurfaceDock      = RGB(19, 22, 28);   // #13161C (floating 3D / MPR dock)

// --- Borders & hairlines ---
inline constexpr COLORREF kBorderHairline   = RGB(42, 48, 58);   // #2A303A
inline constexpr COLORREF kBorderSubtle     = RGB(33, 38, 46);   // #21262E
inline constexpr COLORREF kBorderPaneGrid   = RGB(30, 34, 42);   // #1E222A
inline constexpr COLORREF kBorderHover      = RGB(68, 78, 94);   // #444E5E

// --- Single disciplined primary accent (calm ice-cyan) ---
inline constexpr COLORREF kAccent           = RGB(72, 182, 238); // #48B6EE
inline constexpr COLORREF kAccentBright     = RGB(130, 210, 250);// #82D2FA
inline constexpr COLORREF kAccentActiveFill = RGB(24, 48, 66);   // #183042
inline constexpr COLORREF kAccentActiveHov  = RGB(30, 58, 80);   // #1E3A50
inline constexpr COLORREF kAccentPressFill  = RGB(18, 38, 54);   // #122636
inline constexpr COLORREF kAccentActivePane = RGB(64, 158, 212); // restrained active viewport border

// --- Monochrome icon hierarchy ---
inline constexpr COLORREF kIconResting      = RGB(180, 190, 206);// #B4BECE
inline constexpr COLORREF kIconHover        = RGB(226, 232, 242);// #E2E8F2
inline constexpr COLORREF kIconActive       = RGB(130, 210, 250);// #82D2FA

// --- Typography ---
inline constexpr COLORREF kTextPrimary      = RGB(232, 236, 242);// #E8ECF2
inline constexpr COLORREF kTextSecondary    = RGB(142, 151, 166);// #8E97A6
inline constexpr COLORREF kTextMuted        = RGB(104, 114, 130);// #687282
inline constexpr COLORREF kTextDisabled     = RGB(76, 84, 96);   // #4C5460
inline constexpr COLORREF kTextHud          = RGB(205, 213, 224);// #CDD5E0

// Kept as neutral/accent aliases for compatibility with existing callers
inline constexpr COLORREF kTintView         = kAccentBright;
inline constexpr COLORREF kTint3d           = kAccentBright;
inline constexpr COLORREF kTintMeasure      = kAccentBright;
inline constexpr COLORREF kTintFusion       = kAccentBright;
inline constexpr COLORREF kTintModules      = kTextSecondary;
inline constexpr COLORREF kTintNetwork      = kAccentBright;
inline constexpr COLORREF kEmeraldFill      = kAccentActiveFill;
inline constexpr COLORREF kEmeraldRing      = kAccent;
inline constexpr COLORREF kAmberFill        = kAccentActiveFill;
inline constexpr COLORREF kAmberRing        = kAccent;
inline constexpr COLORREF kVioletFill       = kAccentActiveFill;
inline constexpr COLORREF kVioletRing       = kAccent;
inline constexpr COLORREF kRoseFill         = kSurfacePill;
inline constexpr COLORREF kRoseRing         = kBorderHairline;

// Blend two RGB colors (t in 0..255: 0 = a, 255 = b).
inline COLORREF mixColor(COLORREF a, COLORREF b, int t) {
  const int inv = 255 - t;
  const int r = (GetRValue(a) * inv + GetRValue(b) * t + 127) / 255;
  const int g = (GetGValue(a) * inv + GetGValue(b) * t + 127) / 255;
  const int bl = (GetBValue(a) * inv + GetBValue(b) * t + 127) / 255;
  return RGB(r, g, bl);
}

// Draw a rounded rectangle with optional fill (CLR_INVALID = none) and optional 1px+ border.
inline void drawRoundedBox(HDC dc, const RECT& r, int radius, COLORREF fill,
                           COLORREF border = CLR_INVALID, int borderWidth = 1) {
  HBRUSH br = (fill == CLR_INVALID) ? static_cast<HBRUSH>(GetStockObject(NULL_BRUSH))
                                    : CreateSolidBrush(fill);
  HPEN pn = (border == CLR_INVALID) ? static_cast<HPEN>(GetStockObject(NULL_PEN))
                                    : CreatePen(PS_SOLID, borderWidth, border);
  HGDIOBJ oldB = SelectObject(dc, br);
  HGDIOBJ oldP = SelectObject(dc, pn);
  RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
  SelectObject(dc, oldP);
  SelectObject(dc, oldB);
  if (fill != CLR_INVALID) DeleteObject(br);
  if (border != CLR_INVALID) DeleteObject(pn);
}

}  // namespace ui_tokens
