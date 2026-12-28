#!/usr/bin/env python3
"""Собирает native/src/panel_icons.hpp из SVG-иконок Lucide (ISC).

    uv run --with cairosvg --with pillow python3 tools/make_panel_icons.py

Порядок файлов совпадает с enum Action в native/src/main.cpp. Иконки
растризуются в 24×24 маски прозрачности: цвет задаётся в вьюере при рисовании,
поэтому активная/наведённая кнопка не требует второго набора картинок.
"""

import pathlib

import cairosvg
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
ICONS = ROOT / "third_party" / "lucide" / "icons"
OUT = ROOT / "native" / "src" / "panel_icons.hpp"
SIZE = 24

# kActionStack, Axial, Coronal, Sagittal, Mip, Vr, Fusion, Map, AutoWindow,
# Open, Layout, Ruler, Roi, Voi, Clear, Threshold, Series,
# Pan, Zoom, Cursor3d, Pacs, Tools, Sync,
# Export, Analyze, Invert, NewWindow, Area, Angle, Arrow, Pencil, About.
# Порядок — ровно enum PanelAction в native/src/main.cpp.
FILES = [
    "layers", "circle", "rectangle-horizontal", "rectangle-vertical",
    "chart-column", "box", "blend", "palette", "sun-medium", "folder-open",
    "layout-grid", "ruler", "circle-dashed", "circle-dot", "eraser", "scan-line", "list",
    "move", "zoom-in", "axis-3d", "network", "puzzle", "link",
    "share", "git-compare-arrows", "contrast", "copy-plus",
    "lasso-select", "angle", "move-up-right", "pencil", "info",
]


def mask(name):
    svg = (ICONS / (name + ".svg")).read_bytes()
    png = cairosvg.svg2png(bytestring=svg, output_width=SIZE, output_height=SIZE)
    import io
    image = Image.open(io.BytesIO(png)).convert("RGBA")
    return list(image.getchannel("A").tobytes())


def main():
    lines = [
        "#pragma once",
        "// Сгенерировано tools/make_panel_icons.py из third_party/lucide/icons.",
        "// Lucide Icons, ISC License: текст лицензии в third_party/lucide/LICENSE.",
        "// Порядок масок совпадает с enum Action; цвет задаётся при рисовании в GDI.",
        "#include <cstdint>",
        "",
        f"constexpr int kPanelIconSize = {SIZE};",
        f"constexpr int kPanelIconCount = {len(FILES)};",
        "inline constexpr std::uint8_t kPanelIconMasks[kPanelIconCount]"
        "[kPanelIconSize * kPanelIconSize] = {",
    ]
    for name in FILES:
        values = mask(name)
        assert len(values) == SIZE * SIZE, name
        lines.append(f"  {{  // {name}")
        for row in range(SIZE):
            chunk = values[row * SIZE:(row + 1) * SIZE]
            lines.append("    " + "".join(f"0x{v:02x}," for v in chunk))
        lines.append("  },")
    lines += ["};", ""]
    OUT.write_text("\n".join(lines), encoding="utf-8")
    print(f"wrote {OUT} ({OUT.stat().st_size} bytes, {len(FILES)} icons)")


if __name__ == "__main__":
    main()
