#ifndef STFS_EXTRACTOR_H
#define STFS_EXTRACTOR_H

#include <string>
#include <functional>

typedef std::function<void(float progress, const char *status)> ExtractProgressCallback;

bool is_stfs_package(const char *file_path);
bool extract_stfs_package(const char *package_path, const char *target_dir, ExtractProgressCallback progress_cb = nullptr);

#endif // STFS_EXTRACTOR_H
