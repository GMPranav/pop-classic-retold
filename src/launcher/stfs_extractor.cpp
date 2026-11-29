#include "stfs_extractor.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <map>
#include <filesystem>
#include <algorithm>

namespace fs = std::filesystem;

static size_t blockIndexToOffset(uint64_t baseOffset, uint32_t blockIndex) {
    uint64_t block = blockIndex;
    const uint32_t levels[3] = { 170, 28900, 4913000 };
    for (uint32_t lvl : levels) {
        block += (blockIndex + lvl) / lvl;
        if (blockIndex < lvl) break;
    }
    return baseOffset + (block << 12);
}

static uint32_t blockToHashBlockNumber(uint32_t blockIndex) {
    if (blockIndex < 170) return 0;
    uint32_t block = (blockIndex / 170) * 171;
    block += (blockIndex / 28900) + 1;
    if (blockIndex < 28900) return block;
    return block + 1;
}

static uint32_t getNextBlock(FILE *f, uint64_t baseOffset, uint32_t blockIndex) {
    uint32_t hBlock = blockToHashBlockNumber(blockIndex);
    uint64_t hOffset = baseOffset + ((uint64_t)hBlock << 12);
    uint64_t entryOffset = hOffset + (blockIndex % 170) * 0x18;
#ifdef _WIN32
    _fseeki64(f, entryOffset + 0x14, SEEK_SET);
#else
    fseeko(f, entryOffset + 0x14, SEEK_SET);
#endif
    uint8_t raw[4];
    if (fread(raw, 1, 4, f) != 4) return 0xFFFFFF;
    uint32_t info = ((uint32_t)raw[0] << 24) | ((uint32_t)raw[1] << 16) | ((uint32_t)raw[2] << 8) | (uint32_t)raw[3];
    return info & 0xFFFFFF;
}

bool is_stfs_package(const char *file_path) {
    FILE *f = fopen(file_path, "rb");
    if (!f) return false;

    char magic[5] = {0};
    size_t read_bytes = fread(magic, 1, 4, f);
    fclose(f);

    if (read_bytes < 4) return false;

    return (memcmp(magic, "LIVE", 4) == 0 ||
            memcmp(magic, "PIRS", 4) == 0 ||
            memcmp(magic, "CON ", 4) == 0);
}

struct StfsFileEntry {
    std::string path;
    uint32_t length;
    uint32_t startBlock;
    uint32_t allocBlocks;
    bool isContiguous;
};

bool extract_stfs_package(const char *package_path, const char *target_dir, ExtractProgressCallback progress_cb) {
    FILE *f = fopen(package_path, "rb");
    if (!f) return false;

    uint8_t header[0x1000];
    if (fread(header, 1, sizeof(header), f) != sizeof(header)) {
        fclose(f);
        return false;
    }

    if (memcmp(header, "LIVE", 4) != 0 &&
        memcmp(header, "PIRS", 4) != 0 &&
        memcmp(header, "CON ", 4) != 0) {
        fclose(f);
        return false;
    }

    uint32_t headerSize = ((uint32_t)header[0x340] << 24) |
                          ((uint32_t)header[0x341] << 16) |
                          ((uint32_t)header[0x342] << 8)  |
                          (uint32_t)header[0x343];

    uint64_t baseOffset = ((headerSize + 0x1000 - 1) / 0x1000) * 0x1000;

    const uint8_t *desc = &header[0x379];
    uint16_t tableCount = (uint16_t)desc[2] | ((uint16_t)desc[3] << 8);
    uint32_t tableBlock = (uint32_t)desc[4] | ((uint32_t)desc[5] << 8) | ((uint32_t)desc[6] << 16);

    std::vector<StfsFileEntry> fileList;
    std::map<uint32_t, std::string> dirNames;
    dirNames[0xFFFF] = "";
    uint32_t currentTableBlock = tableBlock;

    for (uint32_t t = 0; t < tableCount; t++) {
        uint64_t tOffset = blockIndexToOffset(baseOffset, currentTableBlock);
#ifdef _WIN32
        _fseeki64(f, tOffset, SEEK_SET);
#else
        fseeko(f, tOffset, SEEK_SET);
#endif
        uint8_t dirBlock[0x1000];
        if (fread(dirBlock, 1, sizeof(dirBlock), f) != sizeof(dirBlock)) break;

        for (uint32_t e = 0; e < 64; e++) {
            const uint8_t *entry = &dirBlock[e * 0x40];
            if (entry[0] == '\0') break;

            uint8_t flags = entry[40];
            uint8_t nameLen = flags & 0x3F;
            bool isDir = (flags & 0x80) != 0;
            bool isContiguous = (flags & 0x40) != 0;

            std::string name((const char *)entry, nameLen);
            uint32_t startBlock = (uint32_t)entry[47] | ((uint32_t)entry[48] << 8) | ((uint32_t)entry[49] << 16);
            uint32_t allocBlocks = (uint32_t)entry[44] | ((uint32_t)entry[45] << 8) | ((uint32_t)entry[46] << 16);
            uint16_t dirIdx = ((uint16_t)entry[50] << 8) | (uint16_t)entry[51];
            uint32_t length = ((uint32_t)entry[52] << 24) | ((uint32_t)entry[53] << 16) | ((uint32_t)entry[54] << 8) | (uint32_t)entry[55];

            std::string prefix = dirNames.count(dirIdx) ? dirNames[dirIdx] : "";
            std::string fullPath = prefix + name;

            if (isDir) {
                dirNames[e] = fullPath + "/";
            } else {
                fileList.push_back({ fullPath, length, startBlock, allocBlocks, isContiguous });
            }
        }

        currentTableBlock = getNextBlock(f, baseOffset, currentTableBlock);
        if (currentTableBlock == 0xFFFFFF) break;
    }

    fs::path outDir(target_dir);
    fs::create_directories(outDir);

    size_t totalFiles = fileList.size();
    for (size_t i = 0; i < totalFiles; i++) {
        const auto &item = fileList[i];
        if (progress_cb) {
            float frac = (float)i / (float)totalFiles;
            std::string msg = "Extracting: " + item.path;
            progress_cb(frac, msg.c_str());
        }

        fs::path destPath = outDir / item.path;
        if (destPath.has_parent_path()) {
            fs::create_directories(destPath.parent_path());
        }

        FILE *outF = fopen(destPath.string().c_str(), "wb");
        if (!outF) continue;

        uint32_t currBlock = item.startBlock;
        uint32_t remaining = item.length;
        uint8_t buffer[4096];

        for (uint32_t b = 0; b < item.allocBlocks; b++) {
            if (remaining == 0) break;

            uint32_t blockToRead = item.isContiguous ? (item.startBlock + b) : currBlock;
            uint64_t blockOffset = blockIndexToOffset(baseOffset, blockToRead);

#ifdef _WIN32
            _fseeki64(f, blockOffset, SEEK_SET);
#else
            fseeko(f, blockOffset, SEEK_SET);
#endif
            uint32_t toRead = std::min((uint32_t)4096, remaining);
            size_t bytesRead = fread(buffer, 1, toRead, f);
            if (bytesRead > 0) {
                fwrite(buffer, 1, bytesRead, outF);
                remaining -= (uint32_t)bytesRead;
            }

            if (!item.isContiguous) {
                currBlock = getNextBlock(f, baseOffset, currBlock);
                if (currBlock == 0xFFFFFF) break;
            }
        }

        fclose(outF);
    }

    fclose(f);

    if (progress_cb) {
        progress_cb(1.0f, "Extraction complete!");
    }

    return true;
}
