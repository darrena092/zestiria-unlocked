# Contributing to Zestiria Unlocked

Thanks for taking a look. This project is meant to be a community effort to modernise *Tales of Zestiria* on PC. The foundations are in place, and there is plenty left to build on them. Pull requests, bug reports and test results are all welcome.

## Ways to help

- **Play it and report back.** Open an issue with what happened, where in the game, your frame rate, resolution, controller and operating system. Attach `tz_patch.log` from the game folder.
- **Test on setups I don't have:** Windows, Steam Deck, 16:10 and 32:9 displays, Bluetooth controllers.
- **Fix or extend something.** Good places to start:
  - Battles and later cutscenes at high frame rates
  - Native support for more controllers (DualShock 4, Switch Pro), and newer Xbox prompts
  - The settings page in languages other than English
  - Anything in the game that still feels tied to 30 FPS

## Building

You need `make` and the 32-bit MinGW-w64 compiler (`i686-w64-mingw32-gcc`). The game is a 32-bit program, so the DLL must be too.

```
make                 # builds xinput1_3.dll
make install         # copies it next to the game; GAME_DIR="..." if it is not in the default Steam library
make test            # controller parser tests, runs natively
```

The build must stay free of warnings under `-Wall -Wextra`.

## Testing in the game

`run_test.sh` starts the game invisibly under Proton inside headless `gamescope`, plays a script of controller input, takes screenshots and checks the log. It needs Linux, Steam, Proton and your own copy of the game.

```
./run_test.sh test_verify_all.txt
TIMEOUT=130 PRELUDE=$'fps 175\ncutscenefps 0' ./run_test.sh test_cutscene.txt
```

- The options are listed at the top of `run_test.sh`; the script commands are in `autotest.c`.
- Screenshots and the log go to `test_shots/`. A passing run only means the script finished, so look at the screenshots.
- The script backs up your `tz_patch.ini`, the game's config and your saves before a run and restores them afterwards. It refuses to start while the game is already running.
- `tools/find_glitches.py` compares recorded frames, which is how the cutscene camera fix was measured.

If you can't run the in-game tests, say so in the pull request and describe what you did check. That is fine.

## Where things are

| Files | What they do |
|---|---|
| `dllmain.c` | Entry point, checks the game version, starts everything else |
| `fps.c` | Frame limiter, the timing fixes, script timing |
| `cutscene_anim.c`, `character_step.c` | Cutscene camera cuts, fixed-step wall collision |
| `ultrawide.c` | Resolution, field of view, HUD layout, 16:9 bars |
| `xinput_proxy.c`, `sdl_bridge.c`, `pad_scheme.c` | Controller input and automatic controller selection |
| `dualsense.c`, `dualsense_parse.c` | Native DualSense support |
| `glyphs.c`, `prompt_art.c`, `embedded_art.h` | Button prompts |
| `options_menu.c`, `title_menu.c` | The in-game settings page |
| `enhancements.c` | Shadows, draw distance, texture filtering |
| `config.c`, `memory.c`, `common.c` | INI file, patching helpers, logging |
| `autotest.c`, `test_*.txt`, `tests/`, `tools/` | Test harness, test scripts, unit tests, scripts |

## Pull requests

- Keep each pull request to one thing, and say how you tested it.
- The patch works on one version of the game's executable and checks for it at startup. When you add a patch to the game's code, comment the address and what the original code does, and log a line when the patch is applied.
- Never add the game's own files to the repository: no textures, scripts, saves or executables. Screenshots are fine.
- New settings go in `config.c` with a comment in the INI template, and on the settings page if a player would want to change them.
- By contributing you agree that your work is released under the project's licence, GPL-3.0-or-later.

## AI-assisted contributions

I'm not anti-AI. Use whatever tools help you, including AI coding assistants. The bar is the same as for any other change: you understand what it does, you have tested it, and you can answer questions about it in review.
