#ifndef EXTRACTOR_H
#define EXTRACTOR_H

#include <string>
#include "stfs_extractor.h"

struct ExtractionProgress {
    bool in_progress = false;
    float fraction = 0.0f;
    std::string current_file;
    std::string status_message;
    bool success = false;
    bool error = false;
    std::string error_message;
};

extern ExtractionProgress g_extraction_progress;

bool verify_game_assets(const char *target_dir = ".");
bool extract_rom_assets(const char *rom_or_dir_path, const char *target_dir = ".", ExtractProgressCallback progress_cb = nullptr);

#endif // EXTRACTOR_H
