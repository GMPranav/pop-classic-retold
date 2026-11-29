#pragma once

// Shared between the PM4 command processor (gpu.cpp) and the OpenGL backend (gl_renderer.cpp).

#include <cstdint>
#include <vector>
#include <algorithm>
#include "kernel/memory.h"

extern uint32_t g_gpuRegisters[0x10000];
extern bool g_aluConstDirty;
extern uint32_t g_aluConstDirtyMin;
extern uint32_t g_aluConstDirtyMax;

inline void MarkAluConstDirty(uint32_t dwordOffset, uint32_t count)
{
    if (dwordOffset >= 512 * 4) return;
    uint32_t end = std::min(dwordOffset + count, 512u * 4u);
    if (!g_aluConstDirty) {
        g_aluConstDirtyMin = dwordOffset;
        g_aluConstDirtyMax = end;
        g_aluConstDirty = true;
    } else {
        if (dwordOffset < g_aluConstDirtyMin) g_aluConstDirtyMin = dwordOffset;
        if (end > g_aluConstDirtyMax) g_aluConstDirtyMax = end;
    }
}

enum : uint32_t {
    REG_ALU_CONST_BASE   = 0x4000,
    REG_FETCH_CONST_BASE = 0x4800,
    REG_BOOL_CONST_BASE  = 0x4900,
    REG_LOOP_CONST_BASE  = 0x4908,
    REG_REGISTERS_BASE   = 0x2000,
    REG_RB_SURFACE_INFO  = 0x2000,
    REG_RB_COLOR_INFO    = 0x2001,
    REG_RB_DEPTH_INFO    = 0x2002,
    REG_PA_SC_WIN_OFFSET = 0x2080,
    REG_PA_SC_WIN_SCISS_TL = 0x2081,
    REG_PA_SC_WIN_SCISS_BR = 0x2082,
    REG_VGT_MAX_VTX_INDX = 0x2100,
    REG_VGT_MIN_VTX_INDX = 0x2101,
    REG_VGT_INDX_OFFSET  = 0x2102,
    REG_RB_COLOR_MASK    = 0x2104,
    REG_RB_BLEND_RED     = 0x2105,
    REG_RB_ALPHA_REF     = 0x210E,
    REG_PA_CL_VPORT_XSCALE = 0x210F,
    REG_PA_CL_VPORT_XOFFSET = 0x2110,
    REG_PA_CL_VPORT_YSCALE = 0x2111,
    REG_PA_CL_VPORT_YOFFSET = 0x2112,
    REG_PA_CL_VPORT_ZSCALE = 0x2113,
    REG_PA_CL_VPORT_ZOFFSET = 0x2114,
    REG_SQ_PROGRAM_CNTL  = 0x2180,
    REG_VGT_DMA_BASE     = 0x21FA,
    REG_VGT_DMA_SIZE     = 0x21FB,
    REG_VGT_DRAW_INIT    = 0x21FC,
    REG_RB_DEPTHCONTROL  = 0x2200,
    REG_RB_BLENDCONTROL0 = 0x2201,
    REG_RB_COLORCONTROL  = 0x2202,
    REG_PA_CL_CLIP_CNTL  = 0x2204,
    REG_PA_SU_SC_MODE    = 0x2205,
    REG_PA_CL_VTE_CNTL   = 0x2206,
    REG_RB_MODECONTROL   = 0x2208,
    REG_RB_COPY_CONTROL  = 0x2318,
    REG_RB_COPY_DEST_BASE = 0x2319,
    REG_RB_COPY_DEST_PITCH = 0x231A,
    REG_RB_COPY_DEST_INFO = 0x231B,
    REG_RB_DEPTH_CLEAR   = 0x231D,
    REG_RB_COLOR_CLEAR   = 0x231E,
};

struct GpuShader {
    std::vector<uint32_t> ucode; // host-endian dwords
    uint64_t hash = 0;
    bool isPixel = false;
};
extern GpuShader g_activeShader[2]; // [0]=vertex, [1]=pixel

inline uint8_t* GpuPhysPtr(uint32_t phys)
{
    return g_memory.base + (0xA0000000u | (phys & 0x1FFFFFFFu));
}

struct SDL_Window;

// ---- OpenGL backend (all calls must come from the GPU thread) ----
bool GlrInit(SDL_Window* window, void* glContext);
void GlrDraw(uint32_t drawInitiator, uint32_t dmaBase, uint32_t dmaSizeReg);
void GlrResolve();
// fetchBE: the 6-dword texture fetch constant describing the front buffer (big-endian, as in guest memory)
void GlrPresent(const uint32_t fetchHost[6], uint32_t fbPhys, uint32_t w, uint32_t h);
