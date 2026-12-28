#pragma once

#include <functional>
#include <string>

enum class ZipInstallMode {
    SD_ROOT,      // Zip contem switch/, atmosphere/, config/, SaltySD/ ou bootloader/
    SWITCH_DIR,   // Zip contem uma pasta de port com .nro dentro (ex: mgsv-nx/mgsv-nx.nro)
    PORT_SUBDIR   // Zip contem .nro ou arquivos soltos -> cria sdmc:/switch/<nome_zip>/
};

struct InstallReport {
    ZipInstallMode mode = ZipInstallMode::PORT_SUBDIR;
    std::string target_base;
    int files_extracted = 0;
    int files_skipped = 0;
};

using ExtractCallback = std::function<void(int current, int total, const std::string& filename)>;

bool ensureDirectories(const std::string& dir_path);

bool installZipSmart(const std::string& zip_path,
                     const std::string& original_zip_name,
                     bool protect_configs,
                     ExtractCallback on_progress,
                     InstallReport& report_out,
                     std::string& error_out);

bool installNroSmart(const std::string& tmp_nro_path,
                     const std::string& original_nro_name,
                     std::string& installed_path_out,
                     std::string& error_out);
