#!/usr/bin/env python3
"""
Post-processing applied to the XenonRecomp output (src/ppc/) so the generated code is reproducible:

  1. Install the project's customized ppc_context.h (tools/ppc/ppc_context.h).
  2. Replace trapping integer divides with PPC_DIVWU/DIVW/DIVDU/DIVD (PowerPC does not trap on /0, x86 does).
  3. Apply the hand patches in tools/ppc/patches/*.patch (sorted by name).
  4. Resolve split switch cases, implement vupkd3d128, fold physical-address views, route `mftb` to the guest timebase and
     add the memory / compiler barriers the guest relies on.

Usage: ppc_postprocess.py <ppc_dir>
"""
import glob
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

DIVIDE_RULES = [
    (re.compile(r'(ctx\.r\d+\.u32 = )(ctx\.r\d+\.u32) / (ctx\.r\d+\.u32);'), r'\1PPC_DIVWU(\2, \3);'),
    (re.compile(r'(ctx\.r\d+\.s32 = )(ctx\.r\d+\.s32) / (ctx\.r\d+\.s32);'), r'\1PPC_DIVW(\2, \3);'),
    (re.compile(r'(ctx\.r\d+\.s64 = )(ctx\.r\d+\.s64) / (ctx\.r\d+\.s64);'), r'\1PPC_DIVD(\2, \3);'),
    (re.compile(r'(ctx\.r\d+\.u64 = )(ctx\.r\d+\.u64) / (ctx\.r\d+\.u64);'), r'\1PPC_DIVDU(\2, \3);'),
]


def install_context(ppc_dir):
    shutil.copyfile(os.path.join(HERE, "ppc_context.h"), os.path.join(ppc_dir, "ppc_context.h"))
    print("[ppc] installed customized ppc_context.h")


def fix_divides(ppc_dir):
    total = 0
    for path in glob.glob(os.path.join(ppc_dir, "ppc_recomp.*.cpp")):
        with open(path, encoding="utf-8", newline="") as f:
            src = f.read()
        out = src
        for rule, repl in DIVIDE_RULES:
            out, n = rule.subn(repl, out)
            total += n
        if out != src:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(out)
    print(f"[ppc] made {total} integer divides non-trapping")


SWITCH_CASE_RE = re.compile(r'(\tcase \d+:(\r?\n))(\t\t// ERROR: 0x([0-9A-F]{8})\r?\n)(\t\treturn;)')
FUNC_MAP_RE = re.compile(r'\{ 0x([0-9A-F]{8}), (sub_[0-9A-F]{8}|\w+) \}')


def fix_switch_tail_calls(ppc_dir):
    """XenonRecomp emits `// ERROR: 0xADDR` + `return;` for jump-table cases whose target lies outside the
    current function's .pdata range (the case bodies were split off as separate functions). The cases are
    tail calls into those functions, so call them."""
    with open(os.path.join(ppc_dir, "ppc_func_mapping.cpp"), encoding="utf-8") as f:
        known = {m.group(1) for m in FUNC_MAP_RE.finditer(f.read())}
    fixed = missing = 0
    for path in glob.glob(os.path.join(ppc_dir, "ppc_recomp.*.cpp")):
        with open(path, encoding="utf-8", newline="") as f:
            src = f.read()

        def repl(m):
            nonlocal fixed, missing
            if m.group(4) not in known:
                missing += 1
                return m.group(0)
            fixed += 1
            nl = m.group(2)
            return f"{m.group(1)}{m.group(3)}\t\tsub_{m.group(4)}(ctx, base);{nl}{m.group(5)}"

        out = SWITCH_CASE_RE.sub(repl, src)
        if out != src:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(out)
    print(f"[ppc] turned {fixed} unresolved switch cases into tail calls ({missing} targets not functions)")


VUPKD3D_RE = re.compile(r"(\t// vupkd3d128 (v\d+),(v\d+),12\r?\n)\t__builtin_debugtrap\(\);")


def fix_vupkd3d(ppc_dir):
    """XenonRecomp leaves vupkd3d128 unimplemented (__builtin_debugtrap). Implement the FLOAT16_2 form (imm 12) used by the game."""
    n = 0
    for path in glob.glob(os.path.join(ppc_dir, "ppc_recomp.*.cpp")):
        with open(path, encoding="utf-8", newline="") as f:
            src = f.read()
        out, c = VUPKD3D_RE.subn(lambda m: m.group(1) + "\t PPC_VUPKD3D128_FLOAT16_2(ctx." + m.group(2) + ", ctx." + m.group(3) + ");", src)
        if c:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(out)
            n += c
    print(f"[ppc] implemented {n} vupkd3d128 (FLOAT16_2)")


def _wrap_base_accesses(src):
    """Rewrite every raw guest access `(base + EXPR)` as `(base + PPC_ADDR(EXPR))` so the 0xC0000000/0xE0000000 views of physical
    memory fold onto the 0xA0000000 view for vector loads/stores, cache-line zeroing and atomics too (the scalar PPC_LOAD/STORE
    macros already do this in ppc_context.h)."""
    out = []
    i = 0
    needle = "(base + "
    n = 0
    while True:
        j = src.find(needle, i)
        if j < 0:
            out.append(src[i:])
            break
        k = j + len(needle)
        depth = 1
        m = k
        end = None
        while m < len(src):
            c = src[m]
            if c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
                if depth == 0:
                    end = m
                    break
            elif c == "," and depth == 1:
                # `memset(base + X, 0, 128)`: the address expression ends at the first top-level comma
                end = m
                break
            m += 1
        if end is None:
            out.append(src[i:])
            break
        inner = src[k:end]
        out.append(src[i:k])
        out.append(inner if inner.startswith("PPC_ADDR(") else "PPC_ADDR(" + inner + ")")
        i = end
        n += 1
    return "".join(out), n


