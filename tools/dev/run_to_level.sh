#!/bin/bash
# Starts the game and presses through the intro, menus and loading screens into the first level (about two minutes),
# then leaves it running. Extra POP_* variables pass through (see SETUP.md).
# Usage: bash tools/dev/run_to_level.sh
cd "$(dirname "$0")/../../game" || exit 1
POP_AUTOPRESS_NOSTART=1 POP_AUTOPRESS_FROM=600 POP_AUTOPRESS=300 ./PoPClassic_PC.exe
