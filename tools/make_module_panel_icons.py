#!/usr/bin/env python3
"""Собирает native/src/module_panel_icons.hpp из SVG-иконок Lucide (ISC).

    uv run --with cairosvg --with pillow python3 tools/make_module_panel_icons.py

Иконки шапки панели «Модули»: установить из папки, установить из ZIP,
удалить модуль, пустое состояние. Тот же формат масок, что panel_icons.hpp.
"""

import io
import pathlib

import cairosvg
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
ICONS = ROOT / "third_party" / "lucide" / "icons"
OUT = ROOT / "native" / "src" / "module_panel_icons.hpp"
SIZE = 24
FILES = ["folder-plus", "package-plus", "trash-2", "puzzle"]


def main():
    lines = [
        "#pragma once",
        "// Иконки шапки панели «Модули»: маски прозрачности 24×24 из Lucide (ISC),",
        "// third_party/lucide/icons. Цвет задаётся при рисовании, как у panel_icons.hpp.",
        "// Пересобрать: uv run --with cairosvg --with pillow python3 tools/make_module_panel_icons.py",
        "#include <cstdint>",
        "",
        "enum ModulePanelIcon { kModuleIconInstallFolder = 0, kModuleIconInstallZip, kModuleIconUninstall, kModuleIconEmpty, kModuleIconCount };",
        f"constexpr int kModulePanelIconSize = {SIZE};",
        "inline constexpr std::uint8_t kModulePanelIconMasks[kModuleIconCount]"
        "[kModulePanelIconSize * kModulePanelIconSize] = {",
    ]
    for name in FILES:
        png = cairosvg.svg2png(url=str(ICONS / (name + ".svg")), output_width=SIZE, output_height=SIZE)
        values = list(Image.open(io.BytesIO(png)).convert("RGBA").getchannel("A").tobytes())
        assert len(values) == SIZE * SIZE, name
        lines.append(f"  {{  // {name}")
        for y in range(SIZE):
            lines.append("    " + ",".join(f"0x{v:02x}" for v in values[y * SIZE:(y + 1) * SIZE]) + ",")
        lines.append("  },")
    lines.append("};")
    OUT.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"записано: {OUT.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
