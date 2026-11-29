#include "function.h"
#include "memory.h"
#include "heap.h"
#include "sync.h"
#include "io.h"
#include "thread.h"
#include "gpu/gpu.h"
#include "audio/audio.h"
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <chrono>
#include <immintrin.h>
#include <SDL2/SDL.h>

// Debugging & Exceptions
void DbgBreakPoint() {}

void KeBugCheck(uint32_t code)
{
    fprintf(stderr, "[-] KeBugCheck: 0x%08X\n", code);
    exit(1);
}

void KeBugCheckEx(uint32_t code, uint32_t p1, uint32_t p2, uint32_t p3, uint32_t p4)
{
    fprintf(stderr, "[-] KeBugCheckEx: 0x%08X (0x%X, 0x%X, 0x%X, 0x%X)\n", code, p1, p2, p3, p4);
    exit(1);
}

void HalReturnToFirmware(uint32_t reason)
{
    printf("[+] HalReturnToFirmware (reason=%u), exiting cleanly.\n", reason);
    exit(0);
}

uint32_t KeGetCurrentProcessType()
{
    return 1; // 1 = Title process
}

uint32_t KeEnableFpuExceptions(bool enable)
{
    (void)enable;
    return 0;
}

void KeLockL2() {}
void KeUnlockL2() {}
void KeEnterCriticalRegion() {}
void KeLeaveCriticalRegion() {}
uint32_t KiApcNormalRoutineNop() { return 0; }

uint64_t KeQueryPerformanceFrequency()
{
    return 49875000; // Xenon standard 49.875 MHz
}

void KeQuerySystemTime(be<int64_t>* systemTime)
{
    if (!systemTime) return;
    auto now = std::chrono::system_clock::now().time_since_epoch();
    auto intervals = std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10000000>>>(now).count();
    *systemTime = intervals + 116444736000000000LL; // Epoch difference between 1601 and 1970
}

PPC_FUNC(sub_82119F00)
{
    uint32_t nowMs = (uint32_t)SDL_GetTicks();
    UpdateKeTimeStampBundle(nowMs);
    ctx.r3.u64 = nowMs;
}

uint32_t ExGetXConfigSetting(uint16_t Category, uint16_t Setting, void* Buffer, uint16_t SizeOfBuffer, be<uint32_t>* RequiredSize)
{
    if (RequiredSize) *RequiredSize = 4;
    if (Buffer && SizeOfBuffer >= 4) {
        if (Category == 0x0002 && Setting == 0x0002) { // Secured AV Region
            *(uint32_t*)Buffer = ByteSwap(0x00001000U); // North America
        } else {
            memset(Buffer, 0, SizeOfBuffer);
        }
    }
    return 0;
}

void ExRegisterTitleTerminateNotification() {}

// Memory
uint32_t MmAllocatePhysicalMemoryEx(uint32_t flags, uint32_t size, uint32_t protect, uint32_t minAddress, uint32_t maxAddress, uint32_t alignment)
{
    (void)flags; (void)protect; (void)minAddress; (void)maxAddress;
    void* ptr = g_userHeap.AllocPhysical(size, alignment);
    return g_memory.MapVirtual(ptr);
}

void MmFreePhysicalMemory(uint32_t type, uint32_t guestAddress)
{
    (void)type;
    if (guestAddress) {
        g_userHeap.Free(g_memory.Translate(guestAddress));
    }
}

uint32_t MmGetPhysicalAddress(uint32_t address)
{
    return address;
}

uint32_t MmQueryAddressProtect(uint32_t guestAddress)
{
    (void)guestAddress;
    return 0x04; // PAGE_READWRITE
}

static std::atomic<uint32_t> s_guestVirtualBump{ 0x10000000 };

uint32_t NtAllocateVirtualMemory(
    be<uint32_t>* baseAddress,
    be<uint32_t>* regionSize,
    uint32_t allocationType,
    uint32_t protect,
    uint32_t debugMemory
)
{
    (void)allocationType; (void)protect; (void)debugMemory;
    if (!baseAddress || !regionSize) return STATUS_FAIL_CHECK;

    uint32_t reqSize = *regionSize;
    if (reqSize == 0) return STATUS_FAIL_CHECK;

    // 64KB alignment for virtual page allocations (standard Xbox 360 / NT granularity)
    uint32_t alignedSize = (reqSize + 0xFFFF) & ~0xFFFF;

    if (*baseAddress == 0) {
        uint32_t addr = s_guestVirtualBump.fetch_add(alignedSize);
        *baseAddress = addr;
    }

    *regionSize = alignedSize;
    return STATUS_SUCCESS;
}

