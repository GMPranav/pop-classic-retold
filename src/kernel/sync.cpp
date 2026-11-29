#include "sync.h"
#include <cstdio>
#include <thread>
#include <chrono>

uint32_t GuestTimeoutToMilliseconds(be<int64_t>* timeout)
{
    if (!timeout) return INFINITE;
    int64_t val = *timeout;
    if (val < 0) {
        // Relative interval in 100ns units. INT64_MIN (and anything past what fits in 32-bit ms) is "forever".
        if (val == INT64_MIN) return INFINITE;
        uint64_t ms = (uint64_t)(-val) / 10000;
        return ms >= 0xFFFFFFFEull ? INFINITE : (uint32_t)ms;
    }
    return INFINITE;
}

uint32_t RtlInitializeCriticalSection(XRTL_CRITICAL_SECTION* cs)
{
    if (!cs) return STATUS_FAIL_CHECK;
    cs->Header.Absolute = 0;
    cs->LockCount = -1;
    cs->RecursionCount = 0;
    cs->OwningThread = 0;
    return STATUS_SUCCESS;
}

void RtlInitializeCriticalSectionAndSpinCount(XRTL_CRITICAL_SECTION* cs, uint32_t spinCount)
{
    (void)spinCount;
    RtlInitializeCriticalSection(cs);
}

void RtlEnterCriticalSection(XRTL_CRITICAL_SECTION* cs)
{
    if (!cs) return;

    uint32_t thisThread = (g_ppcContext && g_ppcContext->r13.u32) ? (uint32_t)g_ppcContext->r13.u32 : 1;
    std::atomic_ref<uint32_t> owner(cs->OwningThread);

    while (true)
    {
        uint32_t prev = 0;
        if (owner.compare_exchange_strong(prev, thisThread, std::memory_order_acq_rel))
        {
            // Unowned: the count must be zero. Guest code may have left it uninitialised.
            cs->RecursionCount = 1;
            return;
        }
        if (prev == thisThread)
        {
            cs->RecursionCount++;
            return;
        }
        WaitOnAddress((volatile void*)&cs->OwningThread, &prev, sizeof(uint32_t), INFINITE);
    }
}

void RtlLeaveCriticalSection(XRTL_CRITICAL_SECTION* cs)
{
    if (!cs) return;

    if (--cs->RecursionCount == 0)
    {
        std::atomic_ref<uint32_t> owner(cs->OwningThread);
        owner.store(0, std::memory_order_release);
        WakeByAddressSingle((void*)&cs->OwningThread);
    }
}

uint32_t RtlTryEnterCriticalSection(XRTL_CRITICAL_SECTION* cs)
{
    if (!cs) return 0;

    uint32_t thisThread = (g_ppcContext && g_ppcContext->r13.u32) ? (uint32_t)g_ppcContext->r13.u32 : 1;
    std::atomic_ref<uint32_t> owner(cs->OwningThread);

    uint32_t prev = 0;
    if (owner.compare_exchange_strong(prev, thisThread) || prev == thisThread)
    {
        cs->RecursionCount++;
        return 1;
    }
    return 0;
}

void KfAcquireSpinLock(uint32_t* spinLock)
{
    if (!spinLock) return;
    std::atomic_ref<uint32_t> lockRef(*spinLock);
    uint32_t thisThread = (g_ppcContext && g_ppcContext->r13.u32) ? (uint32_t)g_ppcContext->r13.u32 : 1;
    uint32_t expectedOwner = ByteSwap(thisThread);

    int spins = 0;
    while (true)
    {
        uint32_t cur = lockRef.load();
        if (cur == expectedOwner || cur == thisThread) {
            // Already owned by this thread
            break;
        }
        uint32_t expected = 0;
        if (lockRef.compare_exchange_weak(expected, expectedOwner))
            break;
        if (++spins == 100000) {
            printf("[sync-warn] KfAcquireSpinLock spinning at %p (cur=0x%08X, expectedOwner=0x%08X, thisThread=0x%08X)\n",
                   (void*)spinLock, cur, expectedOwner, thisThread);
            fflush(stdout);
            // Force-break to avoid locking entire engine
            lockRef.store(expectedOwner);
            break;
        }
        std::this_thread::yield();
    }
}

void KfReleaseSpinLock(uint32_t* spinLock)
{
    if (!spinLock) return;
    std::atomic_ref<uint32_t> lockRef(*spinLock);
    lockRef.store(0);
}

void KeAcquireSpinLockAtRaisedIrql(uint32_t* spinLock)
{
    KfAcquireSpinLock(spinLock);
}

void KeReleaseSpinLockFromRaisedIrql(uint32_t* spinLock)
{
    KfReleaseSpinLock(spinLock);
}

