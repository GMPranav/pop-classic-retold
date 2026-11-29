# Hand patches on top of XenonRecomp output

`tools/run_recomp.py` regenerates `src/ppc/` from `default.xex`, then `tools/ppc/ppc_postprocess.py` applies
these patches in name order (after installing `tools/ppc/ppc_context.h` and making integer divides non-trapping),
then applies its remaining rules.
The generated code is **not** committed (it is derived from the copyrighted executable); these patches are.

| Patch | Files | Purpose |
|-------|-------|---------|
| `01-null-guards.patch` | `ppc_recomp.{1,3,44}` | Early-outs for null object pointers the original console tolerated. |
| `02-game-log.patch` | `ppc_recomp.38` | Prints the game's own debug log strings (`[GAME LOG] ...`). |
| `03-unresolved-calls.patch` | `ppc_recomp.40` | Replaces `// ERROR: 0x...` lines (functions XenonRecomp could not resolve) with direct calls. |
| `04-audio-threading.patch` | `ppc_recomp.{58,59,66,67}` | Audio engine bring-up: bounded waits and null guards in the worker pool, a multi-core barrier that no host thread would release, the render-driver client handle. |

To add or change a patch: edit `src/ppc/...`, then write the difference against the state the patch applies to (the
XenonRecomp output after the divide rule and the earlier patches) as a unified diff with `a/F` and `b/F` labels. Then run
`python tools/run_recomp.py` and `python tools/run_recomp.py --verify`.

Rules that apply across many functions belong in `ppc_postprocess.py`, not in a patch.
