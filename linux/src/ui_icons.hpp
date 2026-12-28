// Crisp vector icons and Windows-parity flat/pill buttons rendered with UiRenderer.
#pragma once

#include <algorithm>
#include <cmath>
#include <string>

#include "gl_compute.hpp"

namespace pvui {

struct Rect {
  float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
  bool contains(float px, float py) const {
    return px >= x && px < x + w && py >= y && py < y + h;
  }
};

enum class Icon {
  NoIcon = 0,
  Folder,
  Pacs,
  Layout,
  SeriesSidebar,
  Stack,
  Axial,
  Coronal,
  Sagittal,
  Cube3D,
  Coreg,
  Fusion,
  Colormap,
  Invert,
  WL,
  Pan,
  Zoom,
  Crosshair,
  Ruler,
  Roi,
  Sync,
  Reset,
  Presets,
  Rotate,
  Clip,
  Close,
};

struct Button {
  int id = 0;
  Rect rect;
  Icon icon = Icon::NoIcon;
  std::string label;    // empty for flat icon-only toolbar buttons
  std::string tooltip;
  bool active = false;
  bool disabled = false;
  bool flat = false;
  bool greenActive = false;  // Sync active uses Windows green RGB(38,150,96)
  bool dropdown = false;     // draws tiny downward triangle in bottom-right
};

inline void drawIcon(const pvgl::GlProcs& gl, pvgl::UiRenderer& ui, Icon icon, float cx, float cy,
                     float r, pvgl::Color c) {
  const float lw = 1.6f;
  switch (icon) {
    case Icon::Folder: {
      ui.strokeRect(gl, cx - r, cy - r * 0.52f, r * 2.f, r * 1.32f, c, lw);
      ui.drawLine(gl, cx - r, cy - r * 0.52f, cx - r * 0.65f, cy - r * 0.85f, c, lw);
      ui.drawLine(gl, cx - r * 0.65f, cy - r * 0.85f, cx - r * 0.05f, cy - r * 0.85f, c, lw);
      ui.drawLine(gl, cx - r * 0.05f, cy - r * 0.85f, cx + r * 0.15f, cy - r * 0.52f, c, lw);
      break;
    }
    case Icon::Pacs: {
      ui.strokeRect(gl, cx - r * 0.92f, cy - r * 0.78f, r * 1.84f, r * 0.48f, c, lw);
      ui.strokeRect(gl, cx - r * 0.92f, cy - r * 0.12f, r * 1.84f, r * 0.48f, c, lw);
      ui.drawLine(gl, cx, cy + r * 0.38f, cx, cy + r * 0.85f, c, lw);
      ui.drawLine(gl, cx - r * 0.65f, cy + r * 0.85f, cx + r * 0.65f, cy + r * 0.85f, c, lw);
      ui.fillRect(gl, cx + r * 0.45f, cy - r * 0.62f, 2.2f, 2.2f, c);
      ui.fillRect(gl, cx + r * 0.45f, cy + r * 0.04f, 2.2f, 2.2f, c);
      break;
    }
    case Icon::Layout: {
      const float g = r * 0.18f;
      const float s = r * 0.84f;
      ui.strokeRect(gl, cx - s - g * 0.5f, cy - s - g * 0.5f, s, s, c, 1.4f);
      ui.strokeRect(gl, cx + g * 0.5f, cy - s - g * 0.5f, s, s, c, 1.4f);
      ui.strokeRect(gl, cx - s - g * 0.5f, cy + g * 0.5f, s, s, c, 1.4f);
      ui.strokeRect(gl, cx + g * 0.5f, cy + g * 0.5f, s, s, c, 1.4f);
      break;
    }
    case Icon::SeriesSidebar: {
      ui.strokeRect(gl, cx - r * 0.95f, cy - r * 0.82f, r * 1.9f, r * 1.64f, c, lw);
      ui.drawLine(gl, cx - r * 0.25f, cy - r * 0.82f, cx - r * 0.25f, cy + r * 0.82f, c, lw);
      ui.fillRect(gl, cx - r * 0.72f, cy - r * 0.52f, r * 0.28f, r * 0.28f, c);
      ui.fillRect(gl, cx - r * 0.72f, cy - r * 0.06f, r * 0.28f, r * 0.28f, c);
      ui.fillRect(gl, cx - r * 0.72f, cy + r * 0.38f, r * 0.28f, r * 0.22f, c);
      break;
    }
    case Icon::Stack: {
      // Three stacked slice frames (Windows kActionStack)
      ui.strokeRect(gl, cx - r * 0.85f, cy - r * 0.85f, r * 1.32f, r * 1.15f, c, 1.4f);
      ui.drawLine(gl, cx - r * 0.55f, cy + r * 0.58f, cx + r * 0.75f, cy + r * 0.58f, c, 1.4f);
      ui.drawLine(gl, cx + r * 0.75f, cy - r * 0.52f, cx + r * 0.75f, cy + r * 0.58f, c, 1.4f);
      ui.drawLine(gl, cx - r * 0.28f, cy + r * 0.86f, cx + r * 0.98f, cy + r * 0.86f, c, 1.4f);
      ui.drawLine(gl, cx + r * 0.98f, cy - r * 0.22f, cx + r * 0.98f, cy + r * 0.86f, c, 1.4f);
      break;
    }
    case Icon::Axial: {
      ui.strokeCircle(gl, cx, cy, r * 0.88f, c, lw, 28);
      ui.drawLine(gl, cx - r * 0.62f, cy, cx + r * 0.62f, cy, c, 1.4f);
      ui.fillRect(gl, cx - 1.5f, cy - 1.5f, 3.f, 3.f, c);
      break;
    }
    case Icon::Coronal: {
      ui.strokeRect(gl, cx - r * 0.78f, cy - r * 0.88f, r * 1.56f, r * 1.76f, c, lw);
      ui.drawLine(gl, cx - r * 0.78f, cy, cx + r * 0.78f, cy, c, 1.3f);
      ui.drawLine(gl, cx, cy - r * 0.88f, cx, cy + r * 0.88f, c, 1.3f);
      break;
    }
    case Icon::Sagittal: {
      ui.strokeRect(gl, cx - r * 0.72f, cy - r * 0.88f, r * 1.44f, r * 1.76f, c, lw);
      ui.drawLine(gl, cx - r * 0.12f, cy - r * 0.88f, cx - r * 0.12f, cy + r * 0.88f, c, lw);
      ui.drawLine(gl, cx - r * 0.12f, cy, cx + r * 0.72f, cy, c, 1.3f);
      break;
    }
    case Icon::Cube3D: {
      const float s = r * 0.88f;
      const float dx = s * 0.86f, dy = s * 0.46f;
      // Isometric cube
      ui.drawLine(gl, cx, cy - s, cx + dx, cy - s + dy, c, lw);
      ui.drawLine(gl, cx + dx, cy - s + dy, cx, cy - s + 2 * dy, c, lw);
      ui.drawLine(gl, cx, cy - s + 2 * dy, cx - dx, cy - s + dy, c, lw);
      ui.drawLine(gl, cx - dx, cy - s + dy, cx, cy - s, c, lw);
      ui.drawLine(gl, cx - dx, cy - s + dy, cx - dx, cy + s - dy, c, lw);
      ui.drawLine(gl, cx + dx, cy - s + dy, cx + dx, cy + s - dy, c, lw);
      ui.drawLine(gl, cx, cy - s + 2 * dy, cx, cy + s, c, lw);
      ui.drawLine(gl, cx - dx, cy + s - dy, cx, cy + s, c, lw);
      ui.drawLine(gl, cx + dx, cy + s - dy, cx, cy + s, c, lw);
      break;
    }
    case Icon::Coreg: {
      ui.strokeRect(gl, cx - r * 0.92f, cy - r * 0.88f, r * 1.25f, r * 1.25f, c, lw);
      ui.strokeRect(gl, cx - r * 0.30f, cy - r * 0.30f, r * 1.25f, r * 1.25f, c, lw);
      break;
    }
    case Icon::Fusion: {
      ui.strokeCircle(gl, cx - r * 0.36f, cy, r * 0.62f, c, lw, 24);
      ui.strokeCircle(gl, cx + r * 0.36f, cy, r * 0.62f, c, lw, 24);
      break;
    }
    case Icon::Colormap: {
      const float x0 = cx - r * 0.92f, y0 = cy - r * 0.62f, h = r * 1.24f, sw = r * 0.46f;
      ui.fillRect(gl, x0, y0, sw, h, pvgl::rgba(56, 118, 224, static_cast<int>(c.a * 255)));
      ui.fillRect(gl, x0 + sw, y0, sw, h, pvgl::rgba(54, 188, 120, static_cast<int>(c.a * 255)));
      ui.fillRect(gl, x0 + sw * 2, y0, sw, h, pvgl::rgba(242, 168, 44, static_cast<int>(c.a * 255)));
      ui.fillRect(gl, x0 + sw * 3, y0, sw, h, pvgl::rgba(232, 68, 56, static_cast<int>(c.a * 255)));
      ui.strokeRect(gl, x0, y0, sw * 4, h, c, 1.2f);
      break;
    }
    case Icon::Invert: {
      ui.strokeCircle(gl, cx, cy, r * 0.85f, c, lw, 28);
      ui.fillHalfDisc(gl, cx, cy, r * 0.83f, c, 28);
      break;
    }
    case Icon::WL: {
      ui.strokeCircle(gl, cx, cy, r * 0.82f, c, lw, 28);
      ui.drawLine(gl, cx, cy - r * 0.82f, cx, cy + r * 0.82f, c, lw);
      ui.drawLine(gl, cx, cy - r * 0.45f, cx + r * 0.58f, cy - r * 0.45f, c, 1.3f);
      ui.drawLine(gl, cx, cy, cx + r * 0.78f, cy, c, 1.3f);
      ui.drawLine(gl, cx, cy + r * 0.45f, cx + r * 0.58f, cy + r * 0.45f, c, 1.3f);
      break;
    }
    case Icon::Pan: {
      const float a = r * 0.88f, t = r * 0.28f;
      ui.drawLine(gl, cx - a, cy, cx + a, cy, c, lw);
      ui.drawLine(gl, cx, cy - a, cx, cy + a, c, lw);
      ui.drawLine(gl, cx - a, cy, cx - a + t, cy - t, c, lw);
      ui.drawLine(gl, cx - a, cy, cx - a + t, cy + t, c, lw);
      ui.drawLine(gl, cx + a, cy, cx + a - t, cy - t, c, lw);
      ui.drawLine(gl, cx + a, cy, cx + a - t, cy + t, c, lw);
      ui.drawLine(gl, cx, cy - a, cx - t, cy - a + t, c, lw);
      ui.drawLine(gl, cx, cy - a, cx + t, cy - a + t, c, lw);
      ui.drawLine(gl, cx, cy + a, cx - t, cy + a - t, c, lw);
      ui.drawLine(gl, cx, cy + a, cx + t, cy + a - t, c, lw);
      break;
    }
    case Icon::Zoom: {
      const float cr = r * 0.60f;
      ui.strokeCircle(gl, cx - r * 0.18f, cy - r * 0.18f, cr, c, lw, 24);
      ui.drawLine(gl, cx + r * 0.26f, cy + r * 0.26f, cx + r * 0.88f, cy + r * 0.88f, c, 2.2f);
      ui.drawLine(gl, cx - r * 0.42f, cy - r * 0.18f, cx + r * 0.06f, cy - r * 0.18f, c, 1.3f);
      ui.drawLine(gl, cx - r * 0.18f, cy - r * 0.42f, cx - r * 0.18f, cy + r * 0.06f, c, 1.3f);
      break;
    }
    case Icon::Crosshair: {
      const float a = r * 0.92f, g = r * 0.26f;
      ui.strokeCircle(gl, cx, cy, r * 0.56f, c, 1.4f, 24);
      ui.drawLine(gl, cx - a, cy, cx - g, cy, c, lw);
      ui.drawLine(gl, cx + g, cy, cx + a, cy, c, lw);
      ui.drawLine(gl, cx, cy - a, cx, cy - g, c, lw);
      ui.drawLine(gl, cx, cy + g, cx, cy + a, c, lw);
      break;
    }
    case Icon::Ruler: {
      ui.drawLine(gl, cx - r * 0.88f, cy + r * 0.80f, cx + r * 0.88f, cy - r * 0.80f, c, 1.9f);
      ui.drawLine(gl, cx - r * 0.88f, cy + r * 0.80f, cx - r * 0.56f, cy + r * 0.95f, c, lw);
      ui.drawLine(gl, cx + r * 0.88f, cy - r * 0.80f, cx + r * 0.56f, cy - r * 0.95f, c, lw);
      ui.drawLine(gl, cx, cy, cx + r * 0.26f, cy + r * 0.26f, c, 1.4f);
      break;
    }
    case Icon::Roi: {
      ui.drawEllipseOutline(gl, cx, cy, r * 0.92f, r * 0.64f, c, lw, 32);
      ui.fillRect(gl, cx - 1.5f, cy - 1.5f, 3.f, 3.f, c);
      break;
    }
    case Icon::Sync: {
      // Linked opposing arrows
      ui.drawLine(gl, cx - r * 0.78f, cy - r * 0.34f, cx + r * 0.78f, cy - r * 0.34f, c, lw);
      ui.drawLine(gl, cx + r * 0.44f, cy - r * 0.66f, cx + r * 0.78f, cy - r * 0.34f, c, lw);
      ui.drawLine(gl, cx + r * 0.44f, cy - r * 0.02f, cx + r * 0.78f, cy - r * 0.34f, c, lw);
      ui.drawLine(gl, cx + r * 0.78f, cy + r * 0.34f, cx - r * 0.78f, cy + r * 0.34f, c, lw);
      ui.drawLine(gl, cx - r * 0.44f, cy + r * 0.02f, cx - r * 0.78f, cy + r * 0.34f, c, lw);
      ui.drawLine(gl, cx - r * 0.44f, cy + r * 0.66f, cx - r * 0.78f, cy + r * 0.34f, c, lw);
      break;
    }
    case Icon::Reset: {
      const int segs = 20;
      for (int i = 0; i < segs; ++i) {
        const float a0 = 0.5f + static_cast<float>(i) / segs * 4.8f;
        const float a1 = 0.5f + static_cast<float>(i + 1) / segs * 4.8f;
        ui.drawLine(gl, cx + std::cos(a0) * r * 0.78f, cy + std::sin(a0) * r * 0.78f,
                    cx + std::cos(a1) * r * 0.78f, cy + std::sin(a1) * r * 0.78f, c, lw);
      }
      const float ax = cx + std::cos(0.5f) * r * 0.78f;
      const float ay = cy + std::sin(0.5f) * r * 0.78f;
      ui.drawLine(gl, ax, ay, ax - r * 0.38f, ay - r * 0.14f, c, lw);
      ui.drawLine(gl, ax, ay, ax + r * 0.08f, ay - r * 0.38f, c, lw);
      break;
    }
    case Icon::Presets: {
      // Three horizontal sliders (CT window presets)
      const float x0 = cx - r * 0.85f, x1 = cx + r * 0.85f;
      ui.drawLine(gl, x0, cy - r * 0.55f, x1, cy - r * 0.55f, c, 1.4f);
      ui.fillRect(gl, cx - r * 0.35f, cy - r * 0.75f, 4.f, r * 0.40f, c);
      ui.drawLine(gl, x0, cy, x1, cy, c, 1.4f);
      ui.fillRect(gl, cx + r * 0.25f, cy - r * 0.20f, 4.f, r * 0.40f, c);
      ui.drawLine(gl, x0, cy + r * 0.55f, x1, cy + r * 0.55f, c, 1.4f);
      ui.fillRect(gl, cx - r * 0.10f, cy + r * 0.35f, 4.f, r * 0.40f, c);
      break;
    }
    case Icon::Rotate: {
      ui.strokeCircle(gl, cx, cy, r * 0.78f, c, lw, 24);
      ui.drawLine(gl, cx - r * 0.78f, cy, cx + r * 0.78f, cy, c, 1.2f);
      ui.drawEllipseOutline(gl, cx, cy, r * 0.38f, r * 0.78f, c, 1.2f, 20);
      break;
    }
    case Icon::Clip: {
      ui.strokeRect(gl, cx - r * 0.82f, cy - r * 0.82f, r * 1.64f, r * 1.64f, c, 1.3f);
      ui.drawLine(gl, cx - r * 0.95f, cy + r * 0.35f, cx + r * 0.95f, cy - r * 0.35f, c, 1.9f);
      break;
    }
    case Icon::Close: {
      ui.drawLine(gl, cx - r, cy - r, cx + r, cy + r, c, 1.6f);
      ui.drawLine(gl, cx + r, cy - r, cx - r, cy + r, c, 1.6f);
      break;
    }
    default:
      break;
  }
}

inline void drawButton(const pvgl::GlProcs& gl, pvgl::UiRenderer& ui, const Button& b,
                       bool hovered, bool pressed = false) {
  pvgl::Color fill;
  pvgl::Color border;
  pvgl::Color fg;
  bool drawBorder = true;

  if (b.flat) {
    // Exact Windows main toolbar style (native/src/main.cpp lines 4809-4835)
    fill = pvgl::rgba(24, 26, 30, 255);
    fg = b.disabled ? pvgl::rgba(78, 84, 94, 255) : pvgl::rgba(198, 206, 218, 255);
    drawBorder = false;
    if (!b.disabled) {
      if (pressed) {
        fill = b.active ? pvgl::rgba(28, 72, 150, 255) : pvgl::rgba(18, 22, 30, 255);
        fg = pvgl::rgba(255, 255, 255, 255);
        border = pvgl::rgba(140, 190, 255, 255);
        drawBorder = true;
      } else if (b.active) {
        fill = b.greenActive ? pvgl::rgba(38, 150, 96, 255) : pvgl::rgba(52, 116, 214, 255);
        fg = pvgl::rgba(255, 255, 255, 255);
        border = b.greenActive ? pvgl::rgba(82, 204, 142, 255) : pvgl::rgba(98, 158, 245, 255);
        drawBorder = true;
      } else if (hovered) {
        fill = pvgl::rgba(52, 57, 66, 255);
        fg = pvgl::rgba(238, 242, 248, 255);
        border = pvgl::rgba(90, 110, 140, 255);
        drawBorder = true;
      }
    }
  } else {
    // Compact dark pill/text buttons (3D bar, Coreg bar, PACS dialog)
    fill = pvgl::rgba(32, 38, 48, 255);
    border = pvgl::rgba(62, 72, 88, 255);
    fg = pvgl::rgba(218, 226, 238, 255);
    if (b.disabled) {
      fill = pvgl::rgba(24, 28, 36, 255);
      border = pvgl::rgba(46, 52, 62, 255);
      fg = pvgl::rgba(96, 104, 118, 255);
    } else if (pressed) {
      fill = pvgl::rgba(28, 72, 150, 255);
      border = pvgl::rgba(140, 190, 255, 255);
      fg = pvgl::rgba(255, 255, 255, 255);
    } else if (b.active) {
      fill = b.greenActive ? pvgl::rgba(38, 150, 96, 255) : pvgl::rgba(52, 116, 214, 255);
      border = b.greenActive ? pvgl::rgba(82, 204, 142, 255) : pvgl::rgba(104, 162, 246, 255);
      fg = pvgl::rgba(255, 255, 255, 255);
    } else if (hovered) {
      fill = pvgl::rgba(48, 56, 70, 255);
      border = pvgl::rgba(96, 116, 146, 255);
      fg = pvgl::rgba(245, 248, 255, 255);
    }
  }

  ui.fillRect(gl, b.rect.x, b.rect.y, b.rect.w, b.rect.h, fill);
  if (drawBorder) {
    ui.strokeRect(gl, b.rect.x, b.rect.y, b.rect.w, b.rect.h, border, 1.f);
  }

  const float cy = b.rect.y + b.rect.h * 0.5f;
  if (b.icon != Icon::NoIcon && b.label.empty()) {
    drawIcon(gl, ui, b.icon, b.rect.x + b.rect.w * 0.5f, cy,
             std::min(b.rect.w, b.rect.h) * 0.27f, fg);
  } else if (b.icon != Icon::NoIcon && !b.label.empty()) {
    const float iconR = std::min(b.rect.h * 0.28f, 7.5f);
    const float ix = b.rect.x + 12.f;
    drawIcon(gl, ui, b.icon, ix, cy, iconR, fg);
    const float tx = ix + iconR + 6.f;
    const std::string txt = ui.truncateText(b.label, b.rect.x + b.rect.w - tx - 6.f, true);
    ui.drawText(gl, tx, b.rect.y + (b.rect.h - ui.fontSmall.lineHeight) * 0.5f, txt, fg, true);
  } else if (!b.label.empty()) {
    const std::string txt = ui.truncateText(b.label, b.rect.w - 10.f, true);
    const float tw = ui.fontSmall.measureWidth(txt);
    ui.drawText(gl, b.rect.x + (b.rect.w - tw) * 0.5f,
                b.rect.y + (b.rect.h - ui.fontSmall.lineHeight) * 0.5f, txt, fg, true);
  }

  if (b.dropdown) {
    // Small Windows-style dropdown arrow at bottom-right of button
    const float dx = b.rect.x + b.rect.w - 7.f;
    const float dy = b.rect.y + b.rect.h - 6.f;
    ui.drawLine(gl, dx - 2.5f, dy - 1.5f, dx, dy + 1.5f, fg, 1.3f);
    ui.drawLine(gl, dx + 2.5f, dy - 1.5f, dx, dy + 1.5f, fg, 1.3f);
  }
}

}  // namespace pvui
