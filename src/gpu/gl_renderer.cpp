// OpenGL 3.3 backend for the emulated Xenos GPU.
// Runs entirely on the GPU thread (the one that owns the GL context).

#include "gpu_internal.h"
#include "xenos_shader.h"

#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include <algorithm>
#include <map>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ---------------------------------------------------------------------------
// GL function loading
// ---------------------------------------------------------------------------
#define GL_FUNCS(X) \
    X(PFNGLCREATESHADERPROC, glCreateShader) \
    X(PFNGLSHADERSOURCEPROC, glShaderSource) \
    X(PFNGLCOMPILESHADERPROC, glCompileShader) \
    X(PFNGLGETSHADERIVPROC, glGetShaderiv) \
    X(PFNGLGETSHADERINFOLOGPROC, glGetShaderInfoLog) \
    X(PFNGLCREATEPROGRAMPROC, glCreateProgram) \
    X(PFNGLATTACHSHADERPROC, glAttachShader) \
    X(PFNGLLINKPROGRAMPROC, glLinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, glGetProgramiv) \
    X(PFNGLGETPROGRAMINFOLOGPROC, glGetProgramInfoLog) \
    X(PFNGLUSEPROGRAMPROC, glUseProgram) \
    X(PFNGLDELETESHADERPROC, glDeleteShader) \
    X(PFNGLGETUNIFORMLOCATIONPROC, glGetUniformLocation) \
    X(PFNGLUNIFORM1IPROC, glUniform1i) \
    X(PFNGLUNIFORM1FPROC, glUniform1f) \
    X(PFNGLUNIFORM3FPROC, glUniform3f) \
    X(PFNGLUNIFORM2IPROC, glUniform2i) \
    X(PFNGLUNIFORM4FPROC, glUniform4f) \
    X(PFNGLUNIFORM4FVPROC, glUniform4fv) \
    X(PFNGLUNIFORM1UIVPROC, glUniform1uiv) \
    X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLBINDVERTEXARRAYPROC, glBindVertexArray) \
    X(PFNGLGENBUFFERSPROC, glGenBuffers) \
    X(PFNGLBINDBUFFERPROC, glBindBuffer) \
    X(PFNGLBUFFERDATAPROC, glBufferData) \
    X(PFNGLTEXBUFFERPROC, glTexBuffer) \
    X(PFNGLACTIVETEXTUREPROC, glActiveTexture) \
    X(PFNGLGENQUERIESPROC, glGenQueries) \
    X(PFNGLBEGINQUERYPROC, glBeginQuery) \
    X(PFNGLENDQUERYPROC, glEndQuery) \
    X(PFNGLGETQUERYOBJECTUI64VPROC, glGetQueryObjectui64v) \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, glFramebufferTexture2D) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
    X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    X(PFNGLBLITFRAMEBUFFERPROC, glBlitFramebuffer) \
    X(PFNGLBLENDFUNCSEPARATEPROC, glBlendFuncSeparate) \
    X(PFNGLBLENDEQUATIONSEPARATEPROC, glBlendEquationSeparate) \
    X(PFNGLBLENDCOLORPROC, glBlendColor) \
    X(PFNGLDELETEBUFFERSPROC, glDeleteBuffers) \
    X(PFNGLBINDBUFFERBASEPROC, glBindBufferBase) \
    X(PFNGLBUFFERSUBDATAPROC, glBufferSubData) \
    X(PFNGLGETUNIFORMBLOCKINDEXPROC, glGetUniformBlockIndex) \
    X(PFNGLUNIFORMBLOCKBINDINGPROC, glUniformBlockBinding) \
    X(PFNGLCLIPCONTROLPROC, glClipControl)

#define X(type, name) static type name = nullptr;
GL_FUNCS(X)
#undef X

static bool LoadGl()
{
#define X(type, name) name = (type)SDL_GL_GetProcAddress(#name); if (!name) { printf("[glr] missing GL function %s\n", #name); ok = false; }
    bool ok = true;
    GL_FUNCS(X)
#undef X
    return ok;
}

// ---------------------------------------------------------------------------
// Helpers: endian, tiling, PNG
// ---------------------------------------------------------------------------
static inline uint32_t ApplyEndian(uint32_t v, uint32_t mode)
{
    switch (mode & 3) {
    default:
    case 0: return v;
    case 1: return ((v << 8) & 0xFF00FF00u) | ((v >> 8) & 0x00FF00FFu);
    case 2: return __builtin_bswap32(v);
    case 3: return (v >> 16) | (v << 16);
    }
}

static inline uint32_t TiledOffset2D(uint32_t x, uint32_t y, uint32_t pitchBlocksAligned, uint32_t log2bpb)
{
    uint32_t outer = (((y >> 5) * (pitchBlocksAligned >> 5)) + (x >> 5)) << 6;
    uint32_t inner = (((y >> 1) & 7) << 3) | (x & 7);
    uint32_t oib = (outer | inner) << log2bpb;
    uint32_t bank = (y >> 4) & 1;
    uint32_t pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
    return ((y & 1) << 4) | (pipe << 6) | (bank << 11) | (oib & 0xF) | (((oib >> 4) & 1) << 5) |
           (((oib >> 5) & 7) << 8) | ((oib >> 8) << 12);
}

static inline uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

