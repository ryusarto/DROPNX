#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <string>
#include <sys/statvfs.h>
#include <vector>

#include <curl/curl.h>
#include <switch.h>

#include "dropbox.hpp"
#include "gfx.h"
#include "home_installer.hpp"
#include "installer.hpp"
#include "qrcodegen.h"
#include "rar_extract.hpp"
#include "save_backup.hpp"
#include "self_update.hpp"
#include "video_player.hpp"
#include "zip_extract.h"

namespace {

const char* CONFIG_PATH = "sdmc:/config/dropnx/config.json";
const char* TMP_DIR = "sdmc:/switch/dropnx/tmp";
const char* TMP_FILE = "sdmc:/switch/dropnx/tmp/download.tmp";
const char* APP_CUR_VER = "2.0.0";
const char* GITHUB_REPO = "ryusarto/DROPNX";
constexpr uint64_t FAT32_MAX_BYTES = 4294967295ULL; // 4 GiB - 1
constexpr int VISIBLE_ROWS = 9;
SelfUpdateInfo g_self_update;
std::string g_self_nro_path = "sdmc:/switch/dropnx/DropNX.nro";

// Authentic Dropbox Desktop/Web Light Palette
inline uint32_t DB_SIDEBAR()   { return gfx_rgb(247, 245, 242); } // #F7F5F2 Dropbox warm stone sidebar
inline uint32_t DB_BG()        { return gfx_rgb(255, 255, 255); } // #FFFFFF clean white canvas
inline uint32_t DB_BLUE()      { return gfx_rgb(0, 97, 255);    } // #0061FF Dropbox brand blue
inline uint32_t DB_SEL_BG()    { return gfx_rgb(237, 244, 255); } // #EDF4FF subtle blue row highlight
inline uint32_t DB_HOVER_SB()  { return gfx_rgb(235, 231, 225); } // #EBE7E1 active sidebar item
inline uint32_t DB_TEXT()      { return gfx_rgb(30, 25, 25);    } // #1E1919 Dropbox obsidian ink
inline uint32_t DB_MUTED()     { return gfx_rgb(115, 108, 100); } // #736C64 warm muted grey
inline uint32_t DB_BORDER()    { return gfx_rgb(231, 229, 228); } // #E7E5E4 hairline divider
inline uint32_t DB_GREEN()     { return gfx_rgb(15, 123, 63);   } // #0F7B3F status ok
inline uint32_t DB_RED()       { return gfx_rgb(197, 34, 31);   } // #C5221F error red
inline uint32_t DB_AMBER()     { return gfx_rgb(180, 105, 14);  } // #B4690E archive accent
inline uint32_t DB_OVERLAY()   { return gfx_rgba(30, 25, 25, 155); }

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

uint64_t getSdFreeBytes() {
    struct statvfs st;
    if (statvfs("sdmc:/", &st) != 0) return 0;
    return static_cast<uint64_t>(st.f_bavail) * static_cast<uint64_t>(st.f_frsize);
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
        while (!out_text.empty() && (out_text.front() == ' ' || out_text.front() == '\n')) out_text.erase(out_text.begin());
        while (!out_text.empty() && (out_text.back() == ' ' || out_text.back() == '\n')) out_text.pop_back();
        return !out_text.empty();
    }
    return false;
}

void drawQrCodeGfx(const std::string& text, int cx, int cy, int max_px) {
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
    uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
    if (!qrcodegen_encodeText(text.c_str(), temp, qr, qrcodegen_Ecc_LOW,
                              qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                              qrcodegen_Mask_AUTO, true)) {
        gfx_text_centered(cx, cy, 18.0f, DB_RED(), "Erro ao gerar QR Code");
        return;
    }

    int size = qrcodegen_getSize(qr);
    int border = 3;
    int total_mod = size + border * 2;
    int cell = max_px / total_mod;
    if (cell < 3) cell = 3;
    int draw_w = total_mod * cell;
    int ox = cx - draw_w / 2;
    int oy = cy - draw_w / 2;

    gfx_rounded_rect(ox - 8, oy - 8, draw_w + 16, draw_w + 16, 10, DB_BG());
    gfx_rounded_rect_outline(ox - 8, oy - 8, draw_w + 16, draw_w + 16, 10, 1, DB_BORDER());

    uint32_t black = gfx_rgb(0, 0, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (qrcodegen_getModule(qr, x, y)) {
                gfx_rect(ox + (x + border) * cell, oy + (y + border) * cell, cell, cell, black);
            }
        }
    }
}

