#include "thread.h"
#include "sync.h"
#include <cstdio>
#include <atomic>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <algorithm>
#include <immintrin.h>
#include <SDL2/SDL.h>

constexpr size_t PCR_SIZE   = 0xAB0;
constexpr size_t TLS_SIZE   = 0x100;
constexpr size_t TEB_SIZE   = 0x2E0;
constexpr size_t STACK_SIZE = 0x200000; // 2 MB stack
constexpr size_t TOTAL_SIZE = PCR_SIZE + TLS_SIZE + TEB_SIZE + STACK_SIZE;
constexpr size_t TEB_OFFSET = PCR_SIZE + TLS_SIZE;

static std::atomic<uint32_t> g_nextThreadId{ 0x1000 };
static std::atomic<uint32_t> g_nextTlsSlot{ 1 };

static std::mutex g_threadTebsMutex;
static std::vector<uint8_t*> g_threadTebs;

static constexpr uint32_t ADDR_VD_GPU_CLOCK        = 0x80240EC0; // ord 0x01C0
static constexpr uint32_t ADDR_VD_HSIO_LOCK        = 0x80240EC4; // ord 0x01C1
static constexpr uint32_t ADDR_VD_GLOBAL_DEVICE    = 0x80240E00; // ord 0x01BE
static constexpr uint32_t ADDR_KE_CERT_MONITOR     = 0x80240EC8; // ord 0x0266
static constexpr uint32_t ADDR_XEX_MODULE_HANDLE   = 0x80240ECC; // ord 0x0193
static constexpr uint32_t ADDR_EX_COMMAND_LINE     = 0x80240ED0; // ord 0x01AE
static constexpr uint32_t ADDR_KE_TIMESTAMP_BUNDLE = 0x80240EE0; // ord 0x00AD
static constexpr uint32_t ADDR_KE_DEBUG_MONITOR    = 0x80240EF8; // ord 0x0059
static constexpr uint32_t ADDR_EX_THREAD_OBJ_TYPE  = 0x80240EFC; // ord 0x001B
static constexpr uint32_t ADDR_XBOX_KRNL_VERSION   = 0x80240F00; // ord 0x0158

void UpdateKeTimeStampBundle(uint32_t ms)
{
    if (!g_memory.base) return;
    auto now = std::chrono::system_clock::now().time_since_epoch();
    int64_t intervals = std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10000000>>>(now).count();
    uint64_t system_time = (uint64_t)(intervals + 116444736000000000LL);
    uint64_t interrupt_time = (uint64_t)ms * 10000ULL;

    *(volatile uint64_t*)(g_memory.base + ADDR_KE_TIMESTAMP_BUNDLE + 0) = __builtin_bswap64(interrupt_time);
    *(volatile uint64_t*)(g_memory.base + ADDR_KE_TIMESTAMP_BUNDLE + 8) = __builtin_bswap64(system_time);
    *(volatile uint32_t*)(g_memory.base + ADDR_KE_TIMESTAMP_BUNDLE + 16) = __builtin_bswap32(ms);
    *(volatile uint32_t*)(g_memory.base + ADDR_KE_TIMESTAMP_BUNDLE + 20) = 0;
}