uint32_t KfLowerIrql(uint32_t newIrql)
{
    return newIrql;
}

uint32_t KeRaiseIrqlToDpcLevel()
{
    return 2; // DISPATCH_LEVEL
}

uint32_t NtCreateEvent(be<uint32_t>* handle, void* objAttributes, uint32_t eventType, uint32_t initialState)
{
    (void)objAttributes;
    Event* ev = CreateKernelObject<Event>(!eventType, !!initialState);
    if (handle) *handle = GetKernelHandle(ev);
    return STATUS_SUCCESS;
}

uint32_t NtSetEvent(uint32_t handle, be<uint32_t>* previousState)
{
    Event* ev = GetKernelObject<Event>(handle);
    if (!ev) return STATUS_FAIL_CHECK;
    if (previousState) *previousState = ev->signaled.load() ? 1 : 0;
    ev->Set();
    return STATUS_SUCCESS;
}

uint32_t NtClearEvent(uint32_t handle)
{
    Event* ev = GetKernelObject<Event>(handle);
    if (!ev) return STATUS_FAIL_CHECK;
    ev->Reset();
    return STATUS_SUCCESS;
}

static std::atomic<uint32_t> g_keSetEventGeneration{ 0 };

uint32_t KeSetEvent(XKEVENT* event, uint32_t increment, bool wait)
{
    (void)increment; (void)wait;
    if (!event) return 0;
    Event* ev = QueryKernelObject<Event>(*event);
    if (ev) ev->Set();
    ++g_keSetEventGeneration;
    WakeByAddressAll((void*)&g_keSetEventGeneration);
    return 0;
}

uint32_t KeResetEvent(XKEVENT* event)
{
    if (!event) return 0;
    Event* ev = QueryKernelObject<Event>(*event);
    if (ev) ev->Reset();
    return 0;
}

uint32_t NtCreateSemaphore(be<uint32_t>* handle, void* objAttributes, uint32_t initialCount, uint32_t maximumCount)
{
    (void)objAttributes;
    Semaphore* sem = CreateKernelObject<Semaphore>(initialCount, maximumCount);
    if (handle) *handle = GetKernelHandle(sem);
    return STATUS_SUCCESS;
}

uint32_t NtReleaseSemaphore(uint32_t handle, uint32_t releaseCount, be<uint32_t>* previousCount)
{
    Semaphore* sem = GetKernelObject<Semaphore>(handle);
    if (!sem) return STATUS_FAIL_CHECK;
    uint32_t prev = 0;
    sem->Release(releaseCount, &prev);
    if (previousCount) *previousCount = prev;
    return STATUS_SUCCESS;
}

void KeInitializeSemaphore(XKSEMAPHORE* semaphore, uint32_t count, uint32_t limit)
{
    if (!semaphore) return;
    semaphore->Header.Type = 5;
    semaphore->Header.SignalState = count;
    semaphore->Limit = limit;
    QueryKernelObject<Semaphore>(semaphore->Header);
}

uint32_t KeReleaseSemaphore(XKSEMAPHORE* semaphore, uint32_t increment, uint32_t adjustment, bool wait)
{
    (void)increment; (void)wait;
    if (!semaphore) return 0;
    Semaphore* sem = QueryKernelObject<Semaphore>(semaphore->Header);
    if (sem) {
        uint32_t prev = 0;
        sem->Release(adjustment, &prev);
        return prev;
    }
    return 0;
}

uint32_t NtWaitForSingleObjectEx(uint32_t handle, uint32_t waitMode, uint32_t alertable, be<int64_t>* timeout)
{
    (void)waitMode; (void)alertable;
    uint32_t timeout_ms = GuestTimeoutToMilliseconds(timeout);
    KernelObject* obj = GetKernelObject(handle);
    if (!obj) return STATUS_FAIL_CHECK;
    return obj->Wait(timeout_ms);
}

uint32_t KeWaitForSingleObject(void* object, uint32_t waitReason, uint32_t waitMode, bool alertable, be<int64_t>* timeout)
{
    (void)waitReason; (void)waitMode; (void)alertable;
    if (!object) return STATUS_FAIL_CHECK;
    uint32_t timeout_ms = GuestTimeoutToMilliseconds(timeout);

    XDISPATCHER_HEADER* header = (XDISPATCHER_HEADER*)object;
    switch (header->Type)
    {
    case 0:
    case 1:
    {
        Event* ev = QueryKernelObject<Event>(*header);
        if (ev) return ev->Wait(timeout_ms);
        break;
    }
    case 5:
    {
        Semaphore* sem = QueryKernelObject<Semaphore>(*header);
        if (sem) return sem->Wait(timeout_ms);
        break;
    }
    default:
    {
        std::lock_guard<std::mutex> guard{ g_kernelLock };
        if (header->WaitListHead.Flink == OBJECT_SIGNATURE)
        {
            KernelObject* obj = static_cast<KernelObject*>(g_memory.Translate(header->WaitListHead.Blink.get()));
            if (obj) return obj->Wait(timeout_ms);
        }
        break;
    }
    }
    { static std::atomic<int> n{0}; if (n++ < 30) { printf("[sync-fallback] KeWaitForSingleObject returning SUCCESS without waiting: obj=%p type=%u timeout_ms=%u\n", object, (unsigned)header->Type, timeout_ms); fflush(stdout); } }
    return STATUS_SUCCESS;
}

