// viewer_3d_panel.hpp — extracted from native/src/main.cpp (Sprint Phase 2 modular refactor).
// 3D reconstruction workspace chrome: panel drawing, lasso cut, Cinematic quality menu, clicks.
//
// Included verbatim, in the original order, from native/src/main.cpp. It relies on the
// declarations that precede the #include there (same translation unit), so it is not a
// standalone header. Keep the include position unchanged.
#pragma once

void drawVol3dPanel(HDC dc, int width, int height) {
  if (!g_vol3d.visible) return;
  ensureWorkspaceInit();
  if (g_activeTab < 0 || g_activeTab >= static_cast<int>(g_tabs.size())) return;
  if (g_tabs[static_cast<std::size_t>(g_activeTab)].id != L"3d") return;
  const int top0 = kPanelHeight + (g_tabs.size() > 1 ? kTabBarHeight : 0);

  // Obsidian Studio: floating rounded pill dock centered at the bottom of the 3D viewport.
  constexpr int kBtnW = 30;
  constexpr int kBtnH = 28;
  constexpr int kPillW = 66;
  constexpr int kDockH = 42;
  constexpr int kPadX = 12;
  const bool hasSkullStrip = vol3dIsMrLikeModality();
  const bool hasCtSculpt = vol3dIsCtModality();
  // Exact width of all buttons + group dividers + horizontal padding
  const int contentW =
      (4 * kBtnW + 3 * 3) + 9 +          // PET / MIP / VR / Cinematic
      kPillW + 9 +                       // Preset pill
      kBtnW + 9 +                        // Rotate R
      (3 * kBtnW + 2 * 3) + 9 +          // Front / Side / Top
      (2 * kBtnW + 1 * 3) + 9 +          // Spin / Clip
      (4 * kBtnW + 3 * 3) +              // Scissor / Undo / Redo / ResetCuts
      (hasCtSculpt ? (2 * (3 + kBtnW)) : 0) +  // CT Table / CTA Bone removal
      (hasSkullStrip ? (3 + kBtnW) : 0) + 9 +  // Skull-strip (MR)
      (g_vol3d.mode == 3 ? (52 + 9) : 0) +  // Cinematic quality (LQ/MQ/HQ)
      kBtnW;                             // Reset view
  const int dockW = std::min(width - 24, contentW + kPadX * 2);
  const int dockBottom = std::max(top0 + kDockH + 8, height - 16);
  const int dockTop = dockBottom - kDockH;
  const int dockLeft = std::max(12, (width - dockW) / 2);
  const int dockRight = dockLeft + dockW;
  g_vol3d.bounds = RECT{dockLeft, dockTop, dockRight, dockBottom};

  // Outer subtle border + dark elevated dock surface
  ui_tokens::drawRoundedBox(dc, g_vol3d.bounds, 12, ui_tokens::kSurfaceDock,
                            ui_tokens::kBorderHairline, 1);

  SetBkMode(dc, TRANSPARENT);
  HGDIOBJ oldFont = SelectObject(dc, g_state.panelFont ? g_state.panelFont
                                                       : GetStockObject(DEFAULT_GUI_FONT));

  const int by = dockTop + (kDockH - kBtnH) / 2;

  auto frame = [&](RECT& out, int id, int x, int w, bool on) -> COLORREF {
    out = RECT{x, by, x + w, by + kBtnH};
    const bool hover = (g_vol3d.chromeHover == id);
    const bool press = (g_vol3d.chromePress == id);
    const bool isWarm = (id == 15 || id == 3);
    const bool isEmerald = (id == 12 || id == 16);
    COLORREF fill = ui_tokens::kSurfacePill;
    COLORREF border = ui_tokens::kBorderSubtle;
    COLORREF icon = ui_tokens::kTextPrimary;
    if (press) {
      fill = on ? ui_tokens::kAccentPressFill : ui_tokens::kSurfacePress;
      border = ui_tokens::kAccentBright;
      icon = RGB(255, 255, 255);
    } else if (on) {
      if (isWarm) {
        fill = ui_tokens::kAmberFill;
        border = ui_tokens::kAmberRing;
        icon = ui_tokens::kTint3d;
      } else if (isEmerald) {
        fill = ui_tokens::kEmeraldFill;
        border = ui_tokens::kEmeraldRing;
        icon = ui_tokens::kTintMeasure;
      } else {
        fill = ui_tokens::kAccentActiveFill;
        border = ui_tokens::kAccent;
        icon = ui_tokens::kAccentBright;
      }
    } else if (hover) {
      fill = ui_tokens::kSurfaceHover;
      border = ui_tokens::kBorderHover;
      icon = RGB(244, 248, 252);
    } else {
      icon = RGB(194, 204, 218);
    }
    const int inset = press ? 1 : 0;
    RECT rr{out.left + inset, out.top + inset, out.right - inset, out.bottom - inset};
    ui_tokens::drawRoundedBox(dc, rr, 7, fill, border, 1);
    return icon;
  };

  auto stroke = [&](COLORREF c, int w, int style = PS_SOLID) {
    LOGBRUSH lb{BS_SOLID, c, 0};
    return ExtCreatePen(PS_GEOMETRIC | style | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                        static_cast<DWORD>(w), &lb, 0, nullptr);
  };
  auto line = [&](int x0, int y0, int x1, int y1, COLORREF c, int w = 2) {
    HPEN p = stroke(c, w);
    HGDIOBJ op = SelectObject(dc, p);
    MoveToEx(dc, x0, y0, nullptr);
    LineTo(dc, x1, y1);
    SelectObject(dc, op);
    DeleteObject(p);
  };
  auto poly = [&](const POINT* pts, int n, COLORREF fill, COLORREF outline, int ow = 1) {
    HBRUSH b = fill == CLR_INVALID ? (HBRUSH)GetStockObject(NULL_BRUSH) : CreateSolidBrush(fill);
    HPEN p = outline == CLR_INVALID ? (HPEN)GetStockObject(NULL_PEN) : stroke(outline, ow);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, p);
    Polygon(dc, pts, n);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    if (fill != CLR_INVALID) DeleteObject(b);
    if (outline != CLR_INVALID) DeleteObject(p);
  };
  auto ellipse = [&](int l, int t, int rr, int b, COLORREF fill, COLORREF outline, int ow = 1) {
    HBRUSH br = fill == CLR_INVALID ? (HBRUSH)GetStockObject(NULL_BRUSH) : CreateSolidBrush(fill);
    HPEN p = outline == CLR_INVALID ? (HPEN)GetStockObject(NULL_PEN) : stroke(outline, ow);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, p);
    Ellipse(dc, l, t, rr, b);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    if (fill != CLR_INVALID) DeleteObject(br);
    if (outline != CLR_INVALID) DeleteObject(p);
  };
  auto arc = [&](int l, int t, int rr, int b, int xs, int ys, int xe, int ye, COLORREF c, int w) {
    HPEN p = stroke(c, w);
    HGDIOBJ op = SelectObject(dc, p);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Arc(dc, l, t, rr, b, xs, ys, xe, ye);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(p);
  };
  auto text = [&](RECT r, const wchar_t* s, COLORREF c, HFONT f) {
    HGDIOBJ of = f ? SelectObject(dc, f) : nullptr;
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (of) SelectObject(dc, of);
  };

  // Изометрический куб: верхняя, левая (фронт) и правая (бок) грани.
  // highlight: 0 нет, 1 фронт, 2 бок, 3 верх. shaded — объёмная заливка VR.
  auto cube = [&](int cx, int cy, int highlight, bool shaded, COLORREF c) {
    const int hw = 9, q = 5, hh = 5;
    POINT top[4] = {{cx, cy - q - hh}, {cx + hw, cy - hh}, {cx, cy + q - hh}, {cx - hw, cy - hh}};
    POINT left[4] = {{cx - hw, cy - hh}, {cx, cy + q - hh}, {cx, cy + q + hh}, {cx - hw, cy + hh}};
    POINT right[4] = {{cx, cy + q - hh}, {cx + hw, cy - hh}, {cx + hw, cy + hh}, {cx, cy + q + hh}};
    const COLORREF accent = ui_tokens::kAccent;
    auto faceFill = [&](int face) -> COLORREF {
      if (highlight == face) return accent;
      if (!shaded) return CLR_INVALID;
      if (face == 3) return RGB(190, 205, 230);
      if (face == 1) return RGB(120, 140, 170);
      return RGB(70, 86, 112);
    };
    const COLORREF edgeC = shaded ? RGB(235, 240, 248) : c;
    poly(top, 4, faceFill(3), edgeC, 1);
    poly(left, 4, faceFill(1), edgeC, 1);
    poly(right, 4, faceFill(2), edgeC, 1);
  };

  // Круговая стрелка: дуга ~270° + наконечник. cw — по часовой.
  auto orbit = [&](int cx, int cy, int r, bool cw, COLORREF c) {
    if (cw) {
      arc(cx - r, cy - r, cx + r + 1, cy + r + 1, cx - r, cy, cx, cy - r, c, 2);
      POINT head[3] = {{cx - 4, cy - r - 4}, {cx - 4, cy - r + 4}, {cx + 3, cy - r}};
      poly(head, 3, c, CLR_INVALID);
    } else {
      // Counter-clockwise ~270°: GDI/Cairo arcs run counter-clockwise from start to end,
      // so start at the bottom and end at the left. The old right->top span was only 90°
      // and looked like a paper plane.
      arc(cx - r, cy - r, cx + r + 1, cy + r + 1, cx, cy + r, cx - r, cy, c, 2);
      POINT head[3] = {{cx - r - 4, cy + 4}, {cx - r + 4, cy + 4}, {cx - r, cy - 3}};
      poly(head, 3, c, CLR_INVALID);
    }
  };

  int x = dockLeft + kPadX;
  // 1. ПЭТ Инверсия: белый квадрат с тёмным «очагом» — инвертированный контраст.
  {
    const COLORREF icon = frame(g_vol3d.modePetRect, 1, x, kBtnW, g_vol3d.mode == 2);
    RECT& r = g_vol3d.modePetRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    HBRUSH wb = CreateSolidBrush(RGB(244, 244, 240));
    HPEN wp = stroke(icon, 1);
    HGDIOBJ ob = SelectObject(dc, wb);
    HGDIOBJ op = SelectObject(dc, wp);
    RoundRect(dc, cx - 9, cy - 9, cx + 10, cy + 10, 4, 4);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(wb);
    DeleteObject(wp);
    ellipse(cx - 5, cy - 5, cx + 6, cy + 6, RGB(22, 22, 26), CLR_INVALID);
    x = r.right + 3;
  }
  // 2. MIP: проекционный «всплеск» лучей из яркой точки.
  {
    const COLORREF icon = frame(g_vol3d.modeMipRect, 2, x, kBtnW, g_vol3d.mode == 0);
    RECT& r = g_vol3d.modeMipRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    const COLORREF ray = icon;
    static const double kDir[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                                      {0.7071, 0.7071}, {-0.7071, 0.7071}, {0.7071, -0.7071}, {-0.7071, -0.7071}};
    for (int i = 0; i < 8; ++i) {
      const double inner = 5.0, outer = (i < 4) ? 10.0 : 8.5;
      line(cx + static_cast<int>(std::lround(kDir[i][0] * inner)),
           cy + static_cast<int>(std::lround(kDir[i][1] * inner)),
           cx + static_cast<int>(std::lround(kDir[i][0] * outer)),
           cy + static_cast<int>(std::lround(kDir[i][1] * outer)), ray, 2);
    }
    ellipse(cx - 3, cy - 3, cx + 4, cy + 4, g_vol3d.mode == 0 ? ui_tokens::kAccentBright : ui_tokens::kTextPrimary, CLR_INVALID);
    (void)icon;
    x = r.right + 3;
  }
  // 3. 3D VR: объёмный затенённый куб.
  {
    const COLORREF icon = frame(g_vol3d.modeVrRect, 3, x, kBtnW, g_vol3d.mode == 1);
    RECT& r = g_vol3d.modeVrRect;
    cube((r.left + r.right) / 2, (r.top + r.bottom) / 2 + 1, 0, true, icon);
    x = r.right + 3;
  }
  // 15. Cinematic Rendering (Path Tracing): 4-лучевая искра студийного света.
  {
    const COLORREF icon = frame(g_vol3d.modeCinRect, 15, x, kBtnW, g_vol3d.mode == 3);
    RECT& r = g_vol3d.modeCinRect;
    const int cx = (r.left + r.right) / 2 - 1;
    const int cy = (r.top + r.bottom) / 2 + 1;
    const COLORREF starCol = icon;
    POINT star[8] = {
        {cx, cy - 8}, {cx + 2, cy - 2}, {cx + 8, cy}, {cx + 2, cy + 2},
        {cx, cy + 8}, {cx - 2, cy + 2}, {cx - 8, cy}, {cx - 2, cy - 2},
    };
    HBRUSH sb = CreateSolidBrush(starCol);
    HPEN sp = stroke(starCol, 1);
    HGDIOBJ ob = SelectObject(dc, sb);
    HGDIOBJ op = SelectObject(dc, sp);
    Polygon(dc, star, 8);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(sb);
    DeleteObject(sp);
    line(cx + 6, cy - 8, cx + 6, cy - 4, starCol, 1);
    line(cx + 4, cy - 6, cx + 8, cy - 6, starCol, 1);
    x = r.right + 9;
  }
  // Разделитель групп.
  auto divider = [&](int dx) {
    RECT d{dx - 5, by + 5, dx - 4, by + kBtnH - 5};
    HBRUSH b = CreateSolidBrush(ui_tokens::kBorderHairline);
    FillRect(dc, &d, b);
    DeleteObject(b);
  };
  divider(x);

  // 4. Пресет / SUV окно: пилюля — ползунки + короткий бейдж.
  std::wstring presetTip;
  {
    const wchar_t* badge = L"Серая";
    if (g_vol3d.mode == 1 || g_vol3d.mode == 3) {
      static const wchar_t* kP[6] = {L"Кости", L"Ангио", L"Мягк", L"Лёгк", L"Кожа", L"Мозг"};
      static const wchar_t* kPN[6] = {L"Кости", L"Ангио", L"Мягкие ткани", L"Лёгкие", L"Кожа", L"Мозг"};
      const int idxP = std::clamp(g_vol3d.vrPreset, 0, 5);
      badge = kP[idxP];
      presetTip = std::wstring(g_vol3d.mode == 3 ? L"Пресет Cinematic: " : L"Пресет VR: ") + kPN[idxP];
    } else if (g_vol3d.mode == 0) {
      static const wchar_t* kM[3] = {L"Серая", L"Iron", L"Радуга"};
      static const wchar_t* kMN[3] = {L"Серая", L"Hot Iron", L"Радуга"};
      badge = kM[std::clamp(g_vol3d.mipMap, 0, 2)];
      presetTip = std::wstring(L"Палитра MIP: ") + kMN[std::clamp(g_vol3d.mipMap, 0, 2)];
    } else {
      static const wchar_t* kPet[3] = {L"SUV", L"Контр", L"Мягк"};
      static const wchar_t* kPetN[3] = {L"SUV окно", L"Контраст", L"Мягкий"};
      badge = kPet[std::clamp(g_vol3d.petPreset, 0, 2)];
      presetTip = kPetN[std::clamp(g_vol3d.petPreset, 0, 2)];
    }
    const COLORREF icon = frame(g_vol3d.presetRect, 4, x, kPillW, false);
    RECT& r = g_vol3d.presetRect;
    const int sx = r.left + 6;
    const int cy = (r.top + r.bottom) / 2;
    line(sx, cy - 5, sx + 13, cy - 5, icon, 2);
    ellipse(sx + 7, cy - 8, sx + 12, cy - 3, RGB(30, 38, 52), icon, 2);
    line(sx, cy + 5, sx + 13, cy + 5, icon, 2);
    ellipse(sx + 1, cy + 2, sx + 6, cy + 7, RGB(30, 38, 52), icon, 2);
    static HFONT badgeFont = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    RECT br{sx + 15, r.top, r.right - 3, r.bottom};
    text(br, badge, icon, badgeFont);
    x = r.right + 9;
  }
  divider(x);

  // 11. R Вращение: орбитальные стрелки + маленькая R.
  {
    const COLORREF icon = frame(g_vol3d.rotateRect, 11, x, kBtnW, g_tool == kToolNone);
    RECT& r = g_vol3d.rotateRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    orbit(cx, cy, 7, true, icon);
    static HFONT rFont = CreateFontW(-9, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    RECT rr{cx - 5, cy - 4, cx + 6, cy + 6};
    text(rr, L"R", icon, rFont);
    x = r.right + 9;
  }
  divider(x);

  // 5/6/7. Фронт / Бок / Верх: куб с подсвеченной гранью.
  {
    const COLORREF icon = frame(g_vol3d.frontRect, 5, x, kBtnW, false);
    RECT& r = g_vol3d.frontRect;
    cube((r.left + r.right) / 2, (r.top + r.bottom) / 2 + 1, 1, false, icon);
    x = r.right + 3;
  }
  {
    const COLORREF icon = frame(g_vol3d.sideRect, 6, x, kBtnW, false);
    RECT& r = g_vol3d.sideRect;
    cube((r.left + r.right) / 2, (r.top + r.bottom) / 2 + 1, 2, false, icon);
    x = r.right + 3;
  }
  {
    const COLORREF icon = frame(g_vol3d.topRect, 7, x, kBtnW, false);
    RECT& r = g_vol3d.topRect;
    cube((r.left + r.right) / 2, (r.top + r.bottom) / 2 + 1, 3, false, icon);
    x = r.right + 9;
  }
  divider(x);

  // 8. Авто 360°: круговая стрелка (включённое — синяя кнопка со стоп-квадратом).
  {
    const COLORREF icon = frame(g_vol3d.spinRect, 8, x, kBtnW, g_vol3d.autoSpin);
    RECT& r = g_vol3d.spinRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    orbit(cx, cy, 8, true, icon);
    if (g_vol3d.autoSpin) {
      RECT sq{cx - 3, cy - 3, cx + 3, cy + 3};
      HBRUSH b = CreateSolidBrush(RGB(255, 255, 255));
      FillRect(dc, &sq, b);
      DeleteObject(b);
    }
    x = r.right + 3;
  }
  // 9. Обрезка: пунктирный куб-рамка.
  {
    const COLORREF icon = frame(g_vol3d.clipRect, 9, x, kBtnW, g_vol3d.clipEnabled);
    RECT& r = g_vol3d.clipRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    HPEN dp = CreatePen(PS_DOT, 1, icon);
    HGDIOBJ op = SelectObject(dc, dp);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, cx - 9, cy - 7, cx + 6, cy + 8);
    Rectangle(dc, cx - 5, cy - 10, cx + 10, cy + 5);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(dp);
    line(cx - 9, cy - 7, cx - 5, cy - 10, icon, 1);
    line(cx + 5, cy - 7, cx + 9, cy - 10, icon, 1);
    line(cx - 9, cy + 7, cx - 5, cy + 4, icon, 1);
    line(cx + 5, cy + 7, cx + 9, cy + 4, icon, 1);
    x = r.right + 3;
  }
  x += 6;
  divider(x);
  // 12. 3D-ножницы (скальпель): скрещённые лезвия + два кольца ручек (+ индикатор режима «Оставить внутри»).
  {
    const COLORREF icon = frame(g_vol3d.scissorRect, 12, x, kBtnW, g_vol3d.scissorActive);
    RECT& r = g_vol3d.scissorRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    ellipse(cx - 8, cy + 2, cx - 2, cy + 8, CLR_INVALID, icon, 2);
    ellipse(cx + 2, cy + 2, cx + 8, cy + 8, CLR_INVALID, icon, 2);
    line(cx - 4, cy + 2, cx + 6, cy - 8, icon, 2);
    line(cx + 4, cy + 2, cx - 6, cy - 8, icon, 2);
    if (g_vol3d.scissorKeepInside) {
      ellipse(r.right - 7, r.top + 3, r.right - 2, r.top + 8, RGB(251, 191, 36), CLR_INVALID);
    }
    x = r.right + 3;
  }
  // 13. Отменить обрезку (Ctrl+Z).
  {
    const bool canUndo = g_vol3d.cutMask.canUndo();
    const COLORREF baseIcon = frame(g_vol3d.cutUndoRect, 13, x, kBtnW, false);
    const COLORREF icon = canUndo ? baseIcon : RGB(95, 108, 128);
    RECT& r = g_vol3d.cutUndoRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    line(cx - 6, cy - 2, cx + 4, cy - 2, icon, 2);
    line(cx + 4, cy - 2, cx + 7, cy + 2, icon, 2);
    line(cx + 7, cy + 2, cx + 3, cy + 6, icon, 2);
    line(cx + 3, cy + 6, cx - 3, cy + 6, icon, 2);
    line(cx - 6, cy - 2, cx - 2, cy - 6, icon, 2);
    line(cx - 6, cy - 2, cx - 2, cy + 2, icon, 2);
    x = r.right + 3;
  }
  // 18. Повторить обрезку (Ctrl+Y).
  {
    const bool canRedo = g_vol3d.cutMask.canRedo();
    const COLORREF baseIcon = frame(g_vol3d.cutRedoRect, 18, x, kBtnW, false);
    const COLORREF icon = canRedo ? baseIcon : RGB(95, 108, 128);
    RECT& r = g_vol3d.cutRedoRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    line(cx + 6, cy - 2, cx - 4, cy - 2, icon, 2);
    line(cx - 4, cy - 2, cx - 7, cy + 2, icon, 2);
    line(cx - 7, cy + 2, cx - 3, cy + 6, icon, 2);
    line(cx - 3, cy + 6, cx + 3, cy + 6, icon, 2);
    line(cx + 6, cy - 2, cx + 2, cy - 6, icon, 2);
    line(cx + 6, cy - 2, cx + 2, cy + 2, icon, 2);
    x = r.right + 3;
  }
  // 14. Восстановить весь объём (сбросить маску обрезки).
  {
    const bool hasCuts = g_vol3d.cutMask.hasMaskEdits || !g_vol3d.cutMask.ops.empty();
    const COLORREF baseIcon = frame(g_vol3d.cutResetRect, 14, x, kBtnW, false);
    const COLORREF icon = hasCuts ? baseIcon : RGB(95, 108, 128);
    RECT& r = g_vol3d.cutResetRect;
    cube((r.left + r.right) / 2, (r.top + r.bottom) / 2 + 1, 0, false, icon);
    x = r.right + 3;
  }
  // 19–20. Удалить стол КТ и удалить кости (КТ-АГ) — только для КТ.
  if (hasCtSculpt) {
    // 19. Удалить стол КТ: дуга стола с зачёркиванием.
    {
      const COLORREF icon = frame(g_vol3d.ctTableRect, 19, x, kBtnW, false);
      RECT& r = g_vol3d.ctTableRect;
      const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
      ellipse(cx - 6, cy - 7, cx + 6, cy + 1, CLR_INVALID, icon, 2);
      line(cx - 9, cy + 4, cx + 9, cy + 4, icon, 2);
      line(cx - 6, cy + 4, cx - 8, cy + 8, icon, 2);
      line(cx + 6, cy + 4, cx + 8, cy + 8, icon, 2);
      line(cx - 8, cy + 8, cx + 8, cy + 1, RGB(248, 113, 113), 2);
      x = r.right + 3;
    }
    // 20. Удалить кости (КТ-АГ): стилизованная кость с диагональным штрихом.
    {
      const COLORREF icon = frame(g_vol3d.ctBoneRect, 20, x, kBtnW, false);
      RECT& r = g_vol3d.ctBoneRect;
      const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
      line(cx - 5, cy - 4, cx + 5, cy + 4, icon, 3);
      ellipse(cx - 8, cy - 8, cx - 3, cy - 3, CLR_INVALID, icon, 2);
      ellipse(cx - 8, cy - 3, cx - 3, cy + 2, CLR_INVALID, icon, 2);
      ellipse(cx + 3, cy - 1, cx + 8, cy + 4, CLR_INVALID, icon, 2);
      ellipse(cx + 3, cy + 3, cx + 8, cy + 8, CLR_INVALID, icon, 2);
      line(cx - 8, cy + 7, cx + 8, cy - 7, RGB(248, 113, 113), 2);
      x = r.right + 3;
    }
  } else {
    g_vol3d.ctTableRect = RECT{};
    g_vol3d.ctBoneRect = RECT{};
  }
  // 16. Убрать череп (МРТ): компактная иконка полушарий мозга.
  if (hasSkullStrip) {
    const bool stripped = g_vol3d.cutMask.baseMaskActive;
    const COLORREF icon = frame(g_vol3d.skullStripRect, 16, x, kBtnW, stripped);
    RECT& r = g_vol3d.skullStripRect;
    const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    ellipse(cx - 8, cy - 6, cx + 1, cy + 6, CLR_INVALID, icon, 2);
    ellipse(cx - 1, cy - 6, cx + 8, cy + 6, CLR_INVALID, icon, 2);
    line(cx, cy - 5, cx, cy + 5, icon, 1);
    line(cx - 5, cy - 1, cx - 2, cy - 1, icon, 1);
    line(cx + 2, cy + 1, cx + 5, cy + 1, icon, 1);
    x = r.right + 9;
  } else {
    g_vol3d.skullStripRect = RECT{};
    x += 6;
  }
  // 17. Качество Cinematic: столбики уровня + бейдж LQ / MQ / HQ (только в Cinematic).
  if (g_vol3d.mode == 3) {
    loadCinematicQuality();
    const int q = std::clamp(g_vol3d.cinematicQuality, 0, 2);
    const COLORREF icon = frame(g_vol3d.qualityRect, 17, x, 52, false);
    RECT& r = g_vol3d.qualityRect;
    const int bx = r.left + 5;
    const int base = (r.top + r.bottom) / 2 + 6;
    for (int i = 0; i < 3; ++i) {
      const int bh = 4 + i * 4;
      RECT bar{bx + i * 4, base - bh, bx + i * 4 + 3, base};
      if (i <= q) {
        HBRUSH bb = CreateSolidBrush(icon);
        FillRect(dc, &bar, bb);
        DeleteObject(bb);
      } else {
        HPEN bp = stroke(icon, 1);
        HGDIOBJ op = SelectObject(dc, bp);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, bar.left, bar.top, bar.right, bar.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(bp);
      }
    }
    static HFONT qFont = CreateFontW(-9, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    RECT qr{bx + 12, r.top, r.right - 1, r.bottom};
    text(qr, q <= 0 ? L"LQ" : (q == 1 ? L"MQ" : L"HQ"), icon, qFont);
    x = r.right + 9;
  } else {
    g_vol3d.qualityRect = RECT{};
  }
  divider(x);
  // 10. Сброс вида: стрелка против часовой.
  {
    const COLORREF icon = frame(g_vol3d.resetRect, 10, x, kBtnW, false);
    RECT& r = g_vol3d.resetRect;
    orbit((r.left + r.right) / 2, (r.top + r.bottom) / 2, 8, false, icon);
    x = r.right + 3;
  }

  // Правая часть той же строки: подсказка наведённой кнопки либо W/L и yaw.
  std::wstring right;
  switch (g_vol3d.chromeHover) {
    case 1: right = L"ПЭТ Инверсия"; break;
    case 2: right = L"MIP"; break;
    case 3: right = L"3D VR"; break;
    case 15: right = L"Cinematic (трассировка путей)"; break;
    case 4: right = presetTip; break;
    case 11: right = L"Вращение 3D (R)"; break;
    case 5: right = L"Вид спереди"; break;
    case 6: right = L"Вид сбоку"; break;
    case 7: right = L"Вид сверху"; break;
    case 8: right = g_vol3d.autoSpin ? L"Остановить автовращение" : L"Автовращение 360°"; break;
    case 9: right = L"Обрезка 3D (бокс)"; break;
    case 12: right = g_vol3d.scissorKeepInside ? L"3D-ножницы (Оставить внутри): ЛКМ — оставить, Alt/Shift — отрезать, ПКМ — режим (X)" : L"3D-ножницы (Вырезать внутри): ЛКМ — отрезать, Alt/Shift/ПКМ — оставить внутри, ПКМ по кнопке — режим (X)"; break;
    case 13: right = L"Отменить обрезку (Ctrl+Z)"; break;
    case 18: right = L"Повторить обрезку (Ctrl+Y)"; break;
    case 14: right = L"Восстановить весь объём"; break;
    case 19: right = L"Удалить стол КТ"; break;
    case 20: right = L"Удалить кости (КТ-АГ)"; break;
    case 16: right = g_vol3d.cutMask.baseMaskActive ? L"Показать череп (МРТ)" : L"Убрать череп (МРТ)"; break;
    case 10: right = L"Сброс вида"; break;
    case 17:
      right = std::wstring(L"Качество 3D Cinematic: ") +
              cinematicQualityName(std::clamp(g_vol3d.cinematicQuality, 0, 2)) +
              L" (клик — переключить: Низкое / Среднее / Высокое)";
      break;
    default: break;
  }
  const bool tip = !right.empty();
  if (!tip) {
    wchar_t hud[256];
    if (g_vol3d.mode == 3) {
      if (g_vol3d.cinematicSpp >= cinematicTier(g_vol3d.cinematicQuality).targetSpp) {
        swprintf(hud, 256, L"CINEMATIC · COMPLETE (%d spp) · W/L %.0f/%.0f",
                 cinematicTier(g_vol3d.cinematicQuality).targetSpp, g_state.windowWidth, g_state.windowLevel);
      } else {
        swprintf(hud, 256, L"CINEMATIC · %d/%d spp · W/L %.0f/%.0f",
                 g_vol3d.cinematicSpp, cinematicTier(g_vol3d.cinematicQuality).targetSpp,
                 g_state.windowWidth, g_state.windowLevel);
      }
    } else {
      const wchar_t* modeName = g_vol3d.mode == 2 ? L"ПЭТ инверсия" : (g_vol3d.mode == 1 ? L"VR" : L"MIP");
      swprintf(hud, 256, L"%ls · W/L %.0f/%.0f · yaw %.0f°",
               modeName, g_state.windowWidth, g_state.windowLevel, g_state.mipYaw);
    }
    right = hud;
  }
  // Minimal floating status pill in the top-right corner of the 3D viewport.
  {
    std::wstring statusText;
    wchar_t hud[256];
    if (g_vol3d.mode == 3) {
      if (g_vol3d.cinematicSpp >= cinematicTier(g_vol3d.cinematicQuality).targetSpp) {
        swprintf(hud, 256, L"CINEMATIC · %d spp · W/L %.0f/%.0f",
                 cinematicTier(g_vol3d.cinematicQuality).targetSpp, g_state.windowWidth, g_state.windowLevel);
      } else {
        swprintf(hud, 256, L"CINEMATIC · %d/%d spp · W/L %.0f/%.0f",
                 g_vol3d.cinematicSpp, cinematicTier(g_vol3d.cinematicQuality).targetSpp,
                 g_state.windowWidth, g_state.windowLevel);
      }
    } else {
      const wchar_t* modeName = g_vol3d.mode == 2 ? L"ПЭТ" : (g_vol3d.mode == 1 ? L"VR" : L"MIP");
      swprintf(hud, 256, L"%ls · W/L %.0f/%.0f · %.0f°",
               modeName, g_state.windowWidth, g_state.windowLevel, g_state.mipYaw);
    }
    statusText = hud;
    SIZE stSz{};
    GetTextExtentPoint32W(dc, statusText.c_str(), static_cast<int>(statusText.size()), &stSz);
    const int pw = std::min(width - 32, static_cast<int>(stSz.cx) + 28);
    const int ph = 26;
    const int pr = width - 16;
    const int pl = pr - pw;
    const int pt = top0 + 12;
    g_vol3d.statusRect = RECT{pl, pt, pr, pt + ph};
    ui_tokens::drawRoundedBox(dc, g_vol3d.statusRect, 13, ui_tokens::kSurfaceHudPill,
                              ui_tokens::kBorderSubtle, 1);
    // Subtle semantic status dot on left of pill
    const COLORREF dotCol = g_vol3d.mode == 3 ? ui_tokens::kTint3d
                            : (g_vol3d.mode == 1 ? ui_tokens::kAccent : ui_tokens::kTintMeasure);
    ellipse(pl + 9, pt + ph / 2 - 3, pl + 15, pt + ph / 2 + 3, dotCol, CLR_INVALID);
    RECT stTxt{pl + 20, pt, pr - 8, pt + ph};
    SetTextColor(dc, ui_tokens::kTextHud);
    DrawTextW(dc, statusText.c_str(), -1, &stTxt,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
  }
  // Floating tooltip opens UPWARD above the bottom dock so it never clips off-screen.
  if (tip && g_vol3d.chromePress < 0) {
    const RECT* hr = nullptr;
    switch (g_vol3d.chromeHover) {
      case 1: hr = &g_vol3d.modePetRect; break;
      case 2: hr = &g_vol3d.modeMipRect; break;
      case 3: hr = &g_vol3d.modeVrRect; break;
      case 15: hr = &g_vol3d.modeCinRect; break;
      case 4: hr = &g_vol3d.presetRect; break;
      case 11: hr = &g_vol3d.rotateRect; break;
      case 5: hr = &g_vol3d.frontRect; break;
      case 6: hr = &g_vol3d.sideRect; break;
      case 7: hr = &g_vol3d.topRect; break;
      case 8: hr = &g_vol3d.spinRect; break;
      case 9: hr = &g_vol3d.clipRect; break;
      case 12: hr = &g_vol3d.scissorRect; break;
      case 13: hr = &g_vol3d.cutUndoRect; break;
      case 14: hr = &g_vol3d.cutResetRect; break;
      case 16: hr = &g_vol3d.skullStripRect; break;
      case 10: hr = &g_vol3d.resetRect; break;
      case 17: hr = &g_vol3d.qualityRect; break;
      default: break;
    }
    if (hr && hr->right > hr->left) {
      SIZE sz{};
      GetTextExtentPoint32W(dc, right.c_str(), static_cast<int>(right.size()), &sz);
      const int tw = sz.cx + 18, th = 24;
      int tl = (hr->left + hr->right) / 2 - tw / 2;
      tl = std::clamp(tl, 8, std::max(8, width - tw - 8));
      const int tt = std::max(top0 + 4, static_cast<int>(g_vol3d.bounds.top) - th - 8);
      RECT tipRect{tl, tt, tl + tw, tt + th};
      ui_tokens::drawRoundedBox(dc, tipRect, 6, ui_tokens::kSurfaceHudPill,
                                ui_tokens::kBorderHairline, 1);
      SetTextColor(dc, ui_tokens::kTextPrimary);
      DrawTextW(dc, right.c_str(), -1, &tipRect,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
  }
  SelectObject(dc, oldFont);

  // Live 3D Scissor lasso overlay on top of the 3D viewport.
  if (g_vol3d.lassoActive && g_vol3d.lassoScreenPts.size() >= 2) {
    const COLORREF col = g_vol3d.lassoKeepInside ? RGB(251, 191, 36) : RGB(56, 189, 248);
    HPEN solidPen = CreatePen(PS_SOLID, 2, col);
    HGDIOBJ op = SelectObject(dc, solidPen);
    const auto& pts = g_vol3d.lassoScreenPts;
    MoveToEx(dc, pts[0].x, pts[0].y, nullptr);
    for (std::size_t i = 1; i < pts.size(); ++i) {
      LineTo(dc, pts[i].x, pts[i].y);
    }
    SelectObject(dc, op);
    DeleteObject(solidPen);
    if (pts.size() >= 3) {
      HPEN dashPen = CreatePen(PS_DOT, 1, col);
      HGDIOBJ op2 = SelectObject(dc, dashPen);
      MoveToEx(dc, pts.back().x, pts.back().y, nullptr);
      LineTo(dc, pts.front().x, pts.front().y);
      SelectObject(dc, op2);
      DeleteObject(dashPen);
    }
  }
}

void vol3dApplyLassoCut(HWND window) {
  if (!g_vol3d.visible || g_vol3d.lassoScreenPts.size() < 3) return;
  if (g_state.volumeWidth <= 0 || g_state.volumeHeight <= 0 || g_state.volumeDepth <= 0) return;
  RECT client{};
  GetClientRect(window, &client);
  const int cw = std::max<int>(client.right - client.left, 1);
  const int ch = std::max<int>(client.bottom - client.top, 1);
  const RECT area = paneRect(0, cw, ch);
  const PaneScale scale = paneScaleOf(0, area, g_state.viewMode);
  const double paneW = static_cast<double>(std::max<LONG>(area.right - area.left, 1));
  const double paneH = static_cast<double>(std::max<LONG>(area.bottom - area.top, 1));
  const double sx = std::max(static_cast<double>(scale.scaleX), 1e-4);
  const double sy = std::max(static_cast<double>(scale.scaleY), 1e-4);

  std::vector<pet::VrCutPoint> poly;
  poly.reserve(g_vol3d.lassoScreenPts.size());
  for (const POINT& pt : g_vol3d.lassoScreenPts) {
    const double nu = (static_cast<double>(pt.x - area.left) / paneW - 0.5 - scale.panX) / sx + 0.5;
    const double nv = (static_cast<double>(pt.y - area.top) / paneH - 0.5 - scale.panY) / sy + 0.5;
    poly.push_back({static_cast<float>(nu), static_cast<float>(nv)});
  }

  vol3dEnsureCutMaskForVolume();
  const pet::DicomSeries& series = g_state.series;
  const double spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  const double spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  const double spacingZ = sliceSpacingMm();
  const int outW = g_state.traceWidth > 0 ? g_state.traceWidth : 512;
  const int outH = g_state.traceHeight > 0 ? g_state.traceHeight : 512;

  pet::VrCutOp op;
  op.proj = pet::buildVrCutProjection(
      g_state.volumeWidth, g_state.volumeHeight, g_state.volumeDepth,
      spacingX, spacingY, spacingZ,
      series.rowDirection, series.columnDirection, series.normalDirection,
      g_state.mipYaw, g_state.mipPitch, g_state.mipZoom, outW, outH);
  op.polygon = std::move(poly);
  op.keepInside = g_vol3d.lassoKeepInside;
  g_vol3d.cutMask.pushCut(std::move(op));

  g_vol3d.status = (g_vol3d.lassoKeepInside ? L"Оставлено внутри · шагов: " : L"Вырезано внутри · шагов: ") +
                   std::to_wstring(g_vol3d.cutMask.undoDepth());
  vol3dInvalidateAfterCutMaskChange();
}

bool vol3dPanelHit(int x, int y) {
  return g_vol3d.visible && x >= g_vol3d.bounds.left && x < g_vol3d.bounds.right &&
         y >= g_vol3d.bounds.top && y < g_vol3d.bounds.bottom;
}

int vol3dChromeHitId(int x, int y) {
  if (!vol3dPanelHit(x, y)) return -1;
  auto inside = [](const RECT& r, int x, int y) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  };
  if (inside(g_vol3d.modePetRect, x, y)) return 1;
  if (inside(g_vol3d.modeMipRect, x, y)) return 2;
  if (inside(g_vol3d.modeVrRect, x, y)) return 3;
  if (inside(g_vol3d.modeCinRect, x, y)) return 15;
  if (inside(g_vol3d.presetRect, x, y)) return 4;
  if (inside(g_vol3d.rotateRect, x, y)) return 11;
  if (inside(g_vol3d.frontRect, x, y)) return 5;
  if (inside(g_vol3d.sideRect, x, y)) return 6;
  if (inside(g_vol3d.topRect, x, y)) return 7;
  if (inside(g_vol3d.spinRect, x, y)) return 8;
  if (inside(g_vol3d.clipRect, x, y)) return 9;
  if (inside(g_vol3d.scissorRect, x, y)) return 12;
  if (inside(g_vol3d.cutUndoRect, x, y)) return 13;
  if (inside(g_vol3d.cutRedoRect, x, y)) return 18;
  if (inside(g_vol3d.cutResetRect, x, y)) return 14;
  if (inside(g_vol3d.ctTableRect, x, y)) return 19;
  if (inside(g_vol3d.ctBoneRect, x, y)) return 20;
  if (inside(g_vol3d.skullStripRect, x, y)) return 16;
  if (inside(g_vol3d.resetRect, x, y)) return 10;
  if (g_vol3d.mode == 3 && inside(g_vol3d.qualityRect, x, y)) return 17;
  return -1;
}

// ПКМ по кнопке качества Cinematic: меню «Качество Cinematic» с тремя уровнями.
void showCinematicQualityMenu() {
  if (!g_state.window) return;
  loadCinematicQuality();
  HMENU menu = CreatePopupMenu();
  if (!menu) return;
  AppendMenuW(menu, MF_STRING, 0, L"Качество Cinematic");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  const wchar_t* labels[3] = {L"Низкое", L"Среднее", L"Высокое"};
  for (int i = 0; i < 3; ++i) {
    AppendMenuW(menu, MF_STRING | (g_vol3d.cinematicQuality == i ? MF_CHECKED : 0),
                4100 + static_cast<UINT>(i), labels[i]);
  }
  POINT point{0, 0};
  GetCursorPos(&point);
  SetForegroundWindow(g_state.window);
  const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, point.x, point.y, 0,
                                     g_state.window, nullptr);
  DestroyMenu(menu);
  if (command >= 4100 && command <= 4102) setCinematicQuality(command - 4100);
}

bool handleVol3dPanelClick(int x, int y) {
  const int id = vol3dChromeHitId(x, y);
  if (id < 0) return false;
  g_vol3d.chromePress = -1;
  switch (id) {
    case 1:
      g_vol3d.mode = 2;
      vol3dApplyPetInvertWindow(g_vol3d.petPreset);
      g_vol3d.status = L"ПЭТ MIP (инверсия)";
      break;
    case 2:
      g_vol3d.mode = 0;
      g_vol3d.status = L"MIP";
      break;
    case 3:
      g_vol3d.mode = 1;
      g_vol3d.status = L"3D VR";
      break;
    case 15:
      g_vol3d.mode = 3;
      g_vol3d.cinematicSpp = 0;
      g_vol3d.cinematicStateHash = 0;
      g_vol3d.status = L"Cinematic (трассировка путей)";
      break;
    case 4:
      if (g_vol3d.mode == 1 || g_vol3d.mode == 3) {
        g_vol3d.vrPreset = (g_vol3d.vrPreset + 1) % 6;
        g_vol3d.cinematicSpp = 0;
        if (g_state.series.modality == "CT") {
          const auto def = pet::vrPresetDefaultWindow(g_vol3d.vrPreset);
          g_state.windowWidth = static_cast<float>(def.width);
          g_state.windowLevel = static_cast<float>(def.level);
        } else if (g_vol3d.vrPreset == 5) {
          vol3dApplyMrBrainWindow();
          vol3dApplyMrSkullStrip(true);
        }
      }
      else if (g_vol3d.mode == 0) g_vol3d.mipMap = (g_vol3d.mipMap + 1) % 3;
      else {
        g_vol3d.petPreset = (g_vol3d.petPreset + 1) % 3;
        vol3dApplyPetInvertWindow(g_vol3d.petPreset);
        g_vol3d.status = g_vol3d.petPreset == 1 ? L"ПЭТ инверсия: контраст"
                         : (g_vol3d.petPreset == 2 ? L"ПЭТ инверсия: мягкий" : L"ПЭТ инверсия: стандарт");
      }
      break;
    case 11:
      g_tool = kToolNone;
      g_vol3d.scissorActive = false;
      g_vol3d.lassoActive = false;
      g_vol3d.lassoScreenPts.clear();
      g_vol3d.status = L"Режим вращения 3D (R)";
      break;
    case 12:
      g_vol3d.scissorActive = !g_vol3d.scissorActive;
      g_vol3d.lassoActive = false;
      g_vol3d.lassoScreenPts.clear();
      g_vol3d.status = g_vol3d.scissorActive
                           ? L"3D-ножницы: ЛКМ — отрезать, ПКМ/Shift — оставить внутри"
                           : L"Режим вращения 3D (R)";
      break;
    case 13:
      vol3dUndoCut();
      return true;
    case 18:
      vol3dRedoCut();
      return true;
    case 14:
      vol3dClearCuts();
      return true;
    case 19:
      vol3dApplyCtTableRemoval();
      return true;
    case 20:
      vol3dApplyCtBoneRemoval();
      return true;
    case 16: {
      const bool next = !g_vol3d.cutMask.baseMaskActive;
      if (vol3dApplyMrSkullStrip(next)) {
        g_vol3d.status = next ? L"Череп убран (МРТ)" : L"Череп показан";
      }
      return true;
    }
    case 5:
      g_state.mipYaw = 0.0;
      g_state.mipPitch = 0.0;
      break;
    case 6:
      g_state.mipYaw = 90.0;
      g_state.mipPitch = 0.0;
      break;
    case 7:
      g_state.mipYaw = 0.0;
      g_state.mipPitch = 90.0;
      break;
    case 8:
      g_vol3d.autoSpin = !g_vol3d.autoSpin;
      if (!g_vol3d.autoSpin) g_vol3d.interacting = false;
      break;
    case 9:
      g_vol3d.clipEnabled = !g_vol3d.clipEnabled;
      if (g_vol3d.clipEnabled) {
        // Default clip: shave table / outer 8%.
        g_vol3d.clipMin[0] = g_vol3d.clipMin[1] = 0.08f;
        g_vol3d.clipMin[2] = 0.0f;
        g_vol3d.clipMax[0] = g_vol3d.clipMax[1] = 0.92f;
        g_vol3d.clipMax[2] = 1.0f;
        g_vol3d.status = L"Обрезка: края 8%";
      } else {
        g_vol3d.clipMin[0] = g_vol3d.clipMin[1] = g_vol3d.clipMin[2] = 0.f;
        g_vol3d.clipMax[0] = g_vol3d.clipMax[1] = g_vol3d.clipMax[2] = 1.f;
        g_vol3d.status = L"Обрезка выкл";
      }
      break;
    case 10:
      vol3dApplySmartDefaults();
      break;
    case 17:
      loadCinematicQuality();
      setCinematicQuality((std::clamp(g_vol3d.cinematicQuality, 0, 2) + 1) % 3);
      break;
    default:
      break;
  }
  vol3dSyncProjectionState();
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}
