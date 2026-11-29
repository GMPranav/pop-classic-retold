#include <cstdlib>
#include "memory.h"
#include "thread.h"
#include <image.h>
#include <cstdio>
#include <vector>
#include <cstring>
#include <cmath>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

Memory g_memory;

Memory::Memory()
{
#ifdef _WIN32
    base = (uint8_t*)VirtualAlloc((void*)0x100000000ull, PPC_MEMORY_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (base == nullptr) {
        base = (uint8_t*)VirtualAlloc(nullptr, PPC_MEMORY_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    if (base == nullptr) {
        fprintf(stderr, "[-] Fatal: Failed to allocate 4GB guest memory address space\n");
        return;
    }
    // Null-page guard is opt-in: the game's audio engine reads through null object pointers.
    if (getenv("POP_NULL_GUARD")) {
        DWORD oldProtect;
        VirtualProtect(base, 4096, PAGE_NOACCESS, &oldProtect);
    }
#else
    base = (uint8_t*)mmap((void*)0x100000000ull, PPC_MEMORY_SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (base == (uint8_t*)MAP_FAILED) {
        base = (uint8_t*)mmap(NULL, PPC_MEMORY_SIZE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    }
    if (base == nullptr || base == (uint8_t*)MAP_FAILED) {
        fprintf(stderr, "[-] Fatal: Failed to allocate 4GB guest memory address space via mmap\n");
        return;
    }
    mprotect(base, 4096, PROT_NONE);
#endif

    printf("[+] Allocated 4GB guest memory space at %p\n", (void*)base);

    // Register all recompiled PowerPC functions in the fast lookup dispatch table
    size_t count = 0;
    for (size_t i = 0; PPCFuncMappings[i].guest != 0; i++)
    {
        if (PPCFuncMappings[i].host != nullptr) {
            InsertFunction(PPCFuncMappings[i].guest, PPCFuncMappings[i].host);
            count++;
        }
    }
    printf("[+] Registered %zu recompiled PPC functions in dispatch table\n", count);
}

Memory::~Memory()
{
    if (base) {
#ifdef _WIN32
        VirtualFree(base, 0, MEM_RELEASE);
#else
        munmap(base, PPC_MEMORY_SIZE);
#endif
        base = nullptr;
    }
}

uint32_t Memory::LdrLoadModule(const std::filesystem::path& path)
{
    FILE* f = fopen(path.string().c_str(), "rb");
    if (!f) {
        fprintf(stderr, "[-] Failed to open XEX executable at '%s'\n", path.string().c_str());
        return 0;
    }

    fseek(f, 0, SEEK_END);
    size_t sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> buffer(sz);
    if (fread(buffer.data(), 1, sz, f) != sz) {
        fprintf(stderr, "[-] Failed to read %zu bytes from '%s'\n", sz, path.string().c_str());
        fclose(f);
        return 0;
    }
    fclose(f);

    printf("[+] Loaded XEX '%s' (%zu bytes), parsing sections and decrypting...\n", path.string().c_str(), sz);

    Image img = Image::ParseImage(buffer.data(), sz);
    if (!img.data) {
        fprintf(stderr, "[-] Failed to parse/decrypt XEX image!\n");
        return 0;
    }

    printf("[+] XEX image parsed successfully: Base=0x%zx, Size=0x%x, EntryPoint=0x%zx, Sections=%zu\n",
           img.base, img.size, img.entry_point, img.sections.size());

    // Copy decrypted image directly into guest virtual address space at load address
    if (img.data && img.size) {
        memcpy(base + img.base, img.data.get(), img.size);
        printf("[+] Copied 0x%x bytes of decrypted XEX image to guest address 0x%zx\n", img.size, img.base);
        InitKernelVariables();
    }

    return (uint32_t)img.entry_point;
}

extern "C" void* MmGetHostAddress(uint32_t ptr)
{
    return g_memory.Translate(ptr);
}

extern "C" float roundevenf(float x)
{
    float rounded = std::round(x);
    float diff = rounded - x;
    if (std::abs(diff) == 0.5f) {
        if (std::fmod(rounded, 2.0f) != 0.0f) {
            rounded += (diff > 0.0f) ? -1.0f : 1.0f;
        }
    }
    return rounded;
}

extern "C" double roundeven(double x)
{
    double rounded = std::round(x);
    double diff = rounded - x;
    if (std::abs(diff) == 0.5) {
        if (std::fmod(rounded, 2.0) != 0.0) {
            rounded += (diff > 0.0) ? -1.0 : 1.0;
        }
    }
    return rounded;
}
