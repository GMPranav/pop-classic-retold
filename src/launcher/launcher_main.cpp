#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <filesystem>
#include <thread>
#include <mutex>
#include <atomic>

#include "build_version.h"
#include "config.h"
#include "extractor.h"

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <GL/gl.h>

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl2.h"

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

static std::thread s_extract_thread;
static std::mutex s_extract_mutex;
static std::string s_status_text = "Idle";
static float s_progress_fraction = 0.0f;
static std::atomic<bool> s_extract_running(false);

static void lock_working_directory() {
#ifdef _WIN32
    char exe_path[MAX_PATH];
    if (GetModuleFileNameA(NULL, exe_path, MAX_PATH)) {
        char *last_slash = strrchr(exe_path, '\\');
        if (last_slash) {
            *last_slash = '\0';
            SetCurrentDirectoryA(exe_path);
        }
    }
#endif
}

static std::string open_rom_dialog() {
#ifdef _WIN32
    char filename[MAX_PATH] = "";
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = NULL;
    ofn.lpstrFilter = "Xbox 360 Package / ROM (*.*)\0*.*\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = filename;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = "Select Prince of Persia: Classic Xbox ROM / Package";
    if (GetOpenFileNameA(&ofn)) {
        return std::string(filename);
    }
#endif
    return "";
}

static void start_rom_extraction(const std::string &rom_path) {
    if (s_extract_running.load()) return;
    if (s_extract_thread.joinable()) {
        s_extract_thread.join();
    }

    s_extract_running.store(true);
    s_progress_fraction = 0.05f;
    s_status_text = "Analyzing Xbox ROM container...";

    s_extract_thread = std::thread([rom_path]() {
        extract_rom_assets(rom_path.c_str(), ".", [](float p, const char *msg) {
            std::lock_guard<std::mutex> lock(s_extract_mutex);
            s_progress_fraction = p;
            s_status_text = msg;
        });
        s_extract_running.store(false);
    });
}

static void launch_game() {
#ifdef _WIN32
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessA("PoPClassic_PC.exe", NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        exit(0);
    } else {
        printf("Failed to start PoPClassic_PC.exe (Error %lu)\n", GetLastError());
    }
#endif
}

int main(int argc, char *argv[]) {
    std::string cli_extract_path;
    bool is_cli_extract = (argc >= 3 && (strcmp(argv[1], "--extract") == 0 || strcmp(argv[1], "-e") == 0));
    if (is_cli_extract) {
        try {
            cli_extract_path = std::filesystem::absolute(argv[2]).string();
        } catch (...) {
            cli_extract_path = argv[2];
        }
    }

    lock_working_directory();

#ifdef _WIN32
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE *fDummy;
        freopen_s(&fDummy, "CONOUT$", "w", stdout);
        freopen_s(&fDummy, "CONOUT$", "w", stderr);
    }
