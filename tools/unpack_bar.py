#!/usr/bin/env python3
"""
Prince of Persia Classic - BAR Asset Unpacker
Decompresses and extracts game assets from data000.bar - data008.bar using info.bar and filenames.dbg.
"""

import os
import sys
import lzma
import struct

PROJECT_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
ASSETS_DIR = os.path.join(PROJECT_ROOT, "game")  # where the launcher extracts the game

def unpack_assets(output_dir):
    filenames_path = os.path.join(ASSETS_DIR, "filenames.dbg")
    info_path = os.path.join(ASSETS_DIR, "info.bar")

    if not os.path.exists(filenames_path) or not os.path.exists(info_path):
        print(f"Error: filenames.dbg or info.bar not found in {ASSETS_DIR}")
        return

    # Parse length-prefixed filenames
    with open(filenames_path, "rb") as f:
        dbg_data = f.read()

    pos = 0
    filenames = []
    while pos < len(dbg_data):
        l = dbg_data[pos]
        pos += 1
        if pos + l <= len(dbg_data):
            filenames.append(dbg_data[pos:pos+l].decode("latin-1"))
            pos += l
        else:
            break

    print(f"[BAR] Found {len(filenames)} asset filenames in filenames.dbg")

    # Decompress bars
    os.makedirs(output_dir, exist_ok=True)
    for bar_idx in range(9):
        bar_filename = f"data00{bar_idx}.bar"
        bar_path = os.path.join(ASSETS_DIR, bar_filename)
        if not os.path.exists(bar_path):
            continue

        with open(bar_path, "rb") as f:
            compressed = f.read()

        try:
            decompressed = lzma.decompress(compressed, format=lzma.FORMAT_ALONE)
            out_file = os.path.join(output_dir, f"decompressed_{bar_filename}.bin")
            with open(out_file, "wb") as f_out:
                f_out.write(decompressed)
            print(f"[BAR] Decompressed {bar_filename} -> {len(decompressed):,} bytes")
        except Exception as e:
            print(f"[BAR] Error decompressing {bar_filename}: {e}")

if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(PROJECT_ROOT, "scratch", "extracted_assets")
    unpack_assets(out)
