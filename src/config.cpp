#include "config.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>

GameConfig g_config;

const char* get_bind_name(int bind_code) {
    if (bind_code == 0) return "None";
    if (bind_code >= MOUSE_BIND_BASE) {
        switch (bind_code) {
            case MOUSE_BIND_LMB: return "Mouse Left";
            case MOUSE_BIND_MMB: return "Mouse Middle";
            case MOUSE_BIND_RMB: return "Mouse Right";
            case MOUSE_BIND_X1:  return "Mouse 4";
            case MOUSE_BIND_X2:  return "Mouse 5";
            case MOUSE_BIND_WHEEL_UP: return "Wheel Up";
            case MOUSE_BIND_WHEEL_DOWN: return "Wheel Down";
            case MOUSE_BIND_WHEEL_LEFT: return "Wheel Left";
            case MOUSE_BIND_WHEEL_RIGHT: return "Wheel Right";
            default: return "Mouse";
        }
    }
    const char* name = SDL_GetScancodeName((SDL_Scancode)bind_code);
    return (name && name[0]) ? name : "Unknown";
}

const char* get_pad_name(int pad_btn) {
    switch (pad_btn) {
        case SDL_CONTROLLER_BUTTON_A: return "A / Cross";
        case SDL_CONTROLLER_BUTTON_B: return "B / Circle";
        case SDL_CONTROLLER_BUTTON_X: return "X / Square";
        case SDL_CONTROLLER_BUTTON_Y: return "Y / Triangle";
        case SDL_CONTROLLER_BUTTON_BACK: return "Back / View";
        case SDL_CONTROLLER_BUTTON_GUIDE: return "Guide";
        case SDL_CONTROLLER_BUTTON_START: return "Start / Menu";
        case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "LS Click";
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "RS Click";
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "LB / L1";
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "RB / R1";
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return "D-Pad Up";
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "D-Pad Down";
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "D-Pad Left";
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "D-Pad Right";
        case PAD_BIND_LT: return "LT / L2";
        case PAD_BIND_RT: return "RT / R2";
        default: return "None";
    }
}

void GameConfig::reset_to_defaults() {
    *this = GameConfig();
}

bool GameConfig::load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[256];
    char section[64] = "";

    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\r' || *p == '\n' || *p == '\0') continue;

        if (*p == '[') {
            char *end = strchr(p, ']');
            if (end) {
                *end = '\0';
                strncpy(section, p + 1, sizeof(section) - 1);
            }
            continue;
        }

        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;

        auto trim = [](char *s) {
            while (*s == ' ' || *s == '\t') s++;
            char *end = s + strlen(s) - 1;
            while (end > s && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) {
                *end = '\0';
                end--;
            }
            return s;
        };

        key = trim(key);
        val = trim(val);

        if (strcmp(section, "Graphics") == 0) {
            if (strcmp(key, "width") == 0) width = atoi(val);
            else if (strcmp(key, "height") == 0) height = atoi(val);
            else if (strcmp(key, "fullscreen") == 0) fullscreen = atoi(val) != 0;
            else if (strcmp(key, "vsync") == 0) vsync = atoi(val) != 0;
            else if (strcmp(key, "fps_limit") == 0) fps_limit = atoi(val);
            else if (strcmp(key, "vblank_hz") == 0) vblank_hz = atoi(val);
            else if (strcmp(key, "msaa") == 0) msaa = atoi(val);
            else if (strcmp(key, "anisotropic") == 0) anisotropic = atoi(val);
            else if (strcmp(key, "gpu_preference") == 0) gpu_preference = atoi(val);
        } else if (strcmp(section, "Audio") == 0) {
            if (strcmp(key, "master_volume") == 0) master_volume = atoi(val);
            else if (strcmp(key, "music_volume") == 0) music_volume = atoi(val);
            else if (strcmp(key, "sfx_volume") == 0) sfx_volume = atoi(val);
        } else if (strcmp(section, "Controls") == 0) {
            if (strcmp(key, "key_up") == 0) key_up = atoi(val);
            else if (strcmp(key, "key_down") == 0) key_down = atoi(val);
            else if (strcmp(key, "key_left") == 0) key_left = atoi(val);
            else if (strcmp(key, "key_right") == 0) key_right = atoi(val);
            else if (strcmp(key, "key_jump") == 0) key_jump = atoi(val);
            else if (strcmp(key, "key_attack") == 0) key_attack = atoi(val);
            else if (strcmp(key, "key_block") == 0) key_block = atoi(val);
            else if (strcmp(key, "key_crouch") == 0) key_crouch = atoi(val);
            else if (strcmp(key, "key_walk") == 0) key_walk = atoi(val);
            else if (strcmp(key, "key_pause") == 0) key_pause = atoi(val);
            else if (strcmp(key, "pad_jump") == 0) pad_jump = atoi(val);
            else if (strcmp(key, "pad_attack") == 0) pad_attack = atoi(val);
            else if (strcmp(key, "pad_block") == 0) pad_block = atoi(val);
            else if (strcmp(key, "pad_crouch") == 0) pad_crouch = atoi(val);
            else if (strcmp(key, "pad_walk") == 0) pad_walk = atoi(val);
            else if (strcmp(key, "pad_pause") == 0) pad_pause = atoi(val);
        }
    }

    fclose(f);
    return true;
}

bool GameConfig::save(const char *path) const {
    FILE *f = fopen(path, "w");
    if (!f) return false;

    fprintf(f, "[Graphics]\n");
    fprintf(f, "width = %d\n", width);
    fprintf(f, "height = %d\n", height);
    fprintf(f, "fullscreen = %d\n", fullscreen ? 1 : 0);
    fprintf(f, "vsync = %d\n", vsync ? 1 : 0);
    fprintf(f, "fps_limit = %d\n", fps_limit);
    fprintf(f, "vblank_hz = %d\n", vblank_hz);
    fprintf(f, "msaa = %d\n", msaa);
    fprintf(f, "anisotropic = %d\n", anisotropic);
    fprintf(f, "gpu_preference = %d\n\n", gpu_preference);

    fprintf(f, "[Audio]\n");
    fprintf(f, "master_volume = %d\n", master_volume);
    fprintf(f, "music_volume = %d\n", music_volume);
    fprintf(f, "sfx_volume = %d\n\n", sfx_volume);

    fprintf(f, "[Controls]\n");
    fprintf(f, "key_up = %d\n", key_up);
    fprintf(f, "key_down = %d\n", key_down);
    fprintf(f, "key_left = %d\n", key_left);
    fprintf(f, "key_right = %d\n", key_right);
    fprintf(f, "key_jump = %d\n", key_jump);
    fprintf(f, "key_attack = %d\n", key_attack);
    fprintf(f, "key_block = %d\n", key_block);
    fprintf(f, "key_crouch = %d\n", key_crouch);
    fprintf(f, "key_walk = %d\n", key_walk);
    fprintf(f, "key_pause = %d\n", key_pause);
    fprintf(f, "pad_jump = %d\n", pad_jump);
    fprintf(f, "pad_attack = %d\n", pad_attack);
    fprintf(f, "pad_block = %d\n", pad_block);
    fprintf(f, "pad_crouch = %d\n", pad_crouch);
    fprintf(f, "pad_walk = %d\n", pad_walk);
    fprintf(f, "pad_pause = %d\n", pad_pause);

    fclose(f);
    return true;
}