void InitKernelVariables()
{
    if (!g_memory.base) return;
    printf("[+] Initializing Xbox kernel variable exports and KeTimeStampBundle...\n");

    // 1. VdGpuClockInMHz (ord 0x01C0)
    *(volatile uint32_t*)(g_memory.base + 0x820006C4) = __builtin_bswap32(ADDR_VD_GPU_CLOCK);
    *(volatile uint32_t*)(g_memory.base + ADDR_VD_GPU_CLOCK) = __builtin_bswap32(500);

    // 2. VdHSIOCalibrationLock (ord 0x01C1)
    *(volatile uint32_t*)(g_memory.base + 0x820006D8) = __builtin_bswap32(ADDR_VD_HSIO_LOCK);
    *(volatile uint32_t*)(g_memory.base + ADDR_VD_HSIO_LOCK) = 0;

    // 3. VdGlobalDevice (ord 0x01BE)
    *(volatile uint32_t*)(g_memory.base + 0x8200075C) = __builtin_bswap32(ADDR_VD_GLOBAL_DEVICE);
    memset(g_memory.base + ADDR_VD_GLOBAL_DEVICE, 0, 64);

    // 4. KeCertMonitorData (ord 0x0266)
    *(volatile uint32_t*)(g_memory.base + 0x82000760) = __builtin_bswap32(ADDR_KE_CERT_MONITOR);
    *(volatile uint32_t*)(g_memory.base + ADDR_KE_CERT_MONITOR) = 0;

    // 5. XexExecutableModuleHandle (ord 0x0193)
    *(volatile uint32_t*)(g_memory.base + 0x8200077C) = __builtin_bswap32(ADDR_XEX_MODULE_HANDLE);
    *(volatile uint32_t*)(g_memory.base + ADDR_XEX_MODULE_HANDLE) = __builtin_bswap32(0x82000000);

    // 6. ExLoadedCommandLine (ord 0x01AE)
    *(volatile uint32_t*)(g_memory.base + 0x82000788) = __builtin_bswap32(ADDR_EX_COMMAND_LINE);
    strcpy((char*)(g_memory.base + ADDR_EX_COMMAND_LINE), "default.xex");

    // 7. KeDebugMonitorData (ord 0x0059)
    *(volatile uint32_t*)(g_memory.base + 0x820007D0) = __builtin_bswap32(ADDR_KE_DEBUG_MONITOR);
    *(volatile uint32_t*)(g_memory.base + ADDR_KE_DEBUG_MONITOR) = 0;

    // 8. ExThreadObjectType (ord 0x001B)
    *(volatile uint32_t*)(g_memory.base + 0x82000800) = __builtin_bswap32(ADDR_EX_THREAD_OBJ_TYPE);
    *(volatile uint32_t*)(g_memory.base + ADDR_EX_THREAD_OBJ_TYPE) = __builtin_bswap32(0xD0000001);

    // 9. KeTimeStampBundle (ord 0x00AD)
    *(volatile uint32_t*)(g_memory.base + 0x82000828) = __builtin_bswap32(ADDR_KE_TIMESTAMP_BUNDLE);
    UpdateKeTimeStampBundle((uint32_t)SDL_GetTicks());

    // 10. XboxKrnlVersion (ord 0x0158)
    *(volatile uint32_t*)(g_memory.base + 0x8200084C) = __builtin_bswap32(ADDR_XBOX_KRNL_VERSION);
    *(volatile uint16_t*)(g_memory.base + ADDR_XBOX_KRNL_VERSION + 0) = __builtin_bswap16(2);
    *(volatile uint16_t*)(g_memory.base + ADDR_XBOX_KRNL_VERSION + 2) = __builtin_bswap16(0);
    *(volatile uint16_t*)(g_memory.base + ADDR_XBOX_KRNL_VERSION + 4) = __builtin_bswap16(17559);
    *(volatile uint16_t*)(g_memory.base + ADDR_XBOX_KRNL_VERSION + 6) = __builtin_bswap16(0);

    // 11. XMA Context Array base address (read by sub_824E7D70 at 0x7FEA1800 and stored to 0x825B7A98)
    *(volatile uint32_t*)(g_memory.base + 0x7FEA1800) = __builtin_bswap32(0x80300000);
    *(volatile uint32_t*)(g_memory.base + 0x825B7A98) = __builtin_bswap32(0x80300000);

    printf("[+] Kernel variable exports initialized (KeTimeStampBundle at 0x%08X)\n", ADDR_KE_TIMESTAMP_BUNDLE);
}

void UpdateAllThreadTimers(uint32_t ms)
{
    UpdateKeTimeStampBundle(ms);

    std::lock_guard<std::mutex> lock(g_threadTebsMutex);
    for (uint8_t* teb : g_threadTebs) {
        if (teb) {
            *(volatile uint32_t*)(teb + 88) = ByteSwap(ms);
        }
    }
}

