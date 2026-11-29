#include "audio.h"
#include <AL/al.h>
#include <AL/alc.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>

#include "kernel/thread.h"
#include "kernel/memory.h"
#include <thread>
#include <atomic>
#include <vector>
#include <mutex>
#include <chrono>

struct DriverClient {
    uint32_t callback;
    uint32_t context;
};

static std::mutex s_driverMutex;
static std::vector<DriverClient> s_driverClients;
static std::thread s_audioThread;
static std::atomic<bool> s_audioRunning{ false };

static ALCdevice* g_alDevice = nullptr;
static ALCcontext* g_alContext = nullptr;
static ALuint s_alSource = 0;
static ALuint s_alBuffers[4] = {0, 0, 0, 0};
static bool s_alInitialized = false;

static constexpr uint32_t XMA_CONTEXT_POOL_ADDR = 0x80300000;
static constexpr uint32_t XMA_CONTEXT_COUNT = 256;
static constexpr uint32_t XMA_CONTEXT_SIZE = 64; // 64 bytes per XMA context

static bool s_xmaAllocated[XMA_CONTEXT_COUNT] = { false };
static std::mutex s_xmaMutex;

void Audio_Init()
{
    g_alDevice = alcOpenDevice(nullptr);
    if (g_alDevice) {
        g_alContext = alcCreateContext(g_alDevice, nullptr);
        if (g_alContext) {
            alcMakeContextCurrent(g_alContext);
            printf("[+] Initialized OpenAL Soft audio output (%s)\n", alcGetString(g_alDevice, ALC_DEVICE_SPECIFIER));
        }
    }

    // Initialize guest XMA context pool at 0x80300000
    if (g_memory.base) {
        memset(g_memory.base + XMA_CONTEXT_POOL_ADDR, 0, XMA_CONTEXT_COUNT * XMA_CONTEXT_SIZE);
        // Write pool base physical address to the guest global pointer at 0x825B7A98
        *(volatile uint32_t*)(g_memory.base + 0x825B7A98) = ByteSwap(XMA_CONTEXT_POOL_ADDR);
        // Also ensure MMIO context array pointer at 0x7FEA0000+0x1800 (if read by sub_824E7D70) points here
        *(volatile uint32_t*)(g_memory.base + 0x7FEA1800) = ByteSwap(XMA_CONTEXT_POOL_ADDR);
        printf("[audio] Initialized XMA context pool at guest 0x%08X (64 contexts)\n", XMA_CONTEXT_POOL_ADDR);
    }
}

void Audio_Shutdown()
{
    if (s_audioRunning.load()) {
        s_audioRunning.store(false);
        if (s_audioThread.joinable()) {
            s_audioThread.join();
        }
    }
    if (g_alContext) {
        alcMakeContextCurrent(nullptr);
        alcDestroyContext(g_alContext);
        g_alContext = nullptr;
    }
    if (g_alDevice) {
        alcCloseDevice(g_alDevice);
        g_alDevice = nullptr;
    }
}

uint32_t XAudioGetVoiceCategoryVolume(uint32_t category, float* volume)
{
    (void)category;
    if (volume) *volume = 1.0f;
    return 0;
}

uint32_t XAudioGetVoiceCategoryVolumeChangeMask(uint32_t* mask)
{
    if (mask) *mask = 0;
    return 0;
}

static void StartAudioDriverThread()
{
    if (s_audioRunning.load()) return;
    s_audioRunning.store(true);
    s_audioThread = std::thread([]() {
        GuestThreadContext audioCtx(2); // Virtual CPU 2
        printf("[audio] Audio render driver thread started\n");
        fflush(stdout);

        while (s_audioRunning.load()) {
            // ~187.5 Hz (every 5.33 ms) or ~60 Hz (16.6 ms)
            // Standard XAudio driver period is typically 5.33ms (128 samples @ 48kHz) or 16.66ms (256/512 samples)
            std::this_thread::sleep_for(std::chrono::microseconds(5333));

            std::vector<DriverClient> clients;
            {
                std::lock_guard<std::mutex> lock(s_driverMutex);
                clients = s_driverClients;
            }

            for (const auto& client : clients) {
                if (client.callback) {
                    PPCFunc* fn = g_memory.FindFunction(client.callback);
                    if (fn) {
                        // Callback(context)
                        audioCtx.ppcContext.r3.u64 = client.context;
                        fn(audioCtx.ppcContext, g_memory.base);
                    }
                }
            }
        }
        printf("[audio] Audio render driver thread exiting\n");
        fflush(stdout);
    });
}

