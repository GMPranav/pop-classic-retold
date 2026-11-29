# Setup

From a fresh clone to a running game. Commands are for PowerShell, run from the project folder.

## 1. Requirements

- Windows 10 or 11, x64, with an OpenGL 4.5 capable graphics driver
- [w64devkit](https://github.com/skeeto/w64devkit/releases): GCC, CMake and Ninja in one download (developed with
  2.9.1, GCC 16.2.0); see "Toolchain location" below
- Python 3 and git on `PATH` (the code generator applies its patches with `git apply`)
- Your own copy of Prince of Persia Classic for Xbox 360 (the Xbox Live Arcade package, or an extracted dump of it)
- `XenonAnalyse` and `XenonRecomp` from [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) (developed against
  commit `ddd128b`; build them following that project's instructions)

### Toolchain location

**Recommended:** keep the toolchain in one folder outside the project, which other projects can share, and name that
folder in the `CPP_DEPS_DIR` environment variable. For example, unpack w64devkit so that GCC is at
`C:\Dev\cpp-deps\w64devkit\bin\gcc.exe`, then run once:

```powershell
setx CPP_DEPS_DIR "C:\Dev\cpp-deps"
```

Open a new terminal afterwards so that it sees the variable. The build scripts use `w64devkit\bin` inside that folder,
and `cmake\bin` too if you keep a separate CMake there. Nothing needs to be added to `PATH`.

Alternatives:

- Unpack w64devkit to `tools/w64devkit` in the project. This takes priority over `CPP_DEPS_DIR`.
- Put w64devkit's `bin` folder, or any other GCC, CMake (3.15+) and Ninja install, on `PATH`. The scripts fall back to it.

### Recompiler tools

Put the two recompiler executables in `tools/xenon/`, or point the `XENON_RECOMP_DIR` environment variable (or
`--xenon-dir`) at their folder, or add them to `PATH`.

All other libraries are in `third_party/`.

## 2. Build the launcher

```powershell
.\build.ps1 -release
```

On a fresh clone `src/ppc/` has no generated code yet, so only `game\PoPClassic_Launcher.exe` is built (CMake warns that
it is skipping the game).

## 3. Extract the game

Run `game\PoPClassic_Launcher.exe` and pick your Xbox 360 package, or use the command line (the file can be anywhere):

```powershell
.\game\PoPClassic_Launcher.exe --extract "D:\path\to\your\package"
```

If you already have the extracted files, copy `default.xex`, `info.bar`, `filenames.dbg` and `data000.bar` to
`data008.bar` into `game\`.

## 4. Generate the C++

```powershell
python tools/run_recomp.py
```

This reads `game\default.xex`, writes `src\ppc\`, and applies the project's post-processing and patches
(see [tools/ppc/patches/README.md](tools/ppc/patches/README.md)). `--xex <file>` reads another copy, and
`--verify` checks that `src\ppc\` still matches a fresh generation.

## 5. Build and run the game

```powershell
.\build.ps1 -release
.\game\PoPClassic_Launcher.exe
```

The first build compiles about 75 large generated files and takes several minutes. Without `-release` the scripts make a
debug build (more logging); switching between the two rebuilds everything. `build.bat` does the same from `cmd`
(`build.bat --release`).

By hand (the build scripts add the toolchain to `PATH` for you; here you do it for the current terminal):

```powershell
$env:PATH = "$env:CPP_DEPS_DIR\w64devkit\bin;" + $env:PATH
cmake -B build_app -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build_app
```

## Debugging switches

The game reads these environment variables.

| Variable | Effect |
| :--- | :--- |
| `POP_DUMP_FRAMES=N` | Write every N-th frame to `game/frame_dump/`. |
| `POP_DUMP_FROM=F` | With the above: start at frame F. |
| `POP_DUMP_RT=1` | With the above: also dump decoded textures and the last resolved render target. |
| `POP_GPU_LOG=1` | Trace draws, constants and fetch constants. |
| `POP_FLOAT_LOG=1` | Trace float-format textures. |
| `POP_DUMPGLSL=1` | Write each translated shader to `game/shader_dump/`. |
| `POP_RESOLVE_TO_MEMORY=1` | Copy every render-target resolve back to guest memory immediately. |
| `POP_SCRIPT="A:20000:200,S:30000:200"` | Press pad buttons (`U D L R A B S`) at *milliseconds since launch* : *hold*. |
| `POP_AUTOPRESS=N` | Press A every N input polls. `POP_AUTOPRESS_FROM` / `_TO` limit the range, `POP_AUTOPRESS_NOSTART=1` leaves Start alone. |
| `POP_IO_LOG=1` | Trace file reads. |
| `POP_NULL_GUARD=1` | Make the guest null page inaccessible (off by default: the game's audio code reads through null). |

`tools/dev/run_to_level.sh` starts the game and presses through to the first level. See
[tools/dev/README.md](tools/dev/README.md) for the other helpers.
