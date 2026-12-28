#!/usr/bin/env bash
set -euo pipefail

# Runs Tales of Zestiria completely invisibly inside headless gamescope
# with audio disabled so the user's desktop, monitor, input, and YouTube
# audio are 100% untouched!

SCRIPT_FILE="${1:-./test_smoke.txt}"
OUT_DIR="./test_shots"
GAME_DIR="$HOME/.local/share/Steam/steamapps/common/Tales of Zestiria"
PROTON="$HOME/.local/share/Steam/steamapps/common/Proton - Experimental/proton"
COMPAT_DATA="$HOME/.local/share/Steam/steamapps/compatdata/351970"
STEAM_CLIENT="$HOME/.local/share/Steam"
XDG_DIR="/tmp/tz_test_xdg"

mkdir -p "$OUT_DIR" "$XDG_DIR"
chmod 700 "$XDG_DIR"
rm -f "$OUT_DIR"/*.bmp "$OUT_DIR"/*.png "$OUT_DIR"/*.lua "$OUT_DIR"/*.luac

# Convert Linux paths to Wine Z:\ paths
WIN_SCRIPT="Z:${SCRIPT_FILE//\//\\}"
WIN_OUTDIR="Z:${OUT_DIR//\//\\}"

export STEAM_COMPAT_DATA_PATH="$COMPAT_DATA"
export STEAM_COMPAT_CLIENT_INSTALL_PATH="$STEAM_CLIENT"
export SteamAppId=351970
export SteamGameId=351970
# Create a strictly silent ALSA null-sink config (zero hardware/PipeWire access, zero sound)
NULL_ALSA="/tmp/tz_null_alsa.conf"
cat > "$NULL_ALSA" << 'EOF'
pcm.!default {
    type null
    hint {
        show on
        description "Silent Null Output"
    }
}
ctl.!default {
    type null
}
EOF

# Load our xinput1_3.dll, disable PulseAudio, and route ALSA to our null sink so ZERO sound leaks!
export WINEDLLOVERRIDES="xinput1_3=n,b;winepulse.drv=d"
export ALSA_CONFIG_PATH="$NULL_ALSA"
export TZ_AUTOTEST_SCRIPT="$WIN_SCRIPT"
export TZ_AUTOTEST_DIR="$WIN_OUTDIR"
export SDL_AUDIODRIVER=dummy

cd "$GAME_DIR"
timeout 75 env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR="$XDG_DIR" \
    gamescope --backend headless -W 3440 -H 1440 -w 3440 -h 1440 -r 175 -- \
    "$PROTON" run "$GAME_DIR/Tales of Zestiria.exe" || true
