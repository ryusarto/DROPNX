#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct DropboxConfig {
    std::string app_key;
    std::string app_secret;
    std::string refresh_token;
    std::string access_token;
    std::string root_path = "/Switch/Ports";
};

struct DropboxEntry {
    std::string name;
    std::string path_display;
    std::string path_lower;
    bool is_folder = false;
    uint64_t size = 0;
};

using ProgressCallback = std::function<void(uint64_t downloaded, uint64_t total, double speed_mb_s)>;

class DropboxClient {
public:
    bool loadConfig(const std::string& config_path, std::string& error_out);
    bool authenticate(std::string& error_out);
    bool listFolder(const std::string& folder_path, std::vector<DropboxEntry>& out_entries, std::string& error_out);
    bool downloadFile(const std::string& dropbox_path, const std::string& local_path,
                      uint64_t expected_size, ProgressCallback on_progress, std::string& error_out);

    const DropboxConfig& config() const { return cfg_; }

private:
    DropboxConfig cfg_;
    bool refreshAccessToken(std::string& error_out);
};