uint32_t KeWaitForMultipleObjects(uint32_t count, void** objects, uint32_t waitType, uint32_t waitReason, uint32_t waitMode, bool alertable, be<int64_t>* timeout, void* waitBlockArray)
{
    (void)waitReason; (void)waitMode; (void)alertable; (void)waitBlockArray;
    uint32_t timeout_ms = GuestTimeoutToMilliseconds(timeout);

    // The guest passes an array of 32-bit big-endian guest addresses.
    // On 64-bit host, void** strides by 8 bytes — NOT 4. We must treat this
    // as a packed uint32_t array to index correctly at 4-byte stride.
    const uint32_t* guestObjects = reinterpret_cast<const uint32_t*>(objects);

    static int s_kwfmo_calls = 0;
    bool log_this = (++s_kwfmo_calls <= 5);

    if (log_this) {
        printf("[sync] KeWaitForMultipleObjects #%d count=%u waitType=%u timeout_ms=%u objects_host=%p\n",
               s_kwfmo_calls, count, waitType, timeout_ms, (void*)objects);
        fflush(stdout);
    }

    auto resolveHeader = [&](uint32_t i) -> XDISPATCHER_HEADER* {
        if (!guestObjects) return nullptr;
        uint32_t guestAddr = ByteSwap(guestObjects[i]);
        if (log_this) {
            printf("[sync]   objects[%u] guestAddr=0x%08X -> header=%p\n",
                   i, guestAddr, guestAddr ? (void*)g_memory.Translate(guestAddr) : nullptr);
            fflush(stdout);
        }
        if (guestAddr == 0) return nullptr;
        return (XDISPATCHER_HEADER*)g_memory.Translate(guestAddr);
    };

    if (waitType == 0) // WaitAll
    {
        for (uint32_t i = 0; i < count; i++)
        {
            XDISPATCHER_HEADER* header = resolveHeader(i);
            if (header) {
                Event* ev = QueryKernelObject<Event>(*header);
                if (log_this) printf("[sync]   objects[%u] type=%u ev=%p\n", i, header->Type, (void*)ev);
                if (ev) ev->Wait(timeout_ms);
            }
        }
        return STATUS_SUCCESS;
    }
    else // WaitAny
    {
        std::vector<Event*> events(count, nullptr);
        for (uint32_t i = 0; i < count; i++) {
            XDISPATCHER_HEADER* header = resolveHeader(i);
            if (header) {
                events[i] = QueryKernelObject<Event>(*header);
                if (log_this) printf("[sync]   objects[%u] type=%u ev=%p signaled=%d\n",
                    i, header->Type, (void*)events[i],
                    events[i] ? (int)events[i]->signaled.load() : -1);
            }
        }
        fflush(stdout);

        auto start = std::chrono::steady_clock::now();
        auto duration = std::chrono::milliseconds(timeout_ms);
        // Enforce a maximum wait of 500ms to prevent infinite block
        // when the mix thread is not yet able to signal these events.
        auto cap = std::chrono::milliseconds(500);

        while (true)
        {
            uint32_t gen = g_keSetEventGeneration.load();
            for (uint32_t i = 0; i < count; i++) {
                if (events[i] && events[i]->Wait(0) == STATUS_SUCCESS) {
                    if (log_this) printf("[sync]   KeWaitForMultipleObjects -> STATUS_WAIT_%u\n", i);
                    return STATUS_WAIT_0 + i;
                }
            }

            if (timeout_ms != INFINITE && (std::chrono::steady_clock::now() - start >= duration)) {
                return STATUS_TIMEOUT;
            }

            // Safety cap: don't block more than 500ms regardless of timeout
            if (std::chrono::steady_clock::now() - start >= cap) {
                printf("[sync]   KeWaitForMultipleObjects 500ms cap hit -> returning STATUS_TIMEOUT\n");
                fflush(stdout);
                return STATUS_TIMEOUT;
            }

            // Wait until any event is signaled via KeSetEvent, or wake periodically (5ms)
            WaitOnAddress((volatile void*)&g_keSetEventGeneration, &gen, sizeof(uint32_t), 5);
        }
    }
}

