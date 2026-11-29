#pragma once

#include <cstdint>

uint32_t XAudioGetVoiceCategoryVolume(uint32_t category, float* volume);
uint32_t XAudioGetVoiceCategoryVolumeChangeMask(uint32_t* mask);
uint32_t XAudioRegisterRenderDriverClient(void* client, void* handle);
uint32_t XAudioUnregisterRenderDriverClient(void* client);
uint32_t XAudioSubmitRenderDriverFrame(void* client, void* frame);
uint32_t XMACreateContext(void* context);
uint32_t XMAReleaseContext(void* context);

void Audio_Init();
void Audio_Shutdown();