void drawDropboxChrome(const std::string& current_path, bool protect_configs) {
    gfx_clear(DB_BG());

    // Left Warm-Stone Sidebar (authentic Dropbox layout)
    int sb_w = 240;
    gfx_rect(0, 0, sb_w, GFX_H, DB_SIDEBAR());
    gfx_vline(sb_w, 0, GFX_H, DB_BORDER());

    // Dropbox brand mark + title
    gfx_icon_dropbox_box(24, 20, 32, DB_BLUE());
    gfx_text(68, 22, 23.0f, DB_TEXT(), "DropNX");

    // Sidebar nav items
    gfx_rounded_rect(14, 82, sb_w - 28, 40, 8, DB_HOVER_SB());
    gfx_icon_folder(28, 93, 18, DB_TEXT());
    gfx_text(58, 93, 16.0f, DB_TEXT(), "Todos os arquivos");

    gfx_circle(37, 148, 6, protect_configs ? DB_GREEN() : DB_RED());
    gfx_text(58, 139, 15.0f, DB_MUTED(), protect_configs ? "Proteção: ON [Y]" : "Proteção: OFF [Y]");

    gfx_text(28, 184, 15.0f, DB_MUTED(), "[-] Trocar conta");

    // One-click Save Backup button (creates/reuses "/Switch Saves Backup")
    gfx_rounded_rect(18, 232, sb_w - 36, 44, 8, DB_BLUE());
    gfx_text_centered(18 + (sb_w - 36) / 2, 245, 15.0f, DB_BG(), "[ZR] Backup Saves");

    // Bottom SD storage panel
    gfx_hline(20, 560, sb_w - 40, DB_BORDER());
    gfx_text(24, 578, 15.0f, DB_TEXT(), "Cartão SD");
    std::string free_s = fmtSize(getSdFreeBytes()) + " disponíveis";
    gfx_text(24, 602, 14.0f, DB_MUTED(), free_s.c_str());
    gfx_rounded_rect(24, 628, sb_w - 48, 6, 3, DB_BORDER());
    gfx_rounded_rect(24, 628, (sb_w - 48) * 65 / 100, 6, 3, DB_BLUE());

    // Top White Header with Breadcrumb + Primary Dropbox Blue Action Button
    int main_x = sb_w;
    int main_w = GFX_W - main_x;
    gfx_hline(main_x, 72, main_w, DB_BORDER());

    std::string crumb = current_path.empty() ? "Dropbox / Todos os arquivos" : ("Dropbox" + current_path);
    gfx_text_clipped(main_x + 28, 24, main_w - 230, 22.0f, DB_TEXT(), crumb.c_str());

    // Primary Blue Dropbox Button "[X] Atualizar"
    gfx_rounded_rect(GFX_W - 178, 18, 150, 38, 8, DB_BLUE());
    gfx_text_centered(GFX_W - 103, 28, 16.0f, DB_BG(), "[X] Atualizar");
}

