#include <cstdlib>
#include "xam.h"
#include "kernel/memory.h"
#include "kernel/heap.h"
#include <SDL2/SDL.h>
#include <cstring>
#include <cstdio>
#include <atomic>
#include <deque>
#include <mutex>
#include <utility>

static std::atomic<uint32_t> g_packetNumber{ 1 };
static SDL_GameController* g_controller = nullptr;

static void EnsureControllerInitialized()
{
    if (!g_controller) {
        for (int i = 0; i < SDL_NumJoysticks(); i++) {
            if (SDL_IsGameController(i)) {
                g_controller = SDL_GameControllerOpen(i);
                if (g_controller) {
                    printf("[+] Connected Game Controller: %s\n", SDL_GameControllerName(g_controller));
                    break;
                }
            }
        }
    }
}

struct PadState {
    uint16_t buttons = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    uint8_t lt = 0, rt = 0;
};

// Samples the SDL game controller and the keyboard (merged) into an Xbox 360 pad state.
static PadState PollPad()
{
    PadState ps;
    EnsureControllerInitialized();
    uint16_t& buttons = ps.buttons;
    int16_t &lx = ps.lx, &ly = ps.ly, &rx = ps.rx, &ry = ps.ry;
    uint8_t &lt = ps.lt, &rt = ps.rt;

    // Read SDL Game Controller if present
    if (g_controller && SDL_GameControllerGetAttached(g_controller))
    {
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_DPAD_UP))    buttons |= XAMINPUT_GAMEPAD_DPAD_UP;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_DPAD_DOWN))  buttons |= XAMINPUT_GAMEPAD_DPAD_DOWN;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_DPAD_LEFT))  buttons |= XAMINPUT_GAMEPAD_DPAD_LEFT;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) buttons |= XAMINPUT_GAMEPAD_DPAD_RIGHT;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_START))      buttons |= XAMINPUT_GAMEPAD_START;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_BACK))       buttons |= XAMINPUT_GAMEPAD_BACK;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_LEFTSTICK))  buttons |= XAMINPUT_GAMEPAD_LEFT_THUMB;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_RIGHTSTICK)) buttons |= XAMINPUT_GAMEPAD_RIGHT_THUMB;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_LEFTSHOULDER))  buttons |= XAMINPUT_GAMEPAD_LEFT_SHOULDER;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) buttons |= XAMINPUT_GAMEPAD_RIGHT_SHOULDER;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_A))          buttons |= XAMINPUT_GAMEPAD_A;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_B))          buttons |= XAMINPUT_GAMEPAD_B;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_X))          buttons |= XAMINPUT_GAMEPAD_X;
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_Y))          buttons |= XAMINPUT_GAMEPAD_Y;

        lx = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTX);
        ly = -SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTY);
        rx = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_RIGHTX);
        ry = -SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_RIGHTY);

        int16_t rawLt = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        int16_t rawRt = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        lt = rawLt > 0 ? (uint8_t)(rawLt / 128) : 0;
        rt = rawRt > 0 ? (uint8_t)(rawRt / 128) : 0;
    }

    // Keyboard Fallback / Simultaneous Input
    const Uint8* keys = SDL_GetKeyboardState(NULL);
    if (keys)
    {
        if (keys[SDL_SCANCODE_UP] || keys[SDL_SCANCODE_W])       { buttons |= XAMINPUT_GAMEPAD_DPAD_UP; ly = 32767; }
        if (keys[SDL_SCANCODE_DOWN] || keys[SDL_SCANCODE_S])     { buttons |= XAMINPUT_GAMEPAD_DPAD_DOWN; ly = -32768; }
        if (keys[SDL_SCANCODE_LEFT] || keys[SDL_SCANCODE_A])     { buttons |= XAMINPUT_GAMEPAD_DPAD_LEFT; lx = -32768; }
        if (keys[SDL_SCANCODE_RIGHT] || keys[SDL_SCANCODE_D])    { buttons |= XAMINPUT_GAMEPAD_DPAD_RIGHT; lx = 32767; }
        if (keys[SDL_SCANCODE_SPACE] || keys[SDL_SCANCODE_Z])    buttons |= XAMINPUT_GAMEPAD_A; // Jump
        if (keys[SDL_SCANCODE_ESCAPE] || keys[SDL_SCANCODE_X])   buttons |= XAMINPUT_GAMEPAD_B; // Crouch / Roll / Cancel
        if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_C])   buttons |= XAMINPUT_GAMEPAD_X; // Action / Sword
        if (keys[SDL_SCANCODE_V])                                buttons |= XAMINPUT_GAMEPAD_Y;
        if (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_Q])   { buttons |= XAMINPUT_GAMEPAD_LEFT_SHOULDER; lt = 255; } // Careful step
        if (keys[SDL_SCANCODE_E])                                { buttons |= XAMINPUT_GAMEPAD_RIGHT_SHOULDER; rt = 255; }
        if (keys[SDL_SCANCODE_RETURN])                           buttons |= XAMINPUT_GAMEPAD_START;
        if (keys[SDL_SCANCODE_BACKSPACE])                        buttons |= XAMINPUT_GAMEPAD_BACK;
    }

    // Debug aid: POP_AUTOPRESS=<period> holds A (then Start) for a burst every <period> polls (headless exploration).
    {
        static int s_autoPeriod = -1;
        static unsigned s_autoPoll = 0;
        if (s_autoPeriod < 0) { const char* e = getenv("POP_AUTOPRESS"); s_autoPeriod = e ? atoi(e) : 0; }
        if (s_autoPeriod > 0) {
            static unsigned s_autoFrom = (unsigned)(getenv("POP_AUTOPRESS_FROM") ? atoi(getenv("POP_AUTOPRESS_FROM")) : 0);
            static unsigned s_autoTo = (unsigned)(getenv("POP_AUTOPRESS_TO") ? atoi(getenv("POP_AUTOPRESS_TO")) : 0xFFFFFFFFu);
            unsigned pn = s_autoPoll++;
            unsigned ph = (pn < s_autoFrom || pn > s_autoTo) ? 1000000u : pn % (unsigned)s_autoPeriod;
            if (ph < (unsigned)s_autoPeriod / 3) buttons |= XAMINPUT_GAMEPAD_A;
            else if (ph >= (unsigned)s_autoPeriod / 2 && ph < (unsigned)s_autoPeriod * 3 / 4 && !getenv("POP_AUTOPRESS_NOSTART")) {
                uint32_t t = SDL_GetTicks();
                if (t >= 5000 && t <= 20000) buttons |= XAMINPUT_GAMEPAD_START;
            }
        }
    }
    // Debug aid: POP_SCRIPT="U:5000:150,A:6000:150" presses buttons (U D L R A B S=start) at <ms since launch>:<hold ms>.
    {
        static std::vector<std::tuple<char, uint32_t, uint32_t>> s_script;
        static bool s_init = false;
        if (!s_init) {
            s_init = true;
            if (const char* e = getenv("POP_SCRIPT")) {
                const char* p = e;
                while (*p) {
                    char c = *p; unsigned st = 0, ln = 0; int n = 0;
                    if (sscanf(p, "%c:%u:%u%n", &c, &st, &ln, &n) >= 3 && n > 0) { s_script.emplace_back(c, st, ln); p += n; }
                    else break;
                    if (*p == ',') p++;
                }
            }
        }
        uint32_t t = SDL_GetTicks();
        for (auto& [c, st, ln] : s_script) {
            if (t < st || t >= st + ln) continue;
            switch (c) {
            case 'U': buttons |= XAMINPUT_GAMEPAD_DPAD_UP; ly = 32767; break;
            case 'D': buttons |= XAMINPUT_GAMEPAD_DPAD_DOWN; ly = -32768; break;
            case 'L': buttons |= XAMINPUT_GAMEPAD_DPAD_LEFT; lx = -32768; break;
            case 'R': buttons |= XAMINPUT_GAMEPAD_DPAD_RIGHT; lx = 32767; break;
            case 'A': buttons |= XAMINPUT_GAMEPAD_A; break;
            case 'B': buttons |= XAMINPUT_GAMEPAD_B; break;
            case 'S': buttons |= XAMINPUT_GAMEPAD_START; break;
            }
        }
    }
    return ps;
}

