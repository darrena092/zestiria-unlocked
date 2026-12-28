# Tales of Zestiria Unified Patch (FPS + Ultrawide + Enhancements)

A clean, from-scratch C11 `xinput1_3.dll` patch for *Tales of Zestiria* PC (Windows & Linux/Proton).

## Features

- **Faithful 30 FPS Default + 60 FPS & High-Refresh (175 Hz+) Engine**
  - Defaults to `30 FPS` (`FPSMode = 0`) for stock-faithful behavior.
  - Supports **30 FPS**, **60 FPS** (no slow-motion on drops), and **Variable / Native Refresh Rate** (auto-detects your monitor refresh, e.g., 175 Hz).
  - Unlocks both hardcoded `/ 60` software frame limiters (`0x00990f40` & `0x00992f30`) with a low-jitter QPC + `Sleep(1)` + spin limiter.
  - Preserves the game's live **time-scale stack** (`0x0213e95c`) so battle hitstop, slow-motion, and pause work properly.
  - Fixes Bullet Physics `fixedTimeStep` (`0x00d562d8`) without mutating the shared `1.0 / 60.0` `.rdata` constant.
  - **Native In-Line Graphics Settings Option:** Injects the restored **Framerate** selector (`30 FPS` / `60 FPS` / `Variable (175 Hz)`) directly into the game's actual Graphics Settings menu (via Lua `f_parser` hook on `MenuGraphicsSettingsCommon`) wired to `CONFIG_PROFILE_PARAMETER_ID_FRAMES_PER_SECOND` (`GetConfigProfileInt`/`SetConfigProfileInt`).
  - **>60 FPS Logic & Animation Scaling:** Converts all 96 x87 integer-timestep reads (`0x0217b468`) in-place to continuous float delta, patches the 5 `idiv` velocity calculations with an SSE2 scaler, drives integer tick counters (playtime clock, event timers, camera lerp) via a 60 Hz Bresenham accumulator, fixes Scaleform menu/feather animation speed (`0x0061b552`), and fixes `CCharacterController` hardcoded `1/30` dt steps (`0x006ae0d0` & `0x006ea2a5`).
  - Automatically drops back to **30 FPS** during in-engine cutscenes (configurable).
- **Ultrawide (`3440×1440` and any 21:9/32:9) + Auto-16:9 Cutscenes**
  - Auto-detects native desktop resolution (`Width = 0`, `Height = 0`) and uses native SDL borderless desktop fullscreen.
  - True **Hor+ 3D projection** (`MatrixPerspectiveFov` at `0x00959190`) with optional `FOVMultiplier`.
  - **Unstretched HUD & Top-Left Minimap:** Expands virtual UI bounds (`SCREEN_WIDTH`/`SAFE_SCREEN_*`), keeps 2D `MatrixOrtho` (`0x00959260`) at 1:1 pixel aspect, hooks `RenderNaviMap` (`0x00671060`) to anchor the field minimap cleanly to the 21:9 top-left corner (while keeping the full-screen area map centered), and fixes `TO12::CCrossFade` (`0x0063d78f`) so area transitions fill the entire ultrawide screen with zero side artifacts.
  - **Native 21:9 Overlays & Auto-16:9 Pillarboxing:** Transparent overlays over the live 3D world scale natively across full 21:9 (In-Game Pause dimmer via `0x00e61bf4`, `TO12::Fade` via `0x0213cb6c`, Pause Map Legend aligned under the 21:9 minimap via `0x00676d79`, and full-width 1:1 Area Map via `0x006711fd` + `CAreaMapTask` gradients). Full-screen 16:9 takeover screens/menus (`MenuPillarbox = 1`: Boot/Language Select, Title Screen, Graphics/Load/Save/Camp/Battle Menus, and Controls diagram), in-engine cutscenes (`CutscenePillarbox = 1`), and Bink movies (`MoviePillarbox = 1`) cleanly black out the outer side strips in `IDirect3DDevice9::EndScene`—without touching Proton/DXVK's `d3d9.dll`.
- **Visual & QoL Enhancements**
  - Shadow map resolution scaling (`ShadowScale = 2` → 1024/2048/4096)
  - Extended draw distance & far-clip plane (`DrawDistanceMultiplier = 2.0`)
  - Forced 16× Anisotropic Filtering on D3D9 samplers
  - Mouse cursor auto-hide on idle
  - Startup `TOZSplash.bmp` popup skip
- **Runtime Hotkeys** (`EnableHotkeys = 1`)
  - `F9`: Cycle FPS mode (`30` → `60` → `Variable / Native Hz`) and save to `tz_patch.ini`
  - `F10`: Toggle HUD mode (`span` ↔ `centered`)
  - `F11`: Toggle automatic 16:9 cutscene pillarboxing

## Building

Requires `i686-w64-mingw32-gcc` (`mingw-w64-gcc` on Arch Linux):

```bash
make
```

## Installing

1. Copy `xinput1_3.dll` into your *Tales of Zestiria* root directory (next to `Tales of Zestiria.exe`).
2. **Linux / Steam Deck (Proton):** Set Steam Launch Options to:
   ```
   WINEDLLOVERRIDES="xinput1_3=n,b" %command%
   ```
3. Launch once to generate `tz_patch.ini` and `tz_patch.log` next to `xinput1_3.dll`.

## Silent Headless Testing (Linux / Proton)

An automated headless test harness (`autotest.c` + `run_test.sh`) is built in and stays **100% dormant** during normal play (only activates when `TZ_AUTOTEST_SCRIPT` is set).

It runs the game invisibly inside `gamescope --backend headless` with an isolated `XDG_RUNTIME_DIR`, ALSA null audio sink, in-process synthetic SDL2/XInput inputs, and GPU backbuffer screenshots—never stealing focus, audio, or display output:

```bash
./run_test.sh test_verify_all.txt
```
