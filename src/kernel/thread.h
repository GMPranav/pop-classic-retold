#pragma once

#include <deque>
#include <condition_variable>
#include <mutex>
#include "xdm.h"
#include <xbox.h>
#include <thread>
#include <atomic>

struct GuestThreadParams
{
    uint32_t function;
    uint32_t value;
    uint32_t flags;
};

struct GuestThreadContext
{
    PPCContext ppcContext{};
    uint8_t* thread = nullptr;

    GuestThreadContext(uint32_t cpuNumber);
    ~GuestThreadContext();
};

void UpdateAllThreadTimers(uint32_t ms);
void UpdateKeTimeStampBundle(uint32_t ms);
void InitKernelVariables();

struct GuestThreadHandle final : KernelObject
{
    GuestThreadParams params;
    std::atomic<bool> suspended;
    std::thread thread;
    uint32_t threadId;

    // User APCs queued to this thread. They are delivered (run on this thread) from an alertable wait.
    struct Apc { uint32_t routine, context, arg1, arg2; };
    std::mutex apcMutex;
    std::condition_variable apcCv;
    std::deque<Apc> apcQueue;
    std::atomic<bool> inAlertableWait{ false };
    std::atomic<bool> everAlertable{ false };

    GuestThreadHandle(const GuestThreadParams& p);
    ~GuestThreadHandle() override;

    uint32_t Wait(uint32_t timeout) override;
};

uint32_t ExCreateThread(
    be<uint32_t>* handle,
    uint32_t stackSize,
    be<uint32_t>* threadId,
    void* xapiThreadStartup,
    uint32_t startAddress,
    uint32_t startContext,
    uint32_t creationFlags
);

void ExTerminateThread(uint32_t exitCode);
uint32_t NtResumeThread(uint32_t handle, be<uint32_t>* suspendCount);
uint32_t NtSuspendThread(uint32_t handle, be<uint32_t>* previousSuspendCount);
uint32_t KeResumeThread(void* thread);
uint32_t KeDelayExecutionThread(uint32_t waitMode, bool alertable, be<int64_t>* timeout);
int32_t KeSetBasePriorityThread(uint32_t handle, int32_t priority);
uint32_t KeSetAffinityThread(uint32_t handle, uint32_t affinity);
uint32_t NtQueueApcThread(uint32_t handle, uint32_t apcRoutine, uint32_t apcContext, uint32_t arg1, uint32_t arg2);

uint32_t KeTlsAlloc();
uint32_t KeTlsFree(uint32_t index);
uint32_t KeTlsGetValue(uint32_t index);
uint32_t KeTlsSetValue(uint32_t index, uint32_t value);
