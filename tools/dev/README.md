# Developer helpers

| Tool | Use |
|------|-----|
| `run_to_level.sh` | Starts the game and presses through the intro and menus into the first level (about two minutes). |
| `contact_sheet.py` | `python contact_sheet.py out.png a.png b.png ...` - downscaled contact sheet of PNG frame dumps (`POP_DUMP_FRAMES=N` writes `game/frame_dump/`). |
| `xenos_dis.py` | `python xenos_dis.py <dir>` - quick control-flow/ALU/fetch listing of Xenos shader dumps in `game/shader_dump/*.bin`. |
| `shader_test/main.cpp` | Standalone harness: `g++ -std=c++17 shader_test/main.cpp ../../src/gpu/xenos_shader.cpp -o shader_test.exe`, then `shader_test.exe game/shader_dump/vs_*.bin` prints the translated GLSL. |
