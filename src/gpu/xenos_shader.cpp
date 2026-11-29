#include "xenos_shader.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <set>
#include <map>

namespace {

enum CfOp { CF_NOP = 0, CF_EXEC = 1, CF_EXEC_END = 2, CF_COND_EXEC = 3, CF_COND_EXEC_END = 4,
            CF_COND_EXEC_PRED = 5, CF_COND_EXEC_PRED_END = 6, CF_LOOP_START = 7, CF_LOOP_END = 8,
            CF_COND_CALL = 9, CF_RETURN = 10, CF_COND_JMP = 11, CF_ALLOC = 12,
            CF_COND_EXEC_PRED_CLEAN = 13, CF_COND_EXEC_PRED_CLEAN_END = 14, CF_MARK_VS_FETCH_DONE = 15 };

enum VecOp { V_ADD = 0, V_MUL, V_MAX, V_MIN, V_SEQ, V_SGT, V_SGE, V_SNE, V_FRC, V_TRUNC, V_FLOOR, V_MAD,
             V_CNDEQ, V_CNDGE, V_CNDGT, V_DP4, V_DP3, V_DP2ADD, V_CUBE, V_MAX4, V_SETPEQ_PUSH,
             V_SETPNE_PUSH, V_SETPGT_PUSH, V_SETPGE_PUSH, V_KILLEQ, V_KILLGT, V_KILLGE, V_KILLNE,
             V_DST, V_MAXA };

enum ScOp { S_ADDS = 0, S_ADDS_PREV, S_MULS, S_MULS_PREV, S_MULS_PREV2, S_MAXS, S_MINS, S_SEQS, S_SGTS,
            S_SGES, S_SNES, S_FRCS, S_TRUNCS, S_FLOORS, S_EXP, S_LOGC, S_LOG, S_RCPC, S_RCPF, S_RCP,
            S_RSQC, S_RSQF, S_RSQ, S_MAXAS, S_MAXASF, S_SUBS, S_SUBS_PREV, S_SETP_EQ, S_SETP_NE,
            S_SETP_GT, S_SETP_GE, S_SETP_INV, S_SETP_POP, S_SETP_CLR, S_SETP_RSTR, S_KILLS_EQ,
            S_KILLS_GT, S_KILLS_GE, S_KILLS_NE, S_KILLS_ONE, S_SQRT, S_MULSC0 = 42, S_MULSC1, S_ADDSC0,
            S_ADDSC1, S_SUBSC0, S_SUBSC1, S_SIN, S_COS, S_RETAIN_PREV };

static inline uint32_t Bits(uint32_t v, uint32_t lo, uint32_t n) { return (v >> lo) & ((1u << n) - 1u); }

static const char kSw[] = "xyzw";

struct Cf {
    uint32_t op;
    uint32_t w0, w1;
};

class Translator {
public:
    Translator(const uint32_t* uc, uint32_t n, bool ps, uint32_t psMask, XenosTranslatedShader& o)
        : uc_(uc), n_(n), ps_(ps), psMask_(psMask), res_(o) {}

    bool Run();

private:
    const uint32_t* uc_;
    uint32_t n_;
    bool ps_;
    uint32_t psMask_;
    XenosTranslatedShader& res_;

    std::string body_;
    int ind_ = 1;
    std::set<uint32_t> vslots_;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vinfo_; // slot -> (stride, tail)
    std::map<uint32_t, uint32_t> tslots_; // const idx -> dim
    uint32_t interpMask_ = 0;
    bool usesA0_ = false, writesDepth_ = false, usesKill_ = false, usesPointSize_ = false;
    uint32_t lastVfetchStride_ = 0;
    std::string fail_;

