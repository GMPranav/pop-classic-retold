#pragma once

#include "heap.h"
#include "memory.h"
#include <xbox.h>
#include <cstdint>
#include <cassert>
#include <utility>
#include <mutex>

#define OBJECT_SIGNATURE           0x58424F58u
#define GUEST_INVALID_HANDLE_VALUE 0xFFFFFFFF

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS             0x00000000
#endif
#ifndef STATUS_WAIT_0
#define STATUS_WAIT_0              0x00000000
#endif
#ifndef STATUS_TIMEOUT
#define STATUS_TIMEOUT             0x00000102
#endif
#ifndef STATUS_USER_APC
#define STATUS_USER_APC            0x000000C0
#endif
#ifndef STATUS_FAIL_CHECK
#define STATUS_FAIL_CHECK          0xC0000229
#endif
#ifndef INFINITE
#define INFINITE                   0xFFFFFFFF
#endif

struct KernelObject
{
    virtual ~KernelObject() = default;

    virtual uint32_t Wait(uint32_t timeout)
    {
        (void)timeout;
        return STATUS_SUCCESS;
    }
};

template<typename T, typename... Args>
inline T* CreateKernelObject(Args&&... args)
{
    static_assert(std::is_base_of_v<KernelObject, T>);
    return g_userHeap.AllocPhysical<T>(std::forward<Args>(args)...);
}

extern std::mutex g_kernelLock;

template<typename T>
inline T* QueryKernelObject(XDISPATCHER_HEADER& header)
{
    std::lock_guard<std::mutex> guard{ g_kernelLock };
    if (header.WaitListHead.Flink != OBJECT_SIGNATURE)
    {
        auto* obj = CreateKernelObject<T>(reinterpret_cast<typename T::guest_type*>(&header));
        header.WaitListHead.Blink = g_memory.MapVirtual(obj);
        header.WaitListHead.Flink = OBJECT_SIGNATURE;

        return obj;
    }

    return static_cast<T*>(g_memory.Translate(header.WaitListHead.Blink.get()));
}

template<typename T = KernelObject>
inline T* GetKernelObject(uint32_t handle)
{
    if (handle == GUEST_INVALID_HANDLE_VALUE || handle == 0)
        return nullptr;
    return reinterpret_cast<T*>(g_memory.Translate(handle));
}

uint32_t GetKernelHandle(KernelObject* obj);
void DestroyKernelObject(KernelObject* obj);
void DestroyKernelObject(uint32_t handle);

bool IsKernelObject(uint32_t handle);
bool IsKernelObject(void* obj);
