#include "heap.h"
#include "memory.h"
#include <cstdio>
#include <cstring>

Heap g_userHeap;

constexpr size_t RESERVED_BEGIN = 0x7FEA0000;
constexpr size_t RESERVED_END   = 0xA0000000;

void Heap::Init()
{
    heap = o1heapInit(g_memory.Translate(0x20000), RESERVED_BEGIN - 0x20000);
    physicalHeap = o1heapInit(g_memory.Translate(RESERVED_END), (size_t)(0x100000000ULL - RESERVED_END));

    printf("[+] Initialized guest virtual heap: %p (0x%zx bytes)\n", (void*)heap, (size_t)(RESERVED_BEGIN - 0x20000));
    printf("[+] Initialized guest physical heap: %p (0x%zx bytes)\n", (void*)physicalHeap, (size_t)(0x100000000ULL - RESERVED_END));
}

void* Heap::Alloc(size_t size)
{
    // 128-byte aligned with a full cache line of padding on both sides: guest dcbzl zeroes whole 128-byte lines and would
    // otherwise clear the o1heap fragment header of the neighbouring block.
    constexpr size_t LINE = 128;
    std::lock_guard<std::mutex> lock(mutex);
    void* raw = o1heapAllocate(heap, std::max<size_t>(1, size) + 3 * LINE);
    if (!raw) return nullptr;
    void* user = (void*)(((uintptr_t)raw + LINE + LINE - 1) & ~(uintptr_t)(LINE - 1));
    virtualRaw[user] = { raw, size };
    return user;
}

void* Heap::AllocPhysical(size_t size, size_t alignment)
{
    size = std::max<size_t>(1, size);
    alignment = (alignment == 0) ? 0x1000 : std::max<size_t>(16, alignment);

    std::lock_guard<std::mutex> lock(physicalMutex);

    void* ptr = o1heapAllocate(physicalHeap, size + alignment + 384);
    if (!ptr) {
        return nullptr;
    }

    size_t rawAddr = (size_t)ptr + 128; // keep a full cache line below the block (guest dcbzl / link slots)
    size_t alignedAddr = (rawAddr + alignment - 1) & ~(alignment - 1);

    physicalRaw[(void*)alignedAddr] = ptr;

    return (void*)alignedAddr;
}

void Heap::Free(void* ptr)
{
    if (!ptr) return;

    uint32_t guestAddr = g_memory.MapVirtual(ptr);
    if (guestAddr >= RESERVED_END)
    {
        std::lock_guard<std::mutex> lock(physicalMutex);
        auto it = physicalRaw.find(ptr);
        if (it == physicalRaw.end()) { printf("[heap] Free of unknown physical pointer %p ignored\n", ptr); return; }
        void* rawPtr = it->second;
        physicalRaw.erase(it);
        o1heapFree(physicalHeap, rawPtr);
    }
    else
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = virtualRaw.find(ptr);
        if (it == virtualRaw.end()) { printf("[heap] Free of unknown virtual pointer %p ignored\n", ptr); return; }
        void* rawPtr = it->second.first;
        virtualRaw.erase(it);
        o1heapFree(heap, rawPtr);
    }
}

size_t Heap::Size(void* ptr)
{
    if (!ptr) return 0;
    std::lock_guard<std::mutex> lock(mutex);
    auto it = virtualRaw.find(ptr);
    return it == virtualRaw.end() ? 0 : it->second.second;
}