    void Line(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void Fail(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    void EmitExec(const Cf& cf, uint32_t addr, uint32_t count, uint32_t seq);
    void EmitAlu(const uint32_t* d);
    void EmitVfetch(const uint32_t* d);
    void EmitTfetch(const uint32_t* d);

    std::string Operand(const uint32_t* d, int which, uint32_t vecMaskForOp);
    std::string DestRef(bool exp, uint32_t dest, bool rel, bool& ok);
    std::string SwizzleDst(uint32_t swz, const char* src /*vec4 expr*/, uint32_t& writeMask);
};

void Translator::Line(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    body_.append((size_t)(ind_ < 0 ? 0 : ind_ > 64 ? 64 : ind_) * 2, ' '); // unbalanced control flow in a bad shader must not blow up the string
    body_ += buf;
    body_ += '\n';
}

void Translator::Fail(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (fail_.empty()) fail_ = buf;
}

static std::string Fmt(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static std::string Fmt(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}

// Returns a GLSL expression (vec4, full swizzle applied) for ALU source operand.
// which: 1,2,3 = vector sources; 4 = scalar_0 (src3 comp3); 5 = scalar_1 (src3 comp0);
//        6 = scalar const operand 0 (src3 as constant); 7 = scalar const operand 1.
// Scalar operands return a scalar expression.
std::string Translator::Operand(const uint32_t* d, int which, uint32_t) {
    uint32_t w1 = d[1], w2 = d[2];
    uint32_t src1_reg = Bits(w2, 16, 8), src2_reg = Bits(w2, 8, 8), src3_reg = Bits(w2, 0, 8);
    uint32_t src1_sel = Bits(w2, 31, 1), src2_sel = Bits(w2, 30, 1), src3_sel = Bits(w2, 29, 1);
    uint32_t src1_swiz = Bits(w1, 16, 8), src2_swiz = Bits(w1, 8, 8), src3_swiz = Bits(w1, 0, 8);
    uint32_t neg1 = Bits(w1, 26, 1), neg2 = Bits(w1, 25, 1), neg3 = Bits(w1, 24, 1);
    uint32_t constAddrReg = Bits(w1, 29, 1);
    uint32_t const1Rel = Bits(w1, 30, 1), const0Rel = Bits(w1, 31, 1);
    uint32_t absConst = Bits(d[0], 7, 1);
    uint32_t scalarOpc = Bits(d[0], 26, 6);

    uint32_t reg = 0, swz = 0;
    bool select = true, neg = false, abs_ = false;
    bool rel = false;
    switch (which) {
    case 1: reg = src1_reg; swz = src1_swiz; select = src1_sel; neg = neg1; break;
    case 2: reg = src2_reg; swz = src2_swiz; select = src2_sel; neg = neg2; break;
    case 3: case 4: case 5: reg = src3_reg; swz = src3_swiz; select = src3_sel; neg = neg3; break;
    case 6: reg = src3_reg; swz = src3_swiz; select = false; neg = neg3; abs_ = absConst; break;
    case 7:
        reg = (scalarOpc & 1) | (src3_sel << 1) | (src3_swiz & 0x3C);
        swz = src3_swiz; select = true; neg = neg3; abs_ = absConst; break;
    }

    // Which constant-addressing flag applies to this operand (mirrors AluInstruction::src_const_is_addressed)
    if (!select && which <= 5) {
        if (which == 1) rel = const0Rel;
        else if (which == 2) rel = src1_sel ? const0Rel : const1Rel;
        else rel = (src1_sel && src2_sel) ? const0Rel : const1Rel;
        abs_ = absConst;
    } else if (!select && which == 6) {
        rel = const0Rel; // constant operand 0 of a scalar op
    } else if (select && which == 7) {
        // reg refers to a temp: for scalar-const ops, operand 1 is a *constant* indexed by reg? In the
        // hardware the second operand is a temp register (reg = low bit of opcode | sel<<1 | swz bits).
    }
    if (select && which <= 5) {
        abs_ = (reg & 0x80) != 0;
        if (reg & 0x40) Fail("relative temp register source unsupported");
        reg &= 0x3F;
    }

    std::string base;
    if (select) {
        base = Fmt("r[%u]", reg);
    } else {
        uint32_t cbase = ps_ ? 256 : 0;
        if (rel) {
            usesA0_ = true;
            base = Fmt("xe_c[%u + %s]", cbase + reg, constAddrReg ? "a0" : "aL");
        } else {
            base = Fmt("xe_c[%u]", cbase + reg);
        }
    }

    std::string s;
    if (which >= 4) {
        uint32_t comp;
        if (which == 4 || which == 6) comp = ((swz >> 6) + 3) & 3;
        else comp = swz & 3;
        s = base + "." + kSw[comp];
        if (abs_) s = "abs(" + s + ")";
        if (neg) s = "-" + s;
        return "(" + s + ")";
    }
    s = base + ".";
    for (int i = 0; i < 4; i++) s += kSw[((swz >> (i * 2)) + i) & 3];
    if (abs_) s = "abs(" + s + ")";
    if (neg) s = "-" + s;
    return "(" + s + ")";
}

std::string Translator::DestRef(bool exp, uint32_t dest, bool rel, bool& ok) {
    ok = true;
    if (!exp) {
        if (rel) { usesA0_ = true; return Fmt("r[%u + a0]", dest); }
        return Fmt("r[%u]", dest);
    }
    if (ps_) {
        if (dest <= 3) return Fmt("oC%u", dest);
        if (dest == 61) { writesDepth_ = true; return "xe_depth"; }
    } else {
        if (dest == 62) return "oPos";
        if (dest == 63) { usesPointSize_ = true; return "oPoint"; }
        if (dest < 16) { interpMask_ |= 1u << dest; return Fmt("xe_i%u", dest); }
    }
    ok = false; // memexport etc.
    return "";
}

void Translator::EmitAlu(const uint32_t* d) {
    uint32_t w0 = d[0], w1 = d[1], w2 = d[2];
    uint32_t vdest = Bits(w0, 0, 6), vrel = Bits(w0, 6, 1);
    uint32_t sdest = Bits(w0, 8, 6), srel = Bits(w0, 14, 1);
    bool exp = Bits(w0, 15, 1);
    uint32_t vmask = Bits(w0, 16, 4), smask = Bits(w0, 20, 4);
    bool vclamp = Bits(w0, 24, 1), sclamp = Bits(w0, 25, 1);
    uint32_t sop = Bits(w0, 26, 6);
    uint32_t vop = Bits(w2, 24, 5);
    bool pred = Bits(w1, 28, 1);
    bool predCond = Bits(w1, 27, 1);

    int saveInd = ind_;
    if (pred) {
        Line("if (%sp0) {", predCond ? "" : "!");
        ind_++;
    }

    auto A = [&](int w) { return Operand(d, w, 0); };

    // ---- kill ops
    if (vop >= V_KILLEQ && vop <= V_KILLNE) {
        if (!ps_) Fail("kill in vertex shader");
        usesKill_ = true;
        const char* fn = vop == V_KILLEQ ? "equal" : vop == V_KILLGT ? "greaterThan" :
                         vop == V_KILLGE ? "greaterThanEqual" : "notEqual";
        Line("if (any(%s(%s, %s))) discard;", fn, A(1).c_str(), A(2).c_str());
    }

    bool dok;
    std::string vdst = DestRef(exp, vdest, vrel, dok);
    bool vdestOk = dok;

    uint32_t vWrite = vmask;
    if (exp) vWrite &= ~smask;

    // ---- predicate-setting vector ops
    if (vop >= V_SETPEQ_PUSH && vop <= V_SETPGE_PUSH) {
        const char* cmp = vop == V_SETPEQ_PUSH ? "==" : vop == V_SETPNE_PUSH ? "!=" :
                          vop == V_SETPGT_PUSH ? ">" : ">=";
        Line("p0 = (%s.w == 0.0 && %s.w %s 0.0);", A(1).c_str(), A(2).c_str(), cmp);
    } else if (vop == V_MAXA) {
        usesA0_ = true;
        Line("a0 = int(clamp(floor(%s.w + 0.5), -256.0, 255.0));", A(1).c_str());
    }

    if (vWrite != 0 && vdestOk) {
        std::string e;
        switch (vop) {
        case V_ADD: e = A(1) + " + " + A(2); break;
        case V_MUL: e = "xe_mul(" + A(1) + ", " + A(2) + ")"; break;
        case V_MAX: case V_MAXA: e = "max(" + A(1) + ", " + A(2) + ")"; break;
        case V_MIN: e = "min(" + A(1) + ", " + A(2) + ")"; break;
        case V_SEQ: e = "vec4(equal(" + A(1) + ", " + A(2) + "))"; break;
        case V_SGT: e = "vec4(greaterThan(" + A(1) + ", " + A(2) + "))"; break;
        case V_SGE: e = "vec4(greaterThanEqual(" + A(1) + ", " + A(2) + "))"; break;
        case V_SNE: e = "vec4(notEqual(" + A(1) + ", " + A(2) + "))"; break;
        case V_FRC: e = "fract(" + A(1) + ")"; break;
        case V_TRUNC: e = "trunc(" + A(1) + ")"; break;
        case V_FLOOR: e = "floor(" + A(1) + ")"; break;
        case V_MAD: e = "xe_mul(" + A(1) + ", " + A(2) + ") + " + A(3); break;
        case V_CNDEQ: e = "mix(" + A(3) + ", " + A(2) + ", equal(" + A(1) + ", vec4(0.0)))"; break;
        case V_CNDGE: e = "mix(" + A(3) + ", " + A(2) + ", greaterThanEqual(" + A(1) + ", vec4(0.0)))"; break;
        case V_CNDGT: e = "mix(" + A(3) + ", " + A(2) + ", greaterThan(" + A(1) + ", vec4(0.0)))"; break;
        case V_DP4: e = "vec4(dot(" + A(1) + ", " + A(2) + "))"; break;
        case V_DP3: e = "vec4(dot(" + A(1) + ".xyz, " + A(2) + ".xyz))"; break;
        case V_DP2ADD: e = "vec4(dot(" + A(1) + ".xy, " + A(2) + ".xy) + " + A(3) + ".x)"; break;
        case V_MAX4: { std::string a = A(1);
            e = "vec4(max(max(" + a + ".x, " + a + ".y), max(" + a + ".z, " + a + ".w)))"; break; }
        case V_SETPEQ_PUSH: case V_SETPNE_PUSH: case V_SETPGT_PUSH: case V_SETPGE_PUSH:
            e = "vec4(p0 ? 0.0 : (" + A(1) + ".x + 1.0))"; break;
        case V_KILLEQ: e = "vec4(equal(" + A(1) + ", " + A(2) + "))"; break;
        case V_KILLGT: e = "vec4(greaterThan(" + A(1) + ", " + A(2) + "))"; break;
        case V_KILLGE: e = "vec4(greaterThanEqual(" + A(1) + ", " + A(2) + "))"; break;
        case V_KILLNE: e = "vec4(notEqual(" + A(1) + ", " + A(2) + "))"; break;
        case V_DST: { std::string a = A(1), b = A(2);
            e = "vec4(1.0, " + a + ".y * " + b + ".y, " + a + ".z, " + b + ".w)"; break; }
        case V_CUBE: Fail("vector op cube unsupported"); e = "vec4(0.0)"; break;
        default: Fail("unknown vector op %u", vop); e = "vec4(0.0)"; break;
        }
        if (vclamp) e = "clamp(" + e + ", 0.0, 1.0)";
        std::string mask;
        for (int i = 0; i < 4; i++) if (vWrite & (1u << i)) mask += kSw[i];
        Line("%s.%s = (%s).%s;", vdst.c_str(), mask.c_str(), e.c_str(), mask.c_str());
    }

    // ---- scalar op
    if (sop != S_RETAIN_PREV) {
        auto S0 = [&]() { return Operand(d, 4, 0); };
        auto S1 = [&]() { return Operand(d, 5, 0); };
        auto C0 = [&]() { return Operand(d, 6, 0); };
        auto C1 = [&]() { return Operand(d, 7, 0); };
        std::string e;
        std::string pset;
        switch (sop) {
        case S_ADDS: e = S0() + " + " + S1(); break;
        case S_ADDS_PREV: e = S0() + " + ps"; break;
        case S_MULS: e = "xe_mul(" + S0() + ", " + S1() + ")"; break;
        case S_MULS_PREV: case S_MULS_PREV2: e = S0() + " * ps"; break;
        case S_MAXS: case S_MAXAS: case S_MAXASF: e = "max(" + S0() + ", " + S1() + ")"; break;
        case S_MINS: e = "min(" + S0() + ", " + S1() + ")"; break;
        case S_SEQS: e = "float(" + S0() + " == 0.0)"; break;
        case S_SGTS: e = "float(" + S0() + " > 0.0)"; break;
        case S_SGES: e = "float(" + S0() + " >= 0.0)"; break;
        case S_SNES: e = "float(" + S0() + " != 0.0)"; break;
        case S_FRCS: e = "fract(" + S0() + ")"; break;
        case S_TRUNCS: e = "trunc(" + S0() + ")"; break;
        case S_FLOORS: e = "floor(" + S0() + ")"; break;
        case S_EXP: e = "exp2(" + S0() + ")"; break;
        case S_LOGC: case S_LOG: e = "xe_log2c(" + S0() + ")"; break;
        case S_RCPC: case S_RCPF: case S_RCP: e = "xe_rcp(" + S0() + ")"; break;
        case S_RSQC: case S_RSQF: case S_RSQ: e = "xe_rsq(" + S0() + ")"; break;
        case S_SUBS: e = S0() + " - " + S1(); break;
        case S_SUBS_PREV: e = S0() + " - ps"; break;
        case S_SETP_EQ: pset = S0() + " == 0.0"; e = "p0 ? 0.0 : 1.0"; break;
        case S_SETP_NE: pset = S0() + " != 0.0"; e = "p0 ? 0.0 : 1.0"; break;
        case S_SETP_GT: pset = S0() + " > 0.0"; e = "p0 ? 0.0 : 1.0"; break;
        case S_SETP_GE: pset = S0() + " >= 0.0"; e = "p0 ? 0.0 : 1.0"; break;
        case S_SETP_INV: pset = S0() + " == 1.0"; { std::string a = S0(); e = "(" + a + " == 0.0 ? 1.0 : " + a + ")"; } break;
        case S_SETP_POP: pset = "(" + S0() + " - 1.0) <= 0.0"; e = "p0 ? 0.0 : (" + S0() + " - 1.0)"; break;
        case S_SETP_CLR: pset = "false"; e = "3.402823466e+38"; break;
        case S_SETP_RSTR: pset = S0() + " == 0.0"; e = "p0 ? 0.0 : " + S0(); break;
        case S_KILLS_EQ: e = "float(" + S0() + " == 0.0)"; break;
        case S_KILLS_GT: e = "float(" + S0() + " > 0.0)"; break;
        case S_KILLS_GE: e = "float(" + S0() + " >= 0.0)"; break;
        case S_KILLS_NE: e = "float(" + S0() + " != 0.0)"; break;
        case S_KILLS_ONE: e = "float(" + S0() + " == 1.0)"; break;
        case S_SQRT: e = "sqrt(" + S0() + ")"; break;
        case S_MULSC0: case S_MULSC1: e = C0() + " * " + C1(); break;
        case S_ADDSC0: case S_ADDSC1: e = C0() + " + " + C1(); break;
        case S_SUBSC0: case S_SUBSC1: e = C0() + " - " + C1(); break;
        case S_SIN: e = "sin(" + S0() + ")"; break;
        case S_COS: e = "cos(" + S0() + ")"; break;
        default: Fail("unknown scalar op %u", sop); e = "0.0"; break;
        }
        if (!pset.empty()) Line("p0 = %s;", pset.c_str());
        if (sclamp) e = "clamp(" + e + ", 0.0, 1.0)";
        Line("ps = %s;", e.c_str());
        if (sop == S_MAXAS) { usesA0_ = true; Line("a0 = int(clamp(floor(%s + 0.5), -256.0, 255.0));", S0().c_str()); }
        if (sop == S_MAXASF) { usesA0_ = true; Line("a0 = int(clamp(floor(%s), -256.0, 255.0));", S0().c_str()); }
        if (sop >= S_KILLS_EQ && sop <= S_KILLS_ONE) {
            if (!ps_) Fail("kill in vertex shader");
            usesKill_ = true;
            Line("if (ps != 0.0) discard;");
        }
    }

    uint32_t sWrite = smask;
    if (exp) sWrite &= ~vmask;
    if (sWrite != 0) {
        bool sok;
        std::string sd = DestRef(exp, sdest, srel, sok);
        if (sok) {
            std::string mask;
            for (int i = 0; i < 4; i++) if (sWrite & (1u << i)) mask += kSw[i];
            Line("%s.%s = vec4(ps).%s;", sd.c_str(), mask.c_str(), mask.c_str());
        }
    }

    if (exp && vdestOk) {
        uint32_t zeroMask = srel ? (0xFu & ~(vmask | smask)) : 0;
        uint32_t oneMask = vmask & smask;
        for (int i = 0; i < 4; i++) {
            if (zeroMask & (1u << i)) Line("%s.%c = 0.0;", vdst.c_str(), kSw[i]);
            else if (oneMask & (1u << i)) Line("%s.%c = 1.0;", vdst.c_str(), kSw[i]);
        }
    }

    ind_ = saveInd;
    if (pred) Line("}");
}

// dst swizzle (12 bits, 3 per component): 0-3 = src comp, 4 = 0.0, 5 = 1.0, 7 = leave unchanged
void EmitDstWrite(std::string& body, int ind, const std::string& dstReg, uint32_t swz, const std::string& src) {
    for (int i = 0; i < 4; i++) {
        uint32_t s = (swz >> (i * 3)) & 7;
        std::string rhs;
        if (s <= 3) rhs = Fmt("%s.%c", src.c_str(), kSw[s]);
        else if (s == 4) rhs = "0.0";
        else if (s == 5) rhs = "1.0";
        else continue; // 6/7: masked
        body.append(ind * 2, ' ');
        body += Fmt("%s.%c = %s;\n", dstReg.c_str(), kSw[i], rhs.c_str());
    }
}

void Translator::EmitVfetch(const uint32_t* d) {
    if (ps_) { Fail("vertex fetch in pixel shader"); return; }
    uint32_t w0 = d[0], w1 = d[1], w2 = d[2];
    uint32_t srcReg = Bits(w0, 5, 6), dstReg = Bits(w0, 12, 6);
    uint32_t constIdx = Bits(w0, 20, 5), constSel = Bits(w0, 25, 2);
    uint32_t slot = constIdx * 3 + constSel;
    uint32_t dstSwz = Bits(w1, 0, 12);
    bool isSigned = Bits(w1, 12, 1);
    bool isNorm = Bits(w1, 13, 1) == 0;
    bool rounded = Bits(w1, 15, 1);
    uint32_t fmt = Bits(w1, 16, 6);
    bool mini = Bits(w1, 30, 1);
    bool pred = Bits(w1, 31, 1);
    uint32_t stride = Bits(w2, 0, 8);
    int32_t offset = (int32_t)(Bits(w2, 8, 23) << 9) >> 9;
    bool predCond = Bits(w2, 31, 1);
    if (!mini) lastVfetchStride_ = stride; else stride = lastVfetchStride_;
    vslots_.insert(slot);
    {
        uint32_t comps = 4;
        switch (fmt) { case 36: case 6: case 7: case 25: case 31: comps = 1; break; case 37: case 26: case 32: comps = 2; break; case 57: comps = 3; break; default: comps = 4; break; }
        auto& vi = vinfo_[slot];
        vi.first = std::max(vi.first, stride);
        vi.second = std::max(vi.second, (uint32_t)std::max(0, offset) + comps);
    }

    int saveInd = ind_;
    if (pred) { Line("if (%sp0) {", predCond ? "" : "!"); ind_++; }

    Line("{");
    ind_++;
    Line("int xe_idx = int(floor(r[%u].x%s));", srcReg, rounded ? " + 0.5" : "");
    Line("int xe_a = xe_idx * %u + (%d);", stride, offset);
    std::string vb = Fmt("xe_vb%u", slot);
    Line("vec4 xe_v = vec4(0.0, 0.0, 0.0, 1.0);");
    auto W = [&](int k) { return Fmt("texelFetch(%s, xe_a + %d).r", vb.c_str(), k); };
    switch (fmt) {
    case 36: // 32_FLOAT
        Line("xe_v.x = uintBitsToFloat(%s);", W(0).c_str()); break;
    case 37: // 32_32_FLOAT
        Line("xe_v.xy = vec2(uintBitsToFloat(%s), uintBitsToFloat(%s));", W(0).c_str(), W(1).c_str()); break;
    case 38: // 32_32_32_32_FLOAT
        Line("xe_v = vec4(uintBitsToFloat(%s), uintBitsToFloat(%s), uintBitsToFloat(%s), uintBitsToFloat(%s));",
             W(0).c_str(), W(1).c_str(), W(2).c_str(), W(3).c_str()); break;
    case 57: // 32_32_32_FLOAT
        Line("xe_v.xyz = vec3(uintBitsToFloat(%s), uintBitsToFloat(%s), uintBitsToFloat(%s));",
             W(0).c_str(), W(1).c_str(), W(2).c_str()); break;
    case 6: { // 8_8_8_8
        Line("uint xe_w = %s;", W(0).c_str());
        if (isSigned) {
            Line("xe_v = vec4(float(int(xe_w << 24u) >> 24), float(int(xe_w << 16u) >> 24), float(int(xe_w << 8u) >> 24), float(int(xe_w) >> 24));");
            if (isNorm) Line("xe_v = max(xe_v / 127.0, vec4(-1.0));");
        } else {
            Line("xe_v = vec4(float(xe_w & 255u), float((xe_w >> 8u) & 255u), float((xe_w >> 16u) & 255u), float(xe_w >> 24u));");
            if (isNorm) Line("xe_v /= 255.0;");
        }
        break; }
    case 7: { // 2_10_10_10
        Line("uint xe_w = %s;", W(0).c_str());
        if (isSigned) {
            Line("xe_v = vec4(float(int(xe_w << 22u) >> 22), float(int(xe_w << 12u) >> 22), float(int(xe_w << 2u) >> 22), float(int(xe_w) >> 30));");
            if (isNorm) Line("xe_v = max(xe_v / vec4(511.0, 511.0, 511.0, 1.0), vec4(-1.0));");
        } else {
            Line("xe_v = vec4(float(xe_w & 1023u), float((xe_w >> 10u) & 1023u), float((xe_w >> 20u) & 1023u), float(xe_w >> 30u));");
            if (isNorm) Line("xe_v /= vec4(1023.0, 1023.0, 1023.0, 3.0);");
        }
        break; }
    case 25: case 26: { // 16_16 / 16_16_16_16 (integer)
        Line("uint xe_w0 = %s;", W(0).c_str());
        if (isSigned) Line("xe_v.xy = vec2(float(int(xe_w0 << 16u) >> 16), float(int(xe_w0) >> 16));");
        else Line("xe_v.xy = vec2(float(xe_w0 & 65535u), float(xe_w0 >> 16u));");
        if (fmt == 26) {
            Line("uint xe_w1 = %s;", W(1).c_str());
            if (isSigned) Line("xe_v.zw = vec2(float(int(xe_w1 << 16u) >> 16), float(int(xe_w1) >> 16));");
            else Line("xe_v.zw = vec2(float(xe_w1 & 65535u), float(xe_w1 >> 16u));");
        }
        if (isNorm) Line("xe_v *= %s;", isSigned ? "(1.0 / 32767.0)" : "(1.0 / 65535.0)");
        if (isSigned && isNorm) Line("xe_v = max(xe_v, vec4(-1.0));");
        break; }
    case 31: // 16_16_FLOAT
        Line("xe_v.xy = unpackHalf2x16(%s);", W(0).c_str()); break;
    case 32: // 16_16_16_16_FLOAT
        Line("xe_v = vec4(unpackHalf2x16(%s), unpackHalf2x16(%s));", W(0).c_str(), W(1).c_str()); break;
    case 33: case 34: case 35: // 32 / 32_32 / 32_32_32_32 (integer)
        Fail("vertex format %u unsupported", fmt); break;
    default:
        Fail("vertex format %u unsupported (mini=%d slot=%u words %08X %08X %08X)", fmt, (int)mini, slot, w0, w1, w2); break;
    }
    // Compose destination
    EmitDstWrite(body_, ind_, Fmt("r[%u]", dstReg), dstSwz, "xe_v");
    ind_--;
    Line("}");
    ind_ = saveInd;
    if (pred) Line("}");
}

void Translator::EmitTfetch(const uint32_t* d) {
    uint32_t w0 = d[0], w1 = d[1], w2 = d[2];
    uint32_t op = Bits(w0, 0, 5);
    uint32_t srcReg = Bits(w0, 5, 6), dstReg = Bits(w0, 12, 6);
    uint32_t constIdx = Bits(w0, 20, 5);
    bool denorm = Bits(w0, 25, 1);
    uint32_t srcSwz = Bits(w0, 26, 6);
    uint32_t dstSwz = Bits(w1, 0, 12);
    bool pred = Bits(w1, 31, 1);
    uint32_t dim = Bits(w2, 14, 2);
    bool predCond = Bits(w2, 31, 1);
    if (op == 24) { // setTextureLod: remember the LOD for following vertex-shader fetches
        int sv = ind_;
        if (pred) { Line("if (%sp0) {", predCond ? "" : "!"); ind_++; }
        Line("xe_lod = r[%u].%c;", srcReg, kSw[srcSwz & 3]);
        ind_ = sv;
        if (pred) Line("}");
        return;
    }
    if (op == 25 || op == 26) return; // setTextureGradients: ignored
    if (op != 1) { Fail("texture fetch opcode %u unsupported", op); return; }
    if (dim != 1) { Fail("texture dimension %u unsupported", dim); return; }
    tslots_[constIdx] = dim;

    auto signExtend5 = [](uint32_t v) -> int32_t {
        return (v & 0x10) ? (int32_t)(v | ~0x1Fu) : (int32_t)(v & 0x1Fu);
    };
    int32_t rawOx = signExtend5(Bits(w2, 16, 5));
    int32_t rawOy = signExtend5(Bits(w2, 21, 5));
    float ox = rawOx * 0.5f;
    float oy = rawOy * 0.5f;

    int saveInd = ind_;
    if (pred) { Line("if (%sp0) {", predCond ? "" : "!"); ind_++; }
    Line("{");
    ind_++;
    Line("vec2 xe_uv = vec2(r[%u].%c, r[%u].%c);", srcReg, kSw[srcSwz & 3], srcReg, kSw[(srcSwz >> 2) & 3]);
    if (denorm) {
        if (ox != 0.0f || oy != 0.0f) Line("xe_uv += vec2(%g, %g);", ox, oy);
        Line("xe_uv /= vec2(textureSize(xe_tex%u, 0));", constIdx);
    } else if (ox != 0.0f || oy != 0.0f) {
        Line("xe_uv += vec2(%g, %g) / vec2(textureSize(xe_tex%u, 0));", ox, oy, constIdx);
    }
    if (ps_) Line("vec4 xe_t = texture(xe_tex%u, xe_uv);", constIdx);
    else Line("vec4 xe_t = textureLod(xe_tex%u, xe_uv, xe_lod);", constIdx);
    EmitDstWrite(body_, ind_, Fmt("r[%u]", dstReg), dstSwz, "xe_t");
    ind_--;
    Line("}");
    ind_ = saveInd;
    if (pred) Line("}");
}

void Translator::EmitExec(const Cf& cf, uint32_t addr, uint32_t count, uint32_t seq) {
    (void)cf;
    for (uint32_t k = 0; k < count; k++) {
        uint32_t base = (addr + k) * 3;
        if (base + 3 > n_) { Fail("exec runs past end of ucode"); return; }
        const uint32_t* ins = uc_ + base;
        bool isFetch = (seq >> (2 * k)) & 1;
        if (isFetch) {
            uint32_t fop = Bits(ins[0], 0, 5);
            if (fop == 0) EmitVfetch(ins); else EmitTfetch(ins);
        } else {
            EmitAlu(ins);
        }
    }
}

bool Translator::Run() {
    // Gather control flow instructions
    std::vector<Cf> cfs;
    uint32_t maxCfDword = n_;
    for (uint32_t i = 0; i + 3 <= n_ && i < maxCfDword; i += 3) {
        uint32_t d0 = uc_[i], d1 = uc_[i + 1], d2 = uc_[i + 2];
        Cf a{ Bits(d1, 12, 4), d0, d1 & 0xFFFF };
        Cf b{ Bits(d2, 28, 4), (d1 >> 16) | (d2 << 16), d2 >> 16 };
        for (Cf* c : { &a, &b }) {
            cfs.push_back(*c);
            if (c->op == CF_EXEC || c->op == CF_EXEC_END || c->op == CF_COND_EXEC || c->op == CF_COND_EXEC_END ||
                c->op == CF_COND_EXEC_PRED || c->op == CF_COND_EXEC_PRED_END || c->op == CF_COND_EXEC_PRED_CLEAN ||
                c->op == CF_COND_EXEC_PRED_CLEAN_END) {
                maxCfDword = std::min(maxCfDword, Bits(c->w0, 0, 12) * 3);
            }
        }
    }

    bool hasJumps = false;
    for (const Cf& cf : cfs) {
        if (cf.op == CF_COND_JMP) {
            hasJumps = true;
            break;
        }
    }

    Line("do {");
    ind_++;
    if (hasJumps) Line("int xe_skip = 0;");
    char dbg[256];
    for (size_t i = 0; i < cfs.size() && fail_.empty(); i++) {
        const Cf& cf = cfs[i];
        switch (cf.op) {
        case CF_COND_JMP: { // forward jumps only: skip the blocks between here and the target
            uint32_t target = Bits(cf.w0, 0, 13);
            bool uncond = Bits(cf.w0, 13, 1), predicated = Bits(cf.w0, 14, 1);
            uint32_t b = Bits(cf.w1, 2, 8);
            bool cond = Bits(cf.w1, 10, 1);
            if (target <= i) { Fail("backward jump unsupported"); break; }
            Line("if (xe_skip <= %u) {", (unsigned)i);
            ind_++;
            if (uncond) {
                Line("xe_skip = %u;", target);
            } else if (predicated) {
                Line("if (p0 == %s) xe_skip = %u;", cond ? "true" : "false", target);
            } else {
                Line("if (((xe_bool[%u] >> %uu) & 1u) == %uu) xe_skip = %u;", b >> 5, b & 31, cond ? 1 : 0, target);
            }
            ind_--;
            Line("}");
            break; }
        case CF_NOP: case CF_ALLOC: case CF_MARK_VS_FETCH_DONE: break;
        case CF_LOOP_START: { // loop const: count[7:0], aL start[15:8], aL step[23:16] (signed)
            uint32_t id = Bits(cf.w0, 16, 5);
            if (hasJumps) { Line("if (xe_skip <= %u) {", (unsigned)i); ind_++; }
            Line("{");
            ind_++;
            Line("int xe_aLsave%u = aL;", id);
            Line("uint xe_lc%u = xe_loop[%u];", id, id);
            Line("int xe_lstep%u = int(xe_lc%u << 8u) >> 24;", id, id);
            Line("aL = int((xe_lc%u >> 8u) & 255u);", id);
            Line("for (int xe_li%u = 0; xe_li%u < int(xe_lc%u & 255u); xe_li%u++) {", id, id, id, id);
            ind_++;
            if (hasJumps) Line("xe_skip = 0;");
            break; }
        case CF_LOOP_END: {
            uint32_t id = Bits(cf.w0, 16, 5);
            Line("aL += xe_lstep%u;", id);
            ind_--;
            Line("}");
            Line("aL = xe_aLsave%u;", id);
            ind_--;
            Line("}");
            if (hasJumps) { ind_--; Line("}"); }
            break; }
        case CF_EXEC: case CF_EXEC_END: {
            snprintf(dbg, sizeof(dbg), "// cf%u: exec%s addr=%u count=%u", (unsigned)i, cf.op == CF_EXEC_END ? "e" : "", Bits(cf.w0, 0, 12), Bits(cf.w0, 12, 3));
            Line("%s", dbg);
            if (hasJumps) { Line("if (xe_skip <= %u) {", (unsigned)i); ind_++; }
            EmitExec(cf, Bits(cf.w0, 0, 12), Bits(cf.w0, 12, 3), Bits(cf.w0, 16, 12));
            if (cf.op == CF_EXEC_END) Line("break;");
            if (hasJumps) { ind_--; Line("}"); }
            break; }
        case CF_COND_EXEC: case CF_COND_EXEC_END: {
            uint32_t b = Bits(cf.w1, 2, 8);
            bool cond = Bits(cf.w1, 10, 1);
            if (hasJumps) { Line("if (xe_skip <= %u) {", (unsigned)i); ind_++; }
            Line("if (((xe_bool[%u] >> %uu) & 1u) == %uu) {", b >> 5, b & 31, cond ? 1 : 0);
            ind_++;
            EmitExec(cf, Bits(cf.w0, 0, 12), Bits(cf.w0, 12, 3), Bits(cf.w0, 16, 12));
            if (cf.op == CF_COND_EXEC_END) Line("break;");
            ind_--;
            Line("}");
            if (hasJumps) { ind_--; Line("}"); }
            break; }
        case CF_COND_EXEC_PRED: case CF_COND_EXEC_PRED_END:
        case CF_COND_EXEC_PRED_CLEAN: case CF_COND_EXEC_PRED_CLEAN_END: {
            bool cond = Bits(cf.w1, 10, 1);
            if (hasJumps) { Line("if (xe_skip <= %u) {", (unsigned)i); ind_++; }
            Line("if (%sp0) {", cond ? "" : "!");
            ind_++;
            EmitExec(cf, Bits(cf.w0, 0, 12), Bits(cf.w0, 12, 3), Bits(cf.w0, 16, 12));
            if (cf.op == CF_COND_EXEC_PRED_END || cf.op == CF_COND_EXEC_PRED_CLEAN_END) Line("break;");
            ind_--;
            Line("}");
            if (hasJumps) { ind_--; Line("}"); }
            break; }
        default:
            Fail("control flow opcode %u unsupported", cf.op);
            break;
        }
    }
    ind_--;
    Line("} while (false);");

    if (!fail_.empty()) { res_.error = fail_; return false; }

    // ---- assemble the full source
    std::string s;
    s += "#version 330 core\n";
    s += "#extension GL_ARB_shading_language_packing : enable\n";
    if (!ps_) s += "invariant gl_Position;\n";
    // xe_c lives in a UBO bound to binding 0 so we can upload only the dirty
    // range instead of re-sending 8 KB of constants per draw call.
    // Note: binding point is set from C++ via glUniformBlockBinding so we don't
    // need the binding= qualifier here (which requires #version 420).
    s += "layout(std140) uniform XeConsts { vec4 xe_c[512]; };\n";
    s += "uniform uint xe_bool[8];\n";
    s += "uniform uint xe_loop[32];\n";
    if (!ps_) {
        s += "uniform int xe_vtxBase;\n";
        s += "uniform vec3 xe_pointParams; // x: constant size (px), y/z: min/max size (px)\n";
        s += "uniform vec4 xe_posParams; // x,y: window->ndc scale (2/w, 2/h) when window-space, zw: unused\n";
        s += "uniform int xe_posMode;   // 0 = clip space, 1 = window space\n";
        for (uint32_t slot : vslots_) s += Fmt("uniform usamplerBuffer xe_vb%u;\n", slot);
        for (auto& kv : tslots_) s += Fmt("uniform sampler2D xe_tex%u;\n", kv.first);
        for (uint32_t i = 0; i < 16; i++) if (interpMask_ & (1u << i)) s += Fmt("out vec4 xe_i%u;\n", i);
    } else {
        for (uint32_t i = 0; i < 16; i++) if (psMask_ & (1u << i)) s += Fmt("in vec4 xe_i%u;\n", i);
        for (auto& kv : tslots_) s += Fmt("uniform sampler2D xe_tex%u;\n", kv.first);
        s += "layout(location = 0) out vec4 oC0;\n";
        s += "uniform int xe_alphaFunc;\nuniform float xe_alphaRef;\n";
        s += "uniform ivec2 xe_paramGen; // x: enabled, y: register receiving screen xy + point-sprite uv\n";
    }
    s += "float xe_log2c(float x) { return clamp(log2(x), -3.402823466e+38, 3.402823466e+38); }\n";
    s += "float xe_rcp(float x) { return clamp(1.0 / x, -3.402823466e+38, 3.402823466e+38); }\n";
    // Xenos multiplies treat 0 * anything (including inf/NaN) as 0.
    s += "float xe_mul(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }\n";
    s += "vec2 xe_mul(vec2 a, vec2 b) { return vec2(xe_mul(a.x, b.x), xe_mul(a.y, b.y)); }\n";
    s += "vec3 xe_mul(vec3 a, vec3 b) { return vec3(xe_mul(a.x, b.x), xe_mul(a.y, b.y), xe_mul(a.z, b.z)); }\n";
    s += "vec4 xe_mul(vec4 a, vec4 b) { return vec4(xe_mul(a.x, b.x), xe_mul(a.y, b.y), xe_mul(a.z, b.z), xe_mul(a.w, b.w)); }\n";

    s += "float xe_rsq(float x) { return clamp(inversesqrt(x), -3.402823466e+38, 3.402823466e+38); }\n";
    s += "void main() {\n";
    s += "  vec4 r[64];\n";
    s += "  for (int k = 0; k < 64; k++) r[k] = vec4(0.0);\n";
    s += "  bool p0 = false; float ps = 0.0; int a0 = 0; int aL = 0; float xe_lod = 0.0;\n";
    if (!ps_) {
        s += "  vec4 oPos = vec4(0.0, 0.0, 0.0, 1.0); vec4 oPoint = vec4(1.0, 0.0, 0.0, 0.0);\n";
        for (uint32_t i = 0; i < 16; i++) if (interpMask_ & (1u << i)) s += Fmt("  xe_i%u = vec4(0.0);\n", i);
        s += "  r[0].x = float(gl_VertexID + xe_vtxBase);\n";
    } else {
        s += "  oC0 = vec4(0.0);\n";
        s += "  vec4 xe_depth = vec4(0.0);\n";
        for (uint32_t i = 0; i < 16; i++) if (psMask_ & (1u << i)) s += Fmt("  r[%u] = xe_i%u;\n", i, i);
        {
            // Indexing r[] with a runtime value forces the whole 64-vec4 array into slow per-thread local memory (and the zero
            // fill above then costs ~1 KB per pixel). Only use constant indices: emit one assignment per register the shader reads.
            std::set<int> used; bool dynamic = false;
            for (size_t pos = body_.find("r["); pos != std::string::npos; pos = body_.find("r[", pos + 2)) {
                if (pos > 0 && (isalnum((unsigned char)body_[pos - 1]) || body_[pos - 1] == '_')) continue;
                size_t q = pos + 2; int v = 0; bool digits = false;
                while (q < body_.size() && isdigit((unsigned char)body_[q])) { v = v * 10 + (body_[q] - '0'); q++; digits = true; }
                if (digits && q < body_.size() && body_[q] == ']') used.insert(v); else dynamic = true;
            }
            if (dynamic) {
                s += "  if (xe_paramGen.x != 0) r[xe_paramGen.y & 63] = vec4(gl_FragCoord.xy, gl_PointCoord);\n";
            } else if (!used.empty()) {
                s += "  if (xe_paramGen.x != 0) {\n    vec4 xe_pg = vec4(gl_FragCoord.xy, gl_PointCoord); int xe_pr = xe_paramGen.y & 63;\n";
                for (int ri : used) if (ri >= 0 && ri < 64) s += Fmt("    if (xe_pr == %d) r[%d] = xe_pg;\n", ri, ri);
                s += "  }\n";
            }
        }
    }
    s += body_;
    if (!ps_) {
        s += Fmt("  gl_PointSize = %s;\n", usesPointSize_ ? "clamp(oPoint.x, xe_pointParams.y, xe_pointParams.z)" : "xe_pointParams.x");
        s += "  if (xe_posMode == 1) {\n";
        s += "    gl_Position = vec4(oPos.x * xe_posParams.x - 1.0, oPos.y * xe_posParams.y - 1.0, oPos.z, 1.0);\n";
        s += "  } else {\n";
        s += "    gl_Position = vec4(oPos.x, -oPos.y, oPos.z, oPos.w);\n";
        s += "  }\n";
    } else {
        // 16-bit float render targets saturate on the Xenos instead of overflowing to infinity (e.g. rcp(0) results).
        s += "  oC0 = clamp(oC0, vec4(-65504.0), vec4(65504.0));\n";
        s += "  if (xe_alphaFunc != 7) {\n";
        s += "    bool pass = (xe_alphaFunc == 0) ? false : (xe_alphaFunc == 1) ? (oC0.a < xe_alphaRef) : (xe_alphaFunc == 2) ? (oC0.a == xe_alphaRef) :\n";
        s += "      (xe_alphaFunc == 3) ? (oC0.a <= xe_alphaRef) : (xe_alphaFunc == 4) ? (oC0.a > xe_alphaRef) : (xe_alphaFunc == 5) ? (oC0.a != xe_alphaRef) : (oC0.a >= xe_alphaRef);\n";
        s += "    if (!pass) discard;\n";
        s += "  }\n";
        if (writesDepth_) s += "  gl_FragDepth = xe_depth.x;\n";
    }
    s += "}\n";

    res_.source = s;
    res_.isPixel = ps_;
    res_.interpolatorMask = ps_ ? psMask_ : interpMask_;
    res_.vertexSlots.assign(vslots_.begin(), vslots_.end());
    for (uint32_t sl : res_.vertexSlots) { res_.vertexStrides.push_back(vinfo_[sl].first); res_.vertexTails.push_back(vinfo_[sl].second); }
    for (auto& kv : tslots_) { res_.textureSlots.push_back(kv.first); res_.textureDims.push_back(kv.second); }
    res_.writesDepth = writesDepth_;
    res_.usesKill = usesKill_;
    return true;
}

} // namespace

bool XenosTranslateShader(const uint32_t* ucode, uint32_t sizeDwords, bool isPixel,
                          uint32_t psInterpolatorMask, XenosTranslatedShader& out) {
    out = XenosTranslatedShader{};
    Translator t(ucode, sizeDwords, isPixel, psInterpolatorMask, out);
    return t.Run();
}