uint32_t XamInputGetState(uint32_t userIndex, uint32_t flags, XAMINPUT_STATE* state)
{
    (void)flags;
    if (userIndex != 0 || !state) {
        return 0x0000048F; // ERROR_DEVICE_NOT_CONNECTED
    }

    memset(state, 0, sizeof(*state));
    // The guest reads this struct big-endian.
    state->dwPacketNumber = ByteSwap(g_packetNumber.fetch_add(1));

    PadState ps = PollPad();
    state->Gamepad.wButtons = ByteSwap(ps.buttons);
    state->Gamepad.bLeftTrigger = ps.lt;
    state->Gamepad.bRightTrigger = ps.rt;
    state->Gamepad.sThumbLX = ByteSwap(ps.lx);
    state->Gamepad.sThumbLY = ByteSwap(ps.ly);
    state->Gamepad.sThumbRX = ByteSwap(ps.rx);
    state->Gamepad.sThumbRY = ByteSwap(ps.ry);

    return 0; // ERROR_SUCCESS
}

uint32_t XamInputSetState(uint32_t userIndex, void* vibration)
{
    (void)userIndex;
    if (g_controller && vibration) {
        uint16_t* vib = (uint16_t*)vibration;
        SDL_GameControllerRumble(g_controller, ByteSwap(vib[0]), ByteSwap(vib[1]), 100);
    }
    return 0;
}