static uint32_t Crc32(const uint8_t* d, size_t n, uint32_t crc = 0)
{
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ d[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

// Minimal PNG writer (stored deflate blocks) for debug dumps. rgba: tightly packed RGBA8.
static void WritePng(const char* path, const uint8_t* rgba, uint32_t w, uint32_t h)
{
    FILE* f = fopen(path, "wb");
    if (!f) return;
    auto be32 = [](uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; };
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        uint8_t len[4]; be32(len, (uint32_t)data.size());
        fwrite(len, 1, 4, f);
        std::vector<uint8_t> buf(type, type + 4);
        buf.insert(buf.end(), data.begin(), data.end());
        fwrite(buf.data(), 1, buf.size(), f);
        uint8_t crc[4]; be32(crc, Crc32(buf.data(), buf.size()));
        fwrite(crc, 1, 4, f);
    };
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    fwrite(sig, 1, 8, f);
    std::vector<uint8_t> ihdr(13);
    be32(&ihdr[0], w); be32(&ihdr[4], h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    chunk("IHDR", ihdr);
    std::vector<uint8_t> raw;
    raw.reserve((size_t)(w * 4 + 1) * h);
    for (uint32_t y = 0; y < h; y++) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba + (size_t)y * w * 4, rgba + (size_t)(y + 1) * w * 4);
    }
    std::vector<uint8_t> z = { 0x78, 0x01 };
    size_t pos = 0;
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
    while (pos < raw.size()) {
        size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n >= raw.size() ? 1 : 0);
        z.push_back(n & 0xFF); z.push_back(n >> 8);
        z.push_back(~n & 0xFF); z.push_back((~n >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    uint8_t ad[4]; be32(ad, (b << 16) | a);
    z.insert(z.end(), ad, ad + 4);
    chunk("IDAT", z);
    chunk("IEND", {});
    fclose(f);
}

// ---------------------------------------------------------------------------
// Tiny profiler: accumulates time per section, printed once a second-ish
// ---------------------------------------------------------------------------
namespace prof {
enum { Draw, Resolve, Present, TexDecode, VtxUpload, Swap, Count };
static const char* kNames[Count] = { "draw(total)", "resolve", "present", "texDecode", "vtxUpload", "swapBuffers" };
static double g_ms[Count];
static uint32_t g_n[Count];
using clk = std::chrono::steady_clock;
struct Scope {
    int id; clk::time_point t0;
    explicit Scope(int i) : id(i), t0(clk::now()) {}
    ~Scope() { g_ms[id] += std::chrono::duration<double, std::milli>(clk::now() - t0).count(); g_n[id]++; }
};
static void Report(int frame)
{
    if (!POP_DEBUG) { (void)frame; return; }
    printf("[prof] frame %d:", frame);
    for (int i = 0; i < Count; i++) printf(" %s=%.1fms/%u", kNames[i], g_ms[i], g_n[i]);
    printf("\n");
    fflush(stdout);
    for (int i = 0; i < Count; i++) { g_ms[i] = 0; g_n[i] = 0; }
}
}

// ---------------------------------------------------------------------------
// Texture decoding (guest memory -> RGBA8)
// ---------------------------------------------------------------------------
struct TexDesc {
    uint32_t phys = 0, w = 0, h = 0, pitchPx = 0, fmt = 0, endian = 0, swizzle = 0x688;
    bool tiled = false;
};

struct FormatInfo { uint32_t bpb; uint32_t bw; uint32_t bh; bool ok; };

static FormatInfo GetFormatInfo(uint32_t fmt)
{
    switch (fmt) {
    case 0:  return { 1, 8, 1, true };   // k_1_REVERSE (1 bpp)
    case 1:  return { 1, 8, 1, true };   // k_1 (1 bpp)
    case 2:  return { 1, 1, 1, true };   // k_8
    case 3:  return { 2, 1, 1, true };   // k_1_5_5_5
    case 4:  return { 2, 1, 1, true };   // k_5_6_5
    case 5:  return { 2, 1, 1, true };   // k_6_5_5
    case 6:  return { 4, 1, 1, true };   // k_8_8_8_8
    case 7:  return { 4, 1, 1, true };   // k_2_10_10_10
    case 8:  return { 1, 1, 1, true };   // k_8_A
    case 9:  return { 1, 1, 1, true };   // k_8_B
    case 10: return { 2, 1, 1, true };   // k_8_8
    case 14: return { 4, 1, 1, true };   // k_8_8_8_8_A
    case 15: return { 2, 1, 1, true };   // k_4_4_4_4
    case 18: return { 8, 4, 4, true };   // DXT1
    case 19: return { 16, 4, 4, true };  // DXT2/3
    case 20: return { 16, 4, 4, true };  // DXT4/5
    case 22: return { 4, 1, 1, true };   // k_24_8
    case 23: return { 4, 1, 1, true };   // k_24_8_FLOAT
    case 24: return { 2, 1, 1, true };   // k_16
    case 25: return { 4, 1, 1, true };   // k_16_16
    case 26: return { 8, 1, 1, true };   // k_16_16_16_16
    default: return { 0, 1, 1, false };
    }
}

static inline uint32_t Pack(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | (g << 8) | (b << 16) | (a << 24); }

static void DecodeDxtColors(uint16_t c0, uint16_t c1, uint32_t out[4], bool oneBitAlpha)
{
    auto expand = [](uint16_t c, uint32_t& r, uint32_t& g, uint32_t& b) {
        r = ((c >> 11) & 31); r = (r << 3) | (r >> 2);
        g = ((c >> 5) & 63); g = (g << 2) | (g >> 4);
        b = (c & 31); b = (b << 3) | (b >> 2);
    };
    uint32_t r0, g0, b0, r1, g1, b1;
    expand(c0, r0, g0, b0);
    expand(c1, r1, g1, b1);
    out[0] = Pack(r0, g0, b0, 255);
    out[1] = Pack(r1, g1, b1, 255);
    if (!oneBitAlpha || c0 > c1) {
        out[2] = Pack((2 * r0 + r1) / 3, (2 * g0 + g1) / 3, (2 * b0 + b1) / 3, 255);
        out[3] = Pack((r0 + 2 * r1) / 3, (g0 + 2 * g1) / 3, (b0 + 2 * b1) / 3, 255);
    } else {
        out[2] = Pack((r0 + r1) / 2, (g0 + g1) / 2, (b0 + b1) / 2, 255);
        out[3] = 0;
    }
}

static void DecodeDxtBlock(const uint8_t* blk, uint32_t fmt, uint32_t out[16])
{
    const uint8_t* cb = (fmt == 18) ? blk : blk + 8;
    uint16_t c0 = cb[0] | (cb[1] << 8), c1 = cb[2] | (cb[3] << 8);
    uint32_t col[4];
    DecodeDxtColors(c0, c1, col, fmt == 18);
    uint32_t bits = cb[4] | (cb[5] << 8) | (cb[6] << 16) | ((uint32_t)cb[7] << 24);
    for (int i = 0; i < 16; i++) out[i] = col[(bits >> (2 * i)) & 3];
    if (fmt == 19) { // explicit 4-bit alpha
        for (int i = 0; i < 16; i++) {
            uint32_t a = (blk[i / 2] >> ((i & 1) * 4)) & 15;
            out[i] = (out[i] & 0x00FFFFFF) | (((a << 4) | a) << 24);
        }
    } else if (fmt == 20) { // interpolated alpha
        uint32_t a0 = blk[0], a1 = blk[1];
        uint32_t al[8];
        al[0] = a0; al[1] = a1;
        if (a0 > a1) { for (int i = 1; i < 7; i++) al[i + 1] = ((7 - i) * a0 + i * a1) / 7; }
        else { for (int i = 1; i < 5; i++) al[i + 1] = ((5 - i) * a0 + i * a1) / 5; al[6] = 0; al[7] = 255; }
        uint64_t ab = 0;
        for (int i = 0; i < 6; i++) ab |= (uint64_t)blk[2 + i] << (8 * i);
        for (int i = 0; i < 16; i++) out[i] = (out[i] & 0x00FFFFFF) | (al[(ab >> (3 * i)) & 7] << 24);
    }
}

static float HalfToFloat(uint16_t h)
{
    uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 31, man = h & 1023, f;
    if (exp == 0) {
        if (man == 0) f = sign << 31;
        else { exp = 1; while (!(man & 1024)) { man <<= 1; exp--; } man &= 1023; f = (sign << 31) | ((exp + 112) << 23) | (man << 13); }
    } else if (exp == 31) f = (sign << 31) | 0x7F800000 | (man << 13);
    else f = (sign << 31) | ((exp + 112) << 23) | (man << 13);
    float r; memcpy(&r, &f, 4); return r;
}

// Float-format textures (16F / 32F) are decoded to RGBA32F so shader data lookups keep full precision.
static bool FloatFormatInfo(uint32_t fmt, uint32_t& comps, uint32_t& bytesPerComp)
{
    switch (fmt) {
    case 30: comps = 1; bytesPerComp = 2; return true;
    case 31: comps = 2; bytesPerComp = 2; return true;
    case 32: comps = 4; bytesPerComp = 2; return true;
    case 36: comps = 1; bytesPerComp = 4; return true;
    case 37: comps = 2; bytesPerComp = 4; return true;
    case 38: comps = 4; bytesPerComp = 4; return true;
    default: return false;
    }
}

static bool DecodeFloatTexture(const TexDesc& t, uint32_t comps, uint32_t bpc, std::vector<float>& out)
{
    if (t.w == 0 || t.h == 0 || t.w > 8192 || t.h > 8192) return false;
    uint32_t bpb = comps * bpc, log2bpb = 0;
    while ((1u << log2bpb) < bpb) log2bpb++;
    uint32_t pitchPx = std::max(t.pitchPx, t.w);
    uint32_t pitchAligned = AlignUp(pitchPx, 32);
    size_t srcBytes = t.tiled ? (size_t)pitchAligned * AlignUp(t.h, 32) * bpb
                              : (size_t)AlignUp(pitchPx * bpb, 256) * t.h;
    srcBytes = AlignUp((uint32_t)srcBytes, 4);
    std::vector<uint8_t> buf(srcBytes);
    const uint8_t* src = GpuPhysPtr(t.phys);
    for (size_t i = 0; i < srcBytes; i += 4) {
        uint32_t v;
        memcpy(&v, src + i, 4);
        v = ApplyEndian(v, t.endian);
        memcpy(&buf[i], &v, 4);
    }
    out.assign((size_t)t.w * t.h * 4, 0.0f);
    for (uint32_t y = 0; y < t.h; y++) {
        for (uint32_t x = 0; x < t.w; x++) {
            size_t off = t.tiled ? TiledOffset2D(x, y, pitchAligned, log2bpb)
                                 : (size_t)y * AlignUp(pitchPx * bpb, 256) + (size_t)x * bpb;
            if (off + bpb > srcBytes) continue;
            float c[6] = { 0, 0, 0, 1, 0, 1 };
            for (uint32_t k = 0; k < comps; k++) {
                const uint8_t* q = &buf[off + k * bpc];
                if (bpc == 2) {
                    c[k] = HalfToFloat((uint16_t)(q[0] | (q[1] << 8)));
                } else {
                    uint32_t u = q[0] | (q[1] << 8) | (q[2] << 16) | ((uint32_t)q[3] << 24);
                    memcpy(&c[k], &u, 4);
                }
            }
            if (comps == 1) {
                c[1] = c[0]; c[2] = c[0]; c[3] = c[0];
            } else if (comps == 2) {
                c[2] = c[1]; c[3] = c[1];
            } else if (comps == 3) {
                c[3] = c[2];
            }
            float* o = &out[((size_t)y * t.w + x) * 4];
            for (int i = 0; i < 4; i++) {
                uint32_t sel = (t.swizzle >> (3 * i)) & 7;
                o[i] = sel < 6 ? c[sel] : 0.0f;
            }
        }
    }
    return true;
}

// Returns false if unsupported. out: w*h RGBA8 (R in low byte)
static bool DecodeTexture(const TexDesc& t, std::vector<uint32_t>& out)
{
    FormatInfo fi = GetFormatInfo(t.fmt);
    if (!fi.ok || t.w == 0 || t.h == 0 || t.w > 8192 || t.h > 8192) return false;

    uint32_t wBlocks = (t.w + fi.bw - 1) / fi.bw;
    uint32_t hBlocks = (t.h + fi.bh - 1) / fi.bh;
    uint32_t pitchBlocks = std::max(t.pitchPx / fi.bw, wBlocks);
    uint32_t log2bpb = 0;
    while ((1u << log2bpb) < fi.bpb) log2bpb++;

    uint32_t pitchAligned = AlignUp(pitchBlocks, 32);
    size_t srcBytes;
    if (t.tiled) srcBytes = (size_t)pitchAligned * AlignUp(hBlocks, 32) * fi.bpb;
    else srcBytes = (size_t)AlignUp(pitchBlocks * fi.bpb, 256) * hBlocks;
    srcBytes = AlignUp((uint32_t)srcBytes, 4);

    // Copy + endian-swap into GPU view
    // DXT textures (fmt 18, 19, 20) are stored in guest memory directly as standard PC
    // little-endian DDS blocks. The Xenos fetch constant has endian=1 (8-in-16 swap) to
    // allow the 360's big-endian GPU bus to read them as native halfwords, but on our
    // little-endian x86 host, swapping them corrupts 5:6:5 colors (swapping red and blue),
    // scrambles DXT5 alpha selectors (making transparent pixels opaque), and swaps rows.
    bool isDxt = (t.fmt == 18 || t.fmt == 19 || t.fmt == 20);
    uint32_t effectiveEndian = t.endian;

    std::vector<uint8_t> buf(srcBytes);
    const uint8_t* src = GpuPhysPtr(t.phys);
    if (effectiveEndian == 0) {
        memcpy(buf.data(), src, srcBytes);
    } else {
        for (size_t i = 0; i < srcBytes; i += 4) {
            uint32_t v;
            memcpy(&v, src + i, 4);
            v = ApplyEndian(v, effectiveEndian);
            memcpy(&buf[i], &v, 4);
        }
    }

    out.assign((size_t)t.w * t.h, 0);
    auto swz = [&](uint32_t px) {
        uint32_t c[6] = { px & 255, (px >> 8) & 255, (px >> 16) & 255, px >> 24, 0, 255 };
        uint32_t r = 0;
        for (int i = 0; i < 4; i++) {
            uint32_t sel = (t.swizzle >> (3 * i)) & 7;
            r |= (sel < 6 ? c[sel] : 0) << (8 * i);
        }
        return r;
    };
    bool identity = (t.swizzle & 0xFFF) == 0x688;

    for (uint32_t by = 0; by < hBlocks; by++) {
        for (uint32_t bx = 0; bx < wBlocks; bx++) {
            size_t off = t.tiled ? TiledOffset2D(bx, by, pitchAligned, log2bpb)
                                 : (size_t)by * AlignUp(pitchBlocks * fi.bpb, 256) + (size_t)bx * fi.bpb;
            if (off + fi.bpb > srcBytes) continue;
            const uint8_t* p = &buf[off];
            if (fi.bw == 4 && fi.bh == 4) {
                uint32_t px[16];
                DecodeDxtBlock(p, t.fmt, px);
                for (int j = 0; j < 16; j++) {
                    uint32_t x = bx * 4 + (j & 3), y = by * 4 + (j >> 2);
                    if (x < t.w && y < t.h) out[(size_t)y * t.w + x] = identity ? px[j] : swz(px[j]);
                }
            } else if (fi.bw == 8 && fi.bh == 1) {
                uint8_t byteVal = *p;
                for (uint32_t bit = 0; bit < 8; bit++) {
                    uint32_t x = bx * 8 + bit, y = by;
                    if (x < t.w && y < t.h) {
                        bool isSet = (t.fmt == 0) ? ((byteVal >> bit) & 1)
                                                  : ((byteVal >> (7 - bit)) & 1);
                        uint32_t px = isSet ? Pack(255, 255, 255, 255) : Pack(0, 0, 0, 0);
                        out[(size_t)y * t.w + x] = identity ? px : swz(px);
                    }
                }
            } else {
                uint32_t px;
                switch (t.fmt) {
                case 2:
                case 8:
                case 9:  px = Pack(p[0], p[0], p[0], p[0]); break; // replicate R to RGBA
                case 10: px = Pack(p[0], p[1], p[1], p[1]); break; // replicate G to GBA
                case 6:
                case 14: px = Pack(p[0], p[1], p[2], p[3]); break;
                case 4: { uint32_t v = p[0] | (p[1] << 8);
                    uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
                    px = Pack((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255); break; }
                case 5: { uint32_t v = p[0] | (p[1] << 8);
                    uint32_t r = (v >> 10) & 63, g = (v >> 5) & 31, b = v & 31;
                    px = Pack((r << 2) | (r >> 4), (g << 3) | (g >> 2), (b << 3) | (b >> 2), 255); break; }
                case 3: { uint32_t v = p[0] | (p[1] << 8);
                    uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31, a = (v >> 15) ? 255 : 0;
                    px = Pack((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2), a); break; }
                case 15: { uint32_t v = p[0] | (p[1] << 8);
                    uint32_t a = (v >> 12) & 15, r = (v >> 8) & 15, g = (v >> 4) & 15, b = v & 15;
                    px = Pack(r * 17, g * 17, b * 17, a * 17); break; }
                case 22:
                case 23: {
                    px = Pack(p[0], p[1], p[2], 255);
                    break;
                }
                case 24: {
                    uint8_t b = p[1];
                    px = Pack(b, b, b, b);
                    break;
                }
                case 25: {
                    uint8_t b0 = p[1], b1 = p[3];
                    px = Pack(b0, b1, b1, b1);
                    break;
                }
                case 26: {
                    uint8_t b0 = p[1], b1 = p[3], b2 = p[5], b3 = p[7];
                    px = Pack(b0, b1, b2, b3);
                    break;
                }
                default: px = 0; break;
                }
                out[(size_t)by * t.w + bx] = identity ? px : swz(px);
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Renderer state
// ---------------------------------------------------------------------------
namespace {

SDL_Window* s_window = nullptr;
bool s_ready = false;
GLuint s_vao = 0;

struct Program {
    GLuint id = 0;
    bool ok = false;
    XenosTranslatedShader vs, ps;
    std::unordered_map<std::string, GLint> locs;

    GLint locPosMode = -1;
    GLint locPosParams = -1;
    GLint locVtxBase = -1;
    GLint locPointParams = -1;
    GLint locParamGen = -1;
    GLint locBool = -1;
    GLint locLoop = -1;
    GLint locAlphaFunc = -1;
    GLint locAlphaRef = -1;

    uint32_t lastBoolVals[8] = {}; bool boolValid = false; uint32_t lastLoopVals[32] = {}; bool loopValid = false;
    int lastPosMode = -1;
    float lastPosW = 0, lastPosH = 0;
    int lastVtxBase = -999999;
    uint32_t lastPointPs = ~0u, lastPointMm = ~0u;
    uint32_t lastParamGenPc = ~0u, lastParamGenCm = ~0u;
    uint32_t lastAlphaCc = ~0u;
    float lastAlphaRef = -999.0f;
    uint32_t lastAlphaRefRaw = ~0u;
    uint32_t lastBoolGen = 0;
    uint32_t lastLoopGen = 0;
};
std::unordered_map<uint64_t, Program> s_programs;
static uint64_t s_lastProgKey = 0;
static Program* s_lastProg = nullptr;
static GLuint s_currentProgId = 0;
static GLuint s_currentFbo = 0;
static GLuint s_bound2DTextures[32] = { 0 };
static GLuint s_boundBufTextures[32] = { 0 };
static int s_curActiveTexUnit = -1;

static inline void SetActiveTexUnit(int unit) {
    if (s_curActiveTexUnit != unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        s_curActiveTexUnit = unit;
    }
}

static GLint s_curVpX = -9999, s_curVpY = -9999;
static GLsizei s_curVpW = -9999, s_curVpH = -9999;
static float s_curVpZNear = -999.0f, s_curVpZFar = -999.0f;
static uint32_t s_lastVte = ~0u;
static uint32_t s_lastVpRegs[6] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };
static uint32_t s_lastVpExtW = ~0u, s_lastVpExtH = ~0u;

static uint32_t s_lastSc = ~0u;
static bool s_lastIsRect = false;
static uint32_t s_lastDc = ~0u;
static uint32_t s_lastCm = ~0u;
static uint32_t s_lastBc = ~0u;
static uint32_t s_lastBcRed = ~0u, s_lastBcGreen = ~0u, s_lastBcBlue = ~0u, s_lastBcAlpha = ~0u;
static uint32_t s_lastScissTl = ~0u, s_lastScissBr = ~0u;

struct TexSlotCache {
    uint32_t d[6];
    GLuint tex;
    int frame;
};
static TexSlotCache s_slotCache[32];
static GLuint s_curBoundIndexBuf = 0;

static GLuint s_staticQuadIb = 0;
static uint32_t s_staticQuadCapacity = 0;

static void EnsureStaticQuadIb(uint32_t numQuads)
{
    if (numQuads <= s_staticQuadCapacity) return;
    uint32_t newCap = std::max(numQuads, std::max(s_staticQuadCapacity * 2, 4096u));
    std::vector<uint32_t> idx;
    idx.reserve((size_t)newCap * 6);
    for (uint32_t i = 0; i < newCap; i++) {
        uint32_t b = i * 4;
        idx.push_back(b);
        idx.push_back(b + 1);
        idx.push_back(b + 2);
        idx.push_back(b);
        idx.push_back(b + 2);
        idx.push_back(b + 3);
    }
    if (!s_staticQuadIb) glGenBuffers(1, &s_staticQuadIb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s_staticQuadIb);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)idx.size() * 4, idx.data(), GL_STATIC_DRAW);
    s_staticQuadCapacity = newCap;
    s_curBoundIndexBuf = s_staticQuadIb;
}

static inline void InvalidateRenderState() {
    s_curVpX = s_curVpY = s_curVpW = s_curVpH = -9999;
    s_curVpZNear = s_curVpZFar = -999.0f;
    s_lastVte = ~0u;
    memset(s_lastVpRegs, 0xFF, sizeof(s_lastVpRegs));
    s_lastVpExtW = s_lastVpExtH = ~0u;
    s_lastSc = ~0u;
    s_lastIsRect = false;
    s_lastDc = ~0u;
    s_lastCm = ~0u;
    s_lastBc = ~0u;
    s_lastBcRed = s_lastBcGreen = s_lastBcBlue = s_lastBcAlpha = ~0u;
    s_lastScissTl = s_lastScissBr = ~0u;
    s_curActiveTexUnit = -1;
    memset(s_bound2DTextures, 0, sizeof(s_bound2DTextures));
    memset(s_boundBufTextures, 0, sizeof(s_boundBufTextures));
    memset(s_slotCache, 0, sizeof(s_slotCache));
    s_currentProgId = 0;
    s_curBoundIndexBuf = 0;
}

static inline void BindFramebuffer(GLuint fbo)
{
    if (s_currentFbo != fbo) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        s_currentFbo = fbo;
    }
}

struct VertexBuf {
    GLuint buf = 0, tex = 0;
    uint64_t hash = 0;  // FNV-1a hash of last uploaded data; skip re-upload if unchanged
    uint32_t size = 0;  // byte size of last upload
    int lastFrameChecked = -1;
};
static std::unordered_map<uint64_t, VertexBuf> s_vbufPool;
GLuint s_indexBuf = 0;

struct CachedIndexBuf {
    GLuint buf = 0;
    uint32_t count = 0;
    uint32_t maxIndex = 0;
    uint64_t hash = 0;
    int lastFrameChecked = -1;
};
static std::unordered_map<uint64_t, CachedIndexBuf> s_ibufPool;

// UBO for xe_c (512 vec4 = 8192 bytes).  We track a dirty range so we only
// upload the slice that actually changed between draws.
static GLuint s_constUbo = 0;
static uint32_t s_constUboShadow[512 * 4]; // shadow copy in CPU memory
static bool s_constUboInit = false;
// Per-program UBO binding has already been linked: track which programs have
// had glUniformBlockBinding called so we only do it once per program.
static std::unordered_set<GLuint> s_uboLinkedProgs;

struct TexKey {
    uint32_t phys;
    uint16_t w;
    uint16_t h;
    uint16_t pitchPx;
    uint8_t fmt;
    uint8_t endian;
    uint8_t tiled;
    uint16_t swizzle;
    bool isFloat;

    bool operator==(const TexKey& o) const noexcept {
        return phys == o.phys && w == o.w && h == o.h && pitchPx == o.pitchPx &&
               fmt == o.fmt && endian == o.endian && tiled == o.tiled &&
               swizzle == o.swizzle && isFloat == o.isFloat;
    }
};

struct TexKeyHash {
    size_t operator()(const TexKey& k) const noexcept {
        uint64_t h = (uint64_t)k.phys * 2654435761ULL ^ ((uint64_t)k.w << 16) ^ (uint64_t)k.h;
        h ^= ((uint64_t)k.swizzle << 32) ^ ((uint64_t)k.fmt << 48) ^ ((uint64_t)k.tiled << 54);
        if (k.isFloat) h ^= 0x5bd1e995ULL;
        return (size_t)h;
    }
};

struct CachedTex {
    GLuint tex = 0;
    uint64_t hash = 0;
    uint32_t w = 0, h = 0;
    uint32_t samplerBits = ~0u;
    int lastFrameChecked = -1;
};
static std::unordered_map<TexKey, CachedTex, TexKeyHash> s_texCache;

struct RenderTarget {
    GLuint fbo = 0, color = 0, depth = 0;
    uint32_t w = 0, h = 0;
    GLenum internalFmt = GL_RGBA8;
};

// Xenos color render target format (RB_COLOR_INFO[19:16]) -> host format
GLenum RtInternalFormat(uint32_t f)
{
    switch (f) {
    case 4: case 5: case 6: case 7: return GL_RGBA16F;   // 16_16, 16_16_16_16, and the float variants
    case 14: case 15: return GL_RGBA32F;                 // 32_FLOAT, 32_32_FLOAT
    default: return GL_RGBA8;                            // 8_8_8_8 and everything else
    }
}
std::unordered_map<uint64_t, RenderTarget> s_rts;

// present
GLuint s_presentProg = 0, s_presentTex = 0;
GLuint s_depthResolveProg = 0; // full-screen shader: samples depth texture and outputs it as RGBA32F colour
uint32_t s_presentW = 0, s_presentH = 0;
int s_frameCount = 0;
std::vector<uint8_t> s_lastResolveRgba;
uint32_t s_lastResolveW = 0, s_lastResolveH = 0;
int s_dumpEvery = 0;
int s_dumpFrom = 0;
bool s_logDraws = false;

GLint Loc(Program& p, const std::string& name)
{
    auto it = p.locs.find(name);
    if (it != p.locs.end()) return it->second;
    GLint l = glGetUniformLocation(p.id, name.c_str());
    p.locs[name] = l;
    return l;
}

GLuint CompileStage(GLenum type, const std::string& src, const char* what, uint64_t hash)
{
    std::string actualSrc = src;
    char ovFn[128];
    snprintf(ovFn, sizeof(ovFn), "shader_override/%s_%016llx.glsl", what, (unsigned long long)hash);
    if (FILE* f = fopen(ovFn, "rb")) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0) {
            actualSrc.resize(sz);
            fread(actualSrc.data(), 1, sz, f);
            printf("[glr] Overriding %s shader %016llx from %s (%ld bytes)\n", what, (unsigned long long)hash, ovFn, sz);
            fflush(stdout);
        }
        fclose(f);
    }
    GLuint s = glCreateShader(type);
    if (getenv("POP_DUMPGLSL")) { char fn[128]; snprintf(fn, sizeof fn, "shader_dump/%s_%016llx.glsl", what, (unsigned long long)hash); if (FILE* f = fopen(fn, "wb")) { fwrite(actualSrc.data(), 1, actualSrc.size(), f); fclose(f); } }
    const char* c = actualSrc.c_str();
    glShaderSource(s, 1, &c, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        printf("[glr] %s shader %016llx compile failed:\n%s\n", what, (unsigned long long)hash, log);
        char name[128];
        snprintf(name, sizeof(name), "shader_dump/fail_%016llx.glsl", (unsigned long long)hash);
        if (FILE* f = fopen(name, "w")) { fputs(src.c_str(), f); fclose(f); }
        fflush(stdout);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

std::string BuildRectGeometryShader(uint32_t interpMask)
{
    std::string s = "#version 330 core\nlayout(triangles) in;\nlayout(triangle_strip, max_vertices = 4) out;\n";
    for (int i = 0; i < 16; i++) if (interpMask & (1u << i)) {
        char b[96];
        snprintf(b, sizeof(b), "in vec4 xe_g%d[];\nout vec4 xe_i%d;\n", i, i);
        s += b;
    }
    s += "void emitV(vec4 p";
    for (int i = 0; i < 16; i++) if (interpMask & (1u << i)) { char b[32]; snprintf(b, sizeof(b), ", vec4 i%d", i); s += b; }
    s += ") {\n  gl_Position = p;\n";
    for (int i = 0; i < 16; i++) if (interpMask & (1u << i)) { char b[48]; snprintf(b, sizeof(b), "  xe_i%d = i%d;\n", i, i); s += b; }
    s += "  EmitVertex();\n}\nvoid main() {\n";
    auto args = [&](const char* expr) {
        std::string a = expr;
        std::string r = "gl_in[0].gl_Position";
        (void)r;
        return a;
    };
    (void)args;
    for (int k = 0; k < 4; k++) {
        std::string call = "  emitV(";
        if (k < 3) { char b[40]; snprintf(b, sizeof(b), "gl_in[%d].gl_Position", k); call += b; }
        else call += "gl_in[1].gl_Position + gl_in[2].gl_Position - gl_in[0].gl_Position";
        for (int i = 0; i < 16; i++) if (interpMask & (1u << i)) {
            char b[160];
            if (k < 3) snprintf(b, sizeof(b), ", xe_g%d[%d]", i, k);
            else snprintf(b, sizeof(b), ", xe_g%d[1] + xe_g%d[2] - xe_g%d[0]", i, i, i);
            call += b;
        }
        call += ");\n";
        s += call;
    }
    s += "  EndPrimitive();\n}\n";
    return s;
}

Program* GetProgram(bool rectList)
{
    GpuShader& vsIn = g_activeShader[0];
    GpuShader& psIn = g_activeShader[1];
    if (vsIn.ucode.empty() || psIn.ucode.empty()) return nullptr;
    uint64_t key = vsIn.hash * 1315423911ull ^ psIn.hash ^ (rectList ? 0x5bd1e995ull : 0);
    if (key == s_lastProgKey && s_lastProg != nullptr) return s_lastProg;

    auto it = s_programs.find(key);
    if (it != s_programs.end()) {
        Program* ret = it->second.ok ? &it->second : nullptr;
        s_lastProgKey = key;
        s_lastProg = ret;
        return ret;
    }

    Program& p = s_programs[key];
    char tag[64];
    auto SafeTranslate = [](const uint32_t* uc, uint32_t n, bool ps, uint32_t mask, auto& out) { try { return XenosTranslateShader(uc, n, ps, mask, out); } catch (...) { out.error = "exception while translating"; return false; } };
    if (!SafeTranslate(vsIn.ucode.data(), (uint32_t)vsIn.ucode.size(), false, 0, p.vs)) {
        printf("[glr] VS %016llx translate failed: %s\n", (unsigned long long)vsIn.hash, p.vs.error.c_str());
        return nullptr;
    }
    if (!SafeTranslate(psIn.ucode.data(), (uint32_t)psIn.ucode.size(), true, p.vs.interpolatorMask, p.ps)) {
        printf("[glr] PS %016llx translate failed: %s\n", (unsigned long long)psIn.hash, p.ps.error.c_str());
        return nullptr;
    }
    snprintf(tag, sizeof(tag), "%016llx", (unsigned long long)vsIn.hash);
    if (rectList) { // rename VS outputs xe_i* -> xe_g* so the geometry shader can re-emit xe_i*
        std::string& src = p.vs.source;
        for (size_t pos = 0; (pos = src.find("xe_i", pos)) != std::string::npos; pos += 4) src[pos + 3] = 'g';
    }
    GLuint vs = CompileStage(GL_VERTEX_SHADER, p.vs.source, "vertex", vsIn.hash);
    GLuint fs = CompileStage(GL_FRAGMENT_SHADER, p.ps.source, "fragment", psIn.hash);
    GLuint gs = 0;
    if (rectList) gs = CompileStage(GL_GEOMETRY_SHADER, BuildRectGeometryShader(p.vs.interpolatorMask), "geometry", vsIn.hash);
    if (!vs || !fs || (rectList && !gs)) return nullptr;
    p.id = glCreateProgram();
    glAttachShader(p.id, vs);
    glAttachShader(p.id, fs);
    if (gs) glAttachShader(p.id, gs);
    glLinkProgram(p.id);
    GLint ok = 0;
    glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    glDeleteShader(vs); glDeleteShader(fs); if (gs) glDeleteShader(gs);
    if (!ok) {
        char log[4096] = {};
        glGetProgramInfoLog(p.id, sizeof(log), nullptr, log);
        printf("[glr] program link failed (vs=%016llx ps=%016llx):\n%s\n",
               (unsigned long long)vsIn.hash, (unsigned long long)psIn.hash, log);
        fflush(stdout);
        return nullptr;
    }
    p.ok = true;
    glUseProgram(p.id);
    s_currentProgId = p.id;
    p.locPosMode = glGetUniformLocation(p.id, "xe_posMode");
    p.locPosParams = glGetUniformLocation(p.id, "xe_posParams");
    p.locVtxBase = glGetUniformLocation(p.id, "xe_vtxBase");
    p.locPointParams = glGetUniformLocation(p.id, "xe_pointParams");
    p.locParamGen = glGetUniformLocation(p.id, "xe_paramGen");
    p.locBool = glGetUniformLocation(p.id, "xe_bool");
    p.locLoop = glGetUniformLocation(p.id, "xe_loop");
    p.locAlphaFunc = glGetUniformLocation(p.id, "xe_alphaFunc");
    p.locAlphaRef = glGetUniformLocation(p.id, "xe_alphaRef");

    // Assign sampler bindings once
    for (size_t i = 0; i < p.vs.vertexSlots.size(); i++) {
        char nm[32]; snprintf(nm, sizeof(nm), "xe_vb%u", p.vs.vertexSlots[i]);
        GLint loc = glGetUniformLocation(p.id, nm);
        if (loc >= 0) glUniform1i(loc, 8 + (int)i);
    }
    for (size_t i = 0; i < p.ps.textureSlots.size(); i++) {
        char nm[32]; snprintf(nm, sizeof(nm), "xe_tex%u", p.ps.textureSlots[i]);
        GLint loc = glGetUniformLocation(p.id, nm);
        if (loc >= 0) glUniform1i(loc, 0 + (int)i);
    }
    for (size_t i = 0; i < p.vs.textureSlots.size(); i++) {
        char nm[32]; snprintf(nm, sizeof(nm), "xe_tex%u", p.vs.textureSlots[i]);
        GLint loc = glGetUniformLocation(p.id, nm);
        if (loc >= 0) glUniform1i(loc, 16 + (int)i);
    }

    // Link UBO block
    GLuint blockIdx = glGetUniformBlockIndex(p.id, "XeConsts");
    if (blockIdx != GL_INVALID_INDEX) glUniformBlockBinding(p.id, blockIdx, 0);

    printf("[glr] linked program vs=%016llx ps=%016llx%s\n", (unsigned long long)vsIn.hash,
           (unsigned long long)psIn.hash, rectList ? " (rect list)" : "");
    fflush(stdout);
    s_lastProgKey = key;
    s_lastProg = &p;
    return &p;
}

// ---- render targets ----
RenderTarget& GetRenderTarget(uint32_t colorBase, uint32_t pitch, uint32_t needW, uint32_t needH, uint32_t colorFmt)
{
    GLenum ifmt = RtInternalFormat(colorFmt);
    uint64_t key = ((uint64_t)colorBase << 32) | ((uint64_t)(ifmt & 0xFF) << 20) | pitch;
    static uint64_t s_lastRtKey = ~0ULL;
    static RenderTarget* s_lastRt = nullptr;
    if (key == s_lastRtKey && s_lastRt != nullptr && s_lastRt->w >= needW && s_lastRt->h >= needH) return *s_lastRt;

    RenderTarget& rt = s_rts[key];
    uint32_t w = std::max(needW, std::max(pitch, 1u));
    uint32_t h = std::max(needH, 720u);
    if (rt.fbo == 0 || rt.w < w || rt.h < h) {
        w = std::max(w, rt.w);
        h = std::max(h, rt.h);
        // depth as texture so it can be sampled in the depth→colour shadow-map resolve
        if (!rt.fbo) { glGenFramebuffers(1, &rt.fbo); glGenTextures(1, &rt.depth); glGenTextures(1, &rt.color); }
        glBindTexture(GL_TEXTURE_2D, rt.color);
        rt.internalFmt = ifmt;
        glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glBindTexture(GL_TEXTURE_2D, rt.depth);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH32F_STENCIL8, w, h, 0, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        glBindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
        s_currentFbo = rt.fbo;
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt.color, 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, rt.depth, 0);
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        printf("[glr] render target base=%u pitch=%u -> %ux%u (fbo status 0x%X)\n", colorBase, pitch, w, h, st);
        fflush(stdout);
        glClearColor(0, 0, 0, 0);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        rt.w = w; rt.h = h;
    }
    s_lastRtKey = key;
    s_lastRt = &rt;
    return rt;
}

void GetScissorExtent(uint32_t& w, uint32_t& h)
{
    uint32_t br = g_gpuRegisters[REG_PA_SC_WIN_SCISS_BR];
    w = br & 0x7FFF;
    h = (br >> 16) & 0x7FFF;
    uint32_t pitch = g_gpuRegisters[REG_RB_SURFACE_INFO] & 0x3FFF;
    if (w == 0 || w > 4096) w = pitch ? pitch : 1280;
    if (h == 0 || h > 4096) h = 720;
}

// ---- resolved surfaces (render-target copies kept on the GPU) ----
// A resolve copies the render target into a GL texture registered under the guest destination address.
// Only a 4 KB marker tile is written to guest memory immediately; the full tiled image is written lazily
// (FlushSurface) if something other than a matching texture fetch needs the memory contents.
struct Surface {
    GLuint tex = 0;
    uint32_t w = 0, h = 0, pitch = 0, endian = 0, phys = 0, fmt = 6;
    bool swapRB = false;
    bool memoryStale = false;
    bool isDepthResolve = false;
    uint32_t samplerBits = ~0u;
    uint32_t lastSwizzle = ~0u;
    bool lastSwapRB = false;
    std::vector<uint8_t> marker;
};
std::unordered_map<uint32_t, Surface> s_surfaces;
uint32_t s_resolveSeq = 0;
struct CropTex { GLuint tex = 0, fboR = 0, fboD = 0; uint32_t w = 0, h = 0, seq = ~0u, sbits = ~0u; };
std::unordered_map<uint32_t, CropTex> s_cropTex; // a texture fetch narrower than the (32-aligned) resolved surface it reads from
bool s_eagerResolve = false; // POP_RESOLVE_TO_MEMORY=1: always write the full resolve to guest memory

// Predicated tiling: the game renders the frame in several narrow tiles and resolves each one to the same destination texture
// at a different RB_COPY_DEST_BASE (the tiled-layout address of that tile's top-left 32x32 block). Track such destinations so the
// tiles can be assembled into one full-size surface instead of each becoming its own surface.
struct TiledRoot {
    uint32_t base, pitch, height;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> blocks; // byte offset from base -> (x, y) of the 32x32 block
};
std::vector<TiledRoot> s_tiledRoots;

bool LocateTile(uint32_t destBase, uint32_t pitch, uint32_t height, uint32_t& rootBase, uint32_t& x, uint32_t& y, bool create = true)
{
    for (auto& r : s_tiledRoots) {
        if (r.pitch != pitch || r.height != height || destBase < r.base) continue;
        auto it = r.blocks.find(destBase - r.base);
        if (it == r.blocks.end()) continue;
        rootBase = r.base; x = it->second.first; y = it->second.second;
        return true;
    }
    if (!create) return false;
    // First tile of a new destination: assume it is the origin block.
    TiledRoot r;
    r.base = destBase; r.pitch = pitch; r.height = height;
    uint32_t pitchA = AlignUp(pitch, 32), tx = pitchA / 32, ty = AlignUp(height, 32) / 32;
    for (uint32_t by = 0; by < ty; by++)
        for (uint32_t bx = 0; bx < tx; bx++)
            r.blocks[TiledOffset2D(bx * 32, by * 32, pitchA, 2)] = { bx * 32, by * 32 };
    s_tiledRoots.push_back(std::move(r));
    rootBase = destBase; x = 0; y = 0;
    return true;
}

void WriteSurfaceToMemory(Surface& sf)
{
    std::vector<uint32_t> px((size_t)sf.w * sf.h);
    glBindTexture(GL_TEXTURE_2D, sf.tex);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    uint32_t pitchAligned = AlignUp(sf.pitch, 32);
    uint8_t* dst = GpuPhysPtr(sf.phys);
    for (uint32_t y = 0; y < sf.h; y++) {
        const uint32_t* row = &px[(size_t)y * sf.w];
        for (uint32_t x = 0; x < sf.w; x++) {
            uint32_t v = row[x];
            if (sf.swapRB) v = (v & 0xFF00FF00u) | ((v & 0xFF) << 16) | ((v >> 16) & 0xFF);
            v = ApplyEndian(v, sf.endian);
            memcpy(dst + TiledOffset2D(x, y, pitchAligned, 2), &v, 4);
        }
    }
    sf.marker.assign(dst, dst + 4096);
    sf.memoryStale = false;
}

// Returns the surface at 'phys' if its marker is still intact in guest memory.
Surface* FindValidSurface(uint32_t phys)
{
    auto it = s_surfaces.find(phys & 0x1FFFFFFF);
    if (it == s_surfaces.end()) return nullptr;
    Surface& sf = it->second;
    if (memcmp(GpuPhysPtr(sf.phys), sf.marker.data(), sf.marker.size()) != 0) {
        glDeleteTextures(1, &sf.tex);
        s_surfaces.erase(it); // memory was overwritten by something else; the GPU copy is stale
        return nullptr;
    }
    return &sf;
}

GLint SwzEnum(uint32_t sel, bool swapRB)
{
    switch (sel) {
    case 0: return swapRB ? GL_BLUE : GL_RED;
    case 1: return GL_GREEN;
    case 2: return swapRB ? GL_RED : GL_BLUE;
    case 3: return GL_ALPHA;
    case 5: return GL_ONE;
    default: return GL_ZERO;
    }
}

void SetTexSwizzle(uint32_t fetchSwizzle, bool swapRB)
{
    GLint sw[4] = { SwzEnum(fetchSwizzle & 7, swapRB), SwzEnum((fetchSwizzle >> 3) & 7, swapRB),
                    SwzEnum((fetchSwizzle >> 6) & 7, swapRB), SwzEnum((fetchSwizzle >> 9) & 7, swapRB) };
    glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw);
}

// Cheap content fingerprint over the texture's guest memory (strided sample, full coverage of the range).
uint64_t FingerprintGuestMemory(uint32_t phys, size_t bytes, bool full = false)
{
    const uint32_t* p = (const uint32_t*)GpuPhysPtr(phys);
    if (!p) return 0;
    size_t n = bytes / 4;
    size_t step = full ? 1 : std::max<size_t>(1, n / 4096);
    uint64_t h = 1469598103934665603ull ^ n;
    for (size_t i = 0; i < n; i += step) { h ^= p[i]; h *= 1099511628211ull; }
    // always include the tail
    if (n) { h ^= p[n - 1]; h *= 1099511628211ull; }
    return h;
}

// ---- textures ----
GLuint GetTexture(uint32_t slot)
{
    const uint32_t* d = &g_gpuRegisters[REG_FETCH_CONST_BASE + slot * 6];
    uint32_t type = d[0] & 3;
    TexDesc t;
    t.phys = (d[1] >> 12) << 12;
    t.pitchPx = ((d[0] >> 22) & 0x1FF) << 5;
    t.tiled = (d[0] >> 31) & 1;
    t.fmt = d[1] & 0x3F;
    t.endian = (d[1] >> 6) & 3;
    t.w = (d[2] & 0x1FFF) + 1;
    t.h = ((d[2] >> 13) & 0x1FFF) + 1;
    t.swizzle = (d[3] >> 1) & 0xFFF;
    uint32_t clampX = (d[0] >> 10) & 7, clampY = (d[0] >> 13) & 7;
    uint32_t magFilter = (d[3] >> 19) & 3, minFilter = (d[3] >> 21) & 3;

    static std::unordered_set<uint32_t> s_warned;
    if (type != 2) {
        if (s_warned.insert(0x1000 + slot).second) printf("[glr] texture slot %u is not a texture fetch constant (type %u)\n", slot, type);
        return 0;
    }

    uint32_t samplerBits = (clampX << 0) | (clampY << 3) | (magFilter << 6) | (minFilter << 8);
    auto applySampler = [&](GLuint tex, uint32_t& cachedBits) {
        if (cachedBits == samplerBits) return;
        glBindTexture(GL_TEXTURE_2D, tex);
        auto wrap = [](uint32_t c) -> GLint {
            switch (c) { case 0: return GL_REPEAT; case 1: return GL_MIRRORED_REPEAT; case 6: case 7: return GL_CLAMP_TO_BORDER; default: return GL_CLAMP_TO_EDGE; }
        };
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(clampX));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(clampY));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter == 0 ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter == 0 ? GL_NEAREST : GL_LINEAR);
        cachedBits = samplerBits;
    };

    // 1. Directly sample a GPU-resident resolved surface when the fetch matches it exactly.
    if (Surface* sf = FindValidSurface(t.phys)) {
        bool isDepth = (sf->fmt == 22 || sf->fmt == 23);
        bool direct = sf->isDepthResolve ? (t.w == sf->w && t.h == sf->h)
                              : isDepth ? ((t.fmt == 22 || t.fmt == 23) && t.w == sf->w && t.h == sf->h)
                              : (sf->fmt == 6) ? (t.fmt == 6 && t.tiled && t.w == sf->w && t.h == sf->h && t.endian == sf->endian)
                                               : (t.fmt == sf->fmt && t.w == sf->w && t.h == sf->h);
        if (!direct && !isDepth && sf->fmt == 6 && t.fmt == 6 && t.tiled && t.endian == sf->endian && t.w < sf->w && t.h <= sf->h && t.w > 0) {
            CropTex& ctx = s_cropTex[t.phys];
            if (ctx.tex == 0) { glGenTextures(1, &ctx.tex); glGenFramebuffers(1, &ctx.fboR); glGenFramebuffers(1, &ctx.fboD); }
            if (ctx.w != t.w || ctx.h != t.h) {
                glBindTexture(GL_TEXTURE_2D, ctx.tex);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                ctx.w = t.w; ctx.h = t.h; ctx.seq = ~0u; ctx.sbits = ~0u;
            }
            if (ctx.seq != s_resolveSeq) {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, ctx.fboR);
                glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sf->tex, 0);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ctx.fboD);
                glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ctx.tex, 0);
                glDisable(GL_SCISSOR_TEST);
                glBlitFramebuffer(0, 0, t.w, t.h, 0, 0, t.w, t.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                glBindFramebuffer(GL_FRAMEBUFFER, s_currentFbo);
                ctx.seq = s_resolveSeq;
                s_lastScissTl = s_lastScissBr = ~0u; s_lastCm = ~0u; // the blit touches scissor / colour-mask state behind the cache's back
            }
            applySampler(ctx.tex, ctx.sbits);
            glBindTexture(GL_TEXTURE_2D, ctx.tex);
            SetTexSwizzle(t.swizzle, sf->swapRB);
            return ctx.tex;
        }
        if (direct) {
            applySampler(sf->tex, sf->samplerBits);
            if (sf->isDepthResolve || isDepth) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
                GLint sw[4] = { GL_RED, GL_RED, GL_RED, GL_ONE };
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw);
            } else if (sf->lastSwizzle != t.swizzle || sf->lastSwapRB != sf->swapRB) {
                SetTexSwizzle(t.swizzle, sf->swapRB);
                sf->lastSwizzle = t.swizzle;
                sf->lastSwapRB = sf->swapRB;
            }
            return sf->tex;
        }
        // Different interpretation of the same memory: make the memory real first.
        if (sf->memoryStale && sf->fmt == 6) WriteSurfaceToMemory(*sf);
    }

    // 2a. Float formats: decode to RGBA32F.
    {
        uint32_t comps, bpc;
        if (FloatFormatInfo(t.fmt, comps, bpc)) {
            TexKey fkey{ t.phys, (uint16_t)t.w, (uint16_t)t.h, (uint16_t)t.pitchPx, (uint8_t)t.fmt, (uint8_t)t.endian, (uint8_t)t.tiled, (uint16_t)t.swizzle, true };
            CachedTex& cf = s_texCache[fkey];
            if (cf.tex != 0 && cf.lastFrameChecked == s_frameCount) {
                applySampler(cf.tex, cf.samplerBits);
                return cf.tex;
            }
            if (cf.tex == 0) glGenTextures(1, &cf.tex);
            uint32_t pitchPx = std::max(t.pitchPx, t.w), bpb = comps * bpc;
            size_t fbytes = t.tiled ? (size_t)AlignUp(pitchPx, 32) * AlignUp(t.h, 32) * bpb : (size_t)AlignUp(pitchPx * bpb, 256) * t.h;
            uint64_t ffp = FingerprintGuestMemory(t.phys, fbytes);
            if (cf.hash != ffp || cf.w != t.w || cf.h != t.h) {
                std::vector<float> fpx;
                if (!DecodeFloatTexture(t, comps, bpc, fpx)) return 0;
                if (getenv("POP_GPU_LOG") || getenv("POP_FLOAT_LOG")) {
                    float mx = 0; for (float v : fpx) mx = std::max(mx, std::fabs(v));
                    printf("[glr] float tex decode phys=%08X fmt=%u %ux%u tiled=%u slot=%u maxabs=%g first=%g %g %g %g\n", t.phys, t.fmt, t.w, t.h, t.tiled, slot, mx, fpx[0], fpx[1], fpx[2], fpx[3]);
                }
                glBindTexture(GL_TEXTURE_2D, cf.tex);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, t.w, t.h, 0, GL_RGBA, GL_FLOAT, fpx.data());
                cf.hash = ffp; cf.w = t.w; cf.h = t.h;
            }
            cf.lastFrameChecked = s_frameCount;
            applySampler(cf.tex, cf.samplerBits);
            return cf.tex;
        }
    }

    // 2. Decode from guest memory (cached by content fingerprint).
    FormatInfo fi = GetFormatInfo(t.fmt);
    if (!fi.ok) {
        if (s_warned.insert(0x2000 + t.fmt).second)
            printf("[glr] unsupported texture format %u (%ux%u, slot %u)\n", t.fmt, t.w, t.h, slot);
        return 0;
    }
    TexKey key{ t.phys, (uint16_t)t.w, (uint16_t)t.h, (uint16_t)t.pitchPx, (uint8_t)t.fmt, (uint8_t)t.endian, (uint8_t)t.tiled, (uint16_t)t.swizzle, false };
    CachedTex& ct = s_texCache[key];

    if (ct.tex != 0 && ct.lastFrameChecked == s_frameCount) {
        applySampler(ct.tex, ct.samplerBits);
        return ct.tex;
    }

    uint32_t wBlocks = (t.w + fi.bw - 1) / fi.bw, hBlocks = (t.h + fi.bh - 1) / fi.bh;
    uint32_t pitchBlocks = std::max(t.pitchPx / fi.bw, wBlocks);
    size_t srcBytes = t.tiled ? (size_t)AlignUp(pitchBlocks, 32) * AlignUp(hBlocks, 32) * fi.bpb
                              : (size_t)AlignUp(pitchBlocks * fi.bpb, 256) * hBlocks;
    uint64_t fp = FingerprintGuestMemory(t.phys, srcBytes);

    if (ct.tex == 0) glGenTextures(1, &ct.tex);

    if (ct.hash != fp || ct.w != t.w || ct.h != t.h) {
        std::vector<uint32_t> px;
        bool decoded;
        { prof::Scope ps(prof::TexDecode); decoded = DecodeTexture(t, px); }
        if (s_logDraws) printf("[glr] tex decode phys=%08X fmt=%u %ux%u tiled=%u slot=%u ok=%d\n", t.phys, t.fmt, t.w, t.h, t.tiled, slot, (int)decoded);
        if (!decoded) return 0;
        if (getenv("POP_DUMP_RT")) {
            static int s_texDumps = 0;
            static std::unordered_set<uint64_t> s_tdSeen; if (s_tdSeen.insert(((uint64_t)t.phys<<24)^(t.w<<12)^t.h^((uint64_t)t.fmt<<56)).second && s_texDumps++ < 400) {
                std::vector<uint8_t> rgba(px.size() * 4);
                memcpy(rgba.data(), px.data(), rgba.size());
                char name[96];
                snprintf(name, sizeof(name), "frame_dump/tex_%08X_%ux%u_fmt%u_%d.png", t.phys, t.w, t.h, t.fmt, s_texDumps);
                WritePng(name, rgba.data(), t.w, t.h);
            }
        }
        glBindTexture(GL_TEXTURE_2D, ct.tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        ct.hash = fp; ct.w = t.w; ct.h = t.h;
    }
    ct.lastFrameChecked = s_frameCount;
    applySampler(ct.tex, ct.samplerBits);
    return ct.tex;
}