uint32_t XAudioRegisterRenderDriverClient(void* client, void* handle)
{
    printf("[audio] XAudioRegisterRenderDriverClient(client=%p, handle=%p)\n", client, handle);
    if (client) {
        const uint32_t* c = (const uint32_t*)client;
        uint32_t callback = ByteSwap(c[0]);
        uint32_t context = ByteSwap(c[1]);
        printf("        client callback=0x%08X (fn=%p), context=0x%08X\n",
               callback, (void*)g_memory.FindFunction(callback), context);

        std::lock_guard<std::mutex> lock(s_driverMutex);
        s_driverClients.push_back({ callback, context });
    }
    if (handle) {
        *(uint32_t*)handle = ByteSwap(0xCAFE0001);
    }
    fflush(stdout);

    StartAudioDriverThread();
    return 0;
}

uint32_t XAudioUnregisterRenderDriverClient(void* client)
{
    printf("[audio] XAudioUnregisterRenderDriverClient(client=%p)\n", client);
    fflush(stdout);
    return 0;
}

uint32_t XAudioSubmitRenderDriverFrame(void* client, void* frame)
{
    static int s_frame_submits = 0;
    ++s_frame_submits;

    if (!frame) return 0;
    if (!g_alContext) return 0;

    // ------------------------------------------------------------------
    // Xbox 360 XAudio render driver frame: `frame` points straight at the
    // mix buffer, not at a header. It holds 256 samples per channel of
    // 6-channel (5.1: FL FR FC LFE BL BR) interleaved big-endian float32 @ 48 kHz.
    // We downmix to stereo s16 for OpenAL.
    // ------------------------------------------------------------------
    constexpr uint32_t kSamples  = 256;
    constexpr uint32_t kSrcChans = 6;
    constexpr uint32_t channels  = 2;
    constexpr uint32_t sample_rate = 48000;

    const uint32_t* src = (const uint32_t*)frame;
    static std::vector<int16_t> s_pcmSwap;
    uint32_t total_samples = kSamples * channels;
    s_pcmSwap.resize(total_samples);

    float peak = 0.0f;
    for (uint32_t i = 0; i < kSamples; i++) {
        float c[kSrcChans];
        for (uint32_t ch = 0; ch < kSrcChans; ch++) {
            uint32_t bits = ByteSwap(src[i * kSrcChans + ch]);
            memcpy(&c[ch], &bits, sizeof(float));
        }
        // FL/FR + 0.707*(center + back); LFE dropped
        float l = c[0] + 0.707f * (c[2] + c[4]);
        float r = c[1] + 0.707f * (c[2] + c[5]);
        peak = (std::max)(peak, (std::max)(std::fabs(l), std::fabs(r)));
        l = (std::min)(1.0f, (std::max)(-1.0f, l));
        r = (std::min)(1.0f, (std::max)(-1.0f, r));
        s_pcmSwap[i * 2 + 0] = (int16_t)(l * 32767.0f);
        s_pcmSwap[i * 2 + 1] = (int16_t)(r * 32767.0f);
    }

    static float s_peakSinceLog = 0.0f;
    s_peakSinceLog = (std::max)(s_peakSinceLog, peak);
    if (s_frame_submits <= 3 || (s_frame_submits % 180) == 0) {
        printf("[audio] XAudioSubmitRenderDriverFrame #%d peak=%.4f (max since last log)\n",
               s_frame_submits, s_peakSinceLog);
        fflush(stdout);
        s_peakSinceLog = 0.0f;
    }

    // ------------------------------------------------------------------
    // Lazy-init OpenAL source + 4 streaming buffers
    // ------------------------------------------------------------------
    if (!s_alInitialized) {
        alGenBuffers(4, s_alBuffers);
        alGenSources(1, &s_alSource);
        alSourcef(s_alSource, AL_GAIN, 1.0f);
        alSourcei(s_alSource, AL_SOURCE_RELATIVE, AL_TRUE);
        alSource3f(s_alSource, AL_POSITION, 0.0f, 0.0f, 0.0f);
        s_alInitialized = true;
        printf("[audio] OpenAL streaming source/buffers initialized\n");
        fflush(stdout);
    }

    // Reclaim any processed buffers back into the pool
    ALint processed = 0;
    alGetSourcei(s_alSource, AL_BUFFERS_PROCESSED, &processed);

    // Find a free buffer slot
    ALuint buf = 0;
    if (processed > 0) {
        alSourceUnqueueBuffers(s_alSource, 1, &buf);
    } else {
        // Check if we still have un-queued slots from initial set
        ALint queued = 0;
        alGetSourcei(s_alSource, AL_BUFFERS_QUEUED, &queued);
        if (queued < 4) {
            buf = s_alBuffers[queued]; // use next unqueued buffer
        } else {
            // All 4 slots are busy and none processed yet — drop frame to avoid stutter
            return 0;
        }
    }

    ALenum fmt = (channels == 2) ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
    alBufferData(buf, fmt, s_pcmSwap.data(), (ALsizei)(total_samples * sizeof(int16_t)), (ALsizei)sample_rate);
    alSourceQueueBuffers(s_alSource, 1, &buf);

    // Kick the source if it stopped (underrun recovery)
    ALint state = 0;
    alGetSourcei(s_alSource, AL_SOURCE_STATE, &state);
    if (state != AL_PLAYING) {
        alSourcePlay(s_alSource);
    }

    return 0;
}

