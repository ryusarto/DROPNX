#include "installer.hpp"
#include "miniz.h"

#include <switch.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return suffix.size() <= s.size() && std::equal(suffix.rbegin(), suffix.rend(), s.rbegin());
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
    return (pos == std::string::npos) ? name : name.substr(0, pos);
}

std::string sanitizeFolderName(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') out.push_back(c);
        else if (c == ' ') out.push_back('_');
    }
    return out.empty() ? "installed_app" : out;
}

std::string firstSegment(const std::string& path) {
    auto pos = path.find('/');
    return (pos == std::string::npos) ? path : path.substr(0, pos);
}

bool isMacJunk(const std::string& entry) {
    std::string low = toLower(entry);
    if (low.rfind("__macosx/", 0) == 0 || low.find("/__macosx/") != std::string::npos) return true;
    auto slash = entry.find_last_of('/');
    std::string base = (slash == std::string::npos) ? entry : entry.substr(slash + 1);
    return base.rfind("._", 0) == 0 || base == ".DS_Store";
}

void removePathRecursive(const std::string& path) {
    struct stat st {};
    if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        for (int i = 0; i < 64; ++i) {
            char p[560];
            snprintf(p, sizeof(p), "%s/%02d", path.c_str(), i);
            if (unlink(p) != 0) break;
        }
        rmdir(path.c_str());
    } else {
        remove(path.c_str());
    }
}

