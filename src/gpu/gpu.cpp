#include "gpu.h"
#include "gpu_internal.h"
#include "kernel/memory.h"
#include "kernel/thread.h"
#include "config.h"
#include <cstring>
#include <cstdio>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <map>
#include <unordered_set>
#include <filesystem>
#include <mutex>
#include <condition_variable>

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

GpuFramebuffer g_frontbuffer{};
uint32_t g_gpuRegisters[0x10000] = { 0 };
bool g_aluConstDirty = true;
uint32_t g_aluConstDirtyMin = 0;
uint32_t g_aluConstDirtyMax = 512 * 4;

static uint32_t g_gpuReadPtrWriteBackVirtual = 0;
static uint32_t g_ringBufferPhys = 0;
static uint32_t g_ringBufferSizeWords = 0;
static uint32_t g_ringBufferMask = 0;
static uint32_t g_ringReadPointer = 0;

static std::thread s_vblankThread;
static std::atomic<bool> s_vblankRunning{ false };
static std::atomic<uint32_t> g_vblankCounter{ 0 };
static std::atomic<bool> s_cpRunning{ false };
// Predicated-tiling state (see PM4_SET_BIN_MASK/SELECT): a type-3 packet with bit 0 set only executes if (select & mask) != 0.
static uint64_t g_binSelect = 0xFFFFFFFFull, g_binMask = 0xFFFFFFFFull;
static std::mutex g_isrMutex; // serialises the guest graphics ISR across vblank and CP-interrupt dispatch
static uint32_t g_graphicsInterruptCallback = 0;
static uint32_t g_graphicsInterruptContext = 0;

static inline uint32_t GpuSwapInline(uint32_t value, uint32_t endianness)
{
    switch (endianness & 3) {
        default:
        case 0: // kNone
            return value;
        case 1: // k8in16 (swap bytes within halfwords)
            return ((value << 8) & 0xFF00FF00) | ((value >> 8) & 0x00FF00FF);
        case 2: // k8in32 (swap all 4 bytes)
            return __builtin_bswap32(value);
        case 3: // k16in32 (swap halfwords)
            return ((value >> 16) & 0xFFFF) | (value << 16);
    }
}

static inline bool MatchValueAndRef(uint32_t value, uint32_t ref, uint32_t wait_info)
{
    return ((((value < ref) << 1) | ((value <= ref) << 2) |
             ((value == ref) << 3) | ((value != ref) << 4) |
             ((value >= ref) << 5) | ((value > ref) << 6) | (1 << 7)) >>
            (wait_info & 7)) & 1;
}

static inline void GpuWritePhysical32(uint32_t phys, uint32_t host_val)
{
    phys &= 0x1FFFFFFF;
    if (g_memory.base) {
        // Physical memory is only mapped at 0xA0000000 (0xC0000000 is remapped by PPC_ADDR). The low (0x00xxxxxx) range is the
        // guest virtual heap and must never be written with physical addresses.
        *(volatile uint32_t*)(g_memory.base + (phys | 0xA0000000)) = host_val;
    }
}

static inline void GpuWritePhysicalBytes(uint32_t phys, const void* data, size_t size)
{
    phys &= 0x1FFFFFFF;
    if (g_memory.base) {
        memcpy(g_memory.base + (phys | 0xA0000000), data, size);
    }
}

void GpuUpdateReadPointer(uint32_t val)
{
    if (g_gpuReadPtrWriteBackVirtual) {
        uint32_t phys = g_gpuReadPtrWriteBackVirtual & 0x1FFFFFFF;
        uint32_t beVal = __builtin_bswap32(val);
        GpuWritePhysical32(phys, beVal);
    }
}

// ---------------------------------------------------------------------------
// Command-processor state: shader ucode capture + draw trace (phase 1)
// ---------------------------------------------------------------------------
GpuShader g_activeShader[2]; // [0]=vertex, [1]=pixel

static inline uint64_t HashUcode(const uint32_t* words, uint32_t count)
{
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i < count; i++) { h ^= words[i]; h *= 1099511628211ull; }
    return h;
}

// hostWords: ucode in host (little-endian) dwords
static void GpuLoadShaderHost(uint32_t type, const uint32_t* hostWords, uint32_t sizeDwords)
{
    if (type > 1 || sizeDwords == 0 || sizeDwords > 0x4000) return;
    GpuShader& sh = g_activeShader[type];
    uint64_t newHash = HashUcode(hostWords, sizeDwords);
    if (sh.hash == newHash && sh.ucode.size() == sizeDwords) {
        return; // Already active shader
    }
    sh.hash = newHash;
    sh.isPixel = (type == 1);
    sh.ucode.assign(hostWords, hostWords + sizeDwords);

    static std::unordered_set<uint64_t> s_dumped;
    if (s_dumped.insert(newHash).second) {
        std::filesystem::create_directories("shader_dump");
        char name[128];
        snprintf(name, sizeof(name), "shader_dump/%s_%016llx.bin", type ? "ps" : "vs", (unsigned long long)newHash);
        if (FILE* f = fopen(name, "wb")) {
            for (uint32_t i = 0; i < sizeDwords; i++) {
                uint32_t be = __builtin_bswap32(hostWords[i]);
                fwrite(&be, 4, 1, f);
            }
            fclose(f);
        }
        printf("[gpu] new %s shader %016llx (%u dwords)\n", type ? "pixel" : "vertex",
               (unsigned long long)newHash, sizeDwords);
        fflush(stdout);
    }
}

static uint32_t g_modeHist[8] = {};
static uint32_t g_swapFetch[6] = {};
static uint32_t g_opcodeHist[128] = {};
static uint32_t g_frameDraws = 0;
static uint32_t g_totalDraws = 0;
static uint32_t g_totalResolves = 0;
static std::map<uint64_t, uint32_t> g_drawConfigs;