GuestThreadContext::GuestThreadContext(uint32_t cpuNumber)
{
    thread = (uint8_t*)g_userHeap.Alloc(TOTAL_SIZE);
    memset(thread, 0, TOTAL_SIZE);

    *(uint32_t*)thread = ByteSwap(g_memory.MapVirtual(thread + PCR_SIZE));
    *(uint32_t*)(thread + 0x100) = ByteSwap(g_memory.MapVirtual(thread + PCR_SIZE + TLS_SIZE));
    *(thread + 0x10C) = (uint8_t)cpuNumber;

    *(uint32_t*)(thread + TEB_OFFSET + 0x68) = ByteSwap(g_memory.MapVirtual(thread + PCR_SIZE));
    *(uint32_t*)(thread + TEB_OFFSET + 0x14C) = ByteSwap((uint32_t)g_nextThreadId.fetch_add(1));

    uint32_t nowMs = (uint32_t)SDL_GetTicks();
    *(uint32_t*)(thread + TEB_OFFSET + 88) = ByteSwap(nowMs);

    {
        std::lock_guard<std::mutex> lock(g_threadTebsMutex);
        g_threadTebs.push_back(thread + TEB_OFFSET);
    }

    ppcContext.r1.u64 = g_memory.MapVirtual(thread + TOTAL_SIZE - 0x100);
    ppcContext.r13.u64 = g_memory.MapVirtual(thread);

    SetPPCContext(ppcContext);
}

GuestThreadContext::~GuestThreadContext()
{
    if (thread) {
        {
            std::lock_guard<std::mutex> lock(g_threadTebsMutex);
            auto it = std::find(g_threadTebs.begin(), g_threadTebs.end(), thread + TEB_OFFSET);
            if (it != g_threadTebs.end()) g_threadTebs.erase(it);
        }
        g_userHeap.Free(thread);
        thread = nullptr;
    }
    g_ppcContext = nullptr;
}

static thread_local GuestThreadHandle* t_currentThread = nullptr;

static void GuestThreadEntryPoint(GuestThreadHandle* hThread)
{
    t_currentThread = hThread;
#if defined(__x86_64__) || defined(_M_X64)
    _mm_setcsr(_mm_getcsr() | 0x1F80);
#endif
    printf("[Thread] GuestThreadEntryPoint starting for threadId=%u (startAddr=0x%08X)\n",
           hThread->threadId, hThread->params.function);
    while (hThread->suspended.load(std::memory_order_acquire)) {
        bool one = true;
        WaitOnAddress((volatile void*)&hThread->suspended, &one, sizeof(bool), INFINITE);
    }
    printf("[Thread] GuestThreadEntryPoint running for threadId=%u (startAddr=0x%08X)\n",
           hThread->threadId, hThread->params.function);

    GuestThreadContext ctx(0);
    ctx.ppcContext.r3.u64 = hThread->params.value;

    PPCFunc* fn = g_memory.FindFunction(hThread->params.function);
    if (fn) {
        fn(ctx.ppcContext, g_memory.base);
    }
    printf("[Thread] GuestThreadEntryPoint finished for threadId=%u (startAddr=0x%08X)\n",
           hThread->threadId, hThread->params.function);
}

GuestThreadHandle::GuestThreadHandle(const GuestThreadParams& p)
    : params(p), suspended(false), threadId(g_nextThreadId.fetch_add(1))
{
    thread = std::thread(GuestThreadEntryPoint, this);
}

GuestThreadHandle::~GuestThreadHandle()
{
    if (thread.joinable()) {
        if (thread.get_id() != std::this_thread::get_id()) {
            thread.join();
        } else {
            thread.detach();
        }
    }
}

uint32_t GuestThreadHandle::Wait(uint32_t timeout)
{
    (void)timeout;
    if (thread.joinable()) {
        thread.join();
    }
    return STATUS_WAIT_0;
}

uint32_t ExCreateThread(
    be<uint32_t>* handle,
    uint32_t stackSize,
    be<uint32_t>* threadId,
    void* xapiThreadStartup,
    uint32_t startAddress,
    uint32_t startContext,
    uint32_t creationFlags
)
{
    (void)stackSize; (void)xapiThreadStartup;
    GuestThreadParams params{ startAddress, startContext, creationFlags };
    GuestThreadHandle* hThread = CreateKernelObject<GuestThreadHandle>(params);

    if (handle) *handle = GetKernelHandle(hThread);
    if (threadId) *threadId = hThread->threadId;

    printf("[Thread] ExCreateThread startAddr=0x%08X, ctx=0x%08X, flags=0x%X -> handle=0x%08X, threadId=%u\n",
           startAddress, startContext, creationFlags, handle ? (uint32_t)*handle : 0, hThread->threadId);

    return STATUS_SUCCESS;
}

void ExTerminateThread(uint32_t exitCode)
{
    (void)exitCode;
}

