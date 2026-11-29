# Vendored libraries

Each library keeps its own license; see the notice in its files or the license file listed.

| Folder | Library | Source | License |
| :--- | :--- | :--- | :--- |
| `SDL2/` | SDL 2.30.12 (headers and MinGW binaries) | https://github.com/libsdl-org/SDL | zlib (notice in the headers) |
| `openal/` | OpenAL Soft (headers and Windows binaries) | https://github.com/kcat/openal-soft | LGPL 2.1 (text: `libmspack/COPYING.LIB`) |
| `imgui/` | Dear ImGui | https://github.com/ocornut/imgui | MIT |
| `stb/` | stb_image | https://github.com/nothings/stb | MIT or public domain (end of the header) |
| `lzma/` | LZMA SDK decoder | https://www.7-zip.org/sdk.html | public domain |
| `o1heap/` | o1heap | https://github.com/pavel-kirienko/o1heap | MIT (notice in the files) |
| `xenon_utils/` | XEX loader and Xbox 360 types from XenonRecomp | https://github.com/hedge-dev/XenonRecomp | MIT (`xenon_utils/LICENSE.md`) |
| `libmspack/` | LZX decompressor from libmspack 1.11 | https://github.com/kyz/libmspack | LGPL 2.1 (`libmspack/COPYING.LIB`) |
| `tiny-AES-c/` | tiny-AES-c | https://github.com/kokke/tiny-AES-c | Unlicense (`tiny-AES-c/unlicense.txt`) |
| `TinySHA1/` | TinySHA1 | https://github.com/mohaps/TinySHA1 | permissive (notice in the header) |
| `simde/` | SIMD Everywhere (core) | https://github.com/simd-everywhere/simde-no-tests | MIT (`simde/COPYING`) |

## Local changes to `xenon_utils/`

Taken from XenonRecomp commit `ddd128b`, with two types made host-endian because the runtime fills them directly:

- `xbox.h`: `XXOVERLAPPED::Error` and `Length` are `uint32_t`.
- `xdbf.h` is not included here.
