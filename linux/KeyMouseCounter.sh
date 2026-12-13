#!/usr/bin/env bash
# ============================================================
# KeyMouse Counter — Linux launcher
# Runs the Windows build (KeyMouseCounter.exe) through Wine.
# A native Linux build is not possible: the app is built on
# Win32-only APIs (low-level hooks, layered windows, GDI+).
#
# Usage:
#   ./KeyMouseCounter.sh            # start the app
#   ./KeyMouseCounter.sh --reset    # wipe the Wine prefix first
#
# Requirements: Wine — https://winehq.org
#   Debian/Ubuntu : sudo apt install wine
#   Fedora        : sudo dnf install wine
#   Arch          : sudo pacman -S wine
# ============================================================
set -u

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXE="$DIR/KeyMouseCounter.exe"
export WINEDEBUG="${WINEDEBUG:--all}" # keep Wine quiet by default

# --- pick a Wine binary --------------------------------------------------
WINE=""
for c in wine64 wine; do
    if command -v "$c" >/dev/null 2>&1; then WINE="$c"; break; fi
done
if [ -z "$WINE" ]; then
    echo "KeyMouse Counter: Wine is not installed."
    echo "  Debian/Ubuntu : sudo apt install wine"
    echo "  Fedora        : sudo dnf install wine"
    echo "  Arch          : sudo pacman -S wine"
    exit 1
fi

# --- the exe must sit next to this script --------------------------------
if [ ! -f "$EXE" ]; then
    echo "KeyMouse Counter: KeyMouseCounter.exe not found next to the launcher."
    echo "Put KeyMouseCounter.sh and KeyMouseCounter.exe in the same folder."
    exit 1
fi

# --- isolated Wine prefix (created once on first run) --------------------
export WINEPREFIX="${WINEPREFIX:-$HOME/.local/share/keymouse-counter/wineprefix}"
if [ "${1:-}" = "--reset" ]; then
    echo "KeyMouse Counter: removing Wine prefix at $WINEPREFIX …"
    rm -rf "$WINEPREFIX"
    shift
fi
if [ ! -d "$WINEPREFIX" ]; then
    echo "KeyMouse Counter: first run — creating Wine prefix (one time) …"
    "$WINE" wineboot --init >/dev/null 2>&1 || true
fi

cd "$DIR"
exec "$WINE" "$EXE" "$@"