GLenum BlendFactor(uint32_t f)
{
    switch (f) {
    case 0: return GL_ZERO; case 1: return GL_ONE;
    case 4: return GL_SRC_COLOR; case 5: return GL_ONE_MINUS_SRC_COLOR;
    case 6: return GL_SRC_ALPHA; case 7: return GL_ONE_MINUS_SRC_ALPHA;
    case 8: return GL_DST_COLOR; case 9: return GL_ONE_MINUS_DST_COLOR;
    case 10: return GL_DST_ALPHA; case 11: return GL_ONE_MINUS_DST_ALPHA;
    case 12: return GL_CONSTANT_COLOR; case 13: return GL_ONE_MINUS_CONSTANT_COLOR;
    case 14: return GL_CONSTANT_ALPHA; case 15: return GL_ONE_MINUS_CONSTANT_ALPHA;
    case 16: return GL_SRC_ALPHA_SATURATE;
    default: return GL_ONE;
    }
}

GLenum BlendOp(uint32_t o)
{
    switch (o) {
    case 0: return GL_FUNC_ADD; case 1: return GL_FUNC_SUBTRACT; case 2: return GL_MIN;
    case 3: return GL_MAX; case 4: return GL_FUNC_REVERSE_SUBTRACT; default: return GL_FUNC_ADD;
    }
}