uint32_t NtFreeVirtualMemory(
    be<uint32_t>* baseAddress,
    be<uint32_t>* regionSize,
    uint32_t freeType,
    uint32_t debugMemory
)
{
    (void)baseAddress; (void)regionSize; (void)freeType; (void)debugMemory;
    // Virtual memory in flat committed 4GB address space remains valid.
    return STATUS_SUCCESS;
}

uint32_t NtQueryVirtualMemory(uint32_t address, void* memoryInformation, uint32_t length, be<uint32_t>* returnLength)
{
    (void)address; (void)length;
    if (memoryInformation) {
        memset(memoryInformation, 0, length);
    }
    if (returnLength) *returnLength = length;
    return STATUS_SUCCESS;
}

// Object Manager
uint32_t ObReferenceObjectByHandle(uint32_t handle, uint32_t desiredAccess, void* objectType, uint8_t accessMode, be<uint32_t>* object, void* handleInformation)
{
    (void)desiredAccess; (void)objectType; (void)accessMode; (void)handleInformation;
    if (object) *object = handle;
    return STATUS_SUCCESS;
}

uint32_t ObDereferenceObject(void* object)
{
    (void)object;
    return 0;
}

uint32_t ObCreateSymbolicLink(void* linkName, void* deviceName) { (void)linkName; (void)deviceName; return 0; }
uint32_t ObDeleteSymbolicLink(void* linkName) { (void)linkName; return 0; }

// RTL Utilities
void RtlFillMemoryUlong(void* destination, uint32_t length, uint32_t pattern)
{
    uint32_t* dst = (uint32_t*)destination;
    size_t count = length / 4;
    for (size_t i = 0; i < count; i++) {
        dst[i] = pattern;
    }
}

uint32_t RtlCompareMemoryUlong(const void* source, uint32_t length, uint32_t pattern)
{
    const uint32_t* src = (const uint32_t*)source;
    size_t count = length / 4;
    for (size_t i = 0; i < count; i++) {
        if (src[i] != pattern) return (uint32_t)(i * 4);
    }
    return length;
}

uint32_t RtlMultiByteToUnicodeN(wchar_t* unicodeString, uint32_t maxBytes, be<uint32_t>* bytesInUnicode, const char* multiByteString, uint32_t bytesInMultiByte)
{
    size_t maxChars = maxBytes / sizeof(wchar_t);
    size_t count = std::min<size_t>(maxChars, bytesInMultiByte);
    for (size_t i = 0; i < count; i++) {
        unicodeString[i] = (wchar_t)(unsigned char)multiByteString[i];
    }
    if (bytesInUnicode) *bytesInUnicode = (uint32_t)(count * sizeof(wchar_t));
    return STATUS_SUCCESS;
}

uint32_t RtlUnicodeToMultiByteN(char* multiByteString, uint32_t maxBytes, be<uint32_t>* bytesInMultiByte, const wchar_t* unicodeString, uint32_t bytesInUnicode)
{
    size_t unicodeCount = bytesInUnicode / sizeof(wchar_t);
    size_t count = std::min<size_t>(maxBytes, unicodeCount);
    for (size_t i = 0; i < count; i++) {
        multiByteString[i] = (char)unicodeString[i];
    }
    if (bytesInMultiByte) *bytesInMultiByte = (uint32_t)count;
    return STATUS_SUCCESS;
}

uint32_t RtlNtStatusToDosError(uint32_t status)
{
    return status == 0 ? 0 : 1;
}

void* RtlImageXexHeaderField(void* xexHeader, uint32_t fieldKey)
{
    (void)xexHeader; (void)fieldKey;
    return nullptr;
}

void RtlRaiseException_x(void* record)
{
    (void)record;
    fprintf(stderr, "[-] RtlRaiseException encountered!\n");
}

