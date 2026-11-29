#pragma once

// Xenos (Xbox 360 GPU) shader microcode -> GLSL 3.30 translator.
// Reference semantics: Xenia (src/xenia/gpu/ucode.h) and XenosRecomp.

#include <cstdint>
#include <string>
#include <vector>

struct XenosVertexFetchInfo {
    uint32_t slot;   // vertex fetch slot (fetch constant index * 3 + sub-index)
};

struct XenosTranslatedShader {
    std::string source;                 // GLSL (empty on failure)
    std::string error;                  // set on failure
    bool isPixel = false;
    uint32_t interpolatorMask = 0;      // VS: exported interpolators; PS: interpolators consumed
    std::vector<uint32_t> vertexSlots;  // sorted unique vertex-fetch slots (VS)
    std::vector<uint32_t> vertexStrides; // per vertexSlots entry: stride in dwords
    std::vector<uint32_t> vertexTails;   // per vertexSlots entry: max (offset + component count) in dwords
    std::vector<uint32_t> textureSlots; // sorted unique texture fetch constant indices (PS/VS)
    std::vector<uint32_t> textureDims;  // per textureSlots entry: 0=1D,1=2D,2=3D,3=cube
    bool writesDepth = false;
    bool usesKill = false;
    std::string disasm;                 // human readable listing (comments are also embedded in source)
};

// ucode: host-endian dwords (i.e. the big-endian words from the guest, byte-swapped).
// psInterpolatorMask: for pixel shaders, the VS interpolator mask to declare as inputs.
bool XenosTranslateShader(const uint32_t* ucode, uint32_t sizeDwords, bool isPixel,
                          uint32_t psInterpolatorMask, XenosTranslatedShader& out);
