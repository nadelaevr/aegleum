// Windows-style floating context menus, dropdowns, and hover tooltips for Linux pet-viewer.
#pragma once

#include <algorithm>
#include <string>
#include <vector>

#include "gl_compute.hpp"
#include "ui_icons.hpp"

namespace pvui {

struct PopupItem {
  int id = 0;
  std::string label;
  std::string hint;
  bool checked = false;
  bool separator = false;
  bool disabled = false;
};

struct UiPopupMenu {
  bool open = false;
  float x = 0.f, y = 0.f, w = 230.f, h = 0.f;
  int hoveredIdx = -1;
  std::vector<PopupItem> items;

  static constexpr float kItemH = 26.f;
  static constexpr float kSepH = 9.f;
  static constexpr float kPadY = 5.f;

  void close() {
    open = false;
    hoveredIdx = -1;
    items.clear();
  }

  void openAt(pvgl::UiRenderer& ui, float anchorX, float anchorY, std::vector<PopupItem> newItems,
              float winW, float winH) {
    items = std::move(newItems);
    open = !items.empty();
    hoveredIdx = -1;
    if (!open) return;

    float maxW = 185.f;
    float totalH = kPadY * 2.f;
    for (const auto& it : items) {
      if (it.separator) {
        totalH += kSepH;
      } else {
        totalH += kItemH;
        const float lw = ui.fontSmall.measureWidth(it.label);
        const float hw = it.hint.empty() ? 0.f : (ui.fontSmall.measureWidth(it.hint) + 18.f);
        maxW = std::max(maxW, 28.f + lw + hw + 14.f);
      }
    }
    w = std::min(maxW, std::max(185.f, winW - 16.f));
    h = totalH;
    x = std::clamp(anchorX, 6.f, std::max(6.f, winW - w - 6.f));
    y = std::clamp(anchorY, 6.f, std::max(6.f, winH - h - 6.f));
  }

  int hitIndex(float mx, float my) const {
    if (!open || mx < x || mx >= x + w || my < y || my >= y + h) return -1;
    float cy = y + kPadY;
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
      const float ih = items[i].separator ? kSepH : kItemH;
      if (my >= cy && my < cy + ih) {
        return (items[i].separator || items[i].disabled) ? -1 : i;
      }
      cy += ih;
    }
    return -1;
  }

  void updateHover(float mx, float my) { hoveredIdx = hitIndex(mx, my); }

  void draw(const pvgl::GlProcs& gl, pvgl::UiRenderer& ui) const {
    if (!open) return;
    // Soft shadow
    ui.fillRect(gl, x + 3.f, y + 4.f, w, h, pvgl::rgba(0, 0, 0, 125));
    // Menu panel (Windows dark menu)
    ui.fillRect(gl, x, y, w, h, pvgl::rgba(26, 31, 40, 250));
    ui.strokeRect(gl, x, y, w, h, pvgl::rgba(74, 88, 112, 255), 1.f);

    float cy = y + kPadY;
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
      const auto& it = items[i];
      if (it.separator) {
        ui.fillRect(gl, x + 8.f, cy + kSepH * 0.5f, w - 16.f, 1.f, pvgl::rgba(56, 66, 84, 255));
        cy += kSepH;
        continue;
      }
      const bool hov = (i == hoveredIdx);
      if (hov) {
        ui.fillRect(gl, x + 3.f, cy + 1.f, w - 6.f, kItemH - 2.f, pvgl::rgba(52, 116, 214, 255));
      }
      const pvgl::Color fg = it.disabled
                                 ? pvgl::rgba(96, 106, 122, 255)
                                 : (hov ? pvgl::rgba(255, 255, 255, 255)
                                        : pvgl::rgba(220, 228, 240, 255));
      const pvgl::Color hintFg =
          hov ? pvgl::rgba(218, 232, 255, 255) : pvgl::rgba(136, 150, 172, 255);
      if (it.checked) {
        ui.fillRect(gl, x + 10.f, cy + (kItemH - 6.f) * 0.5f, 6.f, 6.f,
                    hov ? pvgl::rgba(255, 255, 255, 255) : pvgl::rgba(82, 166, 255, 255));
      }
      const float ty = cy + (kItemH - ui.fontSmall.lineHeight) * 0.5f;
      ui.drawText(gl, x + 24.f, ty, it.label, fg, true);
      if (!it.hint.empty()) {
        const float hw = ui.fontSmall.measureWidth(it.hint);
        ui.drawText(gl, x + w - hw - 12.f, ty, it.hint, hintFg, true);
      }
      cy += kItemH;
    }
  }
};

inline void drawTooltip(const pvgl::GlProcs& gl, pvgl::UiRenderer& ui, const std::string& text,
                        const Rect& anchor, float winW, float winH) {
  if (text.empty()) return;
  const float padX = 8.f, padY = 4.f;
  const float tw = ui.fontSmall.measureWidth(text);
  const float bw = tw + padX * 2.f;
  const float bh = ui.fontSmall.lineHeight + padY * 2.f;
  float bx = anchor.x + (anchor.w - bw) * 0.5f;
  float by = anchor.y + anchor.h + 6.f;
  bx = std::clamp(bx, 6.f, std::max(6.f, winW - bw - 6.f));
  if (by + bh > winH - 6.f) by = anchor.y - bh - 6.f;
  ui.fillRect(gl, bx + 2.f, by + 2.f, bw, bh, pvgl::rgba(0, 0, 0, 120));
  ui.fillRect(gl, bx, by, bw, bh, pvgl::rgba(22, 27, 36, 248));
  ui.strokeRect(gl, bx, by, bw, bh, pvgl::rgba(92, 110, 138, 255), 1.f);
  ui.drawText(gl, bx + padX, by + padY, text, pvgl::rgba(232, 238, 248, 255), true);
}

}  // namespace pvui
