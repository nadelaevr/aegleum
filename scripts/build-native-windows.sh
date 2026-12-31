#!/usr/bin/env bash
# Кросс-сборка нативного вьюера под Windows (x64) через Zig.
#
#   ./scripts/build-native-windows.sh [выходной exe] [--with-modules | --without-modules]
#
# По умолчанию — базовая сборка без встроенных модулей (чистый просмотрщик).
# --with-modules (или AEGLEUM_BUNDLE_MODULES=1) — персональная сборка
# с известными встроенными модулями, как раньше.
#
# Zig умеет и компилятор, и линковщик с MSVC-совместимой рантаймой, поэтому
# для сборки не нужны ни Visual Studio, ни MSYS2.
#
# Каждый файл собирается отдельным процессом: один общий вызов компилятора
# на десяток крупных единиц трансляции требует больше памяти, чем есть на
# машине (5 ГБ), и падал с abort на main.cpp. main.cpp к тому же собирается
# с -Os — -O1/-O2 валит zig на этом объёме кода (сотни мегабайт
# пикового RSS), а -O0 даёт заметно больший и более медленный код.
set -euo pipefail

ZIG="${ZIG:-zig}"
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
OUT="${OUT:-pet-viewer-native.exe}"
case "$BUNDLE" in
  1|ON|on|On|TRUE|true) BUNDLE=1 ;;
  *) BUNDLE=0 ;;
esac
MAIN_OPT="${MAIN_OPT:--Os}"

mapfile -t CHARLS < <(ls third_party/charls/src/*.cpp)
mapfile -t CODECS < <(ls core/src/codecs/*.cpp)
mapfile -t CORE < <(ls core/src/*.cpp | grep -v '/codecs/')

OBJ_DIR="$(mktemp -d)"
trap 'rm -rf "$OBJ_DIR"' EXIT

COMMON=(-target x86_64-windows-gnu -std=c++20 -municode
        -DUNICODE -D_UNICODE -DCHARLS_STATIC
        -I core/include -I core/src/codecs
        -I third_party/charls/include -I third_party/charls/src
        -I third_party/openjpeg -DOPJ_STATIC
        -DAEGLEUM_BUNDLE_MODULES="$BUNDLE")

# OpenJPEG — это C: собираем объектами, иначе zig c++ потащит его как C++.
OPENJPEG_OBJECTS=()
for source in third_party/openjpeg/*.c; do
  object="$OBJ_DIR/opj_$(basename "${source%.c}").o"
  "$ZIG" cc -target x86_64-windows-gnu -O2 -DOPJ_STATIC -I third_party/openjpeg \
    -c "$source" -o "$object"
  OPENJPEG_OBJECTS+=("$object")
done

OBJECTS=()
compile() {
  local source="$1" opt="$2" name
  name="$(echo "$source" | sed 's|/|_|g; s|\.cpp$||')"
  local object="$OBJ_DIR/$name.o"
  "$ZIG" c++ "${COMMON[@]}" "$opt" -c "$source" -o "$object"
  OBJECTS+=("$object")
}

compile native/src/main.cpp "$MAIN_OPT"
for source in "${CORE[@]}"; do compile "$source" -O2; done
for source in "${CODECS[@]}"; do compile "$source" -O2; done
for source in "${CHARLS[@]}"; do compile "$source" -O2; done

RES_OBJ="$OBJ_DIR/aegleum.res"
"$ZIG" rc /fo "$RES_OBJ" native/src/aegleum.rc

"$ZIG" c++ -target x86_64-windows-gnu -municode \
  "${OBJECTS[@]}" "${OPENJPEG_OBJECTS[@]}" "$RES_OBJ" \
  -o "$OUT" \
  -Wl,--subsystem,windows \
  -ld3d11 -ldxgi -luser32 -lgdi32 -lshell32 -lcomdlg32 -lcomctl32 -lgdiplus -lole32 -lws2_32 -lwinhttp

echo "built $OUT (встроенные модули: $BUNDLE)"
