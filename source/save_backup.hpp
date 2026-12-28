#pragma once

#include <cstdint>
#include <functional>
#include <string>

struct SaveBackupStats {
    int total_found = 0;
    int uploaded_ok = 0;
    int failed = 0;
    bool cancelled = false;
};

// Callback called for each zipped save ready to upload.
// Returns true on upload success, false on error (setting error_out).
using SaveUploadFn = std::function<bool(const std::string& zip_filename,
                                        const std::string& local_zip_path,
                                        std::string& error_out)>;

// Progress callback: returns false to cancel backup.
using SaveProgressFn = std::function<bool(int current_idx, int total_count,
                                          const std::string& game_label,
                                          const std::string& stage)>;

// Enumerates all user Account saves on the Switch, zips each one into tmp_dir,
// calls upload_fn to upload it, and removes the temp zip.
bool runSwitchSavesBackup(const std::string& tmp_dir,
                          SaveUploadFn upload_fn,
                          SaveProgressFn progress_fn,
                          SaveBackupStats& stats_out,
                          std::string& error_out);
