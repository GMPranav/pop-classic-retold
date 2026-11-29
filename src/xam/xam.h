#pragma once

#include "kernel/xdm.h"
#include <xbox.h>
#include <vector>
#include <tuple>

#define XAMINPUT_GAMEPAD_DPAD_UP        0x0001
#define XAMINPUT_GAMEPAD_DPAD_DOWN      0x0002
#define XAMINPUT_GAMEPAD_DPAD_LEFT      0x0004
#define XAMINPUT_GAMEPAD_DPAD_RIGHT     0x0008
#define XAMINPUT_GAMEPAD_START          0x0010
#define XAMINPUT_GAMEPAD_BACK           0x0020
#define XAMINPUT_GAMEPAD_LEFT_THUMB     0x0040
#define XAMINPUT_GAMEPAD_RIGHT_THUMB    0x0080
#define XAMINPUT_GAMEPAD_LEFT_SHOULDER  0x0100
#define XAMINPUT_GAMEPAD_RIGHT_SHOULDER 0x0200
#define XAMINPUT_GAMEPAD_A              0x1000
#define XAMINPUT_GAMEPAD_B              0x2000
#define XAMINPUT_GAMEPAD_X              0x4000
#define XAMINPUT_GAMEPAD_Y              0x8000

struct XamListener final : KernelObject
{
    uint64_t areas{};
    std::vector<std::tuple<uint32_t, uint32_t>> notifications;

    XamListener(uint64_t a) : areas(a) {}
};

struct XamEnumeratorBase : KernelObject
{
    virtual uint32_t Next(void* buffer) = 0;
};

// Input
uint32_t XamInputGetState(uint32_t userIndex, uint32_t flags, XAMINPUT_STATE* state);
uint32_t XamInputSetState(uint32_t userIndex, void* vibration);
uint32_t XamInputGetKeystrokeEx(be<uint32_t>* pdwUserIndex, uint32_t flags, void* keystroke);

// User & System
uint32_t XamUserGetName(uint32_t userIndex, char* buffer, uint32_t length);
uint32_t XamUserGetSigninState(uint32_t userIndex);
uint32_t XamUserGetXUID(uint32_t userIndex, be<uint64_t>* xuid);
uint32_t XamUserReadProfileSettings(uint32_t titleId, uint32_t userIndex, uint32_t numSettingIds, const be<uint32_t>* settingIds, be<uint32_t>* bufferSize, void* buffer, void* overlapped);
uint32_t XamGetSystemVersion();
uint32_t XGetLanguage();
uint32_t XGetGameRegion();
uint32_t XGetAVPack();
void XGetVideoMode(XVIDEO_MODE* vm);

// Notifications
uint32_t XamNotifyCreateListener(uint64_t areas, uint32_t flags);
bool XNotifyGetNext(uint32_t hNotification, uint32_t dwMsgFilter, be<uint32_t>* pdwId, be<uint32_t>* pParam);

// Content / Saves
uint32_t XamContentCreateEx(uint32_t userIndex, const char* rootName, void* contentData, uint32_t creationDisposition, void* licenseMask, void* deviceID, uint32_t flags, uint32_t extraBytes, void* overlapped);
void XamContentDelete(const char* rootName, void* contentData, void* overlapped);
uint32_t XamContentClose(const char* rootName, void* overlapped);
uint32_t XamContentGetLicenseMask(be<uint32_t>* mask, void* overlapped);
uint32_t XamContentGetDeviceState(uint32_t deviceID, void* overlapped);
uint32_t XamContentGetDeviceData(uint32_t deviceID, void* deviceData);

// Stats & Achievements
uint32_t XamUserCreateStatsEnumerator(uint32_t titleId, uint32_t userIndex, uint32_t numStats, void* statSpecs, be<uint32_t>* handle);
uint32_t XamUserCreateAchievementEnumerator(uint32_t titleId, uint32_t userIndex, uint32_t startingIndex, uint32_t count, be<uint32_t>* handle);
uint32_t XamEnumerate(uint32_t handle, void* buffer, uint32_t bufferSize, be<uint32_t>* itemsReturned, void* overlapped);

// Memory
uint32_t XamAlloc(uint32_t pool, uint32_t size, be<uint32_t>* address);
void XamFree(uint32_t address);

// UI Popups
void XamShowSigninUI(uint32_t numUsers, uint32_t flags);
void XamShowGamerCardUIForXUID(uint32_t userIndex, uint64_t xuid);
void XamShowAchievementsUI(uint32_t userIndex, uint32_t titleId);
void XamShowMarketplaceUI(uint32_t userIndex, uint32_t entryType, uint64_t offerId, uint32_t contentCategories);
uint32_t XamShowDeviceSelectorUI(uint32_t userIndex, uint32_t contentType, uint32_t contentFlags, uint64_t totalRequested, be<uint32_t>* deviceId, void* overlapped);
void XamShowMessageBoxUI(uint32_t userIndex, const wchar_t* title, const wchar_t* text, uint32_t numButtons, void* buttonLabels, uint32_t defaultButton, uint32_t flags, void* result, void* overlapped);
void XamShowMessageBoxUIEx();

// Loader & Session
void XamLoaderLaunchTitle(const char* titlePath, void* flags);
void XamLoaderTerminateTitle();
void XamGetExecutionId(void* executionId);
uint32_t XamSessionCreateHandle(void* session);
uint32_t XamSessionRefObjByHandle(uint32_t handle, void** session);
uint32_t XMsgStartIORequest(uint32_t app, uint32_t message, void* lpOverlapped, void* buffer, uint32_t szBuffer);
uint32_t XMsgInProcessCall(uint32_t app, uint32_t message, void* buffer, uint32_t szBuffer);

// Network
uint32_t NetDll_WSAStartup(uint32_t version, void* wsaData);
uint32_t NetDll_WSACleanup();
