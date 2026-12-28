#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include <curl/curl.h>
#include <switch.h>

#include "dropbox.hpp"
#include "installer.hpp"

namespace {

const char* CONFIG_PATH = "sdmc:/config/dropnx/config.json";
const char* TMP_DIR = "sdmc:/switch/dropnx/tmp";
const char* TMP_FILE = "sdmc:/switch/dropnx/tmp/download.tmp";

const std::vector<std::string> QUICK_FOLDERS = {
    "/Switch/Ports",
    "/Switch/Mods",
    "/Switch/Themes",
    ""
};

std::string fmtSize(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB"};
    double v = static_cast<double>(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 3) {
        v /= 1024.0;
        u++;
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(u == 0 ? 0 : 1) << v << " " << units[u];
    return oss.str();
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool endsWith(const std::string& s, const std::string& suf) {
    return suf.size() <= s.size() && std::equal(suf.rbegin(), suf.rend(), s.rbegin());
}

std::string parentPath(const std::string& path) {
    auto pos = path.find_last_of('/');
    if (pos == std::string::npos || pos == 0) return "";
    return path.substr(0, pos);
}

void drawUI(const std::string& current_path,
            const std::vector<DropboxEntry>& entries,
            int selected,
            bool protect_configs,
            const std::string& status_msg) {
    consoleClear();
    printf("\x1b[1;36m================================================================================\x1b[0m\n");
    printf("\x1b[1;37m  DROPNX v1.0  |  Switch <-> Dropbox Smart Port Installer\x1b[0m\n");
    printf("\x1b[1;36m================================================================================\x1b[0m\n");
    printf(" Pasta: \x1b[1;33m%s\x1b[0m\n", current_path.empty() ? "/" : current_path.c_str());
    printf(" Protecao configs/saves: %s\n",
           protect_configs ? "\x1b[1;32mATIVADA\x1b[0m (nao sobrescreve .ini/.toml/.sav)"
                           : "\x1b[1;31mDESATIVADA\x1b[0m (sobrescreve tudo)");
    printf("--------------------------------------------------------------------------------\n");

    const int visible_rows = 28;
    int start = 0;
    if (selected >= visible_rows) {
        start = selected - visible_rows + 1;
    }

    if (entries.empty()) {
        printf("\n  (Pasta vazia — jogue arquivos .zip ou .nro aqui pelo Dropbox!)\n");
    } else {
        for (int i = start; i < static_cast<int>(entries.size()) && i < start + visible_rows; ++i) {
            const auto& e = entries[i];
            std::string tag = e.is_folder ? "[DIR]" :
                              endsWith(toLower(e.name), ".zip") ? "[ZIP]" :
                              endsWith(toLower(e.name), ".nro") ? "[NRO]" : "[ARQ]";
            std::string sz = e.is_folder ? "" : fmtSize(e.size);
            std::string display_name = e.name.size() > 54 ? e.name.substr(0, 51) + "..." : e.name;

            if (i == selected) {
                printf("\x1b[7m > %-5s %-54s %12s \x1b[0m\n", tag.c_str(), display_name.c_str(), sz.c_str());
            } else {
                const char* color = e.is_folder ? "\x1b[1;34m" :
                                    (tag == "[ZIP]" || tag == "[NRO]") ? "\x1b[1;32m" : "\x1b[0;37m";
                printf("   %s%-5s\x1b[0m %-54s %12s\n", color, tag.c_str(), display_name.c_str(), sz.c_str());
            }
        }
    }

    printf("\x1b[38;1H--------------------------------------------------------------------------------\n");
    printf(" [A] Abrir/Instalar  [B] Voltar  [X] Atualizar  [Y] Protecao  [L/R] Atalhos  [+] Sair\n");
    printf(" Status: \x1b[1;37m%s\x1b[0m", status_msg.c_str());
    consoleUpdate(nullptr);
}

} // namespace

int main(int argc, char* argv[]) {
    consoleInit(nullptr);
    socketInitializeDefault();
    curl_global_init(CURL_GLOBAL_DEFAULT);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    ensureDirectories("sdmc:/config/dropnx");
    ensureDirectories(TMP_DIR);

    DropboxClient client;
    std::string err;
    std::string status = "Carregando configuracao...";
    bool ready = false;

    printf("DROPNX v1.0 — Iniciando...\n");
    consoleUpdate(nullptr);

    if (!client.loadConfig(CONFIG_PATH, err)) {
        printf("\n\x1b[1;31m[ERRO DE CONFIGURACAO]\x1b[0m\n%s\n\n", err.c_str());
        printf("Crie o arquivo %s com as credenciais do seu app Dropbox.\n", CONFIG_PATH);
        printf("Pressione [+] para sair.\n");
        consoleUpdate(nullptr);
    } else if (!client.authenticate(err)) {
        printf("\n\x1b[1;31m[ERRO DE AUTENTICACAO DROPBOX]\x1b[0m\n%s\n\n", err.c_str());
        printf("Verifique o Wi-Fi do Switch e o arquivo %s.\n", CONFIG_PATH);
        printf("Pressione [+] para sair.\n");
        consoleUpdate(nullptr);
    } else {
        ready = true;
    }

    std::string current_path = client.config().root_path;
    int quick_idx = 0;
    bool protect_configs = true;
    std::vector<DropboxEntry> entries;
    int selected = 0;

    auto reload = [&]() {
        status = "Carregando pasta do Dropbox...";
        drawUI(current_path, entries, selected, protect_configs, status);
        std::string lerr;
        if (client.listFolder(current_path, entries, lerr)) {
            selected = 0;
            status = std::to_string(entries.size()) + " item(ns) encontrados.";
        } else {
            status = "ERRO: " + lerr;
        }
        drawUI(current_path, entries, selected, protect_configs, status);
    };

    if (ready) {
        reload();
    }

    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if (kDown & HidNpadButton_Plus) break;
        if (!ready) continue;

        if (kDown & HidNpadButton_AnyDown) {
            if (!entries.empty()) {
                selected = (selected + 1) % static_cast<int>(entries.size());
                drawUI(current_path, entries, selected, protect_configs, status);
            }
        } else if (kDown & HidNpadButton_AnyUp) {
            if (!entries.empty()) {
                selected = (selected - 1 + static_cast<int>(entries.size())) % static_cast<int>(entries.size());
                drawUI(current_path, entries, selected, protect_configs, status);
            }
        } else if (kDown & HidNpadButton_X) {
            reload();
        } else if (kDown & HidNpadButton_Y) {
            protect_configs = !protect_configs;
            drawUI(current_path, entries, selected, protect_configs, status);
        } else if (kDown & HidNpadButton_R) {
            quick_idx = (quick_idx + 1) % static_cast<int>(QUICK_FOLDERS.size());
            current_path = QUICK_FOLDERS[quick_idx];
            reload();
        } else if (kDown & HidNpadButton_L) {
            quick_idx = (quick_idx - 1 + static_cast<int>(QUICK_FOLDERS.size())) % static_cast<int>(QUICK_FOLDERS.size());
            current_path = QUICK_FOLDERS[quick_idx];
            reload();
        } else if (kDown & HidNpadButton_B) {
            std::string par = parentPath(current_path);
            if (par != current_path) {
                current_path = par;
                reload();
            }
        } else if (kDown & HidNpadButton_A) {
            if (entries.empty()) continue;
            const auto target = entries[selected];

            if (target.is_folder) {
                current_path = target.path_display;
                reload();
                continue;
            }

            std::string low_name = toLower(target.name);
            bool is_zip = endsWith(low_name, ".zip");
            bool is_nro = endsWith(low_name, ".nro");

            if (!is_zip && !is_nro) {
                status = "Formato nao instalavel automaticamente (use .zip ou .nro).";
                drawUI(current_path, entries, selected, protect_configs, status);
                continue;
            }

            // 1. Download em streaming
            consoleClear();
            printf("\x1b[1;36m=== BAIXANDO DO DROPBOX ===\x1b[0m\n\n");
            printf(" Arquivo: %s (%s)\n", target.name.c_str(), fmtSize(target.size).c_str());
            printf(" Conectando...\n");
            consoleUpdate(nullptr);

            std::string derr;
            bool ok = client.downloadFile(
                target.path_display,
                TMP_FILE,
                target.size,
                [&](uint64_t dl, uint64_t tot, double speed) {
                    int pct = (tot > 0) ? static_cast<int>((dl * 100) / tot) : 0;
                    printf("\r Progresso: %3d%%  (%s / %s)  %.2f MB/s   ",
                           pct, fmtSize(dl).c_str(), fmtSize(tot).c_str(), speed);
                    consoleUpdate(nullptr);
                },
                derr);

            if (!ok) {
                status = "Falha no download: " + derr;
                drawUI(current_path, entries, selected, protect_configs, status);
                continue;
            }

            printf("\n\n\x1b[1;32mDownload concluido!\x1b[0m Iniciando Smart Installer...\n");
            consoleUpdate(nullptr);

            // 2. Instalacao inteligente
            if (is_zip) {
                InstallReport rep;
                std::string ierr;
                bool iok = installZipSmart(
                    TMP_FILE,
                    target.name,
                    protect_configs,
                    [&](int cur, int tot, const std::string& fname) {
                        std::string short_f = fname.size() > 44 ? "..." + fname.substr(fname.size() - 41) : fname;
                        printf("\r Extraindo %d/%d: %-44s", cur, tot, short_f.c_str());
                        consoleUpdate(nullptr);
                    },
                    rep,
                    ierr);

                remove(TMP_FILE);

                if (iok) {
                    status = "Instalado em " + rep.target_base + " (" +
                             std::to_string(rep.files_extracted) + " arq, " +
                             std::to_string(rep.files_skipped) + " protegidos)";
                } else {
                    status = "Erro na extracao: " + ierr;
                }
            } else if (is_nro) {
                std::string out_path;
                std::string ierr;
                bool iok = installNroSmart(TMP_FILE, target.name, out_path, ierr);
                remove(TMP_FILE);
                if (iok) {
                    status = "NRO instalado/atualizado em: " + out_path;
                } else {
                    status = "Erro ao instalar NRO: " + ierr;
                }
            }

            drawUI(current_path, entries, selected, protect_configs, status);
        }
    }

    curl_global_cleanup();
    socketExit();
    consoleExit(nullptr);
    return 0;
}
