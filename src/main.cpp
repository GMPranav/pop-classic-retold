#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif
#include <thread>
#include <chrono>
#include <atomic>
#include <memory>
#include <filesystem>

#ifdef _WIN32
// Print where the host crashed (resolve the addresses with addr2line against the exe).
static LONG WINAPI PopCrashFilter(EXCEPTION_POINTERS* ep)
{
    void* frames[32]; USHORT n = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    printf("[CRASH] code=%08lX addr=%p base=%p", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress, (void*)GetModuleHandleA(nullptr));
    if (ep->ExceptionRecord->NumberParameters >= 2) printf(" access=%llu target=%p", (unsigned long long)ep->ExceptionRecord->ExceptionInformation[0], (void*)ep->ExceptionRecord->ExceptionInformation[1]);
    printf("\n[CRASH] stack:");
    for (USHORT i = 0; i < n; i++) printf(" %p", frames[i]);
    printf("\n"); fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

#include "build_version.h"
#include "config.h"

#include "kernel/memory.h"
#include "kernel/heap.h"
#include "kernel/thread.h"
#include "audio/audio.h"
#include "gpu/gpu.h"
#include "xam/xam.h"

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <GL/gl.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>

static void setup_dual_logging() {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
}
#endif

bool g_debug_mode = false;
static SDL_Window *g_window = nullptr;
static SDL_GLContext g_gl_context = nullptr;
static std::atomic<bool> g_running(true);
static GuestThreadHandle* g_guestMainThread = nullptr;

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

int main(int argc, char *argv[]) {
#ifdef _WIN32
    // Guest waits poll with 1 ms sleeps; without this each one rounds up to the ~15.6 ms system tick.
    timeBeginPeriod(1);
    SetUnhandledExceptionFilter(PopCrashFilter);
    {
        // Windows 11 can ignore timeBeginPeriod for processes it considers background; opt out so 1 ms sleeps stay 1 ms.
        struct PowerThrottle { ULONG Version; ULONG ControlMask; ULONG StateMask; } st = { 1, 0x4 /*IGNORE_TIMER_RESOLUTION*/, 0 };
        typedef BOOL (WINAPI* SetProcInfoFn)(HANDLE, int, LPVOID, DWORD);
        if (auto fn = (SetProcInfoFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation")) fn(GetCurrentProcess(), 4 /*ProcessPowerThrottling*/, &st, sizeof(st));
    }
#endif
    lock_working_directory();
#ifdef _WIN32
    setup_dual_logging();
#endif

    std::string xexPath = "default.xex";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--debug") == 0 || strcmp(argv[i], "-d") == 0) {
            g_debug_mode = true;
        } else if (strcmp(argv[i], "--xex") == 0 && i + 1 < argc) {
            xexPath = argv[++i];
        }
    }

    printf("==================================================\n");
    printf("  %s (%s)\n", POP_PORT_NAME, BUILD_TAG);
    printf("  Built: %s %s\n", BUILD_DATE, BUILD_TIME);
    printf("==================================================\n");

    g_config.load("config.ini");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO) < 0) {
        fprintf(stderr, "Failed to initialize SDL2: %s\n", SDL_GetError());
        return 1;
    }

    Audio_Init();

    Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
    if (g_config.fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    if (g_config.msaa > 0) {
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, g_config.msaa);
    }

    g_window = SDL_CreateWindow(
        POP_PORT_NAME,
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        g_config.width,
        g_config.height,
        flags
    );

    if (!g_window) {
        fprintf(stderr, "Failed to create SDL2 window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    g_gl_context = SDL_GL_CreateContext(g_window);
    if (!g_gl_context) {
        fprintf(stderr, "Failed to create OpenGL context: %s\n", SDL_GetError());
        SDL_DestroyWindow(g_window);
        SDL_Quit();
        return 1;
    }

    SDL_GL_SetSwapInterval(g_config.vsync ? 1 : 0);

    // The GL context is owned by the GPU thread from here on (it presents frames itself).
    SDL_GL_MakeCurrent(g_window, nullptr);
    GpuStartRenderer(g_window, g_gl_context);

    printf("[+] Host display & OpenGL subsystem initialized (%dx%d, VSync=%d, MSAA=%dx)\n",
           g_config.width, g_config.height, g_config.vsync, g_config.msaa);

    // Initialize guest heap
    g_userHeap.Init();

    // Check for and load executable
    if (std::filesystem::exists(xexPath)) {
        printf("[+] Found game executable '%s', loading module...\n", xexPath.c_str());
        uint32_t entryPoint = g_memory.LdrLoadModule(xexPath);
        printf("[+] Function lookup for entry 0x%08X: %p\n", entryPoint, (void*)g_memory.FindFunction(entryPoint));
        if (entryPoint != 0) {
            printf("[+] Spawning guest main thread at entry point 0x%08X...\n", entryPoint);
            GuestThreadParams params{ entryPoint, 0, 0 };
            g_guestMainThread = CreateKernelObject<GuestThreadHandle>(params);
        } else {
            fprintf(stderr, "[-] Could not determine entry point for '%s'\n", xexPath.c_str());
        }
    } else {
        printf("[!] No '%s' found in current directory. Please extract assets via launcher first.\n", xexPath.c_str());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, POP_PORT_NAME,
                                 "default.xex was not found next to the game.\nRun PoPClassic_Launcher.exe and extract your copy of the game first.", g_window);
        g_running = false;
    }

    // Main thread: window events only. The GPU thread presents frames.
    SDL_Event event;
    while (g_running) {
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                g_running = false;
            } else if (event.type == SDL_KEYDOWN) {
                if (event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
                    g_running = false;
                }
            }
        }
        SDL_Delay(8);
    }

    printf("[+] Shutting down engine...\n");

    GpuShutdown();
    Audio_Shutdown();

    SDL_GL_DeleteContext(g_gl_context);
    SDL_DestroyWindow(g_window);
    SDL_Quit();

    printf("[+] Engine terminated cleanly.\n");
    return 0;
}
