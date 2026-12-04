#!/bin/sh
# SPDX-License-Identifier: MIT
# Build/install the standalone TDAW://RANDOM desktop app.  No server.
set -eu

SRC=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
APP="${TDAW_DECK_HOME:-$HOME/.local/share/tdaw-deck}"
VENV="$APP/venv"
BIN="$APP/bin/tdaw-deck"

mkdir -p "$APP/app" "$APP/bin" "$HOME/.local/share/applications" \
         "$HOME/.local/share/icons/hicolor/256x256/apps" "$HOME/.local/share/dbus-1/services"

# 1. QtWebEngine runtime in an isolated venv.
if [ ! -x "$VENV/bin/python" ]; then
  command -v uv >/dev/null 2>&1 || {
    echo "install-deck: uv is required to create the runtime (https://docs.astral.sh/uv/)" >&2
    exit 1
  }
  uv venv --python /usr/bin/python3 "$VENV"
  uv pip install --python "$VENV/bin/python" PyQt6 PyQt6-WebEngine numpy
fi

# 2. Runtime files (including the optional native DSP kernels).
if [ -f "$SRC/dsp_kernel.c" ] && command -v cc >/dev/null 2>&1; then
  "$SRC/build-dsp.sh" >/dev/null 2>&1 || true
fi
rm -rf "$APP/app/gui"
cp "$SRC/tdaw_deck.py" "$APP/app/tdaw_deck.py"
cp "$SRC/tdaw-random" "$APP/app/tdaw-random"
if [ -f "$SRC/dsp_kernel.so" ]; then
  cp "$SRC/dsp_kernel.so" "$APP/app/dsp_kernel.so"
fi
cp -a "$SRC/gui" "$APP/app/gui"
chmod 755 "$APP/app/tdaw-random"
rm -rf "$APP/app/__pycache__" "$APP/app/gui/__pycache__"

# 3. Launcher.
cat > "$BIN" <<'LAUNCH'
#!/bin/sh
# TDAW://RANDOM — standalone desktop deck (no server, no browser tab).
set -eu
APP=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-xcb}"
export QTWEBENGINE_CHROMIUM_FLAGS="${QTWEBENGINE_CHROMIUM_FLAGS:---no-sandbox --disable-gpu --disable-dev-shm-usage --user-data-dir=$HOME/.cache/tdaw-deck-qtweb3}"
export TDAW_DECK_DISABLE_SANDBOX=1
exec "$APP/venv/bin/python" "$APP/app/tdaw_deck.py" --no-dbus "$@"
LAUNCH
chmod 755 "$BIN"

# 4. Menu entry, icon, D-Bus activation.
cp "$SRC/gui/icon.png" "$HOME/.local/share/icons/hicolor/256x256/apps/tdaw-deck.png"
cat > "$HOME/.local/share/applications/tdaw-deck.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Version=1.0
Name=TDAW://RANDOM
GenericName=Cyber Song Foundry
Comment=Generate random tinydaw songs and play .tdaw projects
Exec=$BIN --windowed
Icon=tdaw-deck
Terminal=false
Categories=AudioVideo;Audio;Music;
Keywords=music;generator;tdaw;player;synth;
StartupWMClass=tdaw-deck
DESKTOP
chmod 644 "$HOME/.local/share/applications/tdaw-deck.desktop"
rm -f "$HOME/.local/share/dbus-1/services/org.tinydaw.RandomDeck.service"

if command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database "$HOME/.local/share/applications" 2>/dev/null || true
fi

echo "Installed TDAW://RANDOM"
echo "  app:      $APP"
echo "  launcher: $BIN"
echo "  menu:     TDAW://RANDOM (Audio & Music)"
echo "  runtime:  $VENV"
