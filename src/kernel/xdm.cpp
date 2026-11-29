#include "xdm.h"

std::mutex g_kernelLock;

void DestroyKernelObject(KernelObject* obj)
{
    if (!obj) return;
    obj->~KernelObject();
    g_userHeap.Free(obj);
}

uint32_t GetKernelHandle(KernelObject* obj)
{
    if (!obj) return GUEST_INVALID_HANDLE_VALUE;
    return g_memory.MapVirtual(obj);
}

void DestroyKernelObject(uint32_t handle)
{
    if (handle == GUEST_INVALID_HANDLE_VALUE || handle == 0) return;
    DestroyKernelObject(GetKernelObject(handle));
}

bool IsKernelObject(uint32_t handle)
{
    return (handle & 0x80000000) != 0;
}

bool IsKernelObject(void* obj)
{
    if (!obj) return false;
    return IsKernelObject(g_memory.MapVirtual(obj));
}
