#!/usr/bin/env bash
# User-local installer for Aegleum on Linux (no root required).
# Installs binary to ~/.local/bin/aegleum, icons to ~/.local/share/icons/hicolor,
# and desktop entry to ~/.local/share/applications/aegleum.desktop.
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="${PREFIX:-$HOME/.local}"
BIN_DIR="$PREFIX/bin"
ICON_ROOT="$PREFIX/share/icons/hicolor"
APP_DIR="$PREFIX/share/applications"

mkdir -p "$BIN_DIR" "$APP_DIR"
install -m 0755 "$DIR/aegleum" "$BIN_DIR/aegleum"

for sz in 32 48 64 128 256 512; do
  src="$DIR/icons/aegleum-${sz}.png"
  if [ -f "$src" ]; then
    mkdir -p "$ICON_ROOT/${sz}x${sz}/apps"
    install -m 0644 "$src" "$ICON_ROOT/${sz}x${sz}/apps/aegleum.png"
  fi
done

sed "s|^Exec=aegleum|Exec=$BIN_DIR/aegleum|" "$DIR/aegleum.desktop" > "$APP_DIR/aegleum.desktop"
chmod 0644 "$APP_DIR/aegleum.desktop"

if command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -f -t "$ICON_ROOT" >/dev/null 2>&1 || true
fi
if command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database "$APP_DIR" >/dev/null 2>&1 || true
fi

echo "Installed Aegleum to $BIN_DIR/aegleum"
echo "Desktop entry: $APP_DIR/aegleum.desktop"
