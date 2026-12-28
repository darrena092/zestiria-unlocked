<h1 align="center"><img src="docs/logo.png" alt="Zestiria Unlocked" width="480"></h1>

An all-in-one modernisation of *Tales of Zestiria* on PC.

**The game was built for 30 FPS, and its logic is tied to that frame rate.** Lift the cap on its own and the game speeds up, cutscenes fall apart and the character gets stuck on walls. Zestiria Unlocked fixes the timing underneath, which is why it can run at 120, 144, 240 FPS or uncapped and still play at the right speed.

It also adds ultrawide support, controller handling that works like a modern game with matching Xbox or PlayStation button prompts, and its own settings page in the game's menus.

![Ultrawide gameplay at 3440x1440](docs/screenshots/gameplay-ultrawide.jpg)

<p align="center">
  <img src="docs/screenshots/title-screen.jpg" alt="Zestiria Unlocked on the title screen" width="49%">
  <img src="docs/screenshots/settings-page.jpg" alt="The Zestiria Unlocked settings page" width="49%">
</p>

## Fixed at the source

Most of this patch is timing work. The game counts time in frames, so each of these was changed to follow real time instead:

- **Game logic:** more than a hundred places in the game's code read a frame's length as a whole number of ticks. They now read the real elapsed time.
- **Event scripts:** scripted scenes wait by counting frames. A 1.5 second pause lasted a quarter of a second at 175 FPS; it now lasts 1.5 seconds at any frame rate.
- **Cutscene cameras:** above 30 FPS the camera slid between shots at every cut. Cuts are clean again.
- **Collision:** wall collision broke down as frames got shorter and trapped the character against boundaries. It now runs in fixed steps.
- **Battle and menus:** gauge recovery ran almost three times too fast at 175 FPS, and animation timing sped up with it. Both are corrected to follow real time.
- **Frame pacing:** a frame limiter that holds its target, from 30 FPS to uncapped.

## Quick install

**Windows**

1. Download `xinput1_3.dll` from this project's **Releases** page (on the right side of the GitHub page).
2. In Steam, right-click *Tales of Zestiria*, then **Manage**, then **Browse local files**. A folder opens.
3. Put the file you downloaded in that folder, next to `Tales of Zestiria.exe`.

**Linux and Steam Deck** (on the Deck, switch to Desktop Mode first)

1. Do the three steps above.
2. In Steam, right-click the game, then **Properties**. Under **General**, paste this into **Launch Options**:

   ```
   WINEDLLOVERRIDES="xinput1_3=n,b" %command%
   ```

**Then** start the game and pick **Zestiria Unlocked** on the title screen to change the settings. While playing, it is at the top of the game menu's **System**, **Options** page.

To remove the patch, delete `xinput1_3.dll` from that folder. On Linux, clear the launch option too.

## What it does

- **High frame rates:** play at 120, 144, 240, your display's refresh rate or uncapped, and the game still runs at its normal speed. It starts at 60; pick your limit on the settings page.
- **Cutscenes:** real-time cutscenes play smoothly at high frame rates, without glitches at camera cuts.
- **Ultrawide:** follows the resolution you choose in Graphics Settings: anything wider than 16:9 turns it on, without a restart. The HUD is not stretched. Menus, movies and cutscenes stay in 16:9 with bars at the sides; the cutscene bars can be turned off.
- **Controllers:** the game switches to the pad when one is connected. Button prompts follow the pad in use, Xbox or PlayStation, and change when you pick up the other one.
- **DualSense:** read directly, with no Steam Input or other software needed. Other pads work through Steam Input.
- **Picture:** sharper shadows, longer draw distance and 16x anisotropic filtering.
- **Small things:** no splash popup, and the mouse cursor hides when idle.

At a 16:9 resolution the picture is the game's own; everything else works the same. The first launch on an ultrawide display selects its full resolution once.

## Settings

**Zestiria Unlocked** is on the title screen under Graphics Settings, and is the first row of the Options page in the game menu (System, Options). It works like the game's own pages: Confirm applies and saves, Back discards, Reset selects the defaults.

| Row | Choices | Default |
|---|---|---|
| Framerate | 30, 60, 90, 120, 144, 165, 240, Display, Unlimited | 60 |
| Cutscene framerate | Match gameplay, 30, 60 | Match gameplay |
| Cutscene bars * | Off, On | On |
| HUD layout * | Span, Centered | Span |
| Field of view * | 0.8x to 1.4x | 1.0x |
| Button prompts | Auto, Xbox, PlayStation | Auto |
| Shadow resolution ** | 1x, 2x, 4x | 2x |
| Draw distance boost ** | 1.0x to 4.0x | 2.0x |

\* Only at resolutions wider than 16:9. \** Takes effect after a restart.

Every setting, including a few that are not on the page, is also in `tz_patch.ini`, which the first launch writes next to the DLL with comments. Delete the file to get the defaults back.

Hotkeys: `F9` next frame rate limit, `F10` HUD layout, `F11` cutscene bars.

## PlayStation prompts

The PC game still contains the console version's PlayStation prompts but never shows them. The patch builds its prompt textures from them while the game runs, so no game artwork is included in this repository or in the DLL.

To use your own prompts, put `74f5352d.png` (prompts) or `a5d6e8b6.png` (controller diagram) in a `glyphs` folder next to the DLL.

## Building from source

Needs `make` and `i686-w64-mingw32-gcc`.

```
make
make install     # GAME_DIR="..." if the game is not in the default Steam library
```

`make test` runs the controller parser tests. `run_test.sh` runs the scripted in-game tests under Proton.

## Contributing

This is meant to be a community effort, and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). *Tales of Zestiria* belongs to Bandai Namco; this is an unofficial fan project and contains none of the game's files.
