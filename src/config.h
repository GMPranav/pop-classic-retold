#ifndef CONFIG_H
#define CONFIG_H

#include <SDL2/SDL_scancode.h>
#include <SDL2/SDL_gamecontroller.h>
#include <SDL2/SDL_mouse.h>
#include <SDL2/SDL_keyboard.h>

#define MOUSE_BIND_BASE 1000
#define MOUSE_BIND_LMB  1001
#define MOUSE_BIND_MMB  1002
#define MOUSE_BIND_RMB  1003
#define MOUSE_BIND_X1   1004
#define MOUSE_BIND_X2   1005
#define MOUSE_BIND_WHEEL_UP    1006
#define MOUSE_BIND_WHEEL_DOWN  1007
#define MOUSE_BIND_WHEEL_LEFT  1008
#define MOUSE_BIND_WHEEL_RIGHT 1009

inline bool is_mouse_bind(int code) { return code >= 1001 && code <= 1010; }
inline int mouse_to_bind(int sdl_btn) { return MOUSE_BIND_BASE + sdl_btn; }
inline int bind_to_mouse(int code) { return code - MOUSE_BIND_BASE; }

const char* get_bind_name(int bind_code);
const char* get_pad_name(int pad_btn);

#define PAD_BIND_LT 25
#define PAD_BIND_RT 26

struct GameConfig {
    // Graphics Settings
    int width = 1280;
    int height = 720;
    bool fullscreen = false;
    bool vsync = true;
    int fps_limit = 60;
    int vblank_hz = 60; // emulated display refresh the guest paces frames to; 0 = uncapped (loads much faster, game runs faster too)
    int msaa = 4;
    int anisotropic = 16;
    int gpu_preference = -1;

    // Audio Settings
    int master_volume = 100;
    int music_volume = 100;
    int sfx_volume = 100;

    // Keyboard Primary Controls (SDL_Scancode)
    int key_up = SDL_SCANCODE_W;
    int key_down = SDL_SCANCODE_S;
    int key_left = SDL_SCANCODE_A;
    int key_right = SDL_SCANCODE_D;
    int key_jump = SDL_SCANCODE_SPACE;
    int key_attack = SDL_SCANCODE_J;
    int key_block = SDL_SCANCODE_K;
    int key_crouch = SDL_SCANCODE_LSHIFT;
    int key_walk = SDL_SCANCODE_LCTRL;
    int key_pause = SDL_SCANCODE_ESCAPE;

    // Keyboard Secondary Controls (SDL_Scancode)
    int key_sec_up = SDL_SCANCODE_UP;
    int key_sec_down = SDL_SCANCODE_DOWN;
    int key_sec_left = SDL_SCANCODE_LEFT;
    int key_sec_right = SDL_SCANCODE_RIGHT;
    int key_sec_jump = 0;
    int key_sec_attack = 0;
    int key_sec_block = 0;
    int key_sec_crouch = 0;
    int key_sec_walk = 0;
    int key_sec_pause = SDL_SCANCODE_P;

    // Gamepad Controls (SDL_GameControllerButton)
    int pad_up = SDL_CONTROLLER_BUTTON_DPAD_UP;
    int pad_down = SDL_CONTROLLER_BUTTON_DPAD_DOWN;
    int pad_left = SDL_CONTROLLER_BUTTON_DPAD_LEFT;
    int pad_right = SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    int pad_jump = SDL_CONTROLLER_BUTTON_A;
    int pad_attack = SDL_CONTROLLER_BUTTON_X;
    int pad_block = SDL_CONTROLLER_BUTTON_Y;
    int pad_crouch = SDL_CONTROLLER_BUTTON_B;
    int pad_walk = SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    int pad_pause = SDL_CONTROLLER_BUTTON_START;
    int pad_back = SDL_CONTROLLER_BUTTON_BACK;

    void reset_to_defaults();
    bool load(const char *path = "config.ini");
    bool save(const char *path = "config.ini") const;
};

extern GameConfig g_config;

#endif // CONFIG_H
