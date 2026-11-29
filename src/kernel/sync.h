#pragma once

#include "xdm.h"
#include <xbox.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdint>
#include <cstddef>

#ifdef _WIN32
extern "C" {
__declspec(dllimport) int __stdcall WaitOnAddress(volatile void* Address, void* CompareAddress, size_t AddressSize, unsigned long dwMilliseconds);
__declspec(dllimport) void __stdcall WakeByAddressSingle(void* Address);
__declspec(dllimport) void __stdcall WakeByAddressAll(void* Address);
}
#endif

struct Event final : KernelObject, HostObject<XKEVENT>
{
    bool manualReset;
    std::atomic<bool> signaled;

    Event(XKEVENT* header)
        : manualReset(!header->Type), signaled(!!header->SignalState)
    {
    }

    Event(bool manualReset, bool initialState)
        : manualReset(manualReset), signaled(initialState)
    {
    }

    uint32_t Wait(uint32_t timeout) override
    {
        if (timeout == 0)
        {
            if (manualReset)
            {
                if (!signaled.load(std::memory_order_acquire))
                    return STATUS_TIMEOUT;
            }
            else
            {
                bool expected = true;
                if (!signaled.compare_exchange_strong(expected, false, std::memory_order_acq_rel))
                    return STATUS_TIMEOUT;
            }
            return STATUS_SUCCESS;
        }

        auto start = std::chrono::steady_clock::now();
        auto duration = std::chrono::milliseconds(timeout);

        while (true)
        {
            if (manualReset)
            {
                if (signaled.load(std::memory_order_acquire))
                    return STATUS_SUCCESS;
            }
            else
            {
                bool expected = true;
                if (signaled.compare_exchange_strong(expected, false, std::memory_order_acq_rel))
                    return STATUS_SUCCESS;
            }

            unsigned long wait_ms = INFINITE;
            if (timeout != INFINITE)
            {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
                if (elapsed >= duration)
                    return STATUS_TIMEOUT;
                wait_ms = static_cast<unsigned long>((duration - elapsed).count());
            }

            bool zero = false;
            WaitOnAddress((volatile void*)&signaled, &zero, sizeof(bool), wait_ms);

            if (timeout != INFINITE)
            {
                if (manualReset)
                {
                    if (signaled.load(std::memory_order_acquire))
                        return STATUS_SUCCESS;
                }
                else
                {
                    bool expected = true;
                    if (signaled.compare_exchange_strong(expected, false, std::memory_order_acq_rel))
                        return STATUS_SUCCESS;
                }
                if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start) >= duration)
                    return STATUS_TIMEOUT;
            }
        }
    }

    bool Set()
    {
        signaled.store(true, std::memory_order_release);
        if (manualReset)
            WakeByAddressAll((void*)&signaled);
        else
            WakeByAddressSingle((void*)&signaled);
        return true;
    }

    bool Reset()
    {
        signaled.store(false, std::memory_order_release);
        return true;
    }
};

struct Semaphore final : KernelObject, HostObject<XKSEMAPHORE>
{
    std::atomic<uint32_t> count;
    uint32_t maximumCount;

    Semaphore(XKSEMAPHORE* semaphore)
        : count(semaphore->Header.SignalState), maximumCount(semaphore->Limit)
    {
    }

    Semaphore(uint32_t count, uint32_t maximumCount)
        : count(count), maximumCount(maximumCount)
    {
    }