// Keystroke events (menu navigation): generated by diffing the polled pad state between calls.
// Layout of XINPUT_KEYSTROKE (big-endian): u16 VirtualKey, u16 Unicode, u16 Flags, u8 UserIndex, u8 HidCode.
uint32_t XamInputGetKeystrokeEx(be<uint32_t>* pdwUserIndex, uint32_t flags, void* keystroke)
{
    (void)flags;
    struct Mapping { uint32_t mask; uint16_t vk; };
    static const Mapping kMap[] = {
        { XAMINPUT_GAMEPAD_A, 0x5800 }, { XAMINPUT_GAMEPAD_B, 0x5801 }, { XAMINPUT_GAMEPAD_X, 0x5802 },
        { XAMINPUT_GAMEPAD_Y, 0x5803 }, { XAMINPUT_GAMEPAD_RIGHT_SHOULDER, 0x5804 }, { XAMINPUT_GAMEPAD_LEFT_SHOULDER, 0x5805 },
        { XAMINPUT_GAMEPAD_DPAD_UP, 0x5810 }, { XAMINPUT_GAMEPAD_DPAD_DOWN, 0x5811 }, { XAMINPUT_GAMEPAD_DPAD_LEFT, 0x5812 },
        { XAMINPUT_GAMEPAD_DPAD_RIGHT, 0x5813 }, { XAMINPUT_GAMEPAD_START, 0x5814 }, { XAMINPUT_GAMEPAD_BACK, 0x5815 },
        { XAMINPUT_GAMEPAD_LEFT_THUMB, 0x5816 }, { XAMINPUT_GAMEPAD_RIGHT_THUMB, 0x5817 },
        { 0x10000, 0x5820 }, { 0x20000, 0x5821 }, { 0x40000, 0x5822 }, { 0x80000, 0x5823 }, // left stick up/down/right/left
    };
    constexpr size_t kCount = sizeof(kMap) / sizeof(kMap[0]);
    constexpr uint16_t KEYDOWN = 1, KEYUP = 2, REPEAT = 4;

    static std::mutex s_mutex;
    static uint32_t s_prev = 0;
    static uint32_t s_downAt[kCount] = {}, s_repeatAt[kCount] = {};
    static std::deque<std::pair<uint16_t, uint16_t>> s_events;
    std::lock_guard<std::mutex> lock(s_mutex);

    PadState ps = PollPad();
    uint32_t cur = ps.buttons;
    if (ps.ly > 16000) cur |= 0x10000;
    if (ps.ly < -16000) cur |= 0x20000;
    if (ps.lx > 16000) cur |= 0x40000;
    if (ps.lx < -16000) cur |= 0x80000;

    uint32_t now = SDL_GetTicks();
    for (size_t i = 0; i < kCount; i++) {
        uint32_t m = kMap[i].mask;
        bool was = (s_prev & m) != 0, is = (cur & m) != 0;
        if (is && !was) { s_events.push_back({ kMap[i].vk, KEYDOWN }); s_downAt[i] = s_repeatAt[i] = now; }
        else if (!is && was) { s_events.push_back({ kMap[i].vk, KEYUP }); }
        else if (is && was && now - s_downAt[i] > 500 && now - s_repeatAt[i] > 100) {
            s_events.push_back({ kMap[i].vk, (uint16_t)(KEYDOWN | REPEAT) });
            s_repeatAt[i] = now;
        }
    }
    s_prev = cur;
    if (s_events.size() > 32) s_events.erase(s_events.begin(), s_events.end() - 32);

    {
        static unsigned s_polls = 0;
        s_polls++;
        if (s_polls == 1 || (s_polls % 600) == 0) { printf("[xam] keystroke polls=%u events_queued=%zu\n", s_polls, s_events.size()); fflush(stdout); }
    }
    if (s_events.empty() || !keystroke) return 0x000010D2; // ERROR_EMPTY
    auto ev = s_events.front();
    s_events.pop_front();
    uint8_t* k = (uint8_t*)keystroke;
    uint16_t vk = ByteSwap(ev.first), zero = 0, fl = ByteSwap(ev.second);
    memcpy(k + 0, &vk, 2);
    memcpy(k + 2, &zero, 2);
    memcpy(k + 4, &fl, 2);
    k[6] = 0; // user index
    k[7] = 0; // hid code
    // Some callers pass the user index by value (e.g. 255) rather than a pointer.
    if ((uintptr_t)pdwUserIndex - (uintptr_t)g_memory.base >= 0x10000) *pdwUserIndex = 0;
    return 0; // ERROR_SUCCESS
}

