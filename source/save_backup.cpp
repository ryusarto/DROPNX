#include "save_backup.hpp"

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sstream>
#include <sys/stat.h>
#include <vector>

#include <switch.h>

#include "miniz.h"

namespace {

struct SaveTarget {
    u64 title_id = 0;
    AccountUid uid = {};
    std::string display_name;
    std::string zip_name;
};

std::string sanitizeFilename(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        if (c < 32 || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.size() > 64) out.resize(64);
    return out;
}

std::string resolveGameName(u64 title_id, bool ns_ok) {
    char tid_hex[24];
    snprintf(tid_hex, sizeof(tid_hex), "%016lX", title_id);

    if (ns_ok) {
        auto* ctrl = static_cast<NsApplicationControlData*>(calloc(1, sizeof(NsApplicationControlData)));
        if (ctrl) {
            u64 actual = 0;
            Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                                    title_id, ctrl, sizeof(NsApplicationControlData), &actual);
            if (R_SUCCEEDED(rc)) {
                NacpLanguageEntry* lang = nullptr;
                if (R_SUCCEEDED(nacpGetLanguageEntry(&ctrl->nacp, &lang)) && lang && lang->name[0] != '\0') {
                    std::string clean = sanitizeFilename(lang->name);
                    free(ctrl);
                    if (!clean.empty()) return clean;
                }
            }
            free(ctrl);
        }
    }
    return std::string(tid_hex);
}

bool addDirToZipRecursive(mz_zip_archive& zip, const std::string& fs_dir, const std::string& zip_prefix, int& file_count) {
    DIR* d = opendir(fs_dir.c_str());
    if (!d) return true;

    struct dirent* ent = nullptr;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

        std::string full_path = fs_dir + "/" + ent->d_name;
        std::string rel_path = zip_prefix.empty() ? std::string(ent->d_name) : (zip_prefix + "/" + ent->d_name);

        struct stat st = {};
        if (stat(full_path.c_str(), &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            if (!addDirToZipRecursive(zip, full_path, rel_path, file_count)) {
                closedir(d);
                return false;
            }
        } else if (S_ISREG(st.st_mode)) {
            if (!mz_zip_writer_add_file(&zip, rel_path.c_str(), full_path.c_str(), nullptr, 0, MZ_DEFAULT_COMPRESSION)) {
                closedir(d);
                return false;
            }
            file_count++;
        }
    }
    closedir(d);
    return true;
}

bool zipMountedSave(const std::string& out_zip_path, int& files_added) {
    files_added = 0;
    remove(out_zip_path.c_str());

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_file(&zip, out_zip_path.c_str(), 0)) {
        return false;
    }

    bool ok = addDirToZipRecursive(zip, "save:", "", files_added);
    if (ok) {
        ok = mz_zip_writer_finalize_archive(&zip) != 0;
    }
    mz_zip_writer_end(&zip);

    if (!ok || files_added == 0) {
        remove(out_zip_path.c_str());
        return false;
    }
    return true;
}

} // namespace

bool runSwitchSavesBackup(const std::string& tmp_dir,
                          SaveUploadFn upload_fn,
                          SaveProgressFn progress_fn,
                          SaveBackupStats& stats_out,
                          std::string& error_out) {
    stats_out = {};

    FsSaveDataInfoReader reader;
    Result rc = fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User);
    if (R_FAILED(rc)) {
        error_out = "Nao foi possivel abrir lista de saves do Switch.";
        return false;
    }

    bool ns_ok = R_SUCCEEDED(nsInitialize());

    std::vector<SaveTarget> targets;
    FsSaveDataInfo info;
    s64 total_read = 0;
    while (R_SUCCEEDED(fsSaveDataInfoReaderRead(&reader, &info, 1, &total_read)) && total_read > 0) {
        if (info.save_data_type != FsSaveDataType_Account) continue;
        if (info.application_id == 0) continue;

        SaveTarget t;
        t.title_id = info.application_id;
        t.uid = info.uid;
        t.display_name = resolveGameName(info.application_id, ns_ok);

        char tid_hex[24];
        snprintf(tid_hex, sizeof(tid_hex), "%016lX", info.application_id);
        t.zip_name = t.display_name + "_" + tid_hex + ".zip";
        targets.push_back(t);
    }

    fsSaveDataInfoReaderClose(&reader);
    if (ns_ok) nsExit();

    stats_out.total_found = static_cast<int>(targets.size());
    if (targets.empty()) {
        error_out = "Nenhum save de usuario encontrado neste Switch.";
        return false;
    }

    std::string tmp_zip = tmp_dir + "/save_backup.zip";
    for (int i = 0; i < static_cast<int>(targets.size()); ++i) {
        const auto& t = targets[i];

        if (progress_fn && !progress_fn(i + 1, stats_out.total_found, t.display_name, "Compactando save...")) {
            stats_out.cancelled = true;
            break;
        }

        if (R_FAILED(fsdevMountSaveData("save", t.title_id, t.uid))) {
            stats_out.failed++;
            continue;
        }

        int files_added = 0;
        bool zipped = zipMountedSave(tmp_zip, files_added);
        fsdevUnmountDevice("save");

        if (!zipped) {
            // Empty save or unreadable; skip cleanly
            continue;
        }

        if (progress_fn && !progress_fn(i + 1, stats_out.total_found, t.display_name, "Enviando para a nuvem...")) {
            remove(tmp_zip.c_str());
            stats_out.cancelled = true;
            break;
        }

        std::string uerr;
        if (upload_fn(t.zip_name, tmp_zip, uerr)) {
            stats_out.uploaded_ok++;
        } else {
            stats_out.failed++;
            error_out = uerr;
            // Stop immediately on auth/scope errors so user sees the exact reason
            if (uerr.find("403") != std::string::npos ||
                uerr.find("401") != std::string::npos ||
                uerr.find("scope") != std::string::npos ||
                uerr.find("permiss") != std::string::npos) {
                remove(tmp_zip.c_str());
                return false;
            }
        }
        remove(tmp_zip.c_str());
    }

    return stats_out.uploaded_ok > 0 || stats_out.cancelled;
}