void drawUI(const std::string& current_path,
            const std::vector<DropboxEntry>& entries,
            int selected,
            bool protect_configs,
            const std::string& status_msg) {
    gfx_begin_frame();
    drawDropboxChrome(current_path, protect_configs);

    int main_x = 240;
    int main_w = GFX_W - main_x;
    int list_y = 84;

    // Column Header Row
    gfx_text(main_x + 68, list_y + 8, 15.0f, DB_MUTED(), "Nome");
    gfx_text(main_x + main_w - 260, list_y + 8, 15.0f, DB_MUTED(), "Tipo");
    gfx_text(main_x + main_w - 135, list_y + 8, 15.0f, DB_MUTED(), "Tamanho");
    gfx_hline(main_x + 24, list_y + 36, main_w - 48, DB_BORDER());

    int start = 0;
    if (selected >= VISIBLE_ROWS) start = selected - VISIBLE_ROWS + 1;

    if (entries.empty()) {
        gfx_text_centered(main_x + main_w / 2, 360, 18.0f, DB_MUTED(),
                          "Esta pasta está vazia — adicione arquivos no seu Dropbox.");
    } else {
        int row_h = 56;
        for (int i = start; i < static_cast<int>(entries.size()) && i < start + VISIBLE_ROWS; ++i) {
            int r = i - start;
            int ry = list_y + 42 + r * row_h;
            const auto& e = entries[i];
            bool sel = (i == selected);
            std::string tag = isVideoFile(e.name) ? "[VID]" : fileKindTag(e.name, e.is_folder);
            std::string sz = e.is_folder ? "—" : fmtSize(e.size);

            if (sel) {
                gfx_rounded_rect(main_x + 18, ry, main_w - 36, row_h - 4, 8, DB_SEL_BG());
                gfx_rect(main_x + 18, ry + 6, 4, row_h - 16, DB_BLUE());
            } else {
                gfx_hline(main_x + 28, ry + row_h - 2, main_w - 56, DB_BORDER());
            }

            // Classic Dropbox blue folder or file icon
            if (e.is_folder) {
                gfx_icon_folder(main_x + 34, ry + 15, 22, DB_BLUE());
            } else {
                bool is_arch = (tag == "[ZIP]");
                uint32_t ic = (tag == "[NSP]" || tag == "[ROM]") ? DB_AMBER()
                            : (tag != "[ARQ]") ? DB_BLUE() : DB_MUTED();
                gfx_icon_file(main_x + 34, ry + 14, 24, ic, is_arch);
            }

            // Filename
            gfx_text_clipped(main_x + 70, ry + 16, main_w - 345, 17.0f, DB_TEXT(), e.name.c_str());

            // Type badge
            gfx_rounded_rect(main_x + main_w - 264, ry + 14, 68, 24, 6, sel ? DB_BG() : DB_SIDEBAR());
            gfx_text_centered(main_x + main_w - 230, ry + 18, 13.0f, sel ? DB_BLUE() : DB_MUTED(), tag.c_str());

            // Size
            gfx_text(main_x + main_w - 135, ry + 17, 15.0f, DB_MUTED(), sz.c_str());
        }

        if (static_cast<int>(entries.size()) > VISIBLE_ROWS) {
            int track_h = VISIBLE_ROWS * row_h - 12;
            int thumb_h = std::max(28, (track_h * VISIBLE_ROWS) / static_cast<int>(entries.size()));
            int thumb_y = list_y + 44 + ((track_h - thumb_h) * start) / std::max(1, static_cast<int>(entries.size()) - VISIBLE_ROWS);
            gfx_rounded_rect(GFX_W - 12, thumb_y, 4, thumb_h, 2, DB_BLUE());
        }
    }

    // Bottom footer bar
    gfx_hline(main_x, 636, main_w, DB_BORDER());
    std::string dest_preview = "-";
    if (!entries.empty() && !entries[selected].is_folder) {
        dest_preview = isVideoFile(entries[selected].name)
            ? "Streaming de vídeo direto (FFmpeg 720p)"
            : previewInstallTarget(entries[selected].name, entries[selected].size);
    }
    std::string bottom_top = "Destino auto: " + dest_preview + "   •   " + status_msg;
    gfx_text_clipped(main_x + 28, 648, main_w - 56, 15.0f, DB_BLUE(), bottom_top.c_str());
    gfx_text(main_x + 28, 678, 15.0f, DB_MUTED(),
             "[A] Abrir/Instalar  [B] Voltar  [X] Atualizar  [Y] Proteção  [ZR] Saves  [ZL] Update  [-] Conta  [+] Sair");

    gfx_end_frame();
}

