#!/usr/bin/env bash
set -euo pipefail

# Runs Tales of Zestiria completely invisibly inside headless gamescope
# with audio disabled so the user's desktop, monitor, input, and YouTube
# audio are 100% untouched!
#
# Usage: run_test.sh [script.txt]
#   GAME_DIR, PROTON, COMPAT_DATA, STEAM_CLIENT   override the install paths
#   PRELUDE  script commands to run before the script itself, e.g. PRELUDE=$'fps 1\ncutscenefps 0'
#   TIMEOUT  seconds before the game is killed (default 75)
#   EXPECT   newline-separated grep -E patterns that must appear in tz_patch.log
# Copies the log to test_shots/tz_patch.log. Exits non-zero if the patch did not
# finish initializing or an expected pattern is missing.

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT_FILE="$(realpath "${1:-$REPO_DIR/test_smoke.txt}")"
OUT_DIR="$REPO_DIR/test_shots"
STEAM_CLIENT="${STEAM_CLIENT:-$HOME/.local/share/Steam}"
GAME_DIR="${GAME_DIR:-$HOME/.local/share/Steam/steamapps/common/Tales of Zestiria}"
PROTON="${PROTON:-$HOME/.local/share/Steam/steamapps/common/Proton - Experimental/proton}"
COMPAT_DATA="${COMPAT_DATA:-$HOME/.local/share/Steam/steamapps/compatdata/351970}"
GAME_LOG="$GAME_DIR/tz_patch.log"
XDG_DIR="/tmp/tz_test_xdg"

if [[ ! -f "$SCRIPT_FILE" ]]; then
    echo "run_test: no such script: $SCRIPT_FILE" >&2
    exit 2
fi

mkdir -p "$OUT_DIR" "$XDG_DIR"
chmod 700 "$XDG_DIR"
rm -f "${OUT_DIR:?}"/*.bmp "${OUT_DIR:?}"/*.png "${OUT_DIR:?}"/*.lua "${OUT_DIR:?}"/*.luac

if [[ -n "${PRELUDE:-}" ]]; then
    { printf '%s\n' "$PRELUDE"; cat "$SCRIPT_FILE"; } > "$OUT_DIR/script_with_prelude.txt"
    SCRIPT_FILE="$OUT_DIR/script_with_prelude.txt"
fi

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

START_MARK="$(mktemp)"

# The game saves its settings on some screens; put the user's back whatever a script did
GAME_CFG="$COMPAT_DATA/pfx/drive_c/users/steamuser/AppData/Local/BANDAI NAMCO Games/Tales of Zestiria/TOZ.cfg"
CFG_BACKUP="$(mktemp)"
restore_cfg() {
    if [[ -s "$CFG_BACKUP" ]] && ! cmp -s "$CFG_BACKUP" "$GAME_CFG"; then
        cp "$CFG_BACKUP" "$GAME_CFG"
        echo "run_test: restored TOZ.cfg (the game had changed it)"
    fi
    rm -f "${CFG_BACKUP:?}"
}
if [[ -f "$GAME_CFG" ]]; then
    cp "$GAME_CFG" "$CFG_BACKUP"
fi
trap restore_cfg EXIT

cd "$GAME_DIR"
timeout --kill-after=10 "${TIMEOUT:-75}" env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR="$XDG_DIR" \
    gamescope --backend headless -W 3440 -H 1440 -w 3440 -h 1440 -r 175 -- \
    "$PROTON" run "$GAME_DIR/Tales of Zestiria.exe" || true

# --- Check the log (it must be from this run, not a stale one) ---
log_is_new=0
[[ -f "$GAME_LOG" && "$GAME_LOG" -nt "$START_MARK" ]] && log_is_new=1
rm -f "${START_MARK:?}"
if [[ $log_is_new -eq 0 ]]; then
    echo "run_test: FAIL: this run wrote no $GAME_LOG (DLL not loaded?)" >&2
    exit 1
fi
cp "$GAME_LOG" "$OUT_DIR/tz_patch.log"

status=0
while IFS= read -r pattern; do
    [[ -z "$pattern" ]] && continue
    if ! grep -qE -- "$pattern" "$GAME_LOG"; then
        echo "run_test: FAIL: missing pattern: $pattern" >&2
        status=1
    fi
done <<< "=== Initialization complete ===
${EXPECT:-}"

[[ $status -eq 0 ]] && echo "run_test: PASS"
exit "$status"