void setSwitchConcatAttrIfSplit(const std::string& dst_path) {
    struct stat st {};
    if (stat(dst_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        FsFileSystem* sdmc = fsdevGetDeviceFileSystem("sdmc");
        if (sdmc && dst_path.rfind("sdmc:/", 0) == 0) {
            std::string rel = dst_path.substr(5); // starts with '/'
            fsFsSetConcatenationFileAttribute(sdmc, rel.c_str());
        }
    }
}

bool moveOrCopyFile(const std::string& src_path, const std::string& dst_path) {
    // Tenta rename instantaneo no mesmo volume FAT32 primeiro (funciona p/ arquivo e pasta split!)
    removePathRecursive(dst_path);
    if (rename(src_path.c_str(), dst_path.c_str()) == 0) {
        setSwitchConcatAttrIfSplit(dst_path);
        return true;
    }
    FILE* in = fopen(src_path.c_str(), "rb");
    if (!in) return false;
    FILE* out = fopen(dst_path.c_str(), "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    static char buf[256 * 1024];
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
    remove(src_path.c_str());
    return true;
}

// Virtual multi-part reader for miniz (>4 GB ZIP64 split into 00, 01, 02... on FAT32!)
struct SplitZipState {
    std::string dir;
    std::vector<uint64_t> part_sizes;
    std::vector<uint64_t> part_offsets;
    uint64_t total_size = 0;
    int open_idx = -1;
    FILE* fp = nullptr;

    bool init(const std::string& d) {
        dir = d;
        uint64_t off = 0;
        for (int i = 0; i < 64; ++i) {
            char p[560];
            snprintf(p, sizeof(p), "%s/%02d", d.c_str(), i);
            struct stat st {};
            if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) break;
            part_offsets.push_back(off);
            part_sizes.push_back(static_cast<uint64_t>(st.st_size));
            off += static_cast<uint64_t>(st.st_size);
        }
        total_size = off;
        return !part_sizes.empty();
    }

    ~SplitZipState() {
        if (fp) fclose(fp);
    }
};

size_t splitZipRead(void* pOpaque, mz_uint64 file_ofs, void* pBuf, size_t n) {
    auto* s = static_cast<SplitZipState*>(pOpaque);
    if (!s || file_ofs >= s->total_size || n == 0) return 0;

    auto* dst = static_cast<uint8_t*>(pBuf);
    size_t total_read = 0;
    uint64_t pos = file_ofs;
    while (total_read < n && pos < s->total_size) {
        int idx = 0;
        while (idx + 1 < static_cast<int>(s->part_sizes.size()) && pos >= s->part_offsets[idx + 1]) idx++;
        if (s->open_idx != idx) {
            if (s->fp) fclose(s->fp);
            char p[560];
            snprintf(p, sizeof(p), "%s/%02d", s->dir.c_str(), idx);
            s->fp = fopen(p, "rb");
            if (!s->fp) break;
            s->open_idx = idx;
        }
        uint64_t rel = pos - s->part_offsets[idx];
        fseeko(s->fp, static_cast<off_t>(rel), SEEK_SET);
        uint64_t avail = s->part_sizes[idx] - rel;
        size_t want = (n - total_read < avail) ? (n - total_read) : static_cast<size_t>(avail);
        size_t got = fread(dst + total_read, 1, want, s->fp);
        if (got == 0) break;
        total_read += got;
        pos += got;
    }
    return total_read;
}

std::string resolveRomTargetDir(const std::string& filename, uint64_t size_bytes) {
    std::string low = toLower(filename);
    if (endsWith(low, ".cso")) return "sdmc:/roms/psp/";
    if (endsWith(low, ".chd")) return "sdmc:/switch/nethersx2/games/";
    if (endsWith(low, ".iso")) {
        // PS2 ISOs costumam ter >= 900 MB; PSP ISOs menores vao para roms/psp
        if (size_bytes >= 900ULL * 1024 * 1024) return "sdmc:/switch/nethersx2/games/";
        return "sdmc:/roms/psp/";
    }
    if (endsWith(low, ".rvz") || endsWith(low, ".wbfs")) return "sdmc:/roms/wii/";
    if (endsWith(low, ".gcm") || endsWith(low, ".gcz")) return "sdmc:/roms/gc/";
    if (endsWith(low, ".3ds") || endsWith(low, ".cci")) return "sdmc:/roms/3ds/";
    if (endsWith(low, ".nds")) return "sdmc:/roms/nds/";
    if (endsWith(low, ".n64") || endsWith(low, ".z64") || endsWith(low, ".v64")) return "sdmc:/roms/n64/";
    if (endsWith(low, ".gba")) return "sdmc:/roms/gba/";
    if (endsWith(low, ".gb") || endsWith(low, ".gbc")) return "sdmc:/roms/gbc/";
    if (endsWith(low, ".sfc") || endsWith(low, ".smc")) return "sdmc:/roms/snes/";
    if (endsWith(low, ".nes")) return "sdmc:/roms/nes/";
    if (endsWith(low, ".md") || endsWith(low, ".gen")) return "sdmc:/roms/megadrive/";
    if (endsWith(low, ".pnach")) return "sdmc:/switch/nethersx2/cheats/";
    if (endsWith(low, ".o2r") || endsWith(low, ".otr")) {
        if (low.find("mm") != std::string::npos || low.find("majora") != std::string::npos) {
            return "sdmc:/switch/mmask/mods/";
        }
        return "sdmc:/switch/soh/mods/";
    }
    return "sdmc:/roms/outros/";
}

bool installZipSmart(const std::string& zip_path,
                     const std::string& original_zip_name,
                     bool protect_configs,
                     ExtractCallback on_progress,
                     InstallReport& report_out,
                     std::string& error_out) {
    mz_zip_archive zip_archive {};
    SplitZipState split_state;
    struct stat zst {};
    bool is_split_zip = (stat(zip_path.c_str(), &zst) == 0 && S_ISDIR(zst.st_mode));
    bool opened = false;
    if (is_split_zip) {
        if (split_state.init(zip_path)) {
            zip_archive.m_pIO_opaque = &split_state;
            zip_archive.m_pRead = splitZipRead;
            opened = (mz_zip_reader_init(&zip_archive, split_state.total_size, 0) != MZ_FALSE);
        }
    } else {
        opened = (mz_zip_reader_init_file(&zip_archive, zip_path.c_str(), 0) != MZ_FALSE);
    }
    if (!opened) {
        error_out = "Nao foi possivel abrir o ZIP (corrompido ou nao suportado).";
        return false;
    }

    const mz_uint num_entries = mz_zip_reader_get_num_files(&zip_archive);
    bool has_sd_root_folder = false;
    bool has_nested_nro = false;
    std::set<std::string> top_levels;
    int total_files = 0;

    for (mz_uint i = 0; i < num_entries; ++i) {
        mz_zip_archive_file_stat fstat {};
        if (!mz_zip_reader_file_stat(&zip_archive, i, &fstat)) continue;
        std::string entry(fstat.m_filename);
        if (entry.empty() || isMacJunk(entry)) continue;

        if (!fstat.m_is_directory && entry.back() != '/') total_files++;
        std::string seg = toLower(firstSegment(entry));
        top_levels.insert(seg);

        if (seg == "switch" || seg == "atmosphere" || seg == "config" ||
            seg == "saltysd" || seg == "bootloader" || seg == "roms" || seg == "themes") {
            has_sd_root_folder = true;
        }
        if (endsWith(toLower(entry), ".nro") && entry.find('/') != std::string::npos) {
            has_nested_nro = true;
        }
    }

    if (has_sd_root_folder) {
        report_out.target_path = "sdmc:/";
    } else if (top_levels.size() == 1 && has_nested_nro) {
        report_out.target_path = "sdmc:/switch/";
    } else {
        report_out.target_path = "sdmc:/switch/" + sanitizeFolderName(stripExtension(original_zip_name)) + "/";
    }

    ensureDirectories(report_out.target_path);

    int current_idx = 0;
    for (mz_uint i = 0; i < num_entries; ++i) {
        mz_zip_archive_file_stat fstat {};
        if (!mz_zip_reader_file_stat(&zip_archive, i, &fstat)) continue;

        std::string entry(fstat.m_filename);
        if (entry.empty() || isMacJunk(entry)) continue;
        if (entry.find("..") != std::string::npos) continue;

        std::string full_out = report_out.target_path + entry;
        if (fstat.m_is_directory || entry.back() == '/') {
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
        if (slash != std::string::npos) ensureDirectories(full_out.substr(0, slash));

        if (!mz_zip_reader_extract_to_file(&zip_archive, i, full_out.c_str(), 0)) {
            mz_zip_reader_end(&zip_archive);
            error_out = "Erro ao extrair para o SD: " + entry;
            return false;
        }
        report_out.files_extracted++;
    }

    mz_zip_reader_end(&zip_archive);
    removePathRecursive(zip_path);
    return true;
}

bool installNroSmart(const std::string& tmp_nro_path,
                     const std::string& original_nro_name,
                     InstallReport& report_out,
                     std::string& error_out) {
    std::string target_low = toLower(original_nro_name);
    std::string found_existing;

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
        report_out.target_path = found_existing;
        report_out.note = "Atualizado no local existente";
    } else {
        std::string folder = "sdmc:/switch/" + sanitizeFolderName(stripExtension(original_nro_name));
        ensureDirectories(folder);
        report_out.target_path = folder + "/" + original_nro_name;
        report_out.note = "Novo homebrew instalado";
    }

    if (!moveOrCopyFile(tmp_nro_path, report_out.target_path)) {
        error_out = "Falha ao gravar .nro em " + report_out.target_path;
        return false;
    }
    report_out.files_extracted = 1;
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

SwitchFileKind classifySwitchFile(const std::string& filename) {
    std::string low = toLower(filename);
    if (endsWith(low, ".zip")) return SwitchFileKind::ZIP_ARCHIVE;
    if (endsWith(low, ".nro")) return SwitchFileKind::NRO_HOMEBREW;
    if (endsWith(low, ".ovl")) return SwitchFileKind::OVL_OVERLAY;
    if (endsWith(low, ".nxtheme")) return SwitchFileKind::NXTHEME;
    if (endsWith(low, ".nsp") || endsWith(low, ".xci") ||
        endsWith(low, ".nsz") || endsWith(low, ".xcz")) {
        return SwitchFileKind::SWITCH_PACKAGE;
    }
    static const char* kRomExts[] = {
        ".iso", ".cso", ".chd", ".rvz", ".wbfs", ".gcm", ".gcz",
        ".3ds", ".cci", ".nds", ".n64", ".z64", ".v64",
        ".gba", ".gb", ".gbc", ".sfc", ".smc", ".nes", ".md", ".gen",
        ".pnach", ".o2r", ".otr"
    };
    for (const char* ext : kRomExts) {
        if (endsWith(low, ext)) return SwitchFileKind::ROM_OR_ASSET;
    }
    return SwitchFileKind::UNSUPPORTED;
}

std::string fileKindTag(const std::string& filename, bool is_folder) {
    if (is_folder) return "[DIR]";
    switch (classifySwitchFile(filename)) {
        case SwitchFileKind::ZIP_ARCHIVE:    return "[ZIP]";
        case SwitchFileKind::NRO_HOMEBREW:   return "[NRO]";
        case SwitchFileKind::OVL_OVERLAY:    return "[OVL]";
        case SwitchFileKind::NXTHEME:        return "[THM]";
        case SwitchFileKind::SWITCH_PACKAGE: return "[NSP]";
        case SwitchFileKind::ROM_OR_ASSET:   return "[ROM]";
        default:                             return "[ARQ]";
    }
}

std::string previewInstallTarget(const std::string& filename, uint64_t size_bytes) {
    switch (classifySwitchFile(filename)) {
        case SwitchFileKind::ZIP_ARCHIVE:    return "Auto-detectar ZIP (sdmc:/ ou /switch/)";
        case SwitchFileKind::NRO_HOMEBREW:   return "sdmc:/switch/ (atualiza se ja existir)";
        case SwitchFileKind::OVL_OVERLAY:    return "sdmc:/switch/.overlays/";
        case SwitchFileKind::NXTHEME:        return "sdmc:/themes/";
        case SwitchFileKind::SWITCH_PACKAGE: return "sdmc:/nsp/ (instalar via DBI/Sphaira/Tinfoil)";
        case SwitchFileKind::ROM_OR_ASSET:   return resolveRomTargetDir(filename, size_bytes);
        default:                             return "sdmc:/downloads/";
    }
}

bool installFileSmart(const std::string& tmp_file_path,
                      const std::string& original_filename,
                      uint64_t size_bytes,
                      bool protect_configs,
                      ExtractCallback on_progress,
                      InstallReport& report_out,
                      std::string& error_out) {
    report_out = InstallReport {};
    report_out.kind = classifySwitchFile(original_filename);

    switch (report_out.kind) {
        case SwitchFileKind::ZIP_ARCHIVE:
            return installZipSmart(tmp_file_path, original_filename, protect_configs, on_progress, report_out, error_out);

        case SwitchFileKind::NRO_HOMEBREW:
            return installNroSmart(tmp_file_path, original_filename, report_out, error_out);

        case SwitchFileKind::OVL_OVERLAY: {
            ensureDirectories("sdmc:/switch/.overlays");
            report_out.target_path = "sdmc:/switch/.overlays/" + original_filename;
            if (!moveOrCopyFile(tmp_file_path, report_out.target_path)) {
                error_out = "Falha ao instalar overlay em " + report_out.target_path;
                return false;
            }
            report_out.files_extracted = 1;
            report_out.note = "Overlay pronto no menu Tesla/Ultrahand";
            return true;
        }

        case SwitchFileKind::NXTHEME: {
            ensureDirectories("sdmc:/themes");
            report_out.target_path = "sdmc:/themes/" + original_filename;
            if (!moveOrCopyFile(tmp_file_path, report_out.target_path)) {
                error_out = "Falha ao instalar tema em " + report_out.target_path;
                return false;
            }
            report_out.files_extracted = 1;
            report_out.note = "Tema pronto no NXThemesInstaller";
            return true;
        }

        case SwitchFileKind::SWITCH_PACKAGE: {
            ensureDirectories("sdmc:/nsp");
            report_out.target_path = "sdmc:/nsp/" + original_filename;
            if (!moveOrCopyFile(tmp_file_path, report_out.target_path)) {
                error_out = "Falha ao salvar pacote em " + report_out.target_path;
                return false;
            }
            report_out.files_extracted = 1;
            report_out.note = "Salvo em sdmc:/nsp/ -> instale pelo DBI/Sphaira/Tinfoil";
            return true;
        }

        case SwitchFileKind::ROM_OR_ASSET: {
            std::string dir = resolveRomTargetDir(original_filename, size_bytes);
            ensureDirectories(dir);
            report_out.target_path = dir + original_filename;
            if (!moveOrCopyFile(tmp_file_path, report_out.target_path)) {
                error_out = "Falha ao salvar ROM/asset em " + report_out.target_path;
                return false;
            }
            report_out.files_extracted = 1;
            report_out.note = "ROM/asset instalado automaticamente";
            return true;
        }

        default: {
            ensureDirectories("sdmc:/downloads");
            report_out.target_path = "sdmc:/downloads/" + original_filename;
            if (!moveOrCopyFile(tmp_file_path, report_out.target_path)) {
                error_out = "Falha ao salvar arquivo em " + report_out.target_path;
                return false;
            }
            report_out.files_extracted = 1;
            report_out.note = "Salvo em sdmc:/downloads/";
            return true;
        }
    }
}