void drawDropboxModal(const std::string& title, const std::string& l1, const std::string& l2,
                      double pct, uint32_t accent, const std::string& hint) {
    gfx_begin_frame();
    drawDropboxChrome("", true);
    gfx_rect(0, 0, GFX_W, GFX_H, DB_OVERLAY());

    int mw = 680, mh = 248;
    int mx = (GFX_W - mw) / 2;
    int my = (GFX_H - mh) / 2;
    gfx_rounded_rect(mx, my, mw, mh, 14, DB_BG());
    gfx_rounded_rect_outline(mx, my, mw, mh, 14, 2, accent);

    gfx_text_clipped(mx + 28, my + 24, mw - 56, 22.0f, DB_TEXT(), title.c_str());
    if (!l1.empty()) gfx_text_clipped(mx + 28, my + 66, mw - 56, 16.0f, DB_MUTED(), l1.c_str());
    if (!l2.empty()) gfx_text_clipped(mx + 28, my + 94, mw - 56, 15.0f, DB_MUTED(), l2.c_str());

    if (pct >= 0.0) {
        int bx = mx + 28, by = my + 140, bw = mw - 56, bh = 14;
        gfx_rounded_rect(bx, by, bw, bh, 7, DB_SIDEBAR());
        int fill = static_cast<int>((bw * std::clamp(pct, 0.0, 100.0)) / 100.0);
        if (fill > 0) gfx_rounded_rect(bx, by, fill, bh, 7, accent);
    }

    if (!hint.empty()) gfx_text(mx + 28, my + mh - 40, 15.0f, DB_BLUE(), hint.c_str());
    gfx_end_frame();
}