uint32_t XamUserGetName(uint32_t userIndex, char* buffer, uint32_t length)
{
    if (userIndex == 0 && buffer && length > 6) {
        strncpy(buffer, "Prince", length);
        return 0;
    }
    return 0x00000525; // ERROR_NO_SUCH_USER
}

uint32_t XamUserGetSigninState(uint32_t userIndex)
{
    return (userIndex == 0) ? 1 : 0; // 1 = eXUserSigninState_SignedInLocally
}

uint32_t XamUserGetXUID(uint32_t userIndex, be<uint64_t>* xuid)
{
    if (userIndex == 0) {
        if (xuid) *xuid = 0x1000100010001000ULL;
        return 0;
    }
    return 0x00000525;
}

uint32_t XamUserReadProfileSettings(uint32_t titleId, uint32_t userIndex, uint32_t numSettingIds, const be<uint32_t>* settingIds, be<uint32_t>* bufferSize, void* buffer, void* overlapped)
{
    (void)titleId; (void)userIndex; (void)numSettingIds; (void)settingIds; (void)bufferSize; (void)buffer; (void)overlapped;
    return 0;
}

uint32_t XamGetSystemVersion()
{
    return 0x20449700;
}

uint32_t XGetLanguage()
{
    return 1; // XC_LANGUAGE_ENGLISH
}

uint32_t XGetGameRegion()
{
    return 0x03FF; // Region Free
}

uint32_t XGetAVPack()
{
    return 6; // XC_AVPACK_HDTV
}

void XGetVideoMode(XVIDEO_MODE* vm)
{
    if (vm) {
        *vm = {};
        vm->DisplayWidth = 1280;
        vm->DisplayHeight = 720;
        vm->IsInterlaced = 0;
        vm->IsWidescreen = 1;
        vm->IsHighDefinition = 1;
        vm->RefreshRate = 0x42700000; // 60.0f
        vm->VideoStandard = 1;
        vm->Unknown4A = 0x4A;
        vm->Unknown01 = 0x01;
    }
}