def fix_raw_base_accesses(ppc_dir):
    total = 0
    for path in glob.glob(os.path.join(ppc_dir, "ppc_recomp.*.cpp")):
        with open(path, encoding="utf-8", newline="") as f:
            src = f.read()
        out, n = _wrap_base_accesses(src)
        if n:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(out)
            total += n
    print(f"[ppc] folded {total} raw guest memory accesses through PPC_ADDR")


def _rewrite(ppc_dir, transform):
    """Run transform(source) -> (source, count) over every recompiled file; returns the total count."""
    total = 0
    for path in glob.glob(os.path.join(ppc_dir, "ppc_recomp.*.cpp")):
        with open(path, encoding="utf-8", newline="") as f:
            src = f.read()
        out, n = transform(src)
        if out != src:
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write(out)
        total += n
    return total


TIMEBASE_RE = re.compile(r"(\t// mftb [^\n]*\n\t[^\n]*= )__rdtsc\(\);")


def fix_timebase(ppc_dir):
    """XenonRecomp implements `mftb` with the host TSC (several GHz). The guest timebase is 49.875 MHz: use PopTimebase()."""
    n = _rewrite(ppc_dir, lambda src: TIMEBASE_RE.subn(r"\1PopTimebase();", src))
    print(f"[ppc] routed {n} mftb reads through PopTimebase()")


FENCE_RE = re.compile(r"(\t// (?:lwsync|sync|eieio) (\r?\n))")


def fix_memory_barriers(ppc_dir):
    """XenonRecomp drops the PowerPC barriers (lwsync / sync / eieio). The guest relies on them for its multi-core job and
    GPU ring hand-offs, so emit a host fence for each."""
    n = _rewrite(ppc_dir, lambda src: FENCE_RE.subn(lambda m: m.group(1) + "\tstd::atomic_thread_fence(std::memory_order_seq_cst);" + m.group(2), src))
    print(f"[ppc] added {n} memory fences")


# Functions that publish data to another thread or the GPU with vector stores / cache-line clears: the host compiler must not
# move those stores across later accesses.
ORDERED_STORE_FUNCS = {
    "sub_82122C20", "sub_82122D28", "sub_8212E698", "sub_8212E9D0", "sub_82131358", "sub_821315F8", "sub_82136490",
    "sub_821392E8", "sub_8213BFB0", "sub_8213C0B0", "sub_8213C2E0", "sub_8213C7C0", "sub_82141F58", "sub_82142180",
    "sub_821424F8",
}
FUNC_SPLIT_RE = re.compile(r"(?=^PPC_FUNC_IMPL\(__imp__\w+\))", re.M)
ORDERED_STORE_RE = re.compile(r"(\t// (?:stvx|dcbz)\w* [^\n]*\n[^\r\n]*)")


def fix_compiler_barriers(ppc_dir):
    found = set()

    def transform(src):
        parts = FUNC_SPLIT_RE.split(src)
        total = 0
        for i, part in enumerate(parts):
            m = re.match(r"PPC_FUNC_IMPL\(__imp__(\w+)\)", part)
            if m and m.group(1) in ORDERED_STORE_FUNCS:
                found.add(m.group(1))
                parts[i], n = ORDERED_STORE_RE.subn(r'\1 asm volatile("" ::: "memory");', part)
                total += n
        return "".join(parts), total

    n = _rewrite(ppc_dir, transform)
    if found != ORDERED_STORE_FUNCS:
        print(f"[ppc] FAILED: functions needing ordered stores not found: {sorted(ORDERED_STORE_FUNCS - found)}")
        sys.exit(1)
    print(f"[ppc] kept {n} vector stores / cache-line clears ordered in {len(found)} functions")


def apply_patches(ppc_dir):
    patches = sorted(glob.glob(os.path.join(HERE, "patches", "*.patch")))
    for patch in patches:
        # `git apply` works on plain directories too; autocrlf off so line endings are left alone.
        r = subprocess.run(["git", "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn", "-p1", patch], cwd=ppc_dir, capture_output=True, text=True)
        if r.returncode != 0:
            print(f"[ppc] FAILED to apply {os.path.basename(patch)}:\n{r.stderr}")
            sys.exit(1)
        print(f"[ppc] applied {os.path.basename(patch)}")


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    ppc_dir = os.path.abspath(sys.argv[1])
    install_context(ppc_dir)
    fix_divides(ppc_dir)
    apply_patches(ppc_dir)
    fix_switch_tail_calls(ppc_dir)
    fix_vupkd3d(ppc_dir)
    fix_raw_base_accesses(ppc_dir)
    fix_timebase(ppc_dir)
    fix_memory_barriers(ppc_dir)
    fix_compiler_barriers(ppc_dir)


if __name__ == "__main__":
    main()
