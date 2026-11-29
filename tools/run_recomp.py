#!/usr/bin/env python3
"""
Prince of Persia Classic - Static Recompilation Generator
Invokes XenonAnalyse and XenonRecomp to convert default.xex into native C++ code, then runs the
project post-processing (tools/ppc/ppc_postprocess.py): customized ppc_context.h, non-trapping
integer divides and the hand patches in tools/ppc/patches/.

Usage:
    python tools/run_recomp.py                      # regenerate src/ppc in place
    python tools/run_recomp.py --xex path.xex       # use a specific default.xex
    python tools/run_recomp.py --out some/dir       # generate somewhere else
    python tools/run_recomp.py --verify             # check that src/ppc still matches a fresh generation

XenonAnalyse and XenonRecomp are looked for in --xenon-dir, then $XENON_RECOMP_DIR, then tools/xenon/, then PATH.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

PROJECT_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
TOOLS_DIR = os.path.join(PROJECT_ROOT, "tools", "xenon")
PPC_DIR = os.path.join(PROJECT_ROOT, "src", "ppc")
DEFAULT_XEX = os.path.join(PROJECT_ROOT, "game", "default.xex")  # extracted by the launcher
SWITCH_TABLES = "pop_switch_tables.toml"

POSTPROCESS = os.path.join(PROJECT_ROOT, "tools", "ppc", "ppc_postprocess.py")
CONTEXT_HEADER = os.path.join(PROJECT_ROOT, "tools", "ppc", "ppc_context.h")

TOML_TEMPLATE = """[main]
file_path = "{xex}"
out_directory_path = "."
switch_table_file_path = "{tables}"

restgprlr_14_address = 0x8250ac10
savegprlr_14_address = 0x8250abc0
restfpr_14_address = 0x8250d5ac
savefpr_14_address = 0x8250d560
restvmx_14_address = 0x82511398
savevmx_14_address = 0x82511100
restvmx_64_address = 0x8251142c
savevmx_64_address = 0x82511194
"""


def find_tool(name, extra_dir):
    exe = name + (".exe" if os.name == "nt" else "")
    for folder in (extra_dir, os.environ.get("XENON_RECOMP_DIR"), TOOLS_DIR):
        if folder and os.path.isfile(os.path.join(folder, exe)):
            return os.path.abspath(os.path.join(folder, exe))
    found = shutil.which(name)
    if not found:
        print(f"Error: {exe} not found. Put it in tools/xenon/, or pass --xenon-dir / set XENON_RECOMP_DIR (see SETUP.md).")
        sys.exit(1)
    return found


def verify(xex, xenon_dir):
    """Generate into a temporary folder and compare with src/ppc (pop_classic.toml holds a relative path and is skipped)."""
    with tempfile.TemporaryDirectory(dir=PROJECT_ROOT, prefix="ppc-verify-") as tmp:
        generate(xex, tmp, xenon_dir)
        different = []
        names = {n for d in (tmp, PPC_DIR) for n in os.listdir(d) if n.endswith((".cpp", ".h"))}
        for name in sorted(names):
            a, b = os.path.join(tmp, name), os.path.join(PPC_DIR, name)
            if not (os.path.exists(a) and os.path.exists(b)):
                different.append(name + " (only on one side)")
                continue
            with open(a, "rb") as fa, open(b, "rb") as fb:
                if fa.read() != fb.read():
                    different.append(name)
    if different:
        print("[RECOMP] src/ppc differs from a fresh generation:\n  " + "\n  ".join(different))
        sys.exit(1)
    print("[RECOMP] src/ppc matches a fresh generation")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=PPC_DIR, help="output directory (default: src/ppc)")
    ap.add_argument("--xex", default=DEFAULT_XEX, help="path to default.xex (default: game/default.xex)")
    ap.add_argument("--xenon-dir", default=None, help="folder holding XenonAnalyse and XenonRecomp")
    ap.add_argument("--verify", action="store_true", help="compare src/ppc against a fresh generation")
    args = ap.parse_args()

    xex = os.path.abspath(args.xex)
    if not os.path.exists(xex):
        print(f"Error: {xex} not found. Run the launcher to extract the game first, or pass --xex.")
        sys.exit(1)
    if args.verify:
        verify(xex, args.xenon_dir)
    else:
        generate(xex, os.path.abspath(args.out), args.xenon_dir)


def generate(xex, out_dir, xenon_dir):
    analyse, recomp = find_tool("XenonAnalyse", xenon_dir), find_tool("XenonRecomp", xenon_dir)
    os.makedirs(out_dir, exist_ok=True)
    switch_tables_path = os.path.join(out_dir, SWITCH_TABLES)
    tracked_tables = os.path.join(PPC_DIR, SWITCH_TABLES)
    config_path = os.path.join(out_dir, "pop_classic.toml")

    # Step 1: jump tables (tracked in git, so XenonAnalyse only runs the first time)
    if not os.path.exists(switch_tables_path) and os.path.exists(tracked_tables):
        shutil.copyfile(tracked_tables, switch_tables_path)
    if not os.path.exists(switch_tables_path):
        print("[RECOMP] Step 1: analyzing jump tables with XenonAnalyse...")
        subprocess.run([analyse, xex, switch_tables_path], check=True)
    else:
        print(f"[RECOMP] Using existing switch tables: {switch_tables_path}")

    # Step 2: config
    try:
        rel_xex = os.path.relpath(xex, out_dir).replace("\\", "/")
    except ValueError:  # another drive
        shutil.copyfile(xex, os.path.join(out_dir, "default.xex"))
        rel_xex = "default.xex"
    with open(config_path, "w", encoding="utf-8") as f:
        f.write(TOML_TEMPLATE.format(xex=rel_xex, tables=SWITCH_TABLES))
    print(f"[RECOMP] Wrote config: {config_path}")

    # Step 3: recompile (XenonRecomp copies a stock ppc_context.h next to the output; post-processing replaces it)
    print("[RECOMP] Step 2: generating recompiled C++ functions via XenonRecomp...")
    subprocess.run([recomp, config_path, CONTEXT_HEADER], check=True)

    # Step 4: project post-processing
    print("[RECOMP] Step 3: post-processing...")
    subprocess.run([sys.executable, POSTPROCESS, out_dir], check=True)
    print(f"[RECOMP] Done: {out_dir}")


if __name__ == "__main__":
    main()