uint32_t XamNotifyCreateListener(uint64_t areas, uint32_t flags)
{
    (void)flags;
    XamListener* listener = CreateKernelObject<XamListener>(areas);
    // XN_SYS_SIGNINCHANGED (0x0A): param = mask of signed-in users (user 0). Titles learn about the
    // active controller/profile only through this notification.
    listener->notifications.push_back({ 0x0000000A, 0x00000001 });
    return GetKernelHandle(listener);
}

bool XNotifyGetNext(uint32_t hNotification, uint32_t dwMsgFilter, be<uint32_t>* pdwId, be<uint32_t>* pParam)
{
    XamListener* listener = GetKernelObject<XamListener>(hNotification);
    if (!listener) return false;

    if (dwMsgFilter == 0) {
        if (!listener->notifications.empty()) {
            auto item = listener->notifications.front();
            listener->notifications.erase(listener->notifications.begin());
            if (pdwId) *pdwId = std::get<0>(item);
            if (pParam) *pParam = std::get<1>(item);
            return true;
        }
    } else {
        for (auto it = listener->notifications.begin(); it != listener->notifications.end(); ++it) {
            if (std::get<0>(*it) == dwMsgFilter) {
                if (pdwId) *pdwId = std::get<0>(*it);
                if (pParam) *pParam = std::get<1>(*it);
                listener->notifications.erase(it);
                return true;
            }
        }
    }
    return false;
}

uint32_t XamContentCreateEx(uint32_t userIndex, const char* rootName, void* contentData, uint32_t creationDisposition, void* licenseMask, void* deviceID, uint32_t flags, uint32_t extraBytes, void* overlapped)
{
    (void)userIndex; (void)rootName; (void)contentData; (void)creationDisposition; (void)licenseMask; (void)deviceID; (void)flags; (void)extraBytes; (void)overlapped;
    return 0;
}

void XamContentDelete(const char* rootName, void* contentData, void* overlapped)
{
    (void)rootName; (void)contentData; (void)overlapped;
}

uint32_t XamContentClose(const char* rootName, void* overlapped)
{
    (void)rootName; (void)overlapped;
    return 0;
}

uint32_t XamContentGetLicenseMask(be<uint32_t>* mask, void* overlapped)
{
    (void)overlapped;
    if (mask) *mask = 0xFFFFFFFF; // bit 0 set = full (non-trial) license
    return 0;
}

uint32_t XamContentGetDeviceState(uint32_t deviceID, void* overlapped)
{
    (void)deviceID; (void)overlapped;
    return 0;
}

uint32_t XamContentGetDeviceData(uint32_t deviceID, void* deviceData)
{
    (void)deviceID; (void)deviceData;
    return 0;
}

struct EmptyEnumerator final : XamEnumeratorBase
{
    uint32_t Next(void* buffer) override { (void)buffer; return 0; }
};

uint32_t XamUserCreateStatsEnumerator(uint32_t titleId, uint32_t userIndex, uint32_t numStats, void* statSpecs, be<uint32_t>* handle)
{
    (void)titleId; (void)userIndex; (void)numStats; (void)statSpecs;
    EmptyEnumerator* e = CreateKernelObject<EmptyEnumerator>();
    if (handle) *handle = GetKernelHandle(e);
    return 0;
}

uint32_t XamUserCreateAchievementEnumerator(uint32_t titleId, uint32_t userIndex, uint32_t startingIndex, uint32_t count, be<uint32_t>* handle)
{
    printf("[xam] CreateAchievementEnumerator count=%u\n", count); fflush(stdout);
    (void)titleId; (void)userIndex; (void)startingIndex; (void)count;
    EmptyEnumerator* e = CreateKernelObject<EmptyEnumerator>();
    if (handle) *handle = GetKernelHandle(e);
    return 0;
}