void RtlCaptureContext_x(void* context) { (void)context; }
void RtlUnwind_x(void* targetFrame, void* targetIp, void* exceptionRecord, void* returnValue)
{
    (void)targetFrame; (void)targetIp; (void)exceptionRecord; (void)returnValue;
}

uint32_t XexCheckExecutablePrivilege(uint32_t privilege)
{
    (void)privilege;
    return 1; // Granted
}

uint32_t XexGetModuleHandle(const char* moduleName, be<uint32_t>* moduleHandle)
{
    (void)moduleName;
    if (moduleHandle) *moduleHandle = 0x82000000;
    return STATUS_SUCCESS;
}

uint32_t XexGetProcedureAddress(uint32_t moduleHandle, uint32_t ordinal, be<uint32_t>* procAddress)
{
    (void)moduleHandle; (void)ordinal;
    if (procAddress) *procAddress = 0;
    return STATUS_SUCCESS;
}

uint32_t __C_specific_handler_x() { return 0; }

PPC_FUNC(__imp__DbgPrint)
{
    const char* fmt = (const char*)g_memory.Translate(ctx.r3.u32);
    if (fmt) {
#if POP_DEBUG
        printf("[GUEST DBG] %s\n", fmt);
#endif
    }
}

PPC_FUNC(__imp__sprintf)
{
    char* buf = (char*)g_memory.Translate(ctx.r3.u32);
    const char* fmt = (const char*)g_memory.Translate(ctx.r4.u32);
    if (buf && fmt) {
        strcpy(buf, fmt);
        ctx.r3.u64 = strlen(buf);
    } else {
        ctx.r3.u64 = 0;
    }
}

PPC_FUNC(__imp___vsnprintf)
{
    char* buf = (char*)g_memory.Translate(ctx.r3.u32);
    size_t count = ctx.r4.u32;
    const char* fmt = (const char*)g_memory.Translate(ctx.r5.u32);
    if (buf && fmt && count) {
        strncpy(buf, fmt, count);
        buf[count - 1] = '\0';
        ctx.r3.u64 = strlen(buf);
    } else {
        ctx.r3.u64 = 0;
    }
}