float RegF(uint32_t reg) { float f; memcpy(&f, &g_gpuRegisters[reg], 4); return f; }

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
bool GlrInit(SDL_Window* window, void* glContext)
{
    s_window = window;
    if (SDL_GL_MakeCurrent(window, (SDL_GLContext)glContext) != 0) {
        printf("[glr] SDL_GL_MakeCurrent failed: %s\n", SDL_GetError());
        return false;
    }
    if (!LoadGl()) return false;
    printf("[glr] GL_VERSION=%s RENDERER=%s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));

    glEnable(GL_PROGRAM_POINT_SIZE);
    glGenVertexArrays(1, &s_vao);
    glBindVertexArray(s_vao);
    glGenBuffers(1, &s_indexBuf);

    // Create the constant UBO (binding point 0) for xe_c[512].
    glGenBuffers(1, &s_constUbo);
    glBindBuffer(GL_UNIFORM_BUFFER, s_constUbo);
    glBufferData(GL_UNIFORM_BUFFER, 512 * 4 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, s_constUbo);
    memset(s_constUboShadow, 0xFF, sizeof(s_constUboShadow)); // force first upload

    const char* vsrc =
        "#version 330 core\nout vec2 uv;\nvoid main(){ vec2 p = vec2((gl_VertexID<<1)&2, gl_VertexID&2);"
        " uv = p; gl_Position = vec4(p*2.0-1.0, 0.0, 1.0); }\n";
    const char* fsrc =
        "#version 330 core\nin vec2 uv;\nout vec4 c;\nuniform sampler2D t;\nvoid main(){ c = vec4(texture(t, vec2(uv.x, 1.0-uv.y)).rgb, 1.0); }\n";
    GLuint v = CompileStage(GL_VERTEX_SHADER, vsrc, "present-vs", 1);
    GLuint f = CompileStage(GL_FRAGMENT_SHADER, fsrc, "present-fs", 2);
    s_presentProg = glCreateProgram();
    glAttachShader(s_presentProg, v);
    glAttachShader(s_presentProg, f);
    glLinkProgram(s_presentProg);
    glUseProgram(s_presentProg);
    glUniform1i(glGetUniformLocation(s_presentProg, "t"), 0);
    glGenTextures(1, &s_presentTex);

    // Depth → colour resolve shader.  Xenos srcSel=4 resolves the EDRAM depth buffer into a
    // regular colour surface (used for shadow maps).  We implement it by sampling our depth
    // texture and writing the raw depth value as a single-channel float colour.
    {
        const char* dvs =
            "#version 330 core\nvoid main(){\n"
            "  vec2 p = vec2((gl_VertexID<<1)&2, gl_VertexID&2);\n"
            "  gl_Position = vec4(p*2.0-1.0, 0.0, 1.0);\n}\n";
        const char* dfs =
            "#version 330 core\nout vec4 c;\nuniform sampler2D depthTex;\n"
            "void main(){\n"
            "  float d = texelFetch(depthTex, ivec2(gl_FragCoord.xy), 0).r;\n"
            "  c = vec4(d, d, d, 1.0);\n}\n";
        GLuint dv = CompileStage(GL_VERTEX_SHADER, dvs, "depth-resolve-vs", 10);
        GLuint df = CompileStage(GL_FRAGMENT_SHADER, dfs, "depth-resolve-fs", 11);
        s_depthResolveProg = glCreateProgram();
        glAttachShader(s_depthResolveProg, dv);
        glAttachShader(s_depthResolveProg, df);
        glLinkProgram(s_depthResolveProg);
        glUseProgram(s_depthResolveProg);
        glUniform1i(glGetUniformLocation(s_depthResolveProg, "depthTex"), 0);
        glDeleteShader(dv); glDeleteShader(df);
    }
    EnsureStaticQuadIb(4096);

    const char* dump = getenv("POP_DUMP_FRAMES");
    s_dumpEvery = dump ? atoi(dump) : 0;
    const char* dumpFrom = getenv("POP_DUMP_FROM");
    s_dumpFrom = dumpFrom ? atoi(dumpFrom) : 0;
    s_logDraws = getenv("POP_GPU_LOG") != nullptr;
    s_eagerResolve = getenv("POP_RESOLVE_TO_MEMORY") != nullptr;
    std::filesystem::create_directories("frame_dump");
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    s_ready = true;
    printf("[glr] renderer initialised (frame dump every %d frames)\n", s_dumpEvery);
    fflush(stdout);
    return true;
}

void GlrDraw(uint32_t initiator, uint32_t dmaBase, uint32_t dmaSizeReg)
{
    if (!s_ready) return;
    prof::Scope profDraw(prof::Draw);
    uint32_t prim = initiator & 0x3F;
    uint32_t src = (initiator >> 6) & 3;
    uint32_t count = initiator >> 16;
    bool idx32 = (initiator >> 11) & 1;
    if (count == 0) return;

    static std::unordered_set<uint32_t> s_warnPrim;
    GLenum mode;
    switch (prim) {
    case 1: mode = GL_POINTS; break;
    case 2: mode = GL_LINES; break;
    case 3: mode = GL_LINE_STRIP; break;
    case 4: mode = GL_TRIANGLES; break;
    case 5: mode = GL_TRIANGLE_FAN; break;
    case 6: mode = GL_TRIANGLE_STRIP; break;
    case 8: mode = GL_TRIANGLES; break; // rect list (geometry shader expands)
    case 12: mode = GL_LINE_LOOP; break;
    case 13: mode = GL_TRIANGLES; break; // quad list (expanded via indices)
    default:
        if (s_warnPrim.insert(prim).second) printf("[glr] unsupported primitive type %u\n", prim);
        return;
    }

    Program* prog = GetProgram(prim == 8);
    if (!prog) return;

    // ---- render target
    static uint32_t s_lastColorInfo = ~0u;
    static uint32_t s_lastSurfInfo = ~0u;
    static uint32_t s_lastScissBrRt = ~0u;
    static uint32_t s_cachedExtW = 1280, s_cachedExtH = 720;
    static RenderTarget* s_cachedRt = nullptr;

    uint32_t colorInfo = g_gpuRegisters[REG_RB_COLOR_INFO];
    uint32_t surfInfo = g_gpuRegisters[REG_RB_SURFACE_INFO];
    uint32_t scissBr = g_gpuRegisters[REG_PA_SC_WIN_SCISS_BR];
    uint32_t colorBase = colorInfo & 0xFFF;
    uint32_t pitch = surfInfo & 0x3FFF;
    uint32_t extW, extH;
    RenderTarget* pRt;
    if (colorInfo == s_lastColorInfo && surfInfo == s_lastSurfInfo && scissBr == s_lastScissBrRt && s_cachedRt != nullptr) {
        extW = s_cachedExtW;
        extH = s_cachedExtH;
        pRt = s_cachedRt;
    } else {
        GetScissorExtent(extW, extH);
        uint32_t colorFmt = (colorInfo >> 16) & 0xF;
        pRt = &GetRenderTarget(colorBase, pitch, extW, extH, colorFmt);
        s_lastColorInfo = colorInfo;
        s_lastSurfInfo = surfInfo;
        s_lastScissBrRt = scissBr;
        s_cachedExtW = extW;
        s_cachedExtH = extH;
        s_cachedRt = pRt;
    }
    BindFramebuffer(pRt->fbo);

    // ---- viewport / position mode
    uint32_t vte = g_gpuRegisters[REG_PA_CL_VTE_CNTL];
    bool vportOn = (vte & 0xF) == 0xF;
    if (prog->id != s_currentProgId) {
        glUseProgram(prog->id);
        s_currentProgId = prog->id;
    }
    if (vportOn) {
        const uint32_t* vpRegs = &g_gpuRegisters[REG_PA_CL_VPORT_XSCALE];
        if (vte != s_lastVte || vpRegs[0] != s_lastVpRegs[0] || vpRegs[1] != s_lastVpRegs[1] ||
            vpRegs[2] != s_lastVpRegs[2] || vpRegs[3] != s_lastVpRegs[3] ||
            vpRegs[4] != s_lastVpRegs[4] || vpRegs[5] != s_lastVpRegs[5]) {
            float xs = RegF(REG_PA_CL_VPORT_XSCALE), xo = RegF(REG_PA_CL_VPORT_XOFFSET);
            float ys = RegF(REG_PA_CL_VPORT_YSCALE), yo = RegF(REG_PA_CL_VPORT_YOFFSET);
            float vx = xo - std::fabs(xs), vy = yo - std::fabs(ys);
            GLint ivx = (GLint)std::lround(vx), ivy = (GLint)std::lround(vy);
            GLsizei ivw = (GLsizei)std::lround(2 * std::fabs(xs)), ivh = (GLsizei)std::lround(2 * std::fabs(ys));
            if (ivx != s_curVpX || ivy != s_curVpY || ivw != s_curVpW || ivh != s_curVpH) {
                glViewport(ivx, ivy, ivw, ivh);
                s_curVpX = ivx; s_curVpY = ivy; s_curVpW = ivw; s_curVpH = ivh;
            }
            float zn = 0.0f, zf = 1.0f;
            if (vte & 0x10) {
                float zs = RegF(REG_PA_CL_VPORT_ZSCALE), zo = RegF(REG_PA_CL_VPORT_ZOFFSET);
                zn = zo; zf = zo + zs;
            }
            if (zn != s_curVpZNear || zf != s_curVpZFar) {
                glDepthRange(zn, zf);
                s_curVpZNear = zn; s_curVpZFar = zf;
            }
            s_lastVte = vte;
            memcpy(s_lastVpRegs, vpRegs, sizeof(s_lastVpRegs));
        }
    } else {
        if (vte != s_lastVte || extW != s_lastVpExtW || extH != s_lastVpExtH) {
            if (0 != s_curVpX || 0 != s_curVpY || (GLsizei)extW != s_curVpW || (GLsizei)extH != s_curVpH) {
                glViewport(0, 0, extW, extH);
                s_curVpX = 0; s_curVpY = 0; s_curVpW = extW; s_curVpH = extH;
            }
            if (0.0f != s_curVpZNear || 1.0f != s_curVpZFar) {
                glDepthRange(0.0, 1.0);
                s_curVpZNear = 0.0f; s_curVpZFar = 1.0f;
            }
            s_lastVte = vte;
            s_lastVpExtW = extW;
            s_lastVpExtH = extH;
        }
    }
    if (prog->locPosMode >= 0) {
        int pm = vportOn ? 0 : 1;
        if (prog->lastPosMode != pm) { glUniform1i(prog->locPosMode, pm); prog->lastPosMode = pm; }
    }
    if (prog->locPosParams >= 0) {
        if (prog->lastPosW != (float)extW || prog->lastPosH != (float)extH) {
            glUniform4f(prog->locPosParams, 2.0f / extW, 2.0f / extH, 0, 0);
            prog->lastPosW = (float)extW; prog->lastPosH = (float)extH;
        }
    }
    if (prog->locVtxBase >= 0) {
        int vb = (int)g_gpuRegisters[REG_VGT_INDX_OFFSET];
        if (prog->lastVtxBase != vb) { glUniform1i(prog->locVtxBase, vb); prog->lastVtxBase = vb; }
    }
    if (prog->locPointParams >= 0) {
        uint32_t ps = g_gpuRegisters[0x2280], mm = g_gpuRegisters[0x2281];
        if (prog->lastPointPs != ps || prog->lastPointMm != mm) {
            float constSize = (float)(ps >> 16) * (2.0f / 16.0f);
            float mn = (float)(mm & 0xFFFF) * (2.0f / 16.0f), mx = (float)(mm >> 16) * (2.0f / 16.0f);
            if (mx < mn || mx <= 0.0f) mx = 8192.0f;
            glUniform3f(prog->locPointParams, constSize, mn, mx);
            prog->lastPointPs = ps; prog->lastPointMm = mm;
        }
    }
    if (prog->locParamGen >= 0) {
        uint32_t pc = g_gpuRegisters[REG_SQ_PROGRAM_CNTL], cm = g_gpuRegisters[0x2181];
        if (prog->lastParamGenPc != pc || prog->lastParamGenCm != cm) {
            glUniform2i(prog->locParamGen, (int)((pc >> 18) & 1), (int)((cm >> 8) & 0xFF));
            prog->lastParamGenPc = pc; prog->lastParamGenCm = cm;
        }
    }

    // ---- constants (UBO for xe_c: only upload dirty range) ----
    if (g_aluConstDirty) {
        const uint32_t* src = &g_gpuRegisters[REG_ALU_CONST_BASE];
        uint32_t dlo = g_aluConstDirtyMin;
        uint32_t dhi = g_aluConstDirtyMax;
        while (dlo < dhi && src[dlo] == s_constUboShadow[dlo]) dlo++;
        while (dhi > dlo && src[dhi - 1] == s_constUboShadow[dhi - 1]) dhi--;

        if (dhi > dlo) {
            glBindBuffer(GL_UNIFORM_BUFFER, s_constUbo);
            glBufferSubData(GL_UNIFORM_BUFFER,
                            (GLintptr)(dlo * sizeof(uint32_t)),
                            (GLsizeiptr)((dhi - dlo) * sizeof(uint32_t)),
                            src + dlo);
            memcpy(s_constUboShadow + dlo, src + dlo, (dhi - dlo) * sizeof(uint32_t));
        }
        g_aluConstDirty = false;
        g_aluConstDirtyMin = 512 * 4;
        g_aluConstDirtyMax = 0;
    }
    // Bool/loop constants can be written by several PM4 paths (SET_CONSTANT, type-0 register writes, state copies), so compare values instead of trusting a generation counter.
    if (prog->locBool >= 0) {
        const uint32_t* bv = &g_gpuRegisters[REG_BOOL_CONST_BASE];
        if (!prog->boolValid || memcmp(prog->lastBoolVals, bv, sizeof(prog->lastBoolVals)) != 0) {
            glUniform1uiv(prog->locBool, 8, (const GLuint*)bv);
            memcpy(prog->lastBoolVals, bv, sizeof(prog->lastBoolVals)); prog->boolValid = true;
        }
    }
    if (prog->locLoop >= 0) {
        const uint32_t* lv = &g_gpuRegisters[REG_LOOP_CONST_BASE];
        if (!prog->loopValid || memcmp(prog->lastLoopVals, lv, sizeof(prog->lastLoopVals)) != 0) {
            glUniform1uiv(prog->locLoop, 32, (const GLuint*)lv);
            memcpy(prog->lastLoopVals, lv, sizeof(prog->lastLoopVals)); prog->loopValid = true;
        }
    }
    if (prog->locAlphaFunc >= 0 || prog->locAlphaRef >= 0) {
        uint32_t cc = g_gpuRegisters[REG_RB_COLORCONTROL];
        if (prog->locAlphaFunc >= 0 && prog->lastAlphaCc != cc) {
            bool atest = (cc >> 3) & 1;
            glUniform1i(prog->locAlphaFunc, atest ? (int)(cc & 7) : 7);
            prog->lastAlphaCc = cc;
        }
        if (prog->locAlphaRef >= 0) {
            uint32_t rawRef = g_gpuRegisters[REG_RB_ALPHA_REF];
            if (prog->lastAlphaRefRaw != rawRef) {
                glUniform1f(prog->locAlphaRef, RegF(REG_RB_ALPHA_REF));
                prog->lastAlphaRefRaw = rawRef;
            }
        }
    }

    // ---- fixed-function state
    uint32_t sc = g_gpuRegisters[REG_PA_SU_SC_MODE];
    bool isRect = (prim == 8);
    if (sc != s_lastSc || isRect != s_lastIsRect) {
        bool cullFront = sc & 1, cullBack = (sc >> 1) & 1;
        if ((cullFront || cullBack) && !isRect) {
            glEnable(GL_CULL_FACE);
            glFrontFace(((sc >> 2) & 1) ? GL_CCW : GL_CW);
            glCullFace(cullFront && cullBack ? GL_FRONT_AND_BACK : cullFront ? GL_FRONT : GL_BACK);
        } else glDisable(GL_CULL_FACE);
        s_lastSc = sc; s_lastIsRect = isRect;
    }

    uint32_t dc = g_gpuRegisters[REG_RB_DEPTHCONTROL];
    if (dc != s_lastDc) {
        if ((dc >> 1) & 1) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(GL_NEVER + ((dc >> 4) & 7));
        } else glDisable(GL_DEPTH_TEST);
        glDepthMask(((dc >> 2) & 1) ? GL_TRUE : GL_FALSE);
        s_lastDc = dc;
    }

    uint32_t cm = g_gpuRegisters[REG_RB_COLOR_MASK];
    if (cm != s_lastCm) {
        glColorMask(cm & 1, (cm >> 1) & 1, (cm >> 2) & 1, (cm >> 3) & 1);
        s_lastCm = cm;
    }

    uint32_t bc = g_gpuRegisters[REG_RB_BLENDCONTROL0];
    uint32_t bcr = g_gpuRegisters[REG_RB_BLEND_RED], bcg = g_gpuRegisters[REG_RB_BLEND_RED + 1];
    uint32_t bcb = g_gpuRegisters[REG_RB_BLEND_RED + 2], bca = g_gpuRegisters[REG_RB_BLEND_RED + 3];
    if (bc != s_lastBc || bcr != s_lastBcRed || bcg != s_lastBcGreen || bcb != s_lastBcBlue || bca != s_lastBcAlpha) {
        uint32_t cSrc = bc & 31, cOp = (bc >> 5) & 7, cDst = (bc >> 8) & 31;
        uint32_t aSrc = (bc >> 16) & 31, aOp = (bc >> 21) & 7, aDst = (bc >> 24) & 31;
        bool blendOff = cSrc == 1 && cDst == 0 && cOp == 0 && aSrc == 1 && aDst == 0 && aOp == 0;
        if (!blendOff) {
            glEnable(GL_BLEND);
            glBlendFuncSeparate(BlendFactor(cSrc), BlendFactor(cDst), BlendFactor(aSrc), BlendFactor(aDst));
            glBlendEquationSeparate(BlendOp(cOp), BlendOp(aOp));
            glBlendColor(RegF(REG_RB_BLEND_RED), RegF(REG_RB_BLEND_RED + 1), RegF(REG_RB_BLEND_RED + 2), RegF(REG_RB_BLEND_RED + 3));
        } else glDisable(GL_BLEND);
        s_lastBc = bc; s_lastBcRed = bcr; s_lastBcGreen = bcg; s_lastBcBlue = bcb; s_lastBcAlpha = bca;
    }

    // scissor: restrict to the window scissor
    uint32_t tl = g_gpuRegisters[REG_PA_SC_WIN_SCISS_TL], br = g_gpuRegisters[REG_PA_SC_WIN_SCISS_BR];
    if (tl != s_lastScissTl || br != s_lastScissBr) {
        int x0 = tl & 0x7FFF, y0 = (tl >> 16) & 0x7FFF, x1 = br & 0x7FFF, y1 = (br >> 16) & 0x7FFF;
        if (x1 > x0 && y1 > y0 && x1 <= 8192 && y1 <= 8192) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(x0, y0, x1 - x0, y1 - y0);
        } else glDisable(GL_SCISSOR_TEST);
        s_lastScissTl = tl; s_lastScissBr = br;
    }

    // ---- index data
    static std::vector<uint32_t> s_indices;
    static std::vector<uint32_t> s_quadIndices;
    static std::vector<uint32_t> s_vtxTempData;
    bool indexed = false;
    GLuint curIndexBuf = 0;
    uint32_t drawElemCount = count;
    uint32_t maxIndex = count - 1;
    if (src == 0) {
        indexed = true;
        uint32_t swapMode = dmaSizeReg >> 30;
        uint64_t ikey = (uint64_t)dmaBase ^ ((uint64_t)count << 32) ^ ((uint64_t)swapMode << 56) ^ ((uint64_t)idx32 << 58) ^ ((uint64_t)prim << 59);
        static uint64_t s_lastIbufKey[4] = { ~0ULL, ~0ULL, ~0ULL, ~0ULL };
        static CachedIndexBuf* s_lastIbuf[4] = { nullptr, nullptr, nullptr, nullptr };
        uint32_t islot = (uint32_t)(ikey ^ (ikey >> 4)) & 3;
        CachedIndexBuf* pib = (ikey == s_lastIbufKey[islot] && s_lastIbuf[islot] != nullptr) ? s_lastIbuf[islot] : &s_ibufPool[ikey];
        s_lastIbufKey[islot] = ikey;
        s_lastIbuf[islot] = pib;
        CachedIndexBuf& ib = *pib;

        if (ib.buf != 0 && ib.lastFrameChecked == s_frameCount) {
            maxIndex = ib.maxIndex;
            drawElemCount = ib.count;
            curIndexBuf = ib.buf;
        } else {
            size_t rawBytes = (size_t)count * (idx32 ? 4 : 2);
            uint64_t h = FingerprintGuestMemory(dmaBase, rawBytes);
            if (ib.buf != 0 && h == ib.hash) {
                maxIndex = ib.maxIndex;
                drawElemCount = ib.count;
                curIndexBuf = ib.buf;
                ib.lastFrameChecked = s_frameCount;
            } else {
                const uint8_t* ip = GpuPhysPtr(dmaBase);
                s_indices.resize(count);
                uint32_t mx = 0;
                for (uint32_t i = 0; i < count; i++) {
                    uint32_t v;
                    if (idx32) {
                        uint32_t w; memcpy(&w, ip + i * 4, 4);
                        v = ApplyEndian(w, swapMode);
                    } else {
                        uint32_t w; memcpy(&w, ip + (i & ~1u) * 2, 4);
                        w = ApplyEndian(w, swapMode);
                        v = (i & 1) ? (w >> 16) : (w & 0xFFFF);
                    }
                    s_indices[i] = v;
                    mx = std::max(mx, v);
                }
                maxIndex = mx;

                if (prim == 13) { // quad list -> triangles
                    s_quadIndices.clear();
                    uint32_t nq = count / 4;
                    s_quadIndices.reserve(nq * 6);
                    for (uint32_t i = 0; i < nq; i++) {
                        uint32_t b = i * 4;
                        uint32_t i0 = s_indices[b], i1 = s_indices[b + 1];
                        uint32_t i2 = s_indices[b + 2], i3 = s_indices[b + 3];
                        s_quadIndices.insert(s_quadIndices.end(), { i0, i1, i2, i0, i2, i3 });
                    }
                    s_indices.swap(s_quadIndices);
                }

                if (!ib.buf) glGenBuffers(1, &ib.buf);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib.buf);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)s_indices.size() * 4, s_indices.data(), GL_STATIC_DRAW);
                s_curBoundIndexBuf = ib.buf;
                ib.count = (uint32_t)s_indices.size();
                ib.maxIndex = maxIndex;
                ib.hash = h;
                ib.lastFrameChecked = s_frameCount;
                drawElemCount = ib.count;
                curIndexBuf = ib.buf;
            }
        }
    } else if (src != 2) {
        static bool warned = false;
        if (!warned) { printf("[glr] unsupported index source %u\n", src); warned = true; }
        return;
    } else if (prim == 13) {
        // non-indexed quad list -> triangles using pre-allocated static quad index buffer
        uint32_t nq = count / 4;
        EnsureStaticQuadIb(nq);
        curIndexBuf = s_staticQuadIb;
        drawElemCount = nq * 6;
        indexed = true;
    }

    // ---- vertex buffers (as buffer textures)
    uint32_t unit = 0;
    int32_t vtxBase = (int32_t)g_gpuRegisters[REG_VGT_INDX_OFFSET];
    int64_t effMaxIdx = (int64_t)vtxBase + (int64_t)maxIndex;
    if (effMaxIdx < 0) effMaxIdx = 0;

    for (size_t i = 0; i < prog->vs.vertexSlots.size(); i++) {
        uint32_t slot = prog->vs.vertexSlots[i];
        const uint32_t* d = &g_gpuRegisters[REG_FETCH_CONST_BASE + (slot / 3) * 6 + (slot % 3) * 2];
        uint32_t addr = d[0] & ~3u;
        uint32_t sizeDw = (d[1] >> 2) & 0xFFFFFF;
        uint32_t endian = d[1] & 3;
        if ((d[0] & 3) != 3) { // not a vertex fetch constant
            static std::unordered_set<uint32_t> w;
            if (w.insert(slot).second) printf("[glr] vertex slot %u has non-vertex fetch type %u\n", slot, d[0] & 3);
        }
        uint32_t stride = prog->vs.vertexStrides[i], tail = prog->vs.vertexTails[i];
        uint64_t need = ((uint64_t)effMaxIdx + 1) * stride + tail;
        uint64_t needAligned = (need + 255) & ~255ULL;
        const uint64_t kMaxVbDwords = 0x1000000; // vertex data is read through a buffer texture; this must cover the largest level meshes
        uint32_t bufDwords = sizeDw;
        if (bufDwords == 0 || bufDwords > needAligned) bufDwords = (uint32_t)std::min<uint64_t>(needAligned, kMaxVbDwords);
        if (need > bufDwords) bufDwords = (uint32_t)std::min<uint64_t>(needAligned, kMaxVbDwords);
        if (bufDwords == 0) bufDwords = 1;
        uint32_t byteN = bufDwords * 4;

        uint64_t vkey = ((uint64_t)addr << 3) | (uint64_t)endian;
        static uint64_t s_lastVbufKey[8] = { ~0ULL, ~0ULL, ~0ULL, ~0ULL, ~0ULL, ~0ULL, ~0ULL, ~0ULL };
        static VertexBuf* s_lastVbuf[8] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
        VertexBuf* pvb = (i < 8 && vkey == s_lastVbufKey[i] && s_lastVbuf[i] != nullptr) ? s_lastVbuf[i] : &s_vbufPool[vkey];
        if (i < 8) { s_lastVbufKey[i] = vkey; s_lastVbuf[i] = pvb; }
        VertexBuf& vb = *pvb;

        int texUnit = 8 + (int)unit;
        // Fast path: if this vertex buffer was already verified this frame and is large enough, skip fingerprint & upload!
        if (vb.buf != 0 && byteN <= vb.size && vb.lastFrameChecked == s_frameCount) {
            if (s_boundBufTextures[texUnit] != vb.tex) {
                SetActiveTexUnit(texUnit);
                glBindTexture(GL_TEXTURE_BUFFER, vb.tex);
                s_boundBufTextures[texUnit] = vb.tex;
            }
            unit++;
            continue;
        }

        // Target size: never shrink so we avoid ping-pong reallocation and hash thrashing
        uint32_t targetBytes = std::max(byteN, vb.size);
        uint32_t targetDwords = targetBytes / 4;

        // Content fingerprint to detect changes (capped at 4096 samples)
        uint64_t h = FingerprintGuestMemory(addr, targetBytes);
        h ^= (uint64_t)addr * 2654435761ULL;
        h ^= (uint64_t)endian << 32;

        if (!vb.buf || h != vb.hash || targetBytes > vb.size) {
            prof::Scope profV(prof::VtxUpload);
            if (!vb.buf) { glGenBuffers(1, &vb.buf); glGenTextures(1, &vb.tex); }
            const uint8_t* vp = GpuPhysPtr(addr);
            s_vtxTempData.resize(targetDwords);
            for (uint32_t k = 0; k < targetDwords; k++) {
                uint32_t w; memcpy(&w, vp + k * 4, 4);
                s_vtxTempData[k] = ApplyEndian(w, endian);
            }
            glBindBuffer(GL_TEXTURE_BUFFER, vb.buf);
            glBufferData(GL_TEXTURE_BUFFER, (GLsizeiptr)targetBytes, s_vtxTempData.data(), GL_STREAM_DRAW);
            SetActiveTexUnit(texUnit);
            glBindTexture(GL_TEXTURE_BUFFER, vb.tex);
            glTexBuffer(GL_TEXTURE_BUFFER, GL_R32UI, vb.buf);
            s_boundBufTextures[texUnit] = vb.tex;
            vb.hash = h;
            vb.size = targetBytes;
        } else {
            if (s_boundBufTextures[texUnit] != vb.tex) {
                SetActiveTexUnit(texUnit);
                glBindTexture(GL_TEXTURE_BUFFER, vb.tex);
                s_boundBufTextures[texUnit] = vb.tex;
            }
        }
        vb.lastFrameChecked = s_frameCount;
        unit++;
    }

    // ---- textures (pixel shader units 0.., vertex shader units 16..)
    auto bindTextures = [&](const std::vector<uint32_t>& slots, int baseUnit) {
        for (size_t i = 0; i < slots.size(); i++) {
            uint32_t slot = slots[i];
            const uint32_t* d = &g_gpuRegisters[REG_FETCH_CONST_BASE + slot * 6];
            GLuint tex = 0;
            const uint64_t* d64 = (const uint64_t*)d;
            uint64_t* c64 = (uint64_t*)s_slotCache[slot].d;
            if (slot < 32 && s_slotCache[slot].frame == s_frameCount &&
                d64[0] == c64[0] && d64[1] == c64[1] && d64[2] == c64[2]) {
                tex = s_slotCache[slot].tex;
            } else {
                // GetTexture() binds/decodes textures on whatever unit is active; make that the unit being filled and forget the cached binding.
                SetActiveTexUnit(baseUnit + (int)i); s_bound2DTextures[baseUnit + (int)i] = 0;
                tex = GetTexture(slot);
                if (!tex) {
                    static GLuint white = 0;
                    if (!white) {
                        glGenTextures(1, &white);
                        glBindTexture(GL_TEXTURE_2D, white);
                        uint32_t p = 0xFFFFFFFF;
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &p);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    }
                    tex = white;
                }
                // A resolved surface carries per-fetch swizzle/sampler state on the GL texture itself, so it must be re-validated per draw.
                bool isSurf = s_surfaces.find(((d[1] >> 12) << 12) & 0x1FFFFFFF) != s_surfaces.end();
                if (slot < 32 && !isSurf) {
                    c64[0] = d64[0]; c64[1] = d64[1]; c64[2] = d64[2];
                    s_slotCache[slot].tex = tex;
                    s_slotCache[slot].frame = s_frameCount;
                }
            }
            int texUnit = baseUnit + (int)i;
            if (s_bound2DTextures[texUnit] != tex) {
                SetActiveTexUnit(texUnit);
                glBindTexture(GL_TEXTURE_2D, tex);
                s_bound2DTextures[texUnit] = tex;
            }
        }
    };
    bindTextures(prog->ps.textureSlots, 0);
    bindTextures(prog->vs.textureSlots, 16);

    SetActiveTexUnit(0);

    if (s_logDraws) {
        static std::unordered_map<Program*, int> s_dbgCount;
        static int s_dbg = 0;
        if (s_dbgCount[prog]++ < 4) { s_dbg++;
            printf("[glr-dbg] draw %d: prim=%u count=%u vportOn=%d vte=%08X ext=%ux%u colorBase=%u pitch=%u vtxBase=%u\n", s_dbg, prim, count, vportOn, vte, extW, extH, colorBase, pitch, vtxBase);
            const float* c = (const float*)&g_gpuRegisters[REG_ALU_CONST_BASE];
            for (int k = 0; k < 4; k++) printf("   vs c%d = %g %g %g %g\n", k, c[k * 4], c[k * 4 + 1], c[k * 4 + 2], c[k * 4 + 3]);
            const float* pc = (const float*)&g_gpuRegisters[REG_ALU_CONST_BASE + 256 * 4];
            for (int k = 0; k < 3; k++) printf("   ps c%d = %g %g %g %g\n", k, pc[k * 4], pc[k * 4 + 1], pc[k * 4 + 2], pc[k * 4 + 3]);
            for (size_t i = 0; i < prog->vs.vertexSlots.size(); i++) {
                uint32_t slot = prog->vs.vertexSlots[i];
                const uint32_t* d = &g_gpuRegisters[REG_FETCH_CONST_BASE + (slot / 3) * 6 + (slot % 3) * 2];
                uint32_t addr = d[0] & ~3u;
                uint32_t endian = d[1] & 3;
                uint32_t stride = prog->vs.vertexStrides[i];
                printf("   vslot %u: addr=0x%08X size=%u endian=%u stride=%u\n", slot, addr, (d[1] >> 2) & 0xFFFFFF, endian, stride);
                const uint8_t* vp = GpuPhysPtr(addr);
                for (uint32_t v = 0; v < std::min(count, 4u); v++) {
                    printf("     v%u:", v);
                    for (uint32_t k = 0; k < stride; k++) {
                        uint32_t w; memcpy(&w, vp + (v * stride + k) * 4, 4);
                        w = ApplyEndian(w, endian);
                        float f; memcpy(&f, &w, 4);
                        printf(" %08X(%g)", w, f);
                    }
                    printf("\n");
                }
            }
            for (size_t i = 0; i < prog->vs.textureSlots.size(); i++) {
                const uint32_t* d = &g_gpuRegisters[REG_FETCH_CONST_BASE + prog->vs.textureSlots[i] * 6];
                printf("   VS tex slot %u: %08X %08X %08X %08X %08X %08X\n", prog->vs.textureSlots[i], d[0], d[1], d[2], d[3], d[4], d[5]);
            }
            printf("   pointsz reg=%08X minmax=%08X sq_prog=%08X sq_misc=%08X vs.usesPoint? prim=%u\n", g_gpuRegisters[0x2280], g_gpuRegisters[0x2281], g_gpuRegisters[REG_SQ_PROGRAM_CNTL], g_gpuRegisters[0x2181], prim);
            for (size_t i = 0; i < prog->ps.textureSlots.size(); i++) {
                const uint32_t* d = &g_gpuRegisters[REG_FETCH_CONST_BASE + prog->ps.textureSlots[i] * 6];
                printf("   tex slot %u: %08X %08X %08X %08X %08X %08X\n", prog->ps.textureSlots[i], d[0], d[1], d[2], d[3], d[4], d[5]);
            }
            fflush(stdout);
        }
    }

    if (indexed) {
        if (s_curBoundIndexBuf != curIndexBuf) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, curIndexBuf);
            s_curBoundIndexBuf = curIndexBuf;
        }
        glDrawElements(mode, (GLsizei)drawElemCount, GL_UNSIGNED_INT, nullptr);
    } else {
        glDrawArrays(mode, 0, count);
    }

    if (s_logDraws) {
        static std::unordered_map<Program*, int> s_probe;
        if (prim != 1 && s_probe[prog]++ % 6 == 0) {
            uint32_t px[1] = { 0xDEADBEEF };
            glReadPixels(640, 360, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
            GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp);
            GLint sb[4]; glGetIntegerv(GL_SCISSOR_BOX, sb);
            printf("[glr-probe] prim=%u count=%u center=%08X viewport=%d,%d,%d,%d scissor=%d,%d,%d,%d scissorOn=%d blend=%d bc=%08X cull=%d depth=%d mask=%X tl=%08X br=%08X\n",
                   prim, count, px[0], vp[0], vp[1], vp[2], vp[3], sb[0], sb[1], sb[2], sb[3], (int)glIsEnabled(GL_SCISSOR_TEST),
                   (int)glIsEnabled(GL_BLEND), bc, (int)glIsEnabled(GL_CULL_FACE), (int)glIsEnabled(GL_DEPTH_TEST), cm,
                   g_gpuRegisters[REG_PA_SC_WIN_SCISS_TL], g_gpuRegisters[REG_PA_SC_WIN_SCISS_BR]);
            fflush(stdout);
        }
    }

    static int s_errs = 0;
    // glGetError forces a full sync with the (threaded) driver on every call; only look during the first draws.
    static int s_errChecks = 0;
    GLenum e = (s_errChecks++ < 200) ? glGetError() : GL_NO_ERROR;
    if (e != GL_NO_ERROR && s_errs++ < 20) printf("[glr] GL error 0x%X after draw (prim %u, count %u)\n", e, prim, count);
    if (s_logDraws) printf("[glr] draw prim=%u count=%u vp=%d\n", prim, count, vportOn);
}