uint32_t NtResumeThread(uint32_t handle, be<uint32_t>* suspendCount)
{
    GuestThreadHandle* hThread = GetKernelObject<GuestThreadHandle>(handle);
    if (!hThread) return STATUS_FAIL_CHECK;

    bool wasSuspended = hThread->suspended.exchange(false);
    if (suspendCount) *suspendCount = wasSuspended ? 1 : 0;
    if (wasSuspended) {
        WakeByAddressAll((void*)&hThread->suspended);
    }
    return STATUS_SUCCESS;
}

uint32_t NtSuspendThread(uint32_t handle, be<uint32_t>* previousSuspendCount)
{
    GuestThreadHandle* hThread = GetKernelObject<GuestThreadHandle>(handle);
    if (!hThread) return STATUS_FAIL_CHECK;

    bool wasSuspended = hThread->suspended.exchange(true);
    if (previousSuspendCount) *previousSuspendCount = wasSuspended ? 1 : 0;
    if (hThread->thread.get_id() == std::this_thread::get_id()) {
        // Self-suspension: wait with a short timeout to prevent missed-signal deadlocks
        for (int i = 0; i < 2 && hThread->suspended.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        hThread->suspended.store(false);
    }
    return STATUS_SUCCESS;
}

uint32_t KeResumeThread(void* thread)
{
    if (!thread) return 0;
    GuestThreadHandle* hThread = static_cast<GuestThreadHandle*>(thread);
    bool wasSuspended = hThread->suspended.exchange(false);
    if (wasSuspended) {
        WakeByAddressAll((void*)&hThread->suspended);
    }
    return wasSuspended ? 1 : 0;
}

// Runs the pending user APCs of the calling thread on that thread. Returns true if any ran.
static bool DeliverUserApcs(GuestThreadHandle* h)
{
    bool ran = false;
    while (true) {
        GuestThreadHandle::Apc apc;
        {
            std::lock_guard<std::mutex> lock(h->apcMutex);
            if (h->apcQueue.empty()) break;
            apc = h->apcQueue.front();
            h->apcQueue.pop_front();
        }
        if (PPCFunc* fn = g_memory.FindFunction(apc.routine)) {
            PPCContext saved = *g_ppcContext;
            g_ppcContext->r3.u64 = apc.context;
            g_ppcContext->r4.u64 = apc.arg1;
            g_ppcContext->r5.u64 = apc.arg2;
            fn(*g_ppcContext, g_memory.base);
            *g_ppcContext = saved;
        }
        ran = true;
    }
    return ran;
}

uint32_t KeDelayExecutionThread(uint32_t waitMode, bool alertable, be<int64_t>* timeout)
{
    (void)waitMode;
    uint32_t ms = GuestTimeoutToMilliseconds(timeout);
    GuestThreadHandle* h = t_currentThread;
    if (alertable && h) {
        // Alertable sleep: wake early when a user APC is queued to this thread, run it here and report STATUS_USER_APC.
        std::unique_lock<std::mutex> lock(h->apcMutex);
        h->inAlertableWait.store(true); h->everAlertable.store(true);
        auto pred = [h] { return !h->apcQueue.empty(); };
        bool woke;
        if (ms == INFINITE) { h->apcCv.wait(lock, pred); woke = true; }
        else woke = h->apcCv.wait_for(lock, std::chrono::milliseconds(ms), pred);
        h->inAlertableWait.store(false);
        lock.unlock();
        if (woke && DeliverUserApcs(h)) return 0xC0; // STATUS_USER_APC
        return STATUS_SUCCESS;
    }
    if (ms == 0) {
        std::this_thread::yield();
    } else if (ms == INFINITE) {
        while (true) std::this_thread::sleep_for(std::chrono::hours(1));
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    return STATUS_SUCCESS;
}

int32_t KeSetBasePriorityThread(uint32_t handle, int32_t priority)
{
    (void)handle; (void)priority;
    return 0;
}

uint32_t KeSetAffinityThread(uint32_t handle, uint32_t affinity)
{
    // Guest code (e.g. the D3D worker threads) calls this on itself (handle 0) to pick a logical CPU. The game keeps per-CPU
    // queues indexed by the CPU byte in the PCR (r13+0x10C), so record the choice there like the reference emulator does.
    if (affinity != 0 && handle == 0 && g_ppcContext && g_ppcContext->r13.u32) {
        uint8_t cpu = (uint8_t)__builtin_ctz(affinity);
        if (cpu < 6) *(volatile uint8_t*)(g_memory.base + g_ppcContext->r13.u32 + 0x10C) = cpu;
    }
    return affinity;
}

struct ApcTask {
    PPCFunc* fn;
    uint32_t context;
    uint32_t arg1;
    uint32_t arg2;
};

static std::mutex g_apcMutex;
static std::condition_variable g_apcCv;
static std::vector<ApcTask> g_apcQueue;
static std::atomic<bool> g_apcWorkerRunning{ false };
static std::thread g_apcWorkerThread;

static void ApcWorkerMain()
{
#if defined(__x86_64__) || defined(_M_X64)
    _mm_setcsr(_mm_getcsr() | 0x1F80);
#endif
    GuestThreadContext apcThreadCtx(2);
    while (g_apcWorkerRunning.load()) {
        ApcTask task{};
        {
            std::unique_lock<std::mutex> lock(g_apcMutex);
            g_apcCv.wait(lock, [] {
                return !g_apcWorkerRunning.load() || !g_apcQueue.empty();
            });
            if (!g_apcWorkerRunning.load() && g_apcQueue.empty()) break;
            if (!g_apcQueue.empty()) {
                task = g_apcQueue.front();
                g_apcQueue.erase(g_apcQueue.begin());
            }
        }
        if (task.fn) {
            apcThreadCtx.ppcContext.r3.u64 = task.context;
            apcThreadCtx.ppcContext.r4.u64 = task.arg1;
            apcThreadCtx.ppcContext.r5.u64 = task.arg2;
            task.fn(apcThreadCtx.ppcContext, g_memory.base);
        }
    }
}

static void EnsureApcWorkerStarted()
{
    bool expected = false;
    if (g_apcWorkerRunning.compare_exchange_strong(expected, true)) {
        g_apcWorkerThread = std::thread(ApcWorkerMain);
    }
}

uint32_t NtQueueApcThread(uint32_t handle, uint32_t apcRoutine, uint32_t apcContext, uint32_t arg1, uint32_t arg2)
{
    if (apcRoutine) {
        if (GuestThreadHandle* target = GetKernelObject<GuestThreadHandle>(handle)) {
            // A user APC must run on its target thread (serialised with that thread's own code), so queue it there even if the
            // thread is busy; it is delivered at the next alertable wait. Only threads that never wait alertably use the worker.
            if (target->inAlertableWait.load() || target->everAlertable.load()) {
                {
                    std::lock_guard<std::mutex> lock(target->apcMutex);
                    target->apcQueue.push_back({ apcRoutine, apcContext, arg1, arg2 });
                }
                target->apcCv.notify_all();
                return STATUS_SUCCESS;
            }
        }
        PPCFunc* fn = g_memory.FindFunction(apcRoutine);
        if (fn) {
            EnsureApcWorkerStarted();
            {
                std::lock_guard<std::mutex> lock(g_apcMutex);
                g_apcQueue.push_back({ fn, apcContext, arg1, arg2 });
            }
            g_apcCv.notify_one();
        } else {
            printf("[-] NtQueueApcThread: could not find function for 0x%08X\n", apcRoutine);
            fflush(stdout);
        }
    }
    return STATUS_SUCCESS;
}

uint32_t KeTlsAlloc()
{
    return g_nextTlsSlot.fetch_add(1);
}

uint32_t KeTlsFree(uint32_t index)
{
    (void)index;
    return 1;
}

uint32_t KeTlsGetValue(uint32_t index)
{
    if (!g_ppcContext || !g_ppcContext->r13.u32) return 0;
    uint8_t* thread = (uint8_t*)g_memory.Translate(g_ppcContext->r13.u32);
    if (!thread) return 0;
    return ByteSwap(*(uint32_t*)(thread + PCR_SIZE + (index * 4)));
}

uint32_t KeTlsSetValue(uint32_t index, uint32_t value)
{
    if (!g_ppcContext || !g_ppcContext->r13.u32) return 0;
    uint8_t* thread = (uint8_t*)g_memory.Translate(g_ppcContext->r13.u32);
    if (!thread) return 0;
    *(uint32_t*)(thread + PCR_SIZE + (index * 4)) = ByteSwap(value);
    return 1;
}
