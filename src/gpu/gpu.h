#pragma once

#include "xam/xam.h"
#include <cstdint>
#include <atomic>

struct GpuFramebuffer {
    uint32_t address = 0;
    uint32_t width = 1280;
    uint32_t height = 720;
    std::atomic<bool> updated{ false };
};
extern GpuFramebuffer g_frontbuffer;

void GpuShutdown();

uint32_t VdInitializeEngines(uint32_t a1, void* a2);
void VdInitializeRingBuffer(void* a1, uint32_t a2);
void VdEnableRingBufferRPtrWriteBack(void* a1, uint32_t a2);
void VdSetSystemCommandBufferGpuIdentifierAddress(void* a1);
void VdShutdownEngines();
void VdQueryVideoMode(XVIDEO_MODE* vm);
void VdGetCurrentDisplayInformation(void* a1);
uint32_t VdSetDisplayMode(void* a1);
void VdSetGraphicsInterruptCallback(void* callback, void* context);
uint32_t VdIsHSIOTrainingSucceeded();
void VdGetCurrentDisplayGamma(void* a1);
uint32_t VdQueryVideoFlags();
uint32_t VdCallGraphicsNotificationRoutines(uint32_t a1, uint32_t a2);
uint32_t VdInitializeScalerCommandBuffer(void* a1, uint32_t a2, void* a3);
uint32_t VdRetrainEDRAM();
uint32_t VdRetrainEDRAMWorker();
uint32_t VdPersistDisplay(uint32_t a1, uint32_t* a2);
void VdSwap(
    void* buffer_ptr,
    void* fetch_ptr,
    void* unk2,
    void* unk3,
    void* unk4,
    uint32_t* frontbuffer_ptr,
    uint32_t* texture_format_ptr,
    uint32_t* color_space_ptr,
    uint32_t* width,
    uint32_t* height
);
void VdGetSystemCommandBuffer(void* a1, void* a2);
uint32_t VdEnableDisableClockGating(uint32_t a1);

void GpuMmStore32(uint32_t addr, uint32_t val, uint8_t* base);
void GpuUpdateReadPointer(uint32_t val);

struct SDL_Window;
// Starts the GPU thread (command processor + OpenGL backend). The GL context must NOT be current
// on any other thread when this is called; the GPU thread makes it current.
void GpuStartRenderer(SDL_Window* window, void* glContext);