static void GpuTraceDraw(uint32_t initiator, uint32_t dmaBase, uint32_t dmaSize)
{
    g_frameDraws++;
    g_totalDraws++;
    if (g_totalDraws < 5000) {
        uint32_t prim = initiator & 0x3F;
        uint32_t src = (initiator >> 6) & 3;
        uint32_t idxSize = (initiator >> 11) & 1;
        uint32_t n = initiator >> 16;
        uint64_t key = g_activeShader[0].hash * 31 + g_activeShader[1].hash + prim * 7919ull + src;
        uint32_t& seen = g_drawConfigs[key];
        if (seen++ == 0) {
            printf("[draw] NEW cfg #%zu: prim=%u src=%u idx32=%u n=%u dma=0x%08X/%u vs=%016llx ps=%016llx\n",
                   g_drawConfigs.size(), prim, src, idxSize, n, dmaBase, dmaSize,
                   (unsigned long long)g_activeShader[0].hash, (unsigned long long)g_activeShader[1].hash);
            printf("       depth=%08X blend0=%08X color=%08X mode=%08X vte=%08X surf=%08X colorinfo=%08X depthinfo=%08X progcntl=%08X\n",
                   g_gpuRegisters[REG_RB_DEPTHCONTROL], g_gpuRegisters[REG_RB_BLENDCONTROL0],
                   g_gpuRegisters[REG_RB_COLORCONTROL], g_gpuRegisters[REG_PA_SU_SC_MODE],
                   g_gpuRegisters[REG_PA_CL_VTE_CNTL], g_gpuRegisters[0x2000], g_gpuRegisters[0x2001],
                   g_gpuRegisters[0x2002], g_gpuRegisters[REG_SQ_PROGRAM_CNTL]);
            for (int slot = 0; slot < 32; slot++) {
                const uint32_t* fc = &g_gpuRegisters[REG_FETCH_CONST_BASE + slot * 6];
                bool any = false;
                for (int k = 0; k < 6; k++) any |= fc[k] != 0;
                if (any) printf("       fetch[%02d]: %08X %08X %08X %08X %08X %08X\n", slot, fc[0], fc[1], fc[2], fc[3], fc[4], fc[5]);
            }
            fflush(stdout);
        }
    }
}

static void GpuFrameStats(int frame)
{
    printf("[draw] frame %d: draws(since last)=%u total=%u resolves=%u unique_cfgs=%zu\n",
           frame, g_frameDraws, g_totalDraws, g_totalResolves, g_drawConfigs.size());
    printf("[draw] edram mode histogram: 0:%u 4:%u 5:%u 6:%u other:%u\n", g_modeHist[0], g_modeHist[4], g_modeHist[5], g_modeHist[6],
           g_modeHist[1] + g_modeHist[2] + g_modeHist[3] + g_modeHist[7]);
    printf("[draw] opcode histogram:");
    for (int i = 0; i < 128; i++) if (g_opcodeHist[i]) printf(" 0x%02X:%u", i, g_opcodeHist[i]);
    printf("\n");
    fflush(stdout);
    g_frameDraws = 0;
}

struct CommandReader {
    bool isRing;
    const uint32_t* ptr;
    uint32_t count;
    uint32_t index;

    uint32_t Available(uint32_t target_wptr = 0) const {
        if (isRing) {
            return (target_wptr - g_ringReadPointer) & g_ringBufferMask;
        } else {
            return (index < count) ? (count - index) : 0;
        }
    }

    uint32_t Read() {
        if (isRing) {
            uint32_t phys_offset = (g_ringReadPointer & g_ringBufferMask) * 4;
            uint32_t word = ByteSwap(*(const volatile uint32_t*)(g_memory.base + (0xA0000000 | (g_ringBufferPhys + phys_offset))));
            g_ringReadPointer++;
            return word;
        } else {
            if (index < count) {
                return ByteSwap(ptr[index++]);
            }
            return 0;
        }
    }

    void Skip(uint32_t n) {
        if (isRing) {
            g_ringReadPointer += n;
        } else {
            index = (index + n <= count) ? (index + n) : count;
        }
    }
};

static void HandleDraw(uint32_t initiator, uint32_t dmaBase, uint32_t dmaSize)
{
    g_gpuRegisters[REG_VGT_DRAW_INIT] = initiator;
    uint32_t mode = g_gpuRegisters[REG_RB_MODECONTROL] & 7;
    g_modeHist[mode]++;
    if (mode == 6) { // EdramMode::kCopy -> resolve
        g_totalResolves++;
        GlrResolve();
        return;
    }
    if (mode != 4 && mode != 5) return; // color+depth / depth only
    GpuTraceDraw(initiator, dmaBase, dmaSize);
    GlrDraw(initiator, dmaBase, dmaSize);
}