    uint32_t Wait(uint32_t timeout) override
    {
        if (timeout == 0)
        {
            uint32_t currentCount = count.load(std::memory_order_acquire);
            while (currentCount != 0)
            {
                if (count.compare_exchange_weak(currentCount, currentCount - 1, std::memory_order_acq_rel))
                    return STATUS_SUCCESS;
            }
            return STATUS_TIMEOUT;
        }

        auto start = std::chrono::steady_clock::now();
        auto duration = std::chrono::milliseconds(timeout);

        while (true)
        {
            uint32_t currentCount = count.load(std::memory_order_acquire);
            while (currentCount != 0)
            {
                if (count.compare_exchange_weak(currentCount, currentCount - 1, std::memory_order_acq_rel))
                    return STATUS_SUCCESS;
            }

            unsigned long wait_ms = INFINITE;
            if (timeout != INFINITE)
            {
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
                if (elapsed >= duration)
                    return STATUS_TIMEOUT;
                wait_ms = static_cast<unsigned long>((duration - elapsed).count());
            }

            uint32_t zero = 0;
            WaitOnAddress((volatile void*)&count, &zero, sizeof(uint32_t), wait_ms);

            if (timeout != INFINITE)
            {
                currentCount = count.load(std::memory_order_acquire);
                while (currentCount != 0)
                {
                    if (count.compare_exchange_weak(currentCount, currentCount - 1, std::memory_order_acq_rel))
                        return STATUS_SUCCESS;
                }
                if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start) >= duration)
                    return STATUS_TIMEOUT;
            }
        }
    }

    void Release(uint32_t releaseCount, uint32_t* previousCount)
    {
        uint32_t prev = count.load(std::memory_order_relaxed);
        while (true)
        {
            if (previousCount != nullptr)
                *previousCount = prev;

            // NT fails a release past the limit (STATUS_SEMAPHORE_LIMIT_EXCEEDED) and leaves the count alone; never abort the host.
            if (prev + releaseCount > maximumCount) return;
            if (count.compare_exchange_weak(prev, prev + releaseCount, std::memory_order_acq_rel))
                break;
        }

        if (releaseCount == 1)
            WakeByAddressSingle((void*)&count);
        else
            WakeByAddressAll((void*)&count);
    }
};

uint32_t GuestTimeoutToMilliseconds(be<int64_t>* timeout);

uint32_t RtlInitializeCriticalSection(XRTL_CRITICAL_SECTION* cs);
void RtlInitializeCriticalSectionAndSpinCount(XRTL_CRITICAL_SECTION* cs, uint32_t spinCount);
void RtlEnterCriticalSection(XRTL_CRITICAL_SECTION* cs);
void RtlLeaveCriticalSection(XRTL_CRITICAL_SECTION* cs);
uint32_t RtlTryEnterCriticalSection(XRTL_CRITICAL_SECTION* cs);

void KfAcquireSpinLock(uint32_t* spinLock);
void KfReleaseSpinLock(uint32_t* spinLock);
void KeAcquireSpinLockAtRaisedIrql(uint32_t* spinLock);
void KeReleaseSpinLockFromRaisedIrql(uint32_t* spinLock);
uint32_t KfLowerIrql(uint32_t newIrql);
uint32_t KeRaiseIrqlToDpcLevel();

uint32_t NtCreateEvent(be<uint32_t>* handle, void* objAttributes, uint32_t eventType, uint32_t initialState);
uint32_t NtSetEvent(uint32_t handle, be<uint32_t>* previousState);
uint32_t NtClearEvent(uint32_t handle);
uint32_t KeSetEvent(XKEVENT* event, uint32_t increment, bool wait);
uint32_t KeResetEvent(XKEVENT* event);

uint32_t NtCreateSemaphore(be<uint32_t>* handle, void* objAttributes, uint32_t initialCount, uint32_t maximumCount);
uint32_t NtReleaseSemaphore(uint32_t handle, uint32_t releaseCount, be<uint32_t>* previousCount);
void KeInitializeSemaphore(XKSEMAPHORE* semaphore, uint32_t count, uint32_t limit);
uint32_t KeReleaseSemaphore(XKSEMAPHORE* semaphore, uint32_t increment, uint32_t adjustment, bool wait);

uint32_t NtWaitForSingleObjectEx(uint32_t handle, uint32_t waitMode, uint32_t alertable, be<int64_t>* timeout);
uint32_t KeWaitForSingleObject(void* object, uint32_t waitReason, uint32_t waitMode, bool alertable, be<int64_t>* timeout);
uint32_t KeWaitForMultipleObjects(uint32_t count, void** objects, uint32_t waitType, uint32_t waitReason, uint32_t waitMode, bool alertable, be<int64_t>* timeout, void* waitBlockArray);