// Hook registrations for all XboxKrnl, Vd, and XAudio functions
GUEST_FUNCTION_HOOK(__imp__DbgBreakPoint, DbgBreakPoint);
GUEST_FUNCTION_HOOK(__imp__ExCreateThread, ExCreateThread);
GUEST_FUNCTION_HOOK(__imp__ExGetXConfigSetting, ExGetXConfigSetting);
GUEST_FUNCTION_HOOK(__imp__ExRegisterTitleTerminateNotification, ExRegisterTitleTerminateNotification);
GUEST_FUNCTION_HOOK(__imp__ExTerminateThread, ExTerminateThread);
GUEST_FUNCTION_HOOK(__imp__HalReturnToFirmware, HalReturnToFirmware);
GUEST_FUNCTION_HOOK(__imp__KeAcquireSpinLockAtRaisedIrql, KeAcquireSpinLockAtRaisedIrql);
GUEST_FUNCTION_HOOK(__imp__KeBugCheck, KeBugCheck);
GUEST_FUNCTION_HOOK(__imp__KeBugCheckEx, KeBugCheckEx);
GUEST_FUNCTION_HOOK(__imp__KeDelayExecutionThread, KeDelayExecutionThread);
GUEST_FUNCTION_HOOK(__imp__KeEnableFpuExceptions, KeEnableFpuExceptions);
GUEST_FUNCTION_HOOK(__imp__KeEnterCriticalRegion, KeEnterCriticalRegion);
GUEST_FUNCTION_HOOK(__imp__KeGetCurrentProcessType, KeGetCurrentProcessType);
GUEST_FUNCTION_HOOK(__imp__KeInitializeSemaphore, KeInitializeSemaphore);
GUEST_FUNCTION_HOOK(__imp__KeLeaveCriticalRegion, KeLeaveCriticalRegion);
GUEST_FUNCTION_HOOK(__imp__KeLockL2, KeLockL2);
GUEST_FUNCTION_HOOK(__imp__KeQueryPerformanceFrequency, KeQueryPerformanceFrequency);
GUEST_FUNCTION_HOOK(__imp__KeQuerySystemTime, KeQuerySystemTime);
GUEST_FUNCTION_HOOK(__imp__KeRaiseIrqlToDpcLevel, KeRaiseIrqlToDpcLevel);
GUEST_FUNCTION_HOOK(__imp__KeReleaseSemaphore, KeReleaseSemaphore);
GUEST_FUNCTION_HOOK(__imp__KeReleaseSpinLockFromRaisedIrql, KeReleaseSpinLockFromRaisedIrql);
GUEST_FUNCTION_HOOK(__imp__KeResetEvent, KeResetEvent);
GUEST_FUNCTION_HOOK(__imp__KeResumeThread, KeResumeThread);
GUEST_FUNCTION_HOOK(__imp__KeSetAffinityThread, KeSetAffinityThread);
GUEST_FUNCTION_HOOK(__imp__KeSetBasePriorityThread, KeSetBasePriorityThread);
GUEST_FUNCTION_HOOK(__imp__KeSetEvent, KeSetEvent);
GUEST_FUNCTION_HOOK(__imp__KeTlsAlloc, KeTlsAlloc);
GUEST_FUNCTION_HOOK(__imp__KeTlsFree, KeTlsFree);
GUEST_FUNCTION_HOOK(__imp__KeTlsGetValue, KeTlsGetValue);
GUEST_FUNCTION_HOOK(__imp__KeTlsSetValue, KeTlsSetValue);
GUEST_FUNCTION_HOOK(__imp__KeUnlockL2, KeUnlockL2);
GUEST_FUNCTION_HOOK(__imp__KeWaitForMultipleObjects, KeWaitForMultipleObjects);
GUEST_FUNCTION_HOOK(__imp__KeWaitForSingleObject, KeWaitForSingleObject);
GUEST_FUNCTION_HOOK(__imp__KfAcquireSpinLock, KfAcquireSpinLock);
GUEST_FUNCTION_HOOK(__imp__KfLowerIrql, KfLowerIrql);
GUEST_FUNCTION_HOOK(__imp__KfReleaseSpinLock, KfReleaseSpinLock);
GUEST_FUNCTION_HOOK(__imp__KiApcNormalRoutineNop, KiApcNormalRoutineNop);
GUEST_FUNCTION_HOOK(__imp__MmAllocatePhysicalMemoryEx, MmAllocatePhysicalMemoryEx);
GUEST_FUNCTION_HOOK(__imp__MmFreePhysicalMemory, MmFreePhysicalMemory);
GUEST_FUNCTION_HOOK(__imp__MmGetPhysicalAddress, MmGetPhysicalAddress);
GUEST_FUNCTION_HOOK(__imp__MmQueryAddressProtect, MmQueryAddressProtect);
GUEST_FUNCTION_HOOK(__imp__NtAllocateVirtualMemory, NtAllocateVirtualMemory);
GUEST_FUNCTION_HOOK(__imp__NtClearEvent, NtClearEvent);
GUEST_FUNCTION_HOOK(__imp__NtClose, NtClose);
GUEST_FUNCTION_HOOK(__imp__NtCreateEvent, NtCreateEvent);
GUEST_FUNCTION_HOOK(__imp__NtCreateFile, NtCreateFile);
GUEST_FUNCTION_HOOK(__imp__NtCreateSemaphore, NtCreateSemaphore);
GUEST_FUNCTION_HOOK(__imp__NtFlushBuffersFile, NtFlushBuffersFile);
GUEST_FUNCTION_HOOK(__imp__NtFreeVirtualMemory, NtFreeVirtualMemory);
GUEST_FUNCTION_HOOK(__imp__NtOpenFile, NtOpenFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryFullAttributesFile, NtQueryFullAttributesFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryInformationFile, NtQueryInformationFile);
GUEST_FUNCTION_HOOK(__imp__NtQueryVirtualMemory, NtQueryVirtualMemory);
GUEST_FUNCTION_HOOK(__imp__NtQueryVolumeInformationFile, NtQueryVolumeInformationFile);
GUEST_FUNCTION_HOOK(__imp__NtQueueApcThread, NtQueueApcThread);
GUEST_FUNCTION_HOOK(__imp__NtReadFile, NtReadFile);
GUEST_FUNCTION_HOOK(__imp__NtReleaseSemaphore, NtReleaseSemaphore);
GUEST_FUNCTION_HOOK(__imp__NtResumeThread, NtResumeThread);
GUEST_FUNCTION_HOOK(__imp__NtSetEvent, NtSetEvent);
GUEST_FUNCTION_HOOK(__imp__NtSetInformationFile, NtSetInformationFile);
GUEST_FUNCTION_HOOK(__imp__NtSuspendThread, NtSuspendThread);
GUEST_FUNCTION_HOOK(__imp__NtWaitForSingleObjectEx, NtWaitForSingleObjectEx);
GUEST_FUNCTION_HOOK(__imp__NtWriteFile, NtWriteFile);
GUEST_FUNCTION_HOOK(__imp__ObCreateSymbolicLink, ObCreateSymbolicLink);
GUEST_FUNCTION_HOOK(__imp__ObDeleteSymbolicLink, ObDeleteSymbolicLink);
GUEST_FUNCTION_HOOK(__imp__ObDereferenceObject, ObDereferenceObject);
GUEST_FUNCTION_HOOK(__imp__ObReferenceObjectByHandle, ObReferenceObjectByHandle);
GUEST_FUNCTION_HOOK(__imp__RtlCaptureContext, RtlCaptureContext_x);
GUEST_FUNCTION_HOOK(__imp__RtlCompareMemoryUlong, RtlCompareMemoryUlong);
GUEST_FUNCTION_HOOK(__imp__RtlEnterCriticalSection, RtlEnterCriticalSection);
GUEST_FUNCTION_HOOK(__imp__RtlFillMemoryUlong, RtlFillMemoryUlong);
GUEST_FUNCTION_HOOK(__imp__RtlFreeAnsiString, RtlFreeAnsiString);
GUEST_FUNCTION_HOOK(__imp__RtlImageXexHeaderField, RtlImageXexHeaderField);
GUEST_FUNCTION_HOOK(__imp__RtlInitAnsiString, RtlInitAnsiString);
GUEST_FUNCTION_HOOK(__imp__RtlInitUnicodeString, RtlInitUnicodeString);
GUEST_FUNCTION_HOOK(__imp__RtlInitializeCriticalSection, RtlInitializeCriticalSection);
GUEST_FUNCTION_HOOK(__imp__RtlLeaveCriticalSection, RtlLeaveCriticalSection);
GUEST_FUNCTION_HOOK(__imp__RtlMultiByteToUnicodeN, RtlMultiByteToUnicodeN);
GUEST_FUNCTION_HOOK(__imp__RtlNtStatusToDosError, RtlNtStatusToDosError);
GUEST_FUNCTION_HOOK(__imp__RtlRaiseException, RtlRaiseException_x);
GUEST_FUNCTION_HOOK(__imp__RtlTryEnterCriticalSection, RtlTryEnterCriticalSection);
GUEST_FUNCTION_HOOK(__imp__RtlUnicodeStringToAnsiString, RtlUnicodeStringToAnsiString);
GUEST_FUNCTION_HOOK(__imp__RtlUnicodeToMultiByteN, RtlUnicodeToMultiByteN);
GUEST_FUNCTION_HOOK(__imp__RtlUnwind, RtlUnwind_x);
GUEST_FUNCTION_HOOK(__imp__XexCheckExecutablePrivilege, XexCheckExecutablePrivilege);
GUEST_FUNCTION_HOOK(__imp__XexGetModuleHandle, XexGetModuleHandle);
GUEST_FUNCTION_HOOK(__imp__XexGetProcedureAddress, XexGetProcedureAddress);
GUEST_FUNCTION_HOOK(__imp____C_specific_handler, __C_specific_handler_x);

