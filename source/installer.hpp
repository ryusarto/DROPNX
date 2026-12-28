#pragma once

#include <cstdint>
#include <functional>
#include <string>

enum class SwitchFileKind {
    ZIP_ARCHIVE,
    NRO_HOMEBREW,
    OVL_OVERLAY,
    NXTHEME,
    SWITCH_PACKAGE, // .nsp, .xci, .nsz, .xcz -> sdmc:/nsp/
    ROM_OR_ASSET,   // .iso, .cso, .rvz, .nds, .gba, .n64, .pnach, .o2r, etc.
    UNSUPPORTED
};

struct InstallReport {
    SwitchFileKind kind = SwitchFileKind::UNSUPPORTED;
    std::string target_path;
    int files_extracted = 0;
    int files_skipped = 0;
    std::string note;
};

using ExtractCallback = std::function<void(int current, int total, const std::string& filename)>;

bool ensureDirectories(const std::string& dir_path);
SwitchFileKind classifySwitchFile(const std::string& filename);
std::string fileKindTag(const std::string& filename, bool is_folder);
std::string previewInstallTarget(const std::string& filename, uint64_t size_bytes);

bool installFileSmart(const std::string& tmp_file_path,
                      const std::string& original_filename,
                      uint64_t size_bytes,
                      bool protect_configs,
                      ExtractCallback on_progress,
                      InstallReport& report_out,
                      std::string& error_out);