uint32_t XamEnumerate(uint32_t handle, void* buffer, uint32_t bufferSize, be<uint32_t>* itemsReturned, void* overlapped)
{
    (void)handle; (void)buffer; (void)bufferSize; (void)overlapped;
    if (itemsReturned) *itemsReturned = 0;
    return 0x00000103; // STATUS_PENDING or NO_MORE_FILES
}

uint32_t XamAlloc(uint32_t pool, uint32_t size, be<uint32_t>* address)
{
    (void)pool;
    void* ptr = g_userHeap.Alloc(size);
    if (address) *address = g_memory.MapVirtual(ptr);
    return 0;
}

void XamFree(uint32_t address)
{
    if (address) {
        g_userHeap.Free(g_memory.Translate(address));
    }
}

void XamShowSigninUI(uint32_t numUsers, uint32_t flags) { (void)numUsers; (void)flags; }
void XamShowGamerCardUIForXUID(uint32_t userIndex, uint64_t xuid) { (void)userIndex; (void)xuid; }
void XamShowAchievementsUI(uint32_t userIndex, uint32_t titleId) { (void)userIndex; (void)titleId; printf("[xam] XamShowAchievementsUI\n"); fflush(stdout); }
void XamShowMarketplaceUI(uint32_t userIndex, uint32_t entryType, uint64_t offerId, uint32_t contentCategories) { (void)userIndex; (void)entryType; (void)offerId; (void)contentCategories; }
uint32_t XamShowDeviceSelectorUI(uint32_t userIndex, uint32_t contentType, uint32_t contentFlags, uint64_t totalRequested, be<uint32_t>* deviceId, void* overlapped)
{
    (void)userIndex; (void)contentType; (void)contentFlags; (void)totalRequested; (void)overlapped;
    if (deviceId) *deviceId = 1;
    return 0;
}

void XamShowMessageBoxUI(uint32_t userIndex, const wchar_t* title, const wchar_t* text, uint32_t numButtons, void* buttonLabels, uint32_t defaultButton, uint32_t flags, void* result, void* overlapped)
{
    (void)userIndex; (void)title; (void)text; (void)numButtons; (void)buttonLabels; (void)defaultButton; (void)flags; (void)result; (void)overlapped;
}

void XamShowMessageBoxUIEx() {}

// "Return to Arcade" / quit: ask the main thread to close the window, then park the calling guest thread.
static void RequestQuitAndPark()
{
    SDL_Event ev{};
    ev.type = SDL_QUIT;
    SDL_PushEvent(&ev);
    for (;;) SDL_Delay(1000);
}

void XamLoaderLaunchTitle(const char* titlePath, void* flags) { (void)titlePath; (void)flags; printf("[xam] XamLoaderLaunchTitle -> quit\n"); fflush(stdout); RequestQuitAndPark(); }
void XamLoaderTerminateTitle() { printf("[xam] XamLoaderTerminateTitle -> quit\n"); fflush(stdout); RequestQuitAndPark(); }
void XamGetExecutionId(void* executionId) { (void)executionId; }

uint32_t XamSessionCreateHandle(void* session) { (void)session; return 1; }
uint32_t XamSessionRefObjByHandle(uint32_t handle, void** session) { (void)handle; if (session) *session = nullptr; return 0; }

uint32_t XMsgStartIORequest(uint32_t app, uint32_t message, void* lpOverlapped, void* buffer, uint32_t szBuffer)
{
    (void)app; (void)message; (void)lpOverlapped; (void)buffer; (void)szBuffer;
    return STATUS_SUCCESS;
}

uint32_t XMsgInProcessCall(uint32_t app, uint32_t message, void* buffer, uint32_t szBuffer)
{
    (void)app; (void)message; (void)buffer; (void)szBuffer;
    return STATUS_SUCCESS;
}

uint32_t NetDll_WSAStartup(uint32_t version, void* wsaData) { (void)version; (void)wsaData; return 0; }
uint32_t NetDll_WSACleanup() { return 0; }