// GPU Hooks
GUEST_FUNCTION_HOOK(__imp__VdCallGraphicsNotificationRoutines, VdCallGraphicsNotificationRoutines);
GUEST_FUNCTION_HOOK(__imp__VdEnableDisableClockGating, VdEnableDisableClockGating);
GUEST_FUNCTION_HOOK(__imp__VdEnableRingBufferRPtrWriteBack, VdEnableRingBufferRPtrWriteBack);
GUEST_FUNCTION_HOOK(__imp__VdGetCurrentDisplayGamma, VdGetCurrentDisplayGamma);
GUEST_FUNCTION_HOOK(__imp__VdGetCurrentDisplayInformation, VdGetCurrentDisplayInformation);
GUEST_FUNCTION_HOOK(__imp__VdGetSystemCommandBuffer, VdGetSystemCommandBuffer);
GUEST_FUNCTION_HOOK(__imp__VdInitializeEngines, VdInitializeEngines);
GUEST_FUNCTION_HOOK(__imp__VdInitializeRingBuffer, VdInitializeRingBuffer);
GUEST_FUNCTION_HOOK(__imp__VdInitializeScalerCommandBuffer, VdInitializeScalerCommandBuffer);
GUEST_FUNCTION_HOOK(__imp__VdIsHSIOTrainingSucceeded, VdIsHSIOTrainingSucceeded);
GUEST_FUNCTION_HOOK(__imp__VdPersistDisplay, VdPersistDisplay);
GUEST_FUNCTION_HOOK(__imp__VdQueryVideoFlags, VdQueryVideoFlags);
GUEST_FUNCTION_HOOK(__imp__VdQueryVideoMode, VdQueryVideoMode);
GUEST_FUNCTION_HOOK(__imp__VdRetrainEDRAM, VdRetrainEDRAM);
GUEST_FUNCTION_HOOK(__imp__VdRetrainEDRAMWorker, VdRetrainEDRAMWorker);
GUEST_FUNCTION_HOOK(__imp__VdSetDisplayMode, VdSetDisplayMode);
GUEST_FUNCTION_HOOK(__imp__VdSetGraphicsInterruptCallback, VdSetGraphicsInterruptCallback);
GUEST_FUNCTION_HOOK(__imp__VdSetSystemCommandBufferGpuIdentifierAddress, VdSetSystemCommandBufferGpuIdentifierAddress);
GUEST_FUNCTION_HOOK(__imp__VdShutdownEngines, VdShutdownEngines);
GUEST_FUNCTION_HOOK(__imp__VdSwap, VdSwap);

