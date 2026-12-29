#!/usr/bin/env bash
set -euo pipefail

# Runs Tales of Zestiria completely invisibly inside headless gamescope
# with audio disabled, so the desktop, its input and its sound are not touched.
#
# Usage: run_test.sh [script.txt]
#   GAME_DIR, PROTON, COMPAT_DATA, STEAM_CLIENT   override the install paths
#   PRELUDE  script commands to run before the script itself, e.g. PRELUDE=$'fps 60\ncutscenefps 0'
#   SCREEN   size of the headless display (default 3440x1440)
#   REFRESH  refresh rate of the headless display in Hz (default 175)
#   FRESH_INI  set to 1 to run without tz_patch.ini, as after a new install
#   GAME_RES   start with this resolution in the game's settings, e.g. 2560x1440
#   TIMEOUT  seconds before the game is killed (default 75)
#   EXPECT   newline-separated grep -E patterns that must appear in tz_patch.log
#   SAVE     a save file to play from (see tools/mint_save.py): during the run every slot of the load
#            list reads as this save. The save folder itself is not touched.
# Copies the log to test_shots/tz_patch.log. Exits non-zero if the patch did not
# finish initializing, the script did not reach its end (a hang, a crash or the
# timeout) or an expected pattern is missing.

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT_FILE="$(realpath "${1:-$REPO_DIR/test_smoke.txt}")"
OUT_DIR="$REPO_DIR/test_shots"
STEAM_CLIENT="${STEAM_CLIENT:-$HOME/.local/share/Steam}"
GAME_DIR="${GAME_DIR:-$HOME/.local/share/Steam/steamapps/common/Tales of Zestiria}"
PROTON="${PROTON:-$HOME/.local/share/Steam/steamapps/common/Proton - Experimental/proton}"
COMPAT_DATA="${COMPAT_DATA:-$HOME/.local/share/Steam/steamapps/compatdata/351970}"
GAME_LOG="$GAME_DIR/tz_patch.log"
XDG_DIR="/tmp/tz_test_xdg"
SCREEN="${SCREEN:-3440x1440}"

if [[ ! -f "$SCRIPT_FILE" ]]; then
    echo "run_test: no such script: $SCRIPT_FILE" >&2
    exit 2
fi

# Only one instance can run, and a run replaces the log: leave a game someone is playing alone
if pgrep -f 'Tales of Zestiria\.exe' > /dev/null; then
    echo "run_test: the game is already running, not starting another" >&2
    exit 3
fi

mkdir -p "$OUT_DIR" "$XDG_DIR"
chmod 700 "$XDG_DIR"
rm -f "${OUT_DIR:?}"/*.bmp "${OUT_DIR:?}"/*.png "${OUT_DIR:?}"/*.lua "${OUT_DIR:?}"/*.luac "${OUT_DIR:?}"/*.after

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
if [[ -n "${SAVE:-}" ]]; then
    if [[ ! -f "$SAVE" ]]; then
        echo "run_test: no such save: $SAVE" >&2
        exit 2
    fi
    SAVE_FILE="$(realpath "$SAVE")"
    export TZ_AUTOTEST_SAVE="Z:${SAVE_FILE//\//\\}"
fi
export SDL_AUDIODRIVER=dummy

START_MARK="$(mktemp)"

# A run may change the game's settings and tz_patch.ini; put the user's back whatever a script did
GAME_CFG="$COMPAT_DATA/pfx/drive_c/users/steamuser/AppData/Local/BANDAI NAMCO Games/Tales of Zestiria/TOZ.cfg"
PATCH_INI="$GAME_DIR/tz_patch.ini"
BACKUP_DIR="$(mktemp -d)"
# Saves: a script that goes astray in the menus must not leave anything behind
mapfile -t SAVE_DIRS < <(find "$STEAM_CLIENT/userdata" -maxdepth 3 -type d -path '*/351970/remote' 2>/dev/null)
restore_saves() {
    local i dir f
    for i in "${!SAVE_DIRS[@]}"; do
        dir="${SAVE_DIRS[$i]}"
        for f in "$dir"/*; do
            if [[ -f "$f" && ! -e "$BACKUP_DIR/saves$i/$(basename "$f")" ]]; then
                mv "$f" "$OUT_DIR/$(basename "$f").after"
                echo "run_test: WARNING: the run created a save, moved to test_shots/$(basename "$f").after. Steam Cloud may bring it back: delete it in the game" >&2
            fi
        done
        for f in "$BACKUP_DIR/saves$i"/*; do
            if [[ -f "$f" ]] && ! cmp -s "$f" "$dir/$(basename "$f")"; then
                cp -p "$f" "$dir/"
                echo "run_test: WARNING: the run changed $(basename "$f"), put back" >&2
            fi
        done
    done
}
for i in "${!SAVE_DIRS[@]}"; do
    cp -rp "${SAVE_DIRS[$i]}" "$BACKUP_DIR/saves$i"
done
restore_settings() {
    local f saved
    for f in "$GAME_CFG" "$PATCH_INI"; do
        saved="$BACKUP_DIR/$(basename "$f")"
        [[ -s "$saved" ]] || continue
        if ! cmp -s "$saved" "$f"; then
            cp "$f" "$OUT_DIR/$(basename "$f").after"
            cp "$saved" "$f"
            echo "run_test: restored $(basename "$f") (the run had changed it, see test_shots/$(basename "$f").after)"
        fi
    done
    restore_saves
    rm -rf "${BACKUP_DIR:?}"
}
for f in "$GAME_CFG" "$PATCH_INI"; do
    [[ -f "$f" ]] && cp "$f" "$BACKUP_DIR/"
done
trap restore_settings EXIT
if [[ "${FRESH_INI:-0}" == 1 && -s "$BACKUP_DIR/tz_patch.ini" ]]; then
    rm -f "${PATCH_INI:?}"
fi
if [[ -n "${GAME_RES:-}" && -s "$BACKUP_DIR/TOZ.cfg" ]]; then
    sed -i "s/^resolution_X=[0-9]*/resolution_X=${GAME_RES%x*}/; s/^resolution_Y=[0-9]*/resolution_Y=${GAME_RES#*x}/" "$GAME_CFG"
fi

cd "$GAME_DIR"
timeout --kill-after=10 "${TIMEOUT:-75}" env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR="$XDG_DIR" \
    gamescope --backend headless -W "${SCREEN%x*}" -H "${SCREEN#*x}" -w "${SCREEN%x*}" -h "${SCREEN#*x}" -r "${REFRESH:-175}" -- \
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
autotest: script complete
${EXPECT:-}"

[[ $status -eq 0 ]] && echo "run_test: PASS"
exit "$status"
