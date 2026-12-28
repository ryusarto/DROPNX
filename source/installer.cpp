#include "installer.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <set>
#include <sys/stat.h>
#include <vector>

#include <minizip/unzip.h>

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    if (suffix.size() > s.size()) return false;
    return std::equal(suffix.rbegin(), suffix.rend(), s.rbegin());
}

bool fileExists(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool isProtectedConfigFile(const std::string& path) {
    std::string low = toLower(path);
    return endsWith(low, ".sav") || endsWith(low, ".toml") ||
           endsWith(low, ".ini") || endsWith(low, ".cfg") ||
           endsWith(low, ".json");
}

std::string stripExtension(const std::string& name) {
    auto pos = name.find_last_of('.');
    if (pos == std::string::npos) return name;
    return name.substr(0, pos);
}

std::string sanitizeFolderName(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') {
            out.push_back(c);
        } else if (c == ' ') {
            out.push_back('_');
        }
    }
    return out.empty() ? "port_instalado" : out;
}

std::string firstSegment(const std::string& path) {
    auto pos = path.find('/');
    if (pos == std::string::npos) return path;
    return path.substr(0, pos);
}

bool isMacJunk(const std::string& entry) {
    std::string low = toLower(entry);
    if (low.find("__macosx/") == 0 || low.find("/__macosx/") != std::string::npos) return true;
    auto slash = entry.find_last_of('/');
    std::string base = (slash == std::string::npos) ? entry : entry.substr(slash + 1);
    if (base.rfind("._", 0) == 0 || base == ".DS_Store") return true;
    return false;
}

bool copyFileStream(const std::string& src_path, const std::string& dst_path) {
    FILE* in = fopen(src_path.c_str(), "rb");
    if (!in) return false;
    FILE* out = fopen(dst_path.c_str(), "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    static char buf[128 * 1024];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return false;
        }
    }
    fclose(in);
    fclose(out);
    return true;
}

} // namespace

bool ensureDirectories(const std::string& dir_path) {
    std::string cur;
    size_t start = 0;
    if (dir_path.rfind("sdmc:/", 0) == 0) {
        cur = "sdmc:/";
        start = 6;
    }
    for (size_t i = start; i <= dir_path.size(); ++i) {
        if (i == dir_path.size() || dir_path[i] == '/') {
            if (i > start) {
                if (!cur.empty() && cur.back() != '/') cur.push_back('/');
                cur += dir_path.substr(start, i - start);
                mkdir(cur.c_str(), 0777);
            }
            start = i + 1;
        }
    }
    return true;
}