// Audio Hooks
GUEST_FUNCTION_HOOK(__imp__XAudioGetVoiceCategoryVolume, XAudioGetVoiceCategoryVolume);
GUEST_FUNCTION_HOOK(__imp__XAudioGetVoiceCategoryVolumeChangeMask, XAudioGetVoiceCategoryVolumeChangeMask);
GUEST_FUNCTION_HOOK(__imp__XAudioRegisterRenderDriverClient, XAudioRegisterRenderDriverClient);
GUEST_FUNCTION_HOOK(__imp__XAudioSubmitRenderDriverFrame, XAudioSubmitRenderDriverFrame);
GUEST_FUNCTION_HOOK(__imp__XAudioUnregisterRenderDriverClient, XAudioUnregisterRenderDriverClient);
GUEST_FUNCTION_HOOK(__imp__XMACreateContext, XMACreateContext);
GUEST_FUNCTION_HOOK(__imp__XMAReleaseContext, XMAReleaseContext);

#include "ppc/ppc_context.h"
#include <atomic>
#include <thread>

// Guest `mftb`: the Xenon timebase ticks at 49.875 MHz (the value KeQueryPerformanceFrequency reports). The recompiled code used
// the raw host TSC (several GHz), so every timebase-based duration in the game elapsed ~60x too fast and 32-bit compares wrapped.
uint64_t PopTimebase()
{
    static const auto s_start = std::chrono::steady_clock::now();
    auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - s_start).count();
    return (uint64_t)ns * 49875000ull / 1000000000ull + 1000000ull;
}

void PopBadIndirect(uint32_t target, uint64_t lr)
{
    static std::atomic<int> n{ 0 };
    if (n++ < 20) { printf("[bad-indirect] call to invalid guest function %08X (lr=%08X) skipped\n", target, (uint32_t)lr); fflush(stdout); }
}

// The guest polls the GPU fence in sub_8211EDA0 in a tight loop. Use _mm_pause for low-latency
// detection of fence advances without burning full scheduler quanta, yielding only after repeated spins.
extern "C" PPC_FUNC(__imp__sub_8211EDA0);
PPC_FUNC(sub_8211EDA0)
{
    static thread_local unsigned s_spin = 0;
    if (++s_spin < 256) {
        for (int i = 0; i < 16; i++) _mm_pause();
    } else {
        std::this_thread::yield();
        s_spin = 0;
    }
    __imp__sub_8211EDA0(ctx, base);
}
