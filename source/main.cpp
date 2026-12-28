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
#include "qrcodegen.h"

namespace {

const char* CONFIG_PATH = "sdmc:/config/dropnx/config.json";
const char* TMP_DIR = "sdmc:/switch/dropnx/tmp";
const char* TMP_FILE = "sdmc:/switch/dropnx/tmp/download.tmp";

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

bool showKeyboard(const char* header, const char* guide, std::string& out_text) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, header);
    swkbdConfigSetGuideText(&kbd, guide);
    swkbdConfigSetStringLenMax(&kbd, 128);

    char buf[129] = {0};
    Result rc = swkbdShow(&kbd, buf, sizeof(buf));
    swkbdClose(&kbd);
    if (R_SUCCEEDED(rc) && buf[0] != '\0') {
        out_text = buf;
        // Trim espacos
        while (!out_text.empty() && (out_text.front() == ' ' || out_text.front() == '\n')) out_text.erase(out_text.begin());
        while (!out_text.empty() && (out_text.back() == ' ' || out_text.back() == '\n')) out_text.pop_back();
        return !out_text.empty();
    }
    return false;
}

void drawQrCode(const std::string& text) {
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
    uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
    bool ok = qrcodegen_encodeText(text.c_str(), temp, qr, qrcodegen_Ecc_LOW,
                                   qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                                   qrcodegen_Mask_AUTO, true);
    if (!ok) {
        printf(" [Erro ao gerar QR Code]\n");
        return;
    }

    int size = qrcodegen_getSize(qr);
    int border = 2;
    int total = size + border * 2;

    // Usa blocos de meia altura UTF-8 (2 linhas de modulos por linha de texto)
    // Fundo branco (47) + texto preto (30) para contraste perfeito na camera
    for (int y = -border; y < size + border; y += 2) {
        printf("  \x1b[30;47m");
        for (int x = -border; x < size + border; ++x) {
            bool top = (x >= 0 && x < size && y >= 0 && y < size) ? qrcodegen_getModule(qr, x, y) : false;
            bool bot = (x >= 0 && x < size && (y + 1) >= 0 && (y + 1) < size) ? qrcodegen_getModule(qr, x, y + 1) : false;
            if (top && bot) {
                printf("\xE2\x96\x88"); // █
            } else if (top && !bot) {
                printf("\xE2\x96\x80"); // ▀
            } else if (!top && bot) {
                printf("\xE2\x96\x84"); // ▄
            } else {
                printf(" ");
            }
        }
        printf("\x1b[0m\n");
    }
    (void)total;
}