bool installZipSmart(const std::string& zip_path,
                     const std::string& original_zip_name,
                     bool protect_configs,
                     ExtractCallback on_progress,
                     InstallReport& report_out,
                     std::string& error_out) {
    unzFile uf = unzOpen64(zip_path.c_str());
    if (!uf) {
        error_out = "Nao foi possivel abrir o arquivo ZIP (arquivo corrompido ou formato nao suportado).";
        return false;
    }

    // Passo 1: Inspecionar todas as entradas do ZIP para detectar onde instalar
    bool has_sd_root_folder = false;
    bool has_nested_nro = false;
    std::set<std::string> top_levels;
    int total_files = 0;

    if (unzGoToFirstFile(uf) == UNZ_OK) {
        do {
            char name_buf[512] = {0};
            unz_file_info64 finfo {};
            if (unzGetCurrentFileInfo64(uf, &finfo, name_buf, sizeof(name_buf) - 1, nullptr, 0, nullptr, 0) != UNZ_OK) {
                break;
            }
            std::string entry(name_buf);
            if (entry.empty() || isMacJunk(entry)) continue;

            if (entry.back() != '/') total_files++;

            std::string seg = toLower(firstSegment(entry));
            top_levels.insert(seg);

            if (seg == "switch" || seg == "atmosphere" || seg == "config" ||
                seg == "saltysd" || seg == "bootloader" || seg == "roms") {
                has_sd_root_folder = true;
            }
            if (endsWith(toLower(entry), ".nro") && entry.find('/') != std::string::npos) {
                has_nested_nro = true;
            }
        } while (unzGoToNextFile(uf) == UNZ_OK);
    }

    if (has_sd_root_folder) {
        report_out.mode = ZipInstallMode::SD_ROOT;
        report_out.target_base = "sdmc:/";
    } else if (top_levels.size() == 1 && has_nested_nro) {
        report_out.mode = ZipInstallMode::SWITCH_DIR;
        report_out.target_base = "sdmc:/switch/";
    } else {
        report_out.mode = ZipInstallMode::PORT_SUBDIR;
        report_out.target_base = "sdmc:/switch/" + sanitizeFolderName(stripExtension(original_zip_name)) + "/";
    }

    ensureDirectories(report_out.target_base);

    // Passo 2: Extrair em streaming (64 KB por chunk)
    static char read_buf[64 * 1024];
    int current_idx = 0;

    if (unzGoToFirstFile(uf) == UNZ_OK) {
        do {
            char name_buf[512] = {0};
            unz_file_info64 finfo {};
            if (unzGetCurrentFileInfo64(uf, &finfo, name_buf, sizeof(name_buf) - 1, nullptr, 0, nullptr, 0) != UNZ_OK) {
                break;
            }
            std::string entry(name_buf);
            if (entry.empty() || isMacJunk(entry)) continue;
            // Protecao contra path traversal
            if (entry.find("..") != std::string::npos) continue;

            std::string full_out = report_out.target_base + entry;
            if (entry.back() == '/') {
                ensureDirectories(full_out);
                continue;
            }

            current_idx++;
            if (on_progress && (current_idx % 5 == 0 || current_idx == total_files || current_idx == 1)) {
                on_progress(current_idx, total_files, entry);
            }

            if (protect_configs && fileExists(full_out) && isProtectedConfigFile(full_out)) {
                report_out.files_skipped++;
                continue;
            }

            auto slash = full_out.find_last_of('/');
            if (slash != std::string::npos) {
                ensureDirectories(full_out.substr(0, slash));
            }

            if (unzOpenCurrentFile(uf) != UNZ_OK) {
                unzClose(uf);
                error_out = "Erro ao abrir entrada interna do ZIP: " + entry;
                return false;
            }

            FILE* out_fp = fopen(full_out.c_str(), "wb");
            if (!out_fp) {
                unzCloseCurrentFile(uf);
                unzClose(uf);
                error_out = "Erro ao gravar arquivo no SD: " + full_out;
                return false;
            }

            int bytes_read = 0;
            while ((bytes_read = unzReadCurrentFile(uf, read_buf, sizeof(read_buf))) > 0) {
                if (fwrite(read_buf, 1, static_cast<size_t>(bytes_read), out_fp) != static_cast<size_t>(bytes_read)) {
                    fclose(out_fp);
                    unzCloseCurrentFile(uf);
                    unzClose(uf);
                    error_out = "Erro de escrita no SD (espaco insuficiente?): " + full_out;
                    return false;
                }
            }

            fclose(out_fp);
            unzCloseCurrentFile(uf);
            if (bytes_read < 0) {
                unzClose(uf);
                error_out = "Erro de descompressao em: " + entry;
                return false;
            }
            report_out.files_extracted++;
        } while (unzGoToNextFile(uf) == UNZ_OK);
    }

    unzClose(uf);
    return true;
}

bool installNroSmart(const std::string& tmp_nro_path,
                     const std::string& original_nro_name,
                     std::string& installed_path_out,
                     std::string& error_out) {
    std::string target_low = toLower(original_nro_name);
    std::string found_existing;

    // Procura se ja existe um .nro com o mesmo nome dentro de sdmc:/switch/*/
    DIR* sw_dir = opendir("sdmc:/switch");
    if (sw_dir) {
        struct dirent* ent = nullptr;
        while ((ent = readdir(sw_dir)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            std::string sub_path = std::string("sdmc:/switch/") + ent->d_name;
            struct stat st {};
            if (stat(sub_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                DIR* sub = opendir(sub_path.c_str());
                if (!sub) continue;
                struct dirent* sub_ent = nullptr;
                while ((sub_ent = readdir(sub)) != nullptr) {
                    if (toLower(sub_ent->d_name) == target_low) {
                        found_existing = sub_path + "/" + sub_ent->d_name;
                        break;
                    }
                }
                closedir(sub);
                if (!found_existing.empty()) break;
            }
        }
        closedir(sw_dir);
    }

    if (!found_existing.empty()) {
        installed_path_out = found_existing;
    } else {
        std::string folder = "sdmc:/switch/" + sanitizeFolderName(stripExtension(original_nro_name));
        ensureDirectories(folder);
        installed_path_out = folder + "/" + original_nro_name;
    }

    if (!copyFileStream(tmp_nro_path, installed_path_out)) {
        error_out = "Falha ao copiar .nro para " + installed_path_out;
        return false;
    }
    return true;
}
