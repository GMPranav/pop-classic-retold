#pragma once

#include <o1heap.h>
#include <mutex>
#include <unordered_map>
#include <cstdint>
#include <cassert>
#include <algorithm>
#include <utility>

struct Heap
{
    std::mutex mutex;
    O1HeapInstance* heap = nullptr;

    std::mutex physicalMutex;
    O1HeapInstance* physicalHeap = nullptr;
    // aligned guest pointer -> raw o1heap pointer. Kept out of guest memory: the guest writes right below its allocations
    // (e.g. command-buffer link slots) and used to corrupt the pointer stored there.
    std::unordered_map<void*, void*> physicalRaw;
    // Virtual heap blocks are padded on both sides (guest over/underflows used to corrupt o1heap fragment headers):
    // user pointer -> {raw o1heap pointer, requested size}.
    std::unordered_map<void*, std::pair<void*, size_t>> virtualRaw;

    void Init();

    void* Alloc(size_t size);
    void* AllocPhysical(size_t size, size_t alignment = 0x1000);
    void Free(void* ptr);

    size_t Size(void* ptr);

    template<typename T, typename... Args>
    T* Alloc(Args&&... args)
    {
        T* obj = (T*)Alloc(sizeof(T));
        if (obj) {
            new (obj) T(std::forward<Args>(args)...);
        }
        return obj;
    }

    template<typename T, typename... Args>
    T* AllocPhysical(Args&&... args)
    {
        T* obj = (T*)AllocPhysical(sizeof(T), alignof(T));
        if (obj) {
            new (obj) T(std::forward<Args>(args)...);
        }
        return obj;
    }
};

extern Heap g_userHeap;