static void ExecuteCommands(CommandReader& reader, uint32_t target_wptr = 0, int depth = 0)
{
    if (depth > 8) return;

    uint32_t sincePublish = 0;
    while (reader.Available(target_wptr) > 0) {
        // Real hardware advances the read pointer as it consumes the ring; publishing only after the whole batch makes the
        // guest wait for ring space (sub_82134330) far longer than necessary.
        if (reader.isRing && depth == 0 && ++sincePublish >= 2) { sincePublish = 0; GpuUpdateReadPointer(g_ringReadPointer & g_ringBufferMask); }
        uint32_t header = reader.Read();
        uint32_t type = header >> 30;

        if (type == 0) { // Type 0: Register write
            uint32_t count = ((header >> 16) & 0x3FFF) + 1;
            uint32_t base_reg = header & 0x7FFF;
            if (!reader.isRing && base_reg < 0x1000 && count > 8) {
                // A real type-0 write never spans this many registers: this is stale data past the valid end of the indirect buffer.
                static int s_stale = 0;
                if (s_stale++ < 4) {
                    printf("[gpu] stale data past the end of an indirect buffer (header %08X at word %u of %u) - rest skipped\n", header, reader.index - 1, reader.count);
                    fflush(stdout);
                }
                break;
            }
            if (reader.Available(target_wptr) < count) {
                if (reader.isRing) g_ringReadPointer--;
                break;
            }
            bool write_one = (header >> 15) & 1;
            if (!write_one && base_reg >= REG_ALU_CONST_BASE && base_reg + count <= REG_ALU_CONST_BASE + 2048) {
                for (uint32_t i = 0; i < count; i++) {
                    g_gpuRegisters[base_reg + i] = reader.Read();
                }
                MarkAluConstDirty(base_reg - REG_ALU_CONST_BASE, count);
                continue;
            }
            for (uint32_t i = 0; i < count; i++) {
                uint32_t reg_val = reader.Read();
                uint32_t reg_idx = write_one ? base_reg : base_reg + i;
                if (reg_idx < 0x10000) {
                    bool isIsrReg = (reg_idx >= 0x570 && reg_idx <= 0x57F) || reg_idx == 0x1DC || reg_idx == 0x1DD;
                    if (isIsrReg) {
                        std::lock_guard<std::mutex> isrLock(g_isrMutex);
                        g_gpuRegisters[reg_idx] = reg_val;
                    } else {
                        g_gpuRegisters[reg_idx] = reg_val;
                    }
                    if (reg_idx >= REG_ALU_CONST_BASE && reg_idx < REG_ALU_CONST_BASE + 2048) {
                        MarkAluConstDirty(reg_idx - REG_ALU_CONST_BASE, 1);
                    }
                    // Mirror into the guest-visible MMIO window so CPU-side reads observe what the command stream wrote.
                    if (reg_idx < 0x1000 && g_memory.base) {
                        *(volatile uint32_t*)(g_memory.base + 0x7FC80000u + reg_idx * 4) = __builtin_bswap32(reg_val);
                    }
                    // CP scratch register writeback: SCRATCH_REG0..7 (0x578..0x57F) are mirrored to SCRATCH_ADDR + n*4 when enabled in SCRATCH_UMSK.
                    if (g_memory.base && reg_idx >= 0x578 && reg_idx <= 0x57F) {
                        auto mmio = [&](uint32_t r) { return __builtin_bswap32(*(volatile uint32_t*)(g_memory.base + 0x7FC80000u + r * 4)); };
                        uint32_t umsk = mmio(0x1DC) | g_gpuRegisters[0x1DC];
                        uint32_t saddr = mmio(0x1DD) ? mmio(0x1DD) : g_gpuRegisters[0x1DD];
                        uint32_t n = reg_idx - 0x578;
                        if (((umsk >> n) & 1) && saddr) GpuWritePhysical32(saddr + n * 4, __builtin_bswap32(reg_val));
                    }
                }
            }
        }
        else if (type == 1) { // Type 1: 2 registers
            if (!reader.isRing) break; // never emitted by D3D; only seen in stale data past the valid end of an indirect buffer
            if (reader.Available(target_wptr) < 2) {
                if (reader.isRing) g_ringReadPointer--;
                break;
            }
            reader.Read();
            reader.Read();
        }
        else if (type == 2) { // Type 2: NOP
            // Single word header, already consumed
        }
        else if (type == 3) { // Type 3: Packet
            uint32_t count = ((header >> 16) & 0x3FFF) + 1;
            if (reader.Available(target_wptr) < count) {
                if (reader.isRing) g_ringReadPointer--;
                break;
            }
            uint32_t opcode = (header >> 8) & 0x7F;

            g_opcodeHist[opcode & 0x7F]++;
            if ((header & 1) && ((g_binSelect & g_binMask) == 0 || opcode == 0x64)) { // predicated packet not selected: skip it
                reader.Skip(count);
                continue;
            }

            switch (opcode) {
                case 0x00: // PM4_NOP
                    reader.Skip(count);
                    break;

                case 0x3F: { // PM4_INDIRECT_BUFFER
                    uint32_t ib_ptr = (count > 0) ? reader.Read() : 0;
                    uint32_t ib_len = (count > 1) ? reader.Read() : 0;
                    if (count > 2) reader.Skip(count - 2);

                    if (count >= 2 && ib_len > 0) {
                        uint32_t phys = ib_ptr & 0x1FFFFFFF;
                        const uint32_t* ib_words = (const uint32_t*)(g_memory.base + (0xA0000000 | phys));
                        if (*ib_words == 0 && *(const uint32_t*)(g_memory.base + ib_ptr) != 0) {
                            ib_words = (const uint32_t*)(g_memory.base + ib_ptr);
                        }

                        if (reader.isRing && depth == 0) {
                            GpuUpdateReadPointer(g_ringReadPointer & g_ringBufferMask);
                        }
                        CommandReader ibReader{ false, ib_words, ib_len, 0 };
                        ExecuteCommands(ibReader, 0, depth + 1);
                        if (reader.isRing && depth == 0) {
                            GpuUpdateReadPointer(g_ringReadPointer & g_ringBufferMask);
                        }
                    }
                    break;
                }

                case 0x58: { // PM4_EVENT_WRITE_SHD
                    uint32_t initiator = (count > 0) ? reader.Read() : 0;
                    uint32_t address = (count > 1) ? reader.Read() : 0;
                    uint32_t value = (count > 2) ? reader.Read() : 0;
                    if (count > 3) reader.Skip(count - 3);

                    if (count >= 3) {
                        uint32_t data_value;
                        if ((initiator >> 31) & 1) {
                            data_value = g_vblankCounter.load();
                        } else {
                            data_value = value;
                        }

                        uint32_t endianness = address & 3;
                        uint32_t phys = address & 0x1FFFFFFC;
                        data_value = GpuSwapInline(data_value, endianness);

                        GpuWritePhysical32(phys, data_value);
                    }
                    break;
                }

                case 0x3D: { // PM4_MEM_WRITE
                    uint32_t write_addr = (count > 0) ? reader.Read() : 0;
                    for (uint32_t i = 0; i < (count > 0 ? count - 1 : 0); i++) {
                        uint32_t write_data = reader.Read();
                        uint32_t endianness = write_addr & 3;
                        uint32_t phys = write_addr & 0x1FFFFFFC;
                        write_data = GpuSwapInline(write_data, endianness);
                        GpuWritePhysical32(phys, write_data);
                        write_addr += 4;
                    }
                    break;
                }

                case 0x3E: { // PM4_REG_TO_MEM
                    (void)reader.Read(); // reg_addr
                    uint32_t mem_addr = (count > 1) ? reader.Read() : 0;
                    if (count > 2) reader.Skip(count - 2);

                    if (count >= 2) {
                        uint32_t endianness = mem_addr & 3;
                        uint32_t phys = mem_addr & 0x1FFFFFFC;
                        uint32_t reg_val = GpuSwapInline(0, endianness);
                        GpuWritePhysical32(phys, reg_val);
                    }
                    break;
                }

                case 0x5A: // PM4_EVENT_WRITE_EXT (Xenia numbering)
                case 0x59: { // PM4_EVENT_WRITE_EXT
                    (void)reader.Read(); // initiator
                    uint32_t address = (count > 1) ? reader.Read() : 0;
                    if (count > 2) reader.Skip(count - 2);

                    if (count >= 2) {
                        uint32_t phys = address & 0x1FFFFFFC;
                        static const uint16_t extents[6] = {
                            __builtin_bswap16(0),
                            __builtin_bswap16(1280 >> 3),
                            __builtin_bswap16(0),
                            __builtin_bswap16(720 >> 3),
                            __builtin_bswap16(0),
                            __builtin_bswap16(1)
                        };
                        GpuWritePhysicalBytes(phys, extents, sizeof(extents));
                    }
                    break;
                }

                case 0x60: { uint32_t v = (count > 0) ? reader.Read() : 0; if (count > 1) reader.Skip(count - 1); g_binMask = (g_binMask & 0xFFFFFFFF00000000ull) | v; break; }
                case 0x61: { uint32_t v = (count > 0) ? reader.Read() : 0; if (count > 1) reader.Skip(count - 1); g_binMask = (g_binMask & 0xFFFFFFFFull) | ((uint64_t)v << 32); break; }
                case 0x62: { uint32_t v = (count > 0) ? reader.Read() : 0; if (count > 1) reader.Skip(count - 1); g_binSelect = (g_binSelect & 0xFFFFFFFF00000000ull) | v; break; }
                case 0x63: { uint32_t v = (count > 0) ? reader.Read() : 0; if (count > 1) reader.Skip(count - 1); g_binSelect = (g_binSelect & 0xFFFFFFFFull) | ((uint64_t)v << 32); break; }
                case 0x50: { uint64_t hi = (count > 0) ? reader.Read() : 0; uint64_t lo = (count > 1) ? reader.Read() : 0; if (count > 2) reader.Skip(count - 2); g_binMask = (hi << 32) | lo; break; }
                case 0x51: { uint64_t hi = (count > 0) ? reader.Read() : 0; uint64_t lo = (count > 1) ? reader.Read() : 0; if (count > 2) reader.Skip(count - 2); g_binSelect = (hi << 32) | lo; break; }

                case 0x3C: { // PM4_WAIT_REG_MEM: block the command processor until a register/memory value matches
                    uint32_t wait_info = (count > 0) ? reader.Read() : 0;
                    uint32_t poll_addr = (count > 1) ? reader.Read() : 0;
                    uint32_t ref = (count > 2) ? reader.Read() : 0;
                    uint32_t mask = (count > 3) ? reader.Read() : 0;
                    uint32_t waitv = (count > 4) ? reader.Read() : 0;
                    (void)waitv;
                    if (count > 5) reader.Skip(count - 5);
                    if (count < 5) break;
                    const bool isMem = (wait_info & 0x10) != 0;
                    const uint32_t phys = poll_addr & 0x1FFFFFFC;
                    // Fast path: in the vast majority of cases the condition is already met
                    uint32_t init_val;
                    if (isMem) {
                        init_val = g_memory.base ? *(volatile uint32_t*)(g_memory.base + (0xA0000000u | phys)) : 0;
                        init_val = GpuSwapInline(init_val, poll_addr & 3);
                    } else {
                        init_val = (poll_addr < 0x10000) ? g_gpuRegisters[poll_addr] : 0;
                    }
                    if (MatchValueAndRef(init_val & mask, ref, wait_info)) {
                        break;
                    }

                    auto t0 = std::chrono::steady_clock::now();
                    unsigned spins = 0;
                    while (s_cpRunning.load()) {
                        uint32_t value;
                        if (isMem) {
                            value = g_memory.base ? *(volatile uint32_t*)(g_memory.base + (0xA0000000u | phys)) : 0;
                            value = GpuSwapInline(value, poll_addr & 3);
                        } else {
                            value = (poll_addr < 0x10000) ? g_gpuRegisters[poll_addr] : 0;
                        }
                        if (MatchValueAndRef(value & mask, ref, wait_info)) break;
                        if (++spins < 2000) std::this_thread::yield(); else std::this_thread::sleep_for(std::chrono::microseconds(100));
                        if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(10)) {
                            printf("[gpu] WAIT_REG_MEM timed out (info=%08X addr=%08X ref=%08X mask=%08X last=%08X)\n", wait_info, poll_addr, ref, mask, value); fflush(stdout);
                            break;
                        }
                    }
                    break;
                }

                case 0x45: { // PM4_COND_WRITE
                    uint32_t wait_info = (count > 0) ? reader.Read() : 0;
                    uint32_t poll_reg_addr = (count > 1) ? reader.Read() : 0;
                    uint32_t ref = (count > 2) ? reader.Read() : 0;
                    uint32_t mask = (count > 3) ? reader.Read() : 0;
                    uint32_t write_reg_addr = (count > 4) ? reader.Read() : 0;
                    uint32_t write_data = (count > 5) ? reader.Read() : 0;
                    if (count > 6) reader.Skip(count - 6);

                    if (count >= 6) {
                        uint32_t value = 0;
                        if (wait_info & 0x10) { // Memory
                            uint32_t endianness = poll_reg_addr & 3;
                            uint32_t phys = poll_reg_addr & 0x1FFFFFFC;
                            if (g_memory.base) {
                                value = *(volatile uint32_t*)(g_memory.base + (0xA0000000 | phys));
                                value = GpuSwapInline(value, endianness);
                            }
                        }
                        else if (poll_reg_addr < 0x10000) {
                            value = g_gpuRegisters[poll_reg_addr];
                        }
                        bool matched = MatchValueAndRef(value & mask, ref, wait_info);
                        if (matched && (wait_info & 0x100)) {
                            uint32_t endianness = write_reg_addr & 3;
                            uint32_t phys = write_reg_addr & 0x1FFFFFFC;
                            write_data = GpuSwapInline(write_data, endianness);
                            GpuWritePhysical32(phys, write_data);
                        } else if (matched && write_reg_addr < 0x10000) {
                            g_gpuRegisters[write_reg_addr] = write_data;
                        }
                    }
                    break;
                }

                case 0x21: { // PM4_REG_RMW: reg = (reg & and_mask) | or_mask, either mask optionally read from a register
                    uint32_t info = count > 0 ? reader.Read() : 0;
                    uint32_t andMask = count > 1 ? reader.Read() : 0;
                    uint32_t orMask = count > 2 ? reader.Read() : 0;
                    if (count > 3) reader.Skip(count - 3);
                    uint32_t reg = info & 0x1FFF;
                    uint32_t v = g_gpuRegisters[reg];
                    if ((info >> 30) & 1) orMask = g_gpuRegisters[orMask & 0x1FFF];
                    if ((info >> 31) & 1) v &= g_gpuRegisters[andMask & 0x1FFF]; else v &= andMask;
                    g_gpuRegisters[reg] = v | orMask;
                    break;
                }
                case 0x2D: { // PM4_SET_CONSTANT
                    uint32_t offset_type = reader.Read();
                    uint32_t index = offset_type & 0x7FF;
                    uint32_t ctype = (offset_type >> 16) & 0xFF;
                    uint32_t base = 0xFFFFFFFF;
                    switch (ctype) {
                        case 0: base = REG_ALU_CONST_BASE; break;
                        case 1: base = REG_FETCH_CONST_BASE; break;
                        case 2: base = REG_BOOL_CONST_BASE; break;
                        case 3: base = REG_LOOP_CONST_BASE; break;
                        case 4: base = REG_REGISTERS_BASE; break;
                    }
                    if (ctype == 0 && index < 2048) {
                        MarkAluConstDirty(index, count > 1 ? count - 1 : 0);
                    }
                    if (base != 0xFFFFFFFF && base + index + (count > 1 ? count - 2 : 0) < 0x10000) {
                        uint32_t* dst = &g_gpuRegisters[base + index];
                        for (uint32_t i = 1; i < count; i++) {
                            dst[i - 1] = reader.Read();
                        }
                    } else {
                        for (uint32_t i = 1; i < count; i++) {
                            uint32_t v = reader.Read();
                            if (base != 0xFFFFFFFF && base + index + (i - 1) < 0x10000)
                                g_gpuRegisters[base + index + (i - 1)] = v;
                        }
                    }
                    break;
                }

                case 0x55: // PM4_SET_CONSTANT2
                case 0x56: { // PM4_SET_SHADER_CONSTANTS
                    uint32_t index = reader.Read() & 0xFFFF;
                    if (index >= REG_ALU_CONST_BASE && index < REG_ALU_CONST_BASE + 2048) {
                        MarkAluConstDirty(index - REG_ALU_CONST_BASE, count > 1 ? count - 1 : 0);
                    }
                    if (index + (count > 1 ? count - 2 : 0) < 0x10000) {
                        uint32_t* dst = &g_gpuRegisters[index];
                        for (uint32_t i = 1; i < count; i++) {
                            dst[i - 1] = reader.Read();
                        }
                    } else {
                        for (uint32_t i = 1; i < count; i++) {
                            uint32_t v = reader.Read();
                            if (index + (i - 1) < 0x10000) g_gpuRegisters[index + (i - 1)] = v;
                        }
                    }
                    break;
                }

                case 0x2F: { // PM4_LOAD_ALU_CONSTANT
                    uint32_t address = reader.Read() & 0x3FFFFFFF;
                    uint32_t offset_type = reader.Read();
                    uint32_t size = reader.Read() & 0xFFF;
                    if (count > 3) reader.Skip(count - 3);
                    uint32_t index = offset_type & 0x7FF;
                    uint32_t ctype = (offset_type >> 16) & 0xFF;
                    uint32_t base = ctype == 0 ? REG_ALU_CONST_BASE : ctype == 1 ? REG_FETCH_CONST_BASE :
                                    ctype == 2 ? REG_BOOL_CONST_BASE : ctype == 3 ? REG_LOOP_CONST_BASE :
                                    ctype == 4 ? REG_REGISTERS_BASE : 0xFFFFFFFF;
                    if (ctype == 0 && index < 2048) {
                        MarkAluConstDirty(index, size);
                    }
                    if (base != 0xFFFFFFFF && g_memory.base) {
                        const uint32_t* src = (const uint32_t*)(g_memory.base + (0xA0000000 | (address & 0x1FFFFFFF)));
                        if (base + index + size <= 0x10000) {
                            uint32_t* dst = &g_gpuRegisters[base + index];
                            for (uint32_t i = 0; i < size; i++)
                                dst[i] = __builtin_bswap32(src[i]);
                        } else {
                            for (uint32_t i = 0; i < size && base + index + i < 0x10000; i++)
                                g_gpuRegisters[base + index + i] = __builtin_bswap32(src[i]);
                        }
                    }
                    break;
                }

                case 0x27: { // PM4_IM_LOAD (shader ucode by pointer)
                    uint32_t addr_type = reader.Read();
                    uint32_t start_size = reader.Read();
                    if (count > 2) reader.Skip(count - 2);
                    uint32_t size = start_size & 0xFFFF;
                    uint32_t type = addr_type & 3;
                    if (type <= 1 && g_memory.base && size > 0 && size <= 0x4000) {
                        uint32_t phys = (addr_type & ~3u) & 0x1FFFFFFF;
                        static struct { uint32_t phys; uint32_t size; uint64_t hash; } s_addrCache[2] = {};
                        if (s_addrCache[type].phys == phys && s_addrCache[type].size == size && g_activeShader[type].hash == s_addrCache[type].hash) {
                            break;
                        }
                        const uint32_t* src = (const uint32_t*)(g_memory.base + (0xA0000000 | phys));
                        static uint32_t s_imUcode2[0x4000];
                        for (uint32_t i = 0; i < size; i++) s_imUcode2[i] = __builtin_bswap32(src[i]);
                        GpuLoadShaderHost(type, s_imUcode2, size);
                        s_addrCache[type] = { phys, size, g_activeShader[type].hash };
                    }
                    break;
                }

                case 0x2B: { // PM4_IM_LOAD_IMMEDIATE (shader ucode inline)
                    uint32_t stype = reader.Read();
                    uint32_t start_size = reader.Read();
                    uint32_t size = start_size & 0xFFFF;
                    uint32_t avail = (count > 2) ? count - 2 : 0;
                    if (size > avail) size = avail;
                    static uint32_t s_imUcode[0x4000];
                    for (uint32_t i = 0; i < size; i++) s_imUcode[i] = reader.Read();
                    if (avail > size) reader.Skip(avail - size);
                    GpuLoadShaderHost(stype, s_imUcode, size);
                    break;
                }

                case 0x22: { // PM4_DRAW_INDX (viz token, initiator, [dma base, dma size])
                    uint32_t used = 0;
                    if (count > 0) { (void)reader.Read(); used++; }
                    uint32_t initiator = 0;
                    if (used < count) { initiator = reader.Read(); used++; }
                    uint32_t dmaBase = 0, dmaSize = 0;
                    if (((initiator >> 6) & 3) == 0 && used + 2 <= count) {
                        dmaBase = reader.Read(); dmaSize = reader.Read(); used += 2;
                    }
                    if (count > used) reader.Skip(count - used);
                    HandleDraw(initiator, dmaBase, dmaSize);
                    break;
                }

                case 0x36: { // PM4_DRAW_INDX_2 (auto-indexed draw, or resolve copy)
                    uint32_t initiator = (count > 0) ? reader.Read() : 0;
                    if (count > 1) reader.Skip(count - 1);
                    HandleDraw(initiator, 0, 0);
                    break;
                }

                case 0x64: { // PM4_XE_SWAP
                    uint32_t magic = (count > 0) ? reader.Read() : 0;
                    uint32_t fb_ptr = (count > 1) ? reader.Read() : 0;
                    uint32_t fb_w = (count > 2) ? reader.Read() : 0;
                    uint32_t fb_h = (count > 3) ? reader.Read() : 0;
                    if (count > 4) reader.Skip(count - 4);

                    if (count >= 4 && magic == 0x53574150) { // 'SWAP'
                        g_frontbuffer.address = fb_ptr & 0x1FFFFFFF;
                        g_frontbuffer.width = (fb_w > 0) ? fb_w : 1280;
                        g_frontbuffer.height = (fb_h > 0) ? fb_h : 720;
                        g_frontbuffer.updated.store(true);
                        GlrPresent(g_swapFetch, g_frontbuffer.address, g_frontbuffer.width, g_frontbuffer.height);
                    }
                    break;
                }

                case 0x54: { // PM4_INTERRUPT: dispatch the graphics interrupt callback (source 1) per CPU in the mask
                    uint32_t cpu_mask = (count > 0) ? reader.Read() : 0;
                    if (count > 1) reader.Skip(count - 1);
                    static thread_local GuestThreadContext* s_irqCtx = nullptr;
                    static thread_local PPCFunc* s_irqFn = nullptr;
                    if (!s_irqCtx && g_graphicsInterruptCallback) {
                        s_irqCtx = new GuestThreadContext(2);
                        s_irqFn = g_memory.FindFunction(g_graphicsInterruptCallback);
                    }
                    if (s_irqCtx && s_irqFn && cpu_mask) {
                        for (int n = 0; n < 6; n++) {
                            if (!(cpu_mask & (1u << n))) continue;
                            // Like the reference emulator (XThread::SetActiveCpu): run the callback as the target CPU.
                            *(volatile uint8_t*)(g_memory.base + s_irqCtx->ppcContext.r13.u32 + 0x10C) = (uint8_t)n;
                            s_irqCtx->ppcContext.r3.u64 = 1; // source 1 = CP interrupt
                            s_irqCtx->ppcContext.r4.u64 = g_graphicsInterruptContext;
                            std::lock_guard<std::mutex> isrLock(g_isrMutex);
                            s_irqFn(s_irqCtx->ppcContext, g_memory.base);
                        }
                    }
                    break;
                }

                case 0x46: // PM4_EVENT_WRITE
                default:
                    reader.Skip(count);
                    break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// GPU thread: owns the GL context, executes the PM4 ring asynchronously.
// ---------------------------------------------------------------------------
static std::thread s_cpThread;
static std::atomic<uint32_t> s_cpWptr{ 0 };
static std::atomic<bool> s_cpWptrDirty{ false };
static std::mutex s_cpMutex;
static std::condition_variable s_cpCv;

void GpuMmStore32(uint32_t addr, uint32_t val, uint8_t* base)
{
    *(volatile uint32_t*)(base + addr) = __builtin_bswap32(val);

    // CP_RB_WPTR (0x7FC80714) - Ring buffer write pointer
    if ((addr & 0xFFFF) == 0x0714) {
        static int s_wptr_writes = 0;
        s_wptr_writes++;
        if (s_wptr_writes <= 20 || (s_wptr_writes % 600) == 0) {
            printf("[gpu] CP_RB_WPTR updated to 0x%X (count %d)\n", val, s_wptr_writes);
            fflush(stdout);
        }
        {
            std::lock_guard<std::mutex> lock(s_cpMutex);
            s_cpWptr.store(val);
            s_cpWptrDirty.store(true);
        }
        s_cpCv.notify_one();
    }
}

void GpuStartRenderer(SDL_Window* window, void* glContext)
{
    s_cpRunning.store(true);
    s_cpThread = std::thread([window, glContext]() {
        if (!GlrInit(window, glContext)) {
            printf("[gpu] renderer init failed - GPU thread running headless\n");
            fflush(stdout);
        }
        SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
        printf("[gpu] GPU command processor thread started\n");
        fflush(stdout);
        while (s_cpRunning.load()) {
            uint32_t wptr;
            {
                std::unique_lock<std::mutex> lock(s_cpMutex);
                s_cpCv.wait_for(lock, std::chrono::milliseconds(50), [] { return s_cpWptrDirty.load() || !s_cpRunning.load(); });
                if (!s_cpRunning.load()) break;
                if (!s_cpWptrDirty.exchange(false)) continue;
                wptr = s_cpWptr.load();
            }
            if (g_ringBufferSizeWords != 0) {
                CommandReader ringReader{ true, nullptr, 0, 0 };
                try { ExecuteCommands(ringReader, wptr); } catch (const std::exception& e) { printf("[gpu] exception in command processor: %s\n", e.what()); fflush(stdout); g_ringReadPointer = wptr; }
                g_ringReadPointer = wptr;
            }
            GpuUpdateReadPointer(wptr);
        }
        printf("[gpu] GPU command processor thread exiting\n");
        fflush(stdout);
    });
}

static void StartVblankThread()
{
    if (s_vblankRunning.load()) return;
    s_vblankRunning.store(true);
    s_vblankThread = std::thread([]() {
        GuestThreadContext vblankCtx(1); // Virtual CPU 1
        PPCFunc* fn = g_memory.FindFunction(g_graphicsInterruptCallback);
        printf("[gpu] VBlank thread started (callback=0x%08X fn=%p, ctx=0x%08X)\n",
               g_graphicsInterruptCallback, (void*)fn, g_graphicsInterruptContext);
        fflush(stdout);

        while (s_vblankRunning.load()) {
            std::this_thread::sleep_for(std::chrono::microseconds(g_config.vblank_hz > 0 ? 1000000 / g_config.vblank_hz : 250));
            g_vblankCounter++;

            // Set bit 0 of DC_CRTC_STATUS (0x7FC86544)
            if (g_memory.base) {
                *(volatile uint32_t*)(g_memory.base + 0x7FC86544) = __builtin_bswap32(1);
            }

            // Update millisecond timer in all active thread TEBs
            uint32_t nowMs = (uint32_t)SDL_GetTicks();
            UpdateAllThreadTimers(nowMs);
            if (g_memory.base) {
                // (A legacy write of the ms timer to guest 0x20E68 / 0xA0020E68 used to be here. 0xA0020E68 is inside the GPU
                // command-buffer arena and overwrote a command word every vblank; nothing reads it.)
            }

            if (fn) {
                vblankCtx.ppcContext.r3.u64 = 0; // source 0 = VBlank
                vblankCtx.ppcContext.r4.u64 = g_graphicsInterruptContext;
                std::lock_guard<std::mutex> isrLock(g_isrMutex);
                fn(vblankCtx.ppcContext, g_memory.base);
            }
        }
        printf("[gpu] VBlank thread exiting\n");
        fflush(stdout);
    });
}

void GpuShutdown()
{
    if (s_cpRunning.load()) {
        s_cpRunning.store(false);
        s_cpCv.notify_all();
        if (s_cpThread.joinable()) s_cpThread.join();
    }
    if (s_vblankRunning.load()) {
        s_vblankRunning.store(false);
        if (s_vblankThread.joinable()) {
            s_vblankThread.join();
        }
    }
}

uint32_t VdInitializeEngines(uint32_t a1, void* a2)
{
    printf("[gpu] VdInitializeEngines(0x%08X, %p)\n", a1, a2);
    fflush(stdout);
    return 0;
}

void VdInitializeRingBuffer(void* a1, uint32_t a2)
{
    uint32_t guestAddr = g_memory.MapVirtual(a1);
    g_ringBufferPhys = guestAddr & 0x1FFFFFFF;
    g_ringBufferSizeWords = 1 << (a2 + 1);
    g_ringBufferMask = g_ringBufferSizeWords - 1;
    g_ringReadPointer = 0;
    printf("[gpu] VdInitializeRingBuffer(guest=0x%08X, phys=0x%08X, words=%u, mask=0x%X)\n",
           guestAddr, g_ringBufferPhys, g_ringBufferSizeWords, g_ringBufferMask);
    fflush(stdout);
}

void VdEnableRingBufferRPtrWriteBack(void* a1, uint32_t a2)
{
    uint32_t guestAddr = g_memory.MapVirtual(a1);
    g_gpuReadPtrWriteBackVirtual = guestAddr;
    GpuUpdateReadPointer(0);
    printf("[gpu] VdEnableRingBufferRPtrWriteBack(guest=0x%08X, log2=%u)\n", guestAddr, a2);
    fflush(stdout);
}

void VdSetSystemCommandBufferGpuIdentifierAddress(void* a1)
{
    printf("[gpu] VdSetSystemCommandBufferGpuIdentifierAddress(%p)\n", a1);
    fflush(stdout);
}

void VdShutdownEngines()
{
    printf("[gpu] VdShutdownEngines\n");
    fflush(stdout);
    GpuShutdown();
}

void VdQueryVideoMode(XVIDEO_MODE* vm)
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

void VdGetCurrentDisplayInformation(void* a1) { (void)a1; }
uint32_t VdSetDisplayMode(void* a1) { (void)a1; return 0; }

void VdSetGraphicsInterruptCallback(void* callback, void* context)
{
    printf("[gpu] VdSetGraphicsInterruptCallback(callback=%p, context=%p)\n", callback, context);
    fflush(stdout);

    if (g_memory.base) {
        g_graphicsInterruptCallback = (uint32_t)((uintptr_t)callback - (uintptr_t)g_memory.base);
        g_graphicsInterruptContext = (uint32_t)((uintptr_t)context - (uintptr_t)g_memory.base);
    }
    StartVblankThread();
}

uint32_t VdIsHSIOTrainingSucceeded() { return 1; }
void VdGetCurrentDisplayGamma(void* a1) { (void)a1; }
uint32_t VdQueryVideoFlags() { return 0; }
uint32_t VdCallGraphicsNotificationRoutines(uint32_t a1, uint32_t a2) { (void)a1; (void)a2; return 0; }
uint32_t VdInitializeScalerCommandBuffer(void* a1, uint32_t a2, void* a3) { (void)a1; (void)a2; (void)a3; return 0; }
uint32_t VdRetrainEDRAM() { return 0; }
uint32_t VdRetrainEDRAMWorker() { return 0; }
uint32_t VdPersistDisplay(uint32_t a1, uint32_t* a2) { (void)a1; if (a2) *a2 = 0; return 0; }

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
)
{
    static int frame = 0;
    frame++;

    uint32_t fb_addr = frontbuffer_ptr ? __builtin_bswap32(*frontbuffer_ptr) : 0;
    uint32_t fb_w = width ? __builtin_bswap32(*width) : 1280;
    uint32_t fb_h = height ? __builtin_bswap32(*height) : 720;

    if (fb_w > 8192 && width) fb_w = *width;
    if (fb_h > 8192 && height) fb_h = *height;
    if (fb_addr == 0 && frontbuffer_ptr) fb_addr = *frontbuffer_ptr;

    if (fetch_ptr && (fb_addr == 0 || fb_w <= 1 || fb_h <= 1)) {
        uint32_t dw1 = ByteSwap(*(const uint32_t*)((const uint8_t*)fetch_ptr + 4));
        uint32_t dw2 = ByteSwap(*(const uint32_t*)((const uint8_t*)fetch_ptr + 8));
        uint32_t fetch_addr = (dw1 >> 12) << 12;
        uint32_t fetch_w = (dw2 & 0x1FFF) + 1;
        uint32_t fetch_h = ((dw2 >> 13) & 0x1FFF) + 1;
        if (fb_addr == 0 && fetch_addr != 0) fb_addr = fetch_addr;
        if (fb_w <= 1 && fetch_w > 1) fb_w = fetch_w;
        if (fb_h <= 1 && fetch_h > 1) fb_h = fetch_h;
    }

    g_frontbuffer.address = fb_addr & 0x1FFFFFFF;
    g_frontbuffer.width = (fb_w > 0) ? fb_w : 1280;
    g_frontbuffer.height = (fb_h > 0) ? fb_h : 720;
    g_frontbuffer.updated.store(true);

    // Remember the front buffer's texture fetch constant so the swap packet can decode it.
    if (fetch_ptr) {
        const uint32_t* f = (const uint32_t*)fetch_ptr;
        for (int i = 0; i < 6; i++) g_swapFetch[i] = ByteSwap(f[i]);
    } else {
        memset(g_swapFetch, 0, sizeof(g_swapFetch));
    }

    if (frame == 1 || (frame % 60) == 0) {
        GpuFrameStats(frame);
        printf("[gpu] VdSwap Frame %d t=%u (frontbuffer=0x%08X, w=%u, h=%u)\n",
               frame, (unsigned)SDL_GetTicks(), fb_addr, fb_w, fb_h);
        fflush(stdout);
    }

    if (buffer_ptr) {
        uint32_t* dwords = (uint32_t*)buffer_ptr;
        dwords[0] = ByteSwap(0xC0036400U); // PM4_XE_SWAP Type 3, count 4
        dwords[1] = ByteSwap(0x53574150U); // 'SWAP'
        dwords[2] = ByteSwap(g_frontbuffer.address);
        dwords[3] = ByteSwap(g_frontbuffer.width);
        dwords[4] = ByteSwap(g_frontbuffer.height);
        for (int i = 5; i < 64; i++) {
            dwords[i] = ByteSwap(0x80000000U); // PM4 Type 2 (NOP)
        }
    }

    (void)unk2; (void)unk3; (void)unk4;
    (void)texture_format_ptr; (void)color_space_ptr;
}

void VdGetSystemCommandBuffer(void* a1, void* a2)
{
    static int s_call_count = 0;
    ++s_call_count;
    if (s_call_count <= 3) {
        printf("[gpu] VdGetSystemCommandBuffer(%p, %p) call #%d\n", a1, a2, s_call_count);
        fflush(stdout);
    }

    // a1 = command buffer header struct (~0x94 bytes)
    // a2 = GPU identifier / fence pointer. The game busy-waits reading this
    //      until it matches the value it submitted, confirming the GPU consumed
    //      the previous buffer. We must advance it each call so the loop exits.
    static std::atomic<uint32_t> s_gpuFence{ 0 };
    uint32_t fence = ++s_gpuFence;

    if (a1) {
        memset(a1, 0, 0x94);
        // Write fence value into the command buffer header so the game can
        // stamp it and compare with a2 on the next call.
        *(uint32_t*)a1 = ByteSwap(fence);
    }
    if (a2) {
        // This is the "completed fence" readback — always match whatever
        // was last submitted so the busy-wait terminates immediately.
        *(uint32_t*)a2 = ByteSwap(fence);
    }
}

uint32_t VdEnableDisableClockGating(uint32_t a1) { (void)a1; return 0; }