#endif

    // Command-line headless extraction support: --extract <rom-path>
    if (is_cli_extract) {
        const char *rom_input = cli_extract_path.c_str();
        printf("[+] Headless asset extraction from: %s\n", rom_input);
        bool ok = extract_rom_assets(rom_input, ".", [](float p, const char *msg) {
            printf("[%3.0f%%] %s\n", p * 100.0f, msg);
        });
        if (ok) {
            printf("[+] Extraction completed successfully!\n");
            return 0;
        } else {
            fprintf(stderr, "[-] Extraction failed: %s\n", g_extraction_progress.error_message.c_str());
            return 1;
        }
    }

    g_config.load("config.ini");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER) != 0) {
        printf("Error: %s\n", SDL_GetError());
        return -1;
    }

    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);

    SDL_WindowFlags window_flags = (SDL_WindowFlags)(SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Window *window = SDL_CreateWindow(
        "Prince of Persia: Classic - Launcher & Settings",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        800, 600, window_flags
    );

    if (!window) {
        printf("Failed to create window: %s\n", SDL_GetError());
        return -1;
    }

    SDL_GLContext gl_context = SDL_GL_CreateContext(window);
    SDL_GL_MakeCurrent(window, gl_context);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    (void)io;
    ImGui::StyleColorsDark();

    // Customize ImGui Style with Persian gold theme
    ImVec4 *colors = ImGui::GetStyle().Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.09f, 0.12f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.65f, 0.45f, 0.15f, 0.60f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.80f, 0.55f, 0.20f, 0.80f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.90f, 0.65f, 0.25f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.55f, 0.38f, 0.12f, 0.70f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.75f, 0.52f, 0.18f, 0.90f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.85f, 0.60f, 0.22f, 1.00f);

    ImGui_ImplSDL2_InitForOpenGL(window, gl_context);
    ImGui_ImplOpenGL2_Init();

    bool running = true;

    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT)
                running = false;
        }

        bool assets_ready = verify_game_assets(".");
        bool is_extracting = s_extract_running.load();

        ImGui_ImplOpenGL2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("MainLauncher", nullptr,
            ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse
        );

        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "PRINCE OF PERSIA: CLASSIC");
        ImGui::SameLine();
        ImGui::TextDisabled("(PC Port %s)", BUILD_TAG);
        ImGui::Separator();

        if (ImGui::BeginTabBar("LauncherTabs")) {
            if (ImGui::BeginTabItem("Play")) {
                ImGui::Spacing();

                if (is_extracting) {
                    ImGui::TextColored(ImVec4(0.9f, 0.7f, 0.2f, 1.0f), "Extracting assets from Xbox ROM package...");
                    ImGui::Spacing();
                    std::string current_status;
                    float current_frac;
                    {
                        std::lock_guard<std::mutex> lock(s_extract_mutex);
                        current_status = s_status_text;
                        current_frac = s_progress_fraction;
                    }
                    ImGui::ProgressBar(current_frac, ImVec2(-1, 28), current_status.c_str());
                    ImGui::Spacing();
                } else if (assets_ready) {
                    ImGui::TextColored(ImVec4(0.2f, 1.0f, 0.2f, 1.0f), "[+] Game assets verified and ready.");
                    ImGui::Spacing();
                    if (!std::filesystem::exists("PoPClassic_PC.exe")) {
                        ImGui::TextWrapped("The game is not built yet. Run \"python tools/run_recomp.py\" and then build.bat (see SETUP.md).");
                    } else if (ImGui::Button("LAUNCH THE GAME!", ImVec2(240, 50))) {
                        g_config.save("config.ini");
                        launch_game();
                    }

                    ImGui::Spacing();
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextDisabled("Asset Management:");
                    if (ImGui::Button("Select Different Xbox ROM / Re-extract...", ImVec2(280, 32))) {
                        std::string chosen_rom = open_rom_dialog();
                        if (!chosen_rom.empty()) {
                            start_rom_extraction(chosen_rom);
                        }
                    }
                } else {
                    ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "[-] Game assets missing in game directory.");
                    ImGui::TextWrapped("To play, select your legally dumped Prince of Persia Classic Xbox 360 ROM container or package (LIVE / PIRS / CON).");
                    ImGui::Spacing();

                    if (ImGui::Button("Select Xbox ROM File...", ImVec2(240, 42))) {
                        std::string chosen_rom = open_rom_dialog();
                        if (!chosen_rom.empty()) {
                            start_rom_extraction(chosen_rom);
                        }
                    }

                    if (g_extraction_progress.error) {
                        ImGui::Spacing();
                        ImGui::TextColored(ImVec4(1.0f, 0.2f, 0.2f, 1.0f), "Error: %s", g_extraction_progress.error_message.c_str());
                    }
                }
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Graphics")) {
                ImGui::Spacing();
                const char *resolutions[] = { "1280x720", "1600x900", "1920x1080", "2560x1440", "3840x2160" };
                int res_w[] = { 1280, 1600, 1920, 2560, 3840 };
                int res_h[] = { 720, 900, 1080, 1440, 2160 };
                int current_res = 0;
                for (int i = 0; i < 5; i++) {
                    if (g_config.width == res_w[i] && g_config.height == res_h[i]) {
                        current_res = i;
                        break;
                    }
                }
                if (ImGui::Combo("Display Resolution", &current_res, resolutions, 5)) {
                    g_config.width = res_w[current_res];
                    g_config.height = res_h[current_res];
                }

                ImGui::Checkbox("Fullscreen Mode", &g_config.fullscreen);
                ImGui::Checkbox("Vertical Sync (VSync 60 FPS Lock)", &g_config.vsync);

                const char *msaa_labels[] = { "Off", "2x MSAA", "4x MSAA", "8x MSAA" };
                int msaa_vals[] = { 0, 2, 4, 8 };
                int msaa_idx = 2;
                for (int i = 0; i < 4; i++) {
                    if (g_config.msaa == msaa_vals[i]) msaa_idx = i;
                }
                if (ImGui::Combo("Anti-Aliasing", &msaa_idx, msaa_labels, 4)) {
                    g_config.msaa = msaa_vals[msaa_idx];
                }

                const char *af_labels[] = { "Off", "2x AF", "4x AF", "8x AF", "16x AF" };
                int af_vals[] = { 1, 2, 4, 8, 16 };
                int af_idx = 4;
                for (int i = 0; i < 5; i++) {
                    if (g_config.anisotropic == af_vals[i]) af_idx = i;
                }
                if (ImGui::Combo("Anisotropic Filtering", &af_idx, af_labels, 5)) {
                    g_config.anisotropic = af_vals[af_idx];
                }

                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Controls")) {
                ImGui::Spacing();
                ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Controls (fixed for now; any SDL game controller also works):");
                ImGui::Spacing();

                ImGui::Columns(3, "ControlsColumns", true);
                ImGui::Text("Action"); ImGui::NextColumn();
                ImGui::Text("Primary Key"); ImGui::NextColumn();
                ImGui::Text("Controller Button"); ImGui::NextColumn();
                ImGui::Separator();

                auto row = [](const char *action, const char *key, const char *pad) {
                    ImGui::Text("%s", action); ImGui::NextColumn();
                    ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "%s", key); ImGui::NextColumn();
                    ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", pad); ImGui::NextColumn();
                };

                row("Up", "W / Up", "D-Pad Up / Left Stick");
                row("Down", "S / Down", "D-Pad Down / Left Stick");
                row("Left", "A / Left", "D-Pad Left / Left Stick");
                row("Right", "D / Right", "D-Pad Right / Left Stick");
                row("A button", "Space / Z", "A / Cross");
                row("B button", "X", "B / Circle");
                row("X button", "Left Shift / C", "X / Square");
                row("Y button", "V", "Y / Triangle");
                row("Left shoulder / trigger", "Left Ctrl / Q", "LB / L1");
                row("Right shoulder / trigger", "E", "RB / R1");
                row("Start", "Enter", "Start / Menu");
                row("Back", "Backspace", "Back / View");
                row("Quit the game", "Escape", "-");

                ImGui::Columns(1);
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        ImGui::SetCursorPosY(io.DisplaySize.y - 45);
        ImGui::Separator();
        if (ImGui::Button("Save Settings", ImVec2(130, 30))) {
            g_config.save("config.ini");
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset to Defaults", ImVec2(150, 30))) {
            g_config.reset_to_defaults();
        }

        ImGui::End();

        ImGui::Render();
        glViewport(0, 0, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
        glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);
    }

    if (s_extract_thread.joinable()) {
        s_extract_thread.join();
    }

    ImGui_ImplOpenGL2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();

    SDL_GL_DeleteContext(gl_context);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return 0;
}