bool runGuidedSetup(DropboxClient& client, PadState& pad) {
    // Passo 1: Guia claro na tela para criar o proprio app gratis no Dropbox (sem limite de 500 usuarios)
    std::string app_key;
    std::string err_msg;

    while (appletMainLoop()) {
        consoleClear();
        printf("\x1b[1;36m================================================================================\x1b[0m\n");
        printf("\x1b[1;37m  DROPNX v1.1  |  Configuracao Rapida (100%% no Switch, sem PC!)\x1b[0m\n");
        printf("\x1b[1;36m================================================================================\x1b[0m\n\n");
        printf("  \x1b[1;33mPASSO 1 — Crie seu app gratis no Dropbox (pelo celular, leva 1 minuto):\x1b[0m\n");
        printf("   1. Abra: \x1b[1;32mdropbox.com/developers/apps/create\x1b[0m\n");
        printf("   2. Escolha: \x1b[1;37mScoped access\x1b[0m -> \x1b[1;37mFull Dropbox\x1b[0m -> Nome: \x1b[1;37mDropNX\x1b[0m\n");
        printf("   3. Na aba \x1b[1;37mPermissions\x1b[0m (Escopos individuais), marque APENAS:\n");
        printf("      [x] files.metadata.read   e   [x] files.content.read\n");
        printf("      (NAO marque nada em Team/Equipe!) -> clique em \x1b[1;37mSalvar\x1b[0m\n");
        printf("   4. Na aba \x1b[1;37mSettings\x1b[0m (Configuracoes), copie a sua \x1b[1;32mApp key\x1b[0m.\n\n");
        printf("  ----------------------------------------------------------------------------\n");
        printf("   \x1b[1;36m[A]\x1b[0m Digitar minha App key (gera o QR Code na hora)\n");
        printf("   \x1b[1;31m[+]\x1b[0m Sair\n\n");
        if (!err_msg.empty()) {
            printf("  \x1b[1;31mAviso: %s\x1b[0m\n", err_msg.c_str());
        }
        consoleUpdate(nullptr);

        while (appletMainLoop()) {
            padUpdate(&pad);
            u64 kDown = padGetButtonsDown(&pad);
            if (kDown & HidNpadButton_Plus) return false;
            if (kDown & HidNpadButton_A) {
                if (showKeyboard("Dropbox App Key", "Cole/digite sua App key (ex: 9x8y7z...)", app_key)) {
                    break;
                }
            }
        }
        if (app_key.empty()) continue;

        // Passo 2: Gerar par PKCE + exibir QR Code na tela do Switch
        std::string verifier, challenge;
        DropboxClient::generatePkcePair(verifier, challenge);
        std::string auth_url = DropboxClient::buildPkceAuthUrl(app_key, challenge);

        consoleClear();
        printf("\x1b[1;36m  PASSO 2 — Escaneie o QR Code no celular e autorize o Dropbox:\x1b[0m\n\n");
        drawQrCode(auth_url);
        printf("\n  1. Aponte a camera do celular para o QR Code acima\n");
        printf("  2. Clique em \x1b[1;32mPermitir\x1b[0m -> copie o codigo que aparecer no celular\n");
        printf("  3. Aperte \x1b[1;36m[A]\x1b[0m para digitar o codigo no Switch  |  \x1b[1;33m[B]\x1b[0m Voltar  |  \x1b[1;31m[+]\x1b[0m Sair\n");
        consoleUpdate(nullptr);

        bool retry_step1 = false;
        while (appletMainLoop()) {
            padUpdate(&pad);
            u64 kDown = padGetButtonsDown(&pad);
            if (kDown & HidNpadButton_Plus) return false;
            if (kDown & HidNpadButton_B) {
                retry_step1 = true;
                break;
            }
            if (kDown & HidNpadButton_A) {
                std::string auth_code;
                if (!showKeyboard("Codigo do Dropbox", "Digite o codigo mostrado no celular", auth_code)) {
                    continue;
                }

                consoleClear();
                printf("\n  Conectando ao Dropbox (OAuth PKCE)...\n");
                consoleUpdate(nullptr);

                std::string err;
                if (client.exchangePkceCode(app_key, auth_code, verifier, "", err)) {
                    std::string serr;
                    client.saveConfig(CONFIG_PATH, serr);
                    return true;
                } else {
                    err_msg = err;
                    retry_step1 = true;
                    break;
                }
            }
        }
        if (retry_step1) continue;
    }
    return false;
}

void drawUI(const std::string& current_path,
            const std::vector<DropboxEntry>& entries,
            int selected,
            bool protect_configs,
            const std::string& status_msg) {
    consoleClear();
    printf("\x1b[1;36m================================================================================\x1b[0m\n");
    printf("\x1b[1;37m  DROPNX v1.1  |  Switch <-> Dropbox Smart Port Installer\x1b[0m\n");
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
    printf(" [A] Abrir/Instalar [B] Voltar [X] Atualizar [Y] Protecao [-] Trocar Conta [+] Sair\n");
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
    bool ready = false;

    printf("DROPNX v1.1 — Iniciando...\n");
    consoleUpdate(nullptr);

    if (client.loadConfig(CONFIG_PATH, err) && client.authenticate(err)) {
        ready = true;
    } else {
        // Sem config.json ou token invalido -> abre assistente QR Code no proprio Switch!
        ready = runGuidedSetup(client, pad);
    }

    std::string current_path = client.config().root_path;
    bool protect_configs = true;
    std::vector<DropboxEntry> entries;
    int selected = 0;
    std::string status = "Pronto.";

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

    while (appletMainLoop() && ready) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if (kDown & HidNpadButton_Plus) break;

        if (kDown & HidNpadButton_Minus) {
            if (runGuidedSetup(client, pad)) {
                current_path = client.config().root_path;
                reload();
            } else {
                drawUI(current_path, entries, selected, protect_configs, status);
            }
            continue;
        }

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