bool runGuidedSetup(DropboxClient& client, PadState& pad) {
    std::string app_key;
    std::string err_msg;

    while (appletMainLoop()) {
        gfx_begin_frame();
        gfx_clear(DB_SIDEBAR());

        int cw = 880, ch = 520;
        int cx = (GFX_W - cw) / 2, cy = (GFX_H - ch) / 2;
        gfx_rounded_rect(cx, cy, cw, ch, 16, DB_BG());
        gfx_rounded_rect_outline(cx, cy, cw, ch, 16, 1, DB_BORDER());

        gfx_icon_dropbox_box(cx + 36, cy + 30, 34, DB_BLUE());
        gfx_text(cx + 84, cy + 34, 26.0f, DB_TEXT(), "DropNX — Conectar ao Dropbox");
        gfx_hline(cx + 36, cy + 84, cw - 72, DB_BORDER());

        gfx_text(cx + 36, cy + 104, 18.0f, DB_BLUE(), "PASSO 1 — Crie seu app grátis no Dropbox (1 min no celular):");
        gfx_text(cx + 44, cy + 142, 16.0f, DB_TEXT(), "1. Abra dropbox.com/developers/apps/create");
        gfx_text(cx + 44, cy + 174, 16.0f, DB_TEXT(), "2. Escolha: Scoped access -> Full Dropbox -> Nome: DropNX");
        gfx_text(cx + 44, cy + 206, 16.0f, DB_TEXT(), "3. Em Permissions, marque: files.metadata.read, files.content.read e files.content.write");
        gfx_text(cx + 44, cy + 238, 16.0f, DB_TEXT(), "4. Clique em Salvar -> aba Settings -> copie sua App key");
        gfx_text(cx + 44, cy + 270, 16.0f, DB_TEXT(), "5. Aperte [A] abaixo para gerar o QR Code de login.");

        if (!err_msg.empty()) {
            gfx_rounded_rect(cx + 36, cy + 320, cw - 72, 44, 8, gfx_rgb(253, 237, 237));
            gfx_text_clipped(cx + 52, cy + 333, cw - 104, 15.0f, DB_RED(), ("Aviso: " + err_msg).c_str());
        }

        gfx_rounded_rect(cx + 36, cy + ch - 82, 420, 48, 8, DB_BLUE());
        gfx_text_centered(cx + 36 + 210, cy + ch - 67, 17.0f, DB_BG(), "[A] Digitar minha App key (gerar QR)");

        gfx_rounded_rect(cx + cw - 176, cy + ch - 82, 140, 48, 8, DB_SIDEBAR());
        gfx_text_centered(cx + cw - 106, cy + ch - 67, 17.0f, DB_TEXT(), "[+] Sair");

        gfx_end_frame();

        while (appletMainLoop()) {
            padUpdate(&pad);
            u64 kDown = padGetButtonsDown(&pad);
            if (kDown & HidNpadButton_Plus) return false;
            if (kDown & HidNpadButton_A) {
                if (showKeyboard("Dropbox App Key", "Cole/digite sua App key", app_key)) {
                    break;
                }
            }
            svcSleepThread(16000000ULL);
        }
        if (app_key.empty()) continue;

        std::string verifier, challenge;
        DropboxClient::generatePkcePair(verifier, challenge);
        std::string auth_url = DropboxClient::buildPkceAuthUrl(app_key, challenge);

        gfx_begin_frame();
        gfx_clear(DB_SIDEBAR());
        int qw = 920, qh = 520;
        int qx = (GFX_W - qw) / 2, qy = (GFX_H - qh) / 2;
        gfx_rounded_rect(qx, qy, qw, qh, 16, DB_BG());
        gfx_rounded_rect_outline(qx, qy, qw, qh, 16, 1, DB_BORDER());

        gfx_icon_dropbox_box(qx + 36, qy + 28, 30, DB_BLUE());
        gfx_text(qx + 80, qy + 30, 24.0f, DB_TEXT(), "PASSO 2 — Escaneie o QR Code no celular");

        drawQrCodeGfx(auth_url, qx + 210, qy + 280, 290);

        int rx = qx + 400;
        gfx_text(rx, qy + 132, 17.0f, DB_TEXT(), "1. Aponte a câmera do celular para o QR Code");
        gfx_text(rx, qy + 172, 17.0f, DB_TEXT(), "2. Clique em 'Permitir' no Dropbox");
        gfx_text(rx, qy + 212, 17.0f, DB_TEXT(), "3. Copie o código exibido no celular");
        gfx_text(rx, qy + 252, 17.0f, DB_TEXT(), "4. Aperte [A] para digitar o código aqui");

        gfx_rounded_rect(rx, qy + 312, 300, 48, 8, DB_BLUE());
        gfx_text_centered(rx + 150, qy + 327, 17.0f, DB_BG(), "[A] Digitar código");
        gfx_text(rx, qy + 420, 15.0f, DB_MUTED(), "[B] Voltar    |    [+] Sair");
        gfx_end_frame();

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
                if (!showKeyboard("Código do Dropbox", "Digite o código mostrado no celular", auth_code)) {
                    continue;
                }
                drawDropboxModal("Conectando ao Dropbox...", "Validando token OAuth PKCE...", "", -1.0, DB_BLUE(), "");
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
            svcSleepThread(16000000ULL);
        }
        if (retry_step1) continue;
    }
    return false;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc > 0 && argv[0] && argv[0][0] != '\0') g_self_nro_path = argv[0];

    romfsInit();
    gfx_init();
    static const SocketInitConfig sock_cfg = {
        .tcp_tx_buf_size     = 0x80000,   // 512 KB
        .tcp_rx_buf_size     = 0x100000,  // 1 MB
        .tcp_tx_buf_max_size = 0x100000,  // 1 MB
        .tcp_rx_buf_max_size = 0x400000,  // 4 MB (alta velocidade Wi-Fi 5 GHz)
        .udp_tx_buf_size     = 0x2400,
        .udp_rx_buf_size     = 0xA500,
        .sb_efficiency       = 8,
        .num_bsd_sessions    = 3,
        .bsd_service_type    = BsdServiceType_User,
    };
    socketInitialize(&sock_cfg);
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    appletSetMediaPlaybackState(true);
    appletSetAutoSleepDisabled(true);
    curl_global_init(CURL_GLOBAL_DEFAULT);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    ensureDirectories("sdmc:/config/dropnx");
    ensureDirectories(TMP_DIR);

    DropboxClient client;
    std::string err;
    bool ready = false;

    drawDropboxModal("Iniciando DropNX v2.0...", "Verificando atualizações e conectando ao Dropbox...", "", -1.0, DB_BLUE(), "");
    checkGithubSelfUpdate(GITHUB_REPO, APP_CUR_VER, g_self_update);

    if (client.loadConfig(CONFIG_PATH, err) && client.authenticate(err)) {
        ready = true;
    } else {
        ready = runGuidedSetup(client, pad);
    }

    std::string current_path = client.config().root_path;
    bool protect_configs = true;
    std::vector<DropboxEntry> entries;
    int selected = 0;
    std::string status = "Pronto";

    auto reload = [&]() {
        drawDropboxModal("Carregando Dropbox...", current_path.empty() ? "/" : current_path, "", -1.0, DB_BLUE(), "");
        std::string lerr;
        if (client.listFolder(current_path, entries, lerr)) {
            selected = 0;
            status = std::to_string(entries.size()) + " item(ns)";
        } else {
            status = "ERRO: " + lerr;
        }
        drawUI(current_path, entries, selected, protect_configs, status);
    };

    if (ready) reload();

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
        } else if (kDown & HidNpadButton_ZL) {
            drawDropboxModal("Auto-Update DropNX", "Verificando GitHub Releases...", "", -1.0, DB_BLUE(), "");
            checkGithubSelfUpdate(GITHUB_REPO, APP_CUR_VER, g_self_update);
            if (g_self_update.available) {
                std::string uerr;
                bool uok = applyGithubSelfUpdate(
                    g_self_update, g_self_nro_path,
                    [](uint64_t dl, uint64_t tot) {
                        double pct = (tot > 0) ? (static_cast<double>(dl) * 100.0 / tot) : 0.0;
                        drawDropboxModal("Atualizando DropNX...", "Baixando " + g_self_update.latest_version, g_self_nro_path, pct, DB_GREEN(), "");
                    }, uerr);
                status = uok ? ("Atualizado para " + g_self_update.latest_version + "! Feche (+) e reabra.") : ("Update erro: " + uerr);
            } else {
                status = std::string("DropNX já está na última versão (v") + APP_CUR_VER + ").";
            }
            drawUI(current_path, entries, selected, protect_configs, status);
        } else if (kDown & HidNpadButton_ZR) {
            std::string root_base = client.config().root_path;
            std::string backup_dir = root_base + "/Switch Saves Backup";
            drawDropboxModal("Backup de Saves do Switch", "Verificando pasta '" + backup_dir + "' no Dropbox...",
                             "Se já existir, será feito backup rápido atualizando os saves.", -1.0, DB_BLUE(), "");
            std::string berr;
            if (!client.ensureFolder(backup_dir, berr)) {
                status = "Backup falhou: " + berr;
                drawUI(current_path, entries, selected, protect_configs, status);
                continue;
            }
            SaveBackupStats stats;
            bool ok = runSwitchSavesBackup(
                TMP_DIR,
                [&](const std::string& zip_name, const std::string& local_zip, std::string& uerr) {
                    return client.uploadFile(backup_dir + "/" + zip_name, local_zip, uerr);
                },
                [&](int cur, int tot, const std::string& game, const std::string& stage) {
                    padUpdate(&pad);
                    if (padGetButtonsDown(&pad) & HidNpadButton_B) return false;
                    double pct = (tot > 0) ? (static_cast<double>(cur) * 100.0 / static_cast<double>(tot)) : 0.0;
                    drawDropboxModal("Backup de Saves (" + std::to_string(cur) + "/" + std::to_string(tot) + ")",
                                     game, stage, pct, DB_BLUE(), "Aperte [B] para cancelar");
                    return true;
                },
                stats, berr);
            if (stats.cancelled) {
                status = "Backup cancelado (" + std::to_string(stats.uploaded_ok) + " saves enviados).";
                reload();
            } else if (ok) {
                status = "Backup concluido! " + std::to_string(stats.uploaded_ok) + " save(s) em '" + backup_dir + "'.";
                reload();
            } else {
                status = "Erro no backup: " + berr;
                drawUI(current_path, entries, selected, protect_configs, status);
            }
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

            if (isVideoFile(target.name)) {
                drawDropboxModal("Preparando streaming...", target.name, "Gerando link direto no Dropbox...", -1.0, DB_BLUE(), "");
                std::string temp_url, verr;
                if (!client.getTemporaryLink(target.path_display, temp_url, verr)) {
                    status = "Streaming erro: " + verr;
                } else if (!playVideoStream(temp_url, "", target.size, target.name, pad, verr)) {
                    status = "Streaming erro: " + verr;
                } else {
                    status = "Streaming encerrado: " + target.name;
                }
                drawUI(current_path, entries, selected, protect_configs, status);
                continue;
            }

            // Arquivos > 4 GB agora sao divididos automaticamente em partes de 2 GB no FAT32!

            drawDropboxModal("Baixando do Dropbox...", target.name,
                             "Destino: " + previewInstallTarget(target.name, target.size), 0.0, DB_BLUE(), "");

            u64 last_tick = 0;
            std::string derr;
            bool ok = client.downloadFile(
                target.path_display,
                TMP_FILE,
                target.size,
                [&](uint64_t dl, uint64_t tot, double speed) {
                    u64 now = armGetSystemTick();
                    if (armTicksToNs(now - last_tick) < 160000000ULL && dl < tot) return;
                    last_tick = now;
                    double pct = (tot > 0) ? (static_cast<double>(dl) * 100.0 / static_cast<double>(tot)) : 0.0;
                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(1) << pct << "%   •   "
                        << fmtSize(dl) << " / " << fmtSize(tot) << "   •   "
                        << std::setprecision(2) << speed << " MB/s";
                    drawDropboxModal("Baixando do Dropbox...", target.name, oss.str(), pct, DB_BLUE(), "");
                },
                derr);

            if (!ok) {
                status = "Falha no download: " + derr;
                drawUI(current_path, entries, selected, protect_configs, status);
                continue;
            }

            bool is_zip = has_extension_ci(target.name.c_str(), ".zip");
            bool is_rar = has_extension_ci(target.name.c_str(), ".rar");
            bool is_nsp = has_extension_ci(target.name.c_str(), ".nsp");

            if (is_zip || is_rar) {
                struct ExtCtx { PadState* pad; u64 last_tick; };
                ExtCtx ectx{ &pad, 0 };
                ZipExtractResult xres = {};
                char xerr[256] = {0};
                auto prog_cb = [](uint32_t cur, uint32_t tot, const char* fn, void* ud) -> bool {
                    auto* c = static_cast<ExtCtx*>(ud);
                    padUpdate(c->pad);
                    if ((padGetButtonsDown(c->pad) | padGetButtons(c->pad)) & HidNpadButton_B) return false;
                    u64 now = armGetSystemTick();
                    if (armTicksToNs(now - c->last_tick) < 140000000ULL && cur < tot) return true;
                    c->last_tick = now;
                    double pct = (tot > 0) ? (static_cast<double>(cur) * 100.0 / tot) : 0.0;
                    drawDropboxModal("Extraindo para o cartão SD...",
                                     "Arquivo " + std::to_string(cur) + " / " + std::to_string(tot),
                                     fn ? fn : "", pct, DB_GREEN(), "[B] Cancelar");
                    return true;
                };
                bool eok = is_rar
                    ? extract_switch_rar(TMP_FILE, target.name.c_str(), EXTRACT_MODE_AUTO, protect_configs, prog_cb, nullptr, &ectx, &xres, xerr, sizeof(xerr))
                    : extract_switch_zip(TMP_FILE, target.name.c_str(), EXTRACT_MODE_AUTO, protect_configs, prog_cb, nullptr, &ectx, &xres, xerr, sizeof(xerr));
                remove(TMP_FILE);
                if (!eok) {
                    status = std::string("Erro extração: ") + xerr;
                } else if (xres.extracted_nsp[0] != '\0') {
                    uint64_t tid = 0;
                    std::string nerr;
                    bool nok = installNspToHome(xres.extracted_nsp, [&](int st, int tt, const std::string& lb) {
                        double pct = (tt > 0) ? (static_cast<double>(st) * 100.0 / tt) : 0.0;
                        drawDropboxModal("Instalando NSP na Home...", lb, "", pct, DB_BLUE(), "");
                    }, tid, nerr);
                    if (nok) {
                        remove(xres.extracted_nsp);
                        status = "Pronto na Home! (" + std::string(xres.target_dir) + ")";
                    } else {
                        status = "Extraído, mas erro NSP: " + nerr;
                    }
                } else if (xres.extracted_nro[0] != '\0') {
                    uint64_t tid = 0;
                    std::string fname, ferr;
                    bool fok = installNroForwarderToHome(xres.extracted_nro, [&](int st, int tt, const std::string& lb) {
                        double pct = (tt > 0) ? (static_cast<double>(st) * 100.0 / tt) : 0.0;
                        drawDropboxModal("Criando ícone na Home...", lb, "", pct, DB_BLUE(), "");
                    }, fname, tid, ferr);
                    status = fok ? ("Pronto na Home: " + fname) : ("Extraído em " + std::string(xres.target_dir));
                } else {
                    status = "Extraído em " + std::string(xres.target_dir) + " (" + std::to_string(xres.files_extracted) + " arqs)";
                }
            } else if (is_nsp) {
                uint64_t tid = 0;
                std::string nerr;
                bool nok = installNspToHome(TMP_FILE, [&](int st, int tt, const std::string& lb) {
                    double pct = (tt > 0) ? (static_cast<double>(st) * 100.0 / tt) : 0.0;
                    drawDropboxModal("Instalando NSP na Home...", lb, "", pct, DB_BLUE(), "");
                }, tid, nerr);
                remove(TMP_FILE);
                status = nok ? ("Instalado na Home: " + target.name) : ("Erro NSP: " + nerr);
            } else {
                u64 ext_tick = 0;
                InstallReport rep;
                std::string ierr;
                bool iok = installFileSmart(
                    TMP_FILE, target.name, target.size, protect_configs,
                    [&](int cur, int tot, const std::string& fname) {
                        u64 now = armGetSystemTick();
                        if (armTicksToNs(now - ext_tick) < 120000000ULL && cur < tot) return;
                        ext_tick = now;
                        double pct = (tot > 0) ? (static_cast<double>(cur) * 100.0 / static_cast<double>(tot)) : 0.0;
                        drawDropboxModal("Instalando no cartão SD...",
                                         "Arquivo " + std::to_string(cur) + " / " + std::to_string(tot),
                                         fname, pct, DB_GREEN(), "");
                    }, rep, ierr);

                if (iok) {
                    if (has_extension_ci(rep.target_path.c_str(), ".nro")) {
                        uint64_t tid = 0;
                        std::string fname, ferr;
                        bool fok = installNroForwarderToHome(rep.target_path, [&](int st, int tt, const std::string& lb) {
                            double pct = (tt > 0) ? (static_cast<double>(st) * 100.0 / tt) : 0.0;
                            drawDropboxModal("Criando ícone na Home...", lb, "", pct, DB_BLUE(), "");
                        }, fname, tid, ferr);
                        status = fok ? ("Pronto na Home: " + fname) : ("OK -> " + rep.target_path);
                    } else {
                        status = "OK -> " + rep.target_path + (rep.note.empty() ? "" : " (" + rep.note + ")");
                    }
                } else {
                    remove(TMP_FILE);
                    status = "Erro na instalação: " + ierr;
                }
            }
            drawUI(current_path, entries, selected, protect_configs, status);
        }
        svcSleepThread(16000000ULL);
    }

    curl_global_cleanup();
    appletSetAutoSleepDisabled(false);
    appletSetMediaPlaybackState(false);
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    socketExit();
    gfx_exit();
    romfsExit();
    return 0;
}
