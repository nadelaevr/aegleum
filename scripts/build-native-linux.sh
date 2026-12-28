#!/usr/bin/env bash
# Native Linux build of the shared PET/CT viewer (GTK 3 + OpenGL 4.3 compute).
#
#   ./scripts/build-native-linux.sh [output_binary] [--with-modules | --without-modules]
#
# По умолчанию — базовая сборка без встроенных модулей (чистый просмотрщик).
# --with-modules (или AEGLEUM_BUNDLE_MODULES=1) — персональная сборка
# с известными встроенными модулями, как раньше.
#
# Needs pkg-config, libgtk-3-dev and libepoxy-dev. The same sources build the
# Windows viewer; only the window and GPU backends differ.
set -euo pipefail

BUNDLE="${AEGLEUM_BUNDLE_MODULES:-0}"
OUT=""
for arg in "$@"; do
  case "$arg" in
    --with-modules) BUNDLE=1 ;;
    --without-modules) BUNDLE=0 ;;
    -*) echo "неизвестный параметр: $arg" >&2; exit 2 ;;
    *) OUT="$arg" ;;
  esac
done
OUT="${OUT:-dist/pet-viewer-linux}"
case "$BUNDLE" in
  1|ON|on|On|TRUE|true) BUNDLE=ON ;;
  *) BUNDLE=OFF ;;
esac
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
BUILD_DIR="${BUILD_DIR:-build-linux}"

cmake -S . -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release -DAEGLEUM_BUNDLE_MODULES="$BUNDLE"
cmake --build "$BUILD_DIR" --target pet-viewer-linux -j "$JOBS"
mkdir -p "$(dirname "$OUT")"
cp "$BUILD_DIR/pet-viewer-linux" "$OUT"
echo "Built native Linux pet-viewer: $OUT ($(du -h "$OUT" | cut -f1)), встроенные модули: $BUNDLE"
