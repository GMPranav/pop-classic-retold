# Prince of Persia Classic - PC port (static recompilation)

A work-in-progress native Windows port of **Prince of Persia Classic** (Xbox 360, Xbox Live Arcade, 2007). The game's
PowerPC executable is translated to C++ ahead of time with [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and
compiled together with a host runtime that stands in for the Xbox 360: kernel, system library, GPU and audio.

**You need your own copy of the game.** No game code or assets are in this repository; the recompiled C++ is generated on
your machine from your `default.xex`.

## Status

Early. The first level can be played, with visible bugs.

| Area | State |
| :--- | :--- |
| CPU | Statically recompiled; boots through the intro, menus and loading screens into level 1. |
| Video | The Xbox 360 GPU is emulated on OpenGL. Lighting, shadows and most geometry render; some wall triangles are missing in places, which shows up as flat wedges and stray ivy "streaks". |
| Audio | The game's mixer output is routed to OpenAL, but there is no audible sound yet (XMA decoding is not implemented). |
| Saves | Not persisted yet. |
| Input | Keyboard (fixed mapping) and any SDL game controller. |
| Stability | An occasional hang during the intro cutscene; restart the game if it happens. |
| Performance | Varies with the scene and the machine. |

Only Windows x64 builds today.

## Getting started

[SETUP.md](SETUP.md) has the full steps. In short:

1. Install the toolchain (w64devkit) and Python, and get the XenonRecomp tools.
2. Build the launcher, and use it to extract the game from your Xbox 360 package into `game/`.
3. Generate the C++ with `python tools/run_recomp.py`.
4. Build again and run `game/PoPClassic_Launcher.exe`.

## Controls

| Pad button | Keyboard |
| :--- | :--- |
| D-pad / left stick | Arrow keys or W A S D |
| A | Space or Z |
| B | X |
| X | Left Shift or C |
| Y | V |
| Left shoulder and trigger | Left Ctrl or Q |
| Right shoulder and trigger | E |
| Start | Enter |
| Back | Backspace |

`Escape` quits the game immediately. Key bindings are not configurable yet.

## Settings

The launcher writes `game/config.ini`. Resolution, fullscreen, VSync and the window's anti-aliasing take effect;
the anisotropic filtering option is stored but not used by the renderer yet. `vblank_hz` (default 60) sets the emulated
display refresh the game paces itself by.

## How it works

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) describes the layers and where each lives in the source.

## License

The project's own code and tools are licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)).
Vendored libraries keep their own licenses; see [third_party/README.md](third_party/README.md).

Prince of Persia and Prince of Persia Classic are trademarks of their respective owners. This is an unofficial,
non-commercial fan project, not affiliated with or endorsed by Ubisoft, Gameloft or Jordan Mechner.

## Acknowledgments

[XenonRecomp](https://github.com/hedge-dev/XenonRecomp) (static recompiler and XEX loader),
[UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp) and
[XenosRecomp](https://github.com/hedge-dev/XenosRecomp) (reference), [Xenia](https://github.com/xenia-canary/xenia-canary)
(the reference for GPU and kernel behaviour), SDL2, OpenAL Soft and Dear ImGui.
