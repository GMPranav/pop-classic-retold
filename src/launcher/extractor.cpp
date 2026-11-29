#include "extractor.h"
#include "stfs_extractor.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>

ExtractionProgress g_extraction_progress;

bool verify_game_assets(const char *target_dir) {
    namespace fs = std::filesystem;
    fs::path base(target_dir);

    // The executable, the archive index, the name table and all nine data archives
    for (const char *name : { "default.xex", "info.bar", "filenames.dbg" }) {
        if (!fs::exists(base / name)) return false;
    }
    for (int i = 0; i <= 8; i++) {
        char name[16];
        snprintf(name, sizeof(name), "data%03d.bar", i);
        if (!fs::exists(base / name)) return false;
    }
    return true;
}

bool extract_rom_assets(const char *rom_or_dir_path, const char *target_dir, ExtractProgressCallback progress_cb) {
    namespace fs = std::filesystem;
    fs::path src(rom_or_dir_path);
    fs::path dst(target_dir);

    g_extraction_progress.in_progress = true;
    g_extraction_progress.error = false;
    g_extraction_progress.success = false;
    g_extraction_progress.fraction = 0.0f;

    if (!fs::exists(src)) {
        g_extraction_progress.error = true;
        g_extraction_progress.error_message = "Selected ROM or directory does not exist.";
        g_extraction_progress.in_progress = false;
        if (progress_cb) progress_cb(0.0f, g_extraction_progress.error_message.c_str());
        return false;
    }

    // Case 1: Xbox 360 STFS container / ROM package (LIVE / PIRS / CON)
    if (fs::is_regular_file(src) && is_stfs_package(src.string().c_str())) {
        if (progress_cb) progress_cb(0.05f, "Detected Xbox 360 STFS ROM package. Reading file tables...");
        bool ok = extract_stfs_package(src.string().c_str(), dst.string().c_str(), progress_cb);
        g_extraction_progress.in_progress = false;
        g_extraction_progress.success = ok;
        if (ok) {
            g_extraction_progress.status_message = "All assets successfully extracted from Xbox ROM package!";
            g_extraction_progress.fraction = 1.0f;
        } else {
            g_extraction_progress.error = true;
            g_extraction_progress.error_message = "Failed to extract files from Xbox STFS ROM package.";
        }
        return ok;
    }

    // Case 2: Pre-extracted directory (e.g. dump folder or ISO extract)
    if (fs::is_directory(src)) {
        try {
            fs::create_directories(dst);

            const char *essential_files[] = {
                "info.bar",
                "filenames.dbg",
                "data000.bar",
                "data001.bar",
                "data002.bar",
                "data003.bar",
                "data004.bar",
                "data005.bar",
                "data006.bar",
                "data007.bar",
                "data008.bar",
                "default.xex",
                "logo_gameloft.wmv",
                "pop_icon.png"
            };

            size_t total = sizeof(essential_files) / sizeof(essential_files[0]);
            for (size_t i = 0; i < total; i++) {
                float frac = (float)i / (float)total;
                std::string msg = std::string("Copying: ") + essential_files[i];
                if (progress_cb) progress_cb(frac, msg.c_str());

                fs::path src_file = src / essential_files[i];
                fs::path dst_file = dst / essential_files[i];

                if (fs::exists(src_file)) {
                    fs::copy_file(src_file, dst_file, fs::copy_options::overwrite_existing);
                }
            }

            g_extraction_progress.fraction = 1.0f;
            g_extraction_progress.success = true;
            g_extraction_progress.in_progress = false;
            g_extraction_progress.status_message = "All game packages deployed successfully from directory!";
            if (progress_cb) progress_cb(1.0f, g_extraction_progress.status_message.c_str());
            return true;
        } catch (const std::exception &e) {
            g_extraction_progress.error = true;
            g_extraction_progress.error_message = e.what();
            g_extraction_progress.in_progress = false;
            if (progress_cb) progress_cb(0.0f, e.what());
            return false;
        }
    }

    // Case 3: Unsupported format
    g_extraction_progress.error = true;
    g_extraction_progress.error_message = "Unrecognized Xbox ROM format. Expected an STFS package (LIVE/PIRS/CON) or extracted folder.";
    g_extraction_progress.in_progress = false;
    if (progress_cb) progress_cb(0.0f, g_extraction_progress.error_message.c_str());
    return false;
}