void GlrResolve()
{
    if (!s_ready) return;
    s_resolveSeq++;
    prof::Scope profResolve(prof::Resolve);
    uint32_t cc = g_gpuRegisters[REG_RB_COPY_CONTROL];
    uint32_t srcSel = cc & 7;
    bool clearColor = (cc >> 8) & 1, clearDepth = (cc >> 9) & 1;
    uint32_t command = (cc >> 20) & 3;
    uint32_t destBase = g_gpuRegisters[REG_RB_COPY_DEST_BASE] & 0x1FFFFFFF;
    uint32_t dp = g_gpuRegisters[REG_RB_COPY_DEST_PITCH];
    uint32_t destPitch = dp & 0x3FFF, destHeight = (dp >> 16) & 0x3FFF;
    uint32_t di = g_gpuRegisters[REG_RB_COPY_DEST_INFO];
    uint32_t destEndian = di & 7;
    uint32_t destFormat = (di >> 7) & 0x3F;
    bool swapRB = (di >> 24) & 1;

    uint32_t colorBase = g_gpuRegisters[REG_RB_COLOR_INFO] & 0xFFF;
    uint32_t pitch = g_gpuRegisters[REG_RB_SURFACE_INFO] & 0x3FFF;
    uint32_t extW, extH;
    GetScissorExtent(extW, extH);
    RenderTarget& rt = GetRenderTarget(colorBase, pitch, extW, extH, (g_gpuRegisters[REG_RB_COLOR_INFO] >> 16) & 0xF);
    BindFramebuffer(rt.fbo);
    glDisable(GL_SCISSOR_TEST);

    static std::unordered_set<uint64_t> s_resolveSeen;
    uint64_t rkey = ((uint64_t)destBase << 20) ^ ((uint64_t)destPitch << 40) ^ ((uint64_t)destFormat << 8) ^ colorBase ^ ((uint64_t)clearColor << 60) ^ ((uint64_t)srcSel << 56);
    if (s_resolveSeen.size() < 64 && s_resolveSeen.insert(rkey).second) {
        printf("[glr] resolve: src=%u cmd=%u clearC=%d clearD=%d dest=0x%08X pitch=%u h=%u fmt=%u endian=%u swapRB=%d colorBase=%u surfPitch=%u (RT %ux%u)\n",
               srcSel, command, clearColor, clearDepth, destBase, destPitch, destHeight, destFormat, destEndian, swapRB, colorBase, pitch, rt.w, rt.h);
        fflush(stdout);
    }

    if (srcSel == 4 && command != 3 && destBase != 0 && destPitch > 0 && destHeight > 0) {
        // Depth resolve: Xenos srcSel=4 reads the depth buffer and writes it as colour data.
        // Used by the shadow-mapping pass: the depth buffer is resolved to a float surface
        // which is later sampled as a shadow map.
        // We implement this by rendering a full-screen quad that samples our depth texture
        // and writes the raw depth value as RGBA32F colour — no CPU readback needed.
        uint32_t w = std::min(destPitch, rt.w), h = std::min(destHeight, rt.h);
        Surface& sf = s_surfaces[destBase];
        if (sf.tex == 0) glGenTextures(1, &sf.tex);
        glBindTexture(GL_TEXTURE_2D, sf.tex);
        if (sf.w != w || sf.h != h) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        // Render the depth values into the output colour texture
        GLuint prevFbo = s_currentFbo;
        static GLuint s_depthResolveFbo2 = 0;
        if (!s_depthResolveFbo2) glGenFramebuffers(1, &s_depthResolveFbo2);
        glBindFramebuffer(GL_FRAMEBUFFER, s_depthResolveFbo2);
        s_currentFbo = s_depthResolveFbo2;
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sf.tex, 0);
        glViewport(0, 0, w, h);
        glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glColorMask(1,1,1,1);
        glUseProgram(s_depthResolveProg);
        glBindVertexArray(s_vao);
        // Bind the source render target's depth texture to unit 0
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, rt.depth);
        glDrawArrays(GL_TRIANGLES, 0, 3); // fullscreen triangle
        glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
        s_currentFbo = prevFbo;
        s_currentProgId = 0;
        InvalidateRenderState();

        uint32_t depthFmt = (g_gpuRegisters[REG_RB_DEPTH_INFO] >> 16) & 1;
        sf.w = w; sf.h = h; sf.pitch = destPitch; sf.endian = destEndian; sf.phys = destBase; sf.swapRB = false;
        sf.fmt = destFormat;
        sf.isDepthResolve = true;
        sf.memoryStale = false;
        static uint32_t s_stamp = 0x5AFE0000;
        uint32_t stamp[4] = { ++s_stamp, destBase, w, h };
        uint8_t* dst = GpuPhysPtr(destBase);
        if (dst) {
            memcpy(dst, stamp, sizeof(stamp));
            sf.marker.assign(dst, dst + sizeof(stamp));
        }
    } else if (srcSel <= 3 && command != 3 && destBase != 0 && destPitch > 0 && destHeight > 0 && destFormat == 6) {
        // A resolve smaller than its destination is one tile of a predicated-tiling frame: place it inside the full surface.
        bool partial = rt.w < destPitch || rt.h < destHeight;
        uint32_t surfBase = destBase, dx = 0, dy = 0;
        bool tiled = false;
        if (destPitch % 32 == 0) tiled = LocateTile(destBase, destPitch, destHeight, surfBase, dx, dy, partial);
        if (tiled) partial = true;
        if (partial) { static int n = 0; if (n++ < 60) { printf("[tile] dest=0x%08X pitch=%u h=%u rt=%ux%u -> root=0x%08X dx=%u dy=%u\n", destBase, destPitch, destHeight, rt.w, rt.h, surfBase, dx, dy); fflush(stdout); } }
        uint32_t texW = partial ? destPitch : std::min(destPitch, rt.w);
        uint32_t texH = partial ? destHeight : std::min(destHeight, rt.h);
        uint32_t w = std::min(rt.w > dx ? rt.w - dx : 0u, texW > dx ? texW - dx : 0u), h = std::min(rt.h > dy ? rt.h - dy : 0u, texH > dy ? texH - dy : 0u);
        Surface& sf = s_surfaces[surfBase];
        if (sf.tex == 0) glGenTextures(1, &sf.tex);
        glBindTexture(GL_TEXTURE_2D, sf.tex);
        if (sf.w != texW || sf.h != texH) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, texW, texH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
 if (w > 0 && h > 0) glCopyTexSubImage2D(GL_TEXTURE_2D, 0, dx, dy, dx, dy, w, h);
        sf.w = texW; sf.h = texH; sf.pitch = destPitch; sf.endian = destEndian; sf.phys = surfBase; sf.swapRB = swapRB;
        sf.memoryStale = true;
        if (s_eagerResolve) {
            WriteSurfaceToMemory(sf);
        } else if (dx == 0 && dy == 0) {
            // Marker written to guest memory so GetTexture() can later verify this surface
            // is still fresh without a CPU<->GPU readback.
            // We use the same stamp approach as the 16/32-bit float path to avoid the
            // glReadPixels pipeline stall (~3-4 ms per resolve on this machine).
            static uint32_t s_stamp = 0xBEEF0000;
            uint32_t stamp[4] = { ++s_stamp, destBase, texW, texH };
            uint8_t* dst = GpuPhysPtr(destBase);
            if (dst) {
                memcpy(dst, stamp, sizeof(stamp));
                sf.marker.assign(dst, dst + sizeof(stamp));
            }
        }
        if (s_dumpEvery > 0 && getenv("POP_DUMP_RT") && destPitch == 1280) {
            std::vector<uint32_t> px((size_t)rt.w * rt.h);
            glBindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
        s_currentFbo = rt.fbo;
            glReadPixels(0, 0, rt.w, rt.h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            s_lastResolveRgba.resize(px.size() * 4);
            memcpy(s_lastResolveRgba.data(), px.data(), s_lastResolveRgba.size());
            for (size_t i = 3; i < s_lastResolveRgba.size(); i += 4) s_lastResolveRgba[i] = 255;
            s_lastResolveW = rt.w; s_lastResolveH = rt.h;
        }
 glBindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
    } else if (srcSel <= 3 && command != 3 && destBase != 0 && destPitch > 0 && destHeight > 0 &&
               (destFormat == 24 || destFormat == 25 || destFormat == 26 || destFormat == 31 || destFormat == 32 || destFormat == 36 || destFormat == 37)) {
        // 16/32-bit float or 16-bit destinations: kept purely on the GPU; guest memory only receives a stamp.
        uint32_t w = std::min(destPitch, rt.w), h = std::min(destHeight, rt.h);
        Surface& sf = s_surfaces[destBase];
        if (sf.tex == 0) glGenTextures(1, &sf.tex);
        glBindTexture(GL_TEXTURE_2D, sf.tex);
        if (sf.w != w || sf.h != h || sf.fmt != destFormat) {
            glTexImage2D(GL_TEXTURE_2D, 0, rt.internalFmt, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);
        sf.w = w; sf.h = h; sf.pitch = destPitch; sf.endian = destEndian; sf.phys = destBase;
        sf.swapRB = swapRB; sf.lastSwapRB = !sf.swapRB;
        sf.fmt = destFormat; sf.memoryStale = false;
        static uint32_t s_stamp = 0x5AFE0000;
        uint32_t stamp[4] = { ++s_stamp, destBase, w, h };
        uint8_t* dst = GpuPhysPtr(destBase);
        memcpy(dst, stamp, sizeof(stamp));
        sf.marker.assign(dst, dst + sizeof(stamp));
        glBindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
        s_currentFbo = rt.fbo;
    } else if (srcSel <= 3 && destBase != 0 && command != 3) {
        static std::unordered_set<uint32_t> w;
        if (w.insert(destFormat).second) printf("[glr] resolve to unsupported dest format %u\n", destFormat);
    }

    if (clearColor) {
        uint32_t c = g_gpuRegisters[REG_RB_COLOR_CLEAR];
        glColorMask(1, 1, 1, 1);
        uint32_t clo = g_gpuRegisters[REG_RB_COLOR_CLEAR + 1];
        uint32_t cfmt = (g_gpuRegisters[REG_RB_COLOR_INFO] >> 16) & 0xF;
        auto half = [](uint32_t h) { uint32_t sg = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023; float v = e == 0 ? m * (1.0f / 16777216.0f) : e == 31 ? 65504.0f : std::ldexp(1.0f + m / 1024.0f, (int)e - 15); return sg ? -v : v; };
        if (cfmt == 7) { glClearColor(half(c & 0xFFFF), half(c >> 16), half(clo & 0xFFFF), half(clo >> 16)); }
        else if (cfmt == 6) { glClearColor(half(c & 0xFFFF), half(c >> 16), 0.f, 1.f); }
        else
    glClearColor((c & 255) / 255.f, ((c >> 8) & 255) / 255.f, ((c >> 16) & 255) / 255.f, (c >> 24) / 255.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    if (clearDepth) {
        uint32_t d = g_gpuRegisters[REG_RB_DEPTH_CLEAR];
        glDepthMask(GL_TRUE);
        glClearDepth((d >> 8) / 16777215.0);
        glClearStencil(d & 255);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }
    memset(s_bound2DTextures, 0, sizeof(s_bound2DTextures));
    memset(s_boundBufTextures, 0, sizeof(s_boundBufTextures));
    memset(s_slotCache, 0, sizeof(s_slotCache));
    s_currentProgId = 0;
    InvalidateRenderState();
}

void GlrPresent(const uint32_t fetch[6], uint32_t fbPhys, uint32_t w, uint32_t h)
{
    if (!s_ready) return;
    {
        // Host presentation is limited by the display (compositor / hybrid-GPU copy), so a guest running faster than ~70 fps only
        // stalls the GPU thread on back-buffer availability. Drop presents that would arrive faster than that.
        static auto s_lastPresent = std::chrono::steady_clock::time_point{};
        auto now = std::chrono::steady_clock::now();
        if (s_dumpEvery <= 0 && now - s_lastPresent < std::chrono::microseconds(14000)) return; // frame dumps keep every frame
        s_lastPresent = now;
    }
    prof::Scope profPresent(prof::Present);
    TexDesc t;
    t.phys = fbPhys;
    t.w = w; t.h = h;
    t.fmt = 6; t.endian = 2; t.tiled = true; t.pitchPx = AlignUp(w, 32);
    if (fetch && (fetch[0] & 3) == 2) {
        t.phys = (fetch[1] >> 12) << 12;
        t.fmt = fetch[1] & 0x3F;
        t.endian = (fetch[1] >> 6) & 3;
        t.tiled = (fetch[0] >> 31) & 1;
        t.pitchPx = ((fetch[0] >> 22) & 0x1FF) << 5;
        t.w = (fetch[2] & 0x1FFF) + 1;
        t.h = ((fetch[2] >> 13) & 0x1FFF) + 1;
    }
    t.swizzle = (fetch && (fetch[0] & 3) == 2) ? ((fetch[3] >> 1) & 0xFFF) : 0x688;
    std::vector<uint32_t> px;
    static int s_presentLog = 0;
    if (s_presentLog++ < 3) {
        printf("[glr] present: phys=0x%08X %ux%u fmt=%u endian=%u tiled=%d pitch=%u swizzle=0x%03X\n", t.phys, t.w, t.h, t.fmt, t.endian, t.tiled, t.pitchPx, t.swizzle);
        fflush(stdout);
    }
    GLuint presentTex = 0;
    Surface* sf = FindValidSurface(t.phys);
    bool fromSurface = sf && sf->fmt == 6 && t.fmt == 6 && t.tiled && t.w == sf->w && t.h == sf->h && t.endian == sf->endian;
    if (!fromSurface) {
        if (sf && sf->memoryStale && sf->fmt == 6) WriteSurfaceToMemory(*sf);
        if (!DecodeTexture(t, px)) return;
    }

    BindFramebuffer(0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(1, 1, 1, 1);
    SetActiveTexUnit(0);
    if (fromSurface) {
        presentTex = sf->tex;
        glBindTexture(GL_TEXTURE_2D, presentTex);
        SetTexSwizzle(t.swizzle, sf->swapRB);
    } else {
        presentTex = s_presentTex;
        glBindTexture(GL_TEXTURE_2D, presentTex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        SetTexSwizzle(0x688, false);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(s_window, &dw, &dh);
    glViewport(0, 0, dw, dh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(s_presentProg);
    s_currentProgId = s_presentProg;
    glBindVertexArray(s_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    { prof::Scope ps(prof::Swap); SDL_GL_SwapWindow(s_window); }
    s_bound2DTextures[0] = presentTex;
    s_curActiveTexUnit = 0;

    s_frameCount++;
    if ((s_frameCount % 30) == 0) prof::Report(s_frameCount);
    if (s_dumpEvery > 0 && s_frameCount >= s_dumpFrom && (s_frameCount % s_dumpEvery) == 0 && !s_lastResolveRgba.empty()) {
        char name[96];
        snprintf(name, sizeof(name), "frame_dump/preresolve_f%05d.png", s_frameCount);
        WritePng(name, s_lastResolveRgba.data(), s_lastResolveW, s_lastResolveH);
    }
    if (s_dumpEvery > 0 && s_frameCount >= s_dumpFrom && (s_frameCount % s_dumpEvery) == 0) {
        if (fromSurface) {
            px.resize((size_t)t.w * t.h);
            glBindTexture(GL_TEXTURE_2D, presentTex);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data()); // swizzle is not applied by glGetTexImage
            if (sf->swapRB) for (auto& v : px) v = (v & 0xFF00FF00u) | ((v & 0xFF) << 16) | ((v >> 16) & 0xFF);
            // apply the fetch swizzle on the CPU for the dump
            if ((t.swizzle & 0xFFF) != 0x688) {
                for (auto& v : px) {
                    uint32_t c[6] = { v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24, 0, 255 };
                    uint32_t r = 0;
                    for (int i = 0; i < 4; i++) { uint32_t sel = (t.swizzle >> (3 * i)) & 7; r |= (sel < 6 ? c[sel] : 0) << (8 * i); }
                    v = r;
                }
            }
        }
        std::vector<uint8_t> rgba(px.size() * 4);
        memcpy(rgba.data(), px.data(), rgba.size());
        for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
        char name[64];
        snprintf(name, sizeof(name), "frame_dump/frame_%05d.png", s_frameCount);
        WritePng(name, rgba.data(), t.w, t.h);
        printf("[dump] %s t=%u\n", name, (unsigned)SDL_GetTicks()); fflush(stdout);
    }
}