uint32_t XMACreateContext(void* out_ptr)
{
    if (!out_ptr) return 0x80070057; // E_INVALIDARG

    std::lock_guard<std::mutex> lock(s_xmaMutex);
    for (uint32_t i = 0; i < XMA_CONTEXT_COUNT; i++) {
        if (!s_xmaAllocated[i]) {
            s_xmaAllocated[i] = true;
            uint32_t guestAddr = XMA_CONTEXT_POOL_ADDR + i * XMA_CONTEXT_SIZE;
            *(uint32_t*)out_ptr = ByteSwap(guestAddr);
            static int s_allocLog = 0;
            if (s_allocLog++ < 4) {
                printf("[audio] XMACreateContext: allocated slot %u -> guest 0x%08X\n", i, guestAddr);
                fflush(stdout);
            }
            return 0; // S_OK
        }
    }

    static bool s_warnedExhausted = false;
    if (!s_warnedExhausted) {
        printf("[audio-warn] XMACreateContext: all %u slots exhausted!\n", XMA_CONTEXT_COUNT);
        fflush(stdout);
        s_warnedExhausted = true;
    }
    return 0x8007000E; // E_OUTOFMEMORY
}

uint32_t XMAReleaseContext(void* context_ptr)
{
    if (!context_ptr) return 0;

    uint32_t guestAddr = g_memory.MapVirtual(context_ptr);
    if (guestAddr >= XMA_CONTEXT_POOL_ADDR &&
        guestAddr < XMA_CONTEXT_POOL_ADDR + (XMA_CONTEXT_COUNT * XMA_CONTEXT_SIZE)) {
        uint32_t slot = (guestAddr - XMA_CONTEXT_POOL_ADDR) / XMA_CONTEXT_SIZE;
        std::lock_guard<std::mutex> lock(s_xmaMutex);
        s_xmaAllocated[slot] = false;
        static int s_freeLog = 0;
        if (s_freeLog++ < 4) {
            printf("[audio] XMAReleaseContext: freed slot %u (0x%08X)\n", slot, guestAddr);
            fflush(stdout);
        }
    }
    return 0;
}
