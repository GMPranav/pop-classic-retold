# Architecture

The game's executable (`default.xex`, PowerPC) is translated to C++ ahead of time and linked with a host runtime that
provides what the game expects from an Xbox 360.

```
default.xex --XenonRecomp--> src/ppc/*.cpp --post-processing--> compiled with src/ --> PoPClassic_PC.exe
                                                                      |
        guest kernel calls  -> src/kernel   (memory, threads, synchronisation, files)
        system library calls-> src/xam      (input, profile, notifications)
        GPU command stream  -> src/gpu      (command processor, shader translator, OpenGL)
        audio frames        -> src/audio    (OpenAL)
```

## Recompiled code (`src/ppc/`, generated)

Each guest function becomes `void sub_XXXXXXXX(PPCContext& ctx, uint8_t* base)`. Registers live in `ctx`; guest memory is
one 4 GB block at `base`, big-endian, so loads and stores swap bytes. Nothing here is tracked except
`pop_switch_tables.toml` (jump tables found by XenonAnalyse).

**Never edit these files by hand.** `tools/run_recomp.py` rebuilds them, so a change has to live in one of:

| Where | For |
| :--- | :--- |
| `tools/ppc/ppc_context.h` | Behaviour of every load, store, divide or indirect call (it replaces the stock header). |
| `tools/ppc/ppc_postprocess.py` | Rules applied across the generated code: non-trapping divides, unresolved switch cases, one missing vector instruction, physical-address views, the guest timebase, memory and compiler barriers. |
| `tools/ppc/patches/` | Edits inside particular functions (documented in its README). |
| `src/kernel/kernel_imports.cpp` | Replacing a whole function: define `PPC_FUNC(sub_XXXXXXXX)`; the generated one is weak and remains callable as `__imp__sub_XXXXXXXX`. |

`python tools/run_recomp.py --verify` checks that `src/ppc/` matches what the tracked inputs produce.

## Kernel (`src/kernel/`)

- `memory.*` reserves the guest address space, loads the XEX (with the loader in `third_party/xenon_utils`) and fills the
  table that maps guest addresses to host functions. Physical memory is visible at `0xA0000000`; the other physical views
  are folded onto it.
- `heap.*` guest heaps (o1heap). Blocks are padded and aligned to 128 bytes because the guest clears whole cache lines.
- `thread.*`, `sync.*` guest threads on host threads, APCs, events, semaphores, critical sections.
- `io.*` guest paths mapped to files in the game folder.
- `kernel_imports.cpp` the exports the game links against, plus the whole-function overrides.

## GPU (`src/gpu/`)

- `gpu.cpp` the `Vd*` video exports and a model of the Xenos command processor. The game writes PM4 packets to a ring
  buffer; one GPU thread, which owns the OpenGL context, executes them: registers, constants, shader uploads, draws,
  resolves and swaps. A second thread raises the vertical-blank interrupt.
- `xenos_shader.*` translates Xenos shader microcode to GLSL at run time.
- `gl_renderer.cpp` the OpenGL backend: shader programs, state, vertex fetch through buffer textures, texture decoding
  (tiled and byte-swapped formats), render targets, EDRAM resolves kept as GPU textures, presentation and frame dumps.

A frame: the guest submits packets -> draws render into a framebuffer per guest surface -> a resolve copies the result
into a texture registered at the guest address -> `VdSwap` presents that surface. The game renders its 1280x720 scene
in horizontal tiles (predicated tiling), which are assembled at resolve time. It uses reversed depth (greater-or-equal
test, cleared to zero).

## Input, audio, launcher

- `src/xam/` merges keyboard and SDL game controller into the pad state the game polls
  (`XamInputGetState`, `XamInputGetKeystrokeEx`). Sign-in is a single local user; content/save calls are stubs.
- `src/audio/` receives the game's mixed 6-channel frames, downmixes them and streams them through OpenAL. XMA decoding
  is not implemented.
- `src/launcher/` a Dear ImGui settings window that also extracts the game files from an Xbox 360 STFS package.
