#include "dropbox.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include <curl/curl.h>
#include <jansson.h>
#include <mbedtls/sha256.h>
#include <switch.h>

namespace {

constexpr uint64_t kFat32SplitThreshold = 4290000000ULL;
constexpr uint64_t kSplitPartBytes      = 0x80000000ULL; // 2 GiB por parte (seguro no FAT32)

void removeFileOrSplitDir(const std::string& path) {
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

size_t writeToString(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(static_cast<char*>(ptr), size * nmemb);
    return size * nmemb;
}

struct FileDownloadCtx {
    FILE* fp = nullptr;
    char* io_buf = nullptr;
    size_t io_buf_sz = 0;
    bool is_split = false;
    std::string split_dir;
    int part_idx = 0;
    uint64_t part_written = 0;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point last_ui;
    ProgressCallback on_progress;
};

size_t writeToFile(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<FileDownloadCtx*>(userdata);
    size_t bytes = size * nmemb;
    size_t written = 0;

    if (!ctx->is_split) {
        written = fwrite(ptr, 1, bytes, ctx->fp);
    } else {
        const auto* p = static_cast<const uint8_t*>(ptr);
        size_t rem = bytes;
        while (rem > 0) {
            if (ctx->part_written >= kSplitPartBytes) {
                if (ctx->fp) { fflush(ctx->fp); fclose(ctx->fp); ctx->fp = nullptr; }
                ctx->part_idx++;
                ctx->part_written = 0;
                char ppath[560];
                snprintf(ppath, sizeof(ppath), "%s/%02d", ctx->split_dir.c_str(), ctx->part_idx);
                ctx->fp = fopen(ppath, "wb");
                if (!ctx->fp) return 0;
                if (ctx->io_buf) setvbuf(ctx->fp, ctx->io_buf, _IOFBF, ctx->io_buf_sz);
            }
            uint64_t room = kSplitPartBytes - ctx->part_written;
            size_t chunk = (rem < room) ? rem : static_cast<size_t>(room);
            if (fwrite(p, 1, chunk, ctx->fp) != chunk) return 0;
            ctx->part_written += chunk;
            p += chunk;
            rem -= chunk;
            written += chunk;
        }
    }
    ctx->downloaded += written;

    auto now = std::chrono::steady_clock::now();
    auto elapsed_ui = std::chrono::duration_cast<std::chrono::milliseconds>(now - ctx->last_ui).count();
    if (ctx->on_progress && elapsed_ui >= 200) {
        double secs = std::chrono::duration<double>(now - ctx->start_time).count();
        double speed = secs > 0.05 ? (ctx->downloaded / (1024.0 * 1024.0)) / secs : 0.0;
        ctx->on_progress(ctx->downloaded, ctx->total, speed);
        ctx->last_ui = now;
    }
    return written;
}

std::string jsonEscape(const std::string& s) {
    json_t* js = json_string(s.c_str());
    char* dumped = json_dumps(js, JSON_ENCODE_ANY);
    std::string res = dumped ? dumped : "\"\"";
    free(dumped);
    json_decref(js);
    return res;
}

std::string base64UrlEncode(const uint8_t* data, size_t len) {
    static const char* kTbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3F]);
        out.push_back(kTbl[(v >> 12) & 0x3F]);
        if (i + 1 < len) out.push_back(kTbl[(v >> 6) & 0x3F]);
        if (i + 2 < len) out.push_back(kTbl[v & 0x3F]);
    }
    return out;
}

std::string urlEncode(const std::string& value) {
    CURL* c = curl_easy_init();
    if (!c) return value;
    char* esc = curl_easy_escape(c, value.c_str(), static_cast<int>(value.size()));
    std::string out = esc ? esc : value;
    if (esc) curl_free(esc);
    curl_easy_cleanup(c);
    return out;
}

} // namespace

void DropboxClient::generatePkcePair(std::string& verifier_out, std::string& challenge_out) {
    uint8_t rnd[48] = {0};
    randomGet(rnd, sizeof(rnd));
    verifier_out = base64UrlEncode(rnd, sizeof(rnd));

    uint8_t digest[32] = {0};
    mbedtls_sha256(reinterpret_cast<const unsigned char*>(verifier_out.data()),
                   verifier_out.size(), digest, 0);
    challenge_out = base64UrlEncode(digest, sizeof(digest));
}

std::string DropboxClient::buildPkceAuthUrl(const std::string& app_key, const std::string& challenge) {
    return "https://www.dropbox.com/oauth2/authorize?client_id=" + urlEncode(app_key) +
           "&response_type=code&token_access_type=offline"
           "&code_challenge=" + urlEncode(challenge) +
           "&code_challenge_method=S256"
           "&scope=files.metadata.read%20files.content.read%20files.content.write";
}

bool DropboxClient::loadConfig(const std::string& config_path, std::string& error_out) {
    json_error_t jerr;
    json_t* root = json_load_file(config_path.c_str(), 0, &jerr);
    if (!root) {
        error_out = "Arquivo de configuracao nao encontrado.";
        return false;
    }

    auto readStr = [&](const char* key, std::string& target) {
        json_t* val = json_object_get(root, key);
        if (val && json_is_string(val)) {
            target = json_string_value(val);
        }
    };

    readStr("app_key", cfg_.app_key);
    readStr("app_secret", cfg_.app_secret);
    readStr("refresh_token", cfg_.refresh_token);
    readStr("access_token", cfg_.access_token);
    readStr("root_path", cfg_.root_path);

    json_decref(root);

    if (cfg_.root_path == "/") cfg_.root_path = "";

    // PKCE nao exige app_secret (apenas refresh_token + app_key)
    if (cfg_.access_token.empty() && (cfg_.refresh_token.empty() || cfg_.app_key.empty())) {
        error_out = "config.json incompleto.";
        return false;
    }
    return true;
}

bool DropboxClient::saveConfig(const std::string& config_path, std::string& error_out) const {
    json_t* root = json_object();
    json_object_set_new(root, "app_key", json_string(cfg_.app_key.c_str()));
    json_object_set_new(root, "app_secret", json_string(cfg_.app_secret.c_str()));
    json_object_set_new(root, "refresh_token", json_string(cfg_.refresh_token.c_str()));
    json_object_set_new(root, "access_token", json_string(""));
    json_object_set_new(root, "root_path", json_string(cfg_.root_path.c_str()));

    int rc = json_dump_file(root, config_path.c_str(), JSON_INDENT(2));
    json_decref(root);
    if (rc != 0) {
        error_out = "Falha ao salvar " + config_path;
        return false;
    }
    return true;
}

bool DropboxClient::exchangePkceCode(const std::string& app_key, const std::string& auth_code,
                                     const std::string& verifier, const std::string& root_path,
                                     std::string& error_out) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string response;
    std::string post_fields = "grant_type=authorization_code"
                              "&code=" + urlEncode(auth_code) +
                              "&client_id=" + urlEncode(app_key) +
                              "&code_verifier=" + urlEncode(verifier);

    curl_easy_setopt(curl, CURLOPT_URL, "https://api.dropbox.com/oauth2/token");
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_fields.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        error_out = std::string("Erro de rede: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code != 200) {
        error_out = "Dropbox HTTP " + std::to_string(http_code) + ": " + response.substr(0, 140);
        return false;
    }

    json_error_t jerr;
    json_t* root = json_loads(response.c_str(), 0, &jerr);
    if (!root) {
        error_out = "JSON invalido do Dropbox.";
        return false;
    }
    json_t* atok = json_object_get(root, "access_token");
    json_t* rtok = json_object_get(root, "refresh_token");
    if (!atok || !json_is_string(atok) || !rtok || !json_is_string(rtok)) {
        json_decref(root);
        error_out = "Token ausente na resposta do Dropbox.";
        return false;
    }

    cfg_.app_key = app_key;
    cfg_.app_secret.clear();
    cfg_.access_token = json_string_value(atok);
    cfg_.refresh_token = json_string_value(rtok);
    cfg_.root_path = (root_path == "/") ? "" : root_path;
    json_decref(root);
    return true;
}

bool DropboxClient::refreshAccessToken(std::string& error_out) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string response;
    std::string post_fields = "grant_type=refresh_token"
                              "&refresh_token=" + urlEncode(cfg_.refresh_token) +
                              "&client_id=" + urlEncode(cfg_.app_key);
    if (!cfg_.app_secret.empty()) {
        post_fields += "&client_secret=" + urlEncode(cfg_.app_secret);
    }

    curl_easy_setopt(curl, CURLOPT_URL, "https://api.dropbox.com/oauth2/token");
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_fields.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        error_out = std::string("Erro de rede no OAuth: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code != 200) {
        error_out = "Dropbox OAuth HTTP " + std::to_string(http_code) + ": " + response.substr(0, 140);
        return false;
    }

    json_error_t jerr;
    json_t* root = json_loads(response.c_str(), 0, &jerr);
    if (!root) {
        error_out = "JSON invalido na resposta OAuth.";
        return false;
    }
    json_t* tok = json_object_get(root, "access_token");
    if (!tok || !json_is_string(tok)) {
        json_decref(root);
        error_out = "access_token ausente na resposta OAuth.";
        return false;
    }
    cfg_.access_token = json_string_value(tok);
    json_decref(root);
    return true;
}

bool DropboxClient::authenticate(std::string& error_out) {
    if (!cfg_.refresh_token.empty() && !cfg_.app_key.empty()) {
        return refreshAccessToken(error_out);
    }
    if (!cfg_.access_token.empty()) {
        return true;
    }
    error_out = "Nenhuma credencial Dropbox configurada.";
    return false;
}

bool DropboxClient::listFolder(const std::string& folder_path, std::vector<DropboxEntry>& out_entries, std::string& error_out) {
    out_entries.clear();
    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string clean_path = (folder_path == "/") ? "" : folder_path;
    std::string body = "{\"path\":" + jsonEscape(clean_path) + ",\"recursive\":false,\"include_deleted\":false}";
    std::string response;

    struct curl_slist* headers = nullptr;
    std::string auth_hdr = "Authorization: Bearer " + cfg_.access_token;
    headers = curl_slist_append(headers, auth_hdr.c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, "https://api.dropboxapi.com/2/files/list_folder");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        error_out = std::string("Erro de rede: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code == 401 && !cfg_.refresh_token.empty()) {
        if (refreshAccessToken(error_out)) {
            return listFolder(folder_path, out_entries, error_out);
        }
        return false;
    }
    if (http_code != 200) {
        error_out = "Dropbox list_folder HTTP " + std::to_string(http_code) + ": " + response.substr(0, 140);
        return false;
    }

    json_error_t jerr;
    json_t* root = json_loads(response.c_str(), 0, &jerr);
    if (!root) {
        error_out = "Erro ao decodificar JSON de list_folder.";
        return false;
    }

    json_t* entries = json_object_get(root, "entries");
    if (entries && json_is_array(entries)) {
        size_t idx = 0;
        json_t* item = nullptr;
        json_array_foreach(entries, idx, item) {
            DropboxEntry e;
            json_t* tag = json_object_get(item, ".tag");
            json_t* name = json_object_get(item, "name");
            json_t* pdisp = json_object_get(item, "path_display");
            json_t* plow = json_object_get(item, "path_lower");
            json_t* sz = json_object_get(item, "size");

            if (tag && json_is_string(tag)) {
                e.is_folder = (std::string(json_string_value(tag)) == "folder");
            }
            if (name && json_is_string(name)) e.name = json_string_value(name);
            if (pdisp && json_is_string(pdisp)) e.path_display = json_string_value(pdisp);
            if (plow && json_is_string(plow)) e.path_lower = json_string_value(plow);
            if (sz && json_is_integer(sz)) e.size = static_cast<uint64_t>(json_integer_value(sz));

            out_entries.push_back(std::move(e));
        }
    }
    json_decref(root);

    std::sort(out_entries.begin(), out_entries.end(), [](const DropboxEntry& a, const DropboxEntry& b) {
        if (a.is_folder != b.is_folder) return a.is_folder > b.is_folder;
        return a.name < b.name;
    });

    return true;
}

bool DropboxClient::downloadFile(const std::string& dropbox_path, const std::string& local_path,
                                 uint64_t expected_size, ProgressCallback on_progress, std::string& error_out) {
    removeFileOrSplitDir(local_path);
    bool is_split = (expected_size >= kFat32SplitThreshold);
    FILE* fp = nullptr;
    if (is_split) {
        mkdir(local_path.c_str(), 0777);
        std::string p0 = local_path + "/00";
        fp = fopen(p0.c_str(), "wb");
    } else {
        fp = fopen(local_path.c_str(), "wb");
    }
    if (!fp) {
        error_out = "Nao foi possivel criar arquivo temporario: " + local_path;
        return false;
    }

    static char io_buf[2 * 1024 * 1024];
    setvbuf(fp, io_buf, _IOFBF, sizeof(io_buf));

    CURL* curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    FileDownloadCtx ctx;
    ctx.fp = fp;
    ctx.io_buf = io_buf;
    ctx.io_buf_sz = sizeof(io_buf);
    ctx.is_split = is_split;
    ctx.split_dir = local_path;
    ctx.total = expected_size;
    ctx.start_time = std::chrono::steady_clock::now();
    ctx.last_ui = ctx.start_time;
    ctx.on_progress = on_progress;

    struct curl_slist* headers = nullptr;
    std::string auth_hdr = "Authorization: Bearer " + cfg_.access_token;
    std::string api_arg = "Dropbox-API-Arg: {\"path\":" + jsonEscape(dropbox_path) + "}";
    headers = curl_slist_append(headers, auth_hdr.c_str());
    headers = curl_slist_append(headers, api_arg.c_str());

    curl_easy_setopt(curl, CURLOPT_URL, "https://content.dropboxapi.com/2/files/download");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 512 * 1024L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (ctx.fp) { fflush(ctx.fp); fclose(ctx.fp); }

    if (res != CURLE_OK) {
        removeFileOrSplitDir(local_path);
        error_out = std::string("Falha no download: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code != 200) {
        removeFileOrSplitDir(local_path);
        error_out = "Dropbox download HTTP " + std::to_string(http_code);
        return false;
    }

    if (on_progress) {
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - ctx.start_time).count();
        double speed = secs > 0.05 ? (ctx.downloaded / (1024.0 * 1024.0)) / secs : 0.0;
        on_progress(ctx.downloaded, ctx.total ? ctx.total : ctx.downloaded, speed);
    }
    return true;
}

bool DropboxClient::ensureFolder(const std::string& folder_path, std::string& error_out) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string body = "{\"path\":" + jsonEscape(folder_path) + ",\"autorename\":false}";
    std::string response;
    struct curl_slist* headers = nullptr;
    std::string auth_hdr = "Authorization: Bearer " + cfg_.access_token;
    headers = curl_slist_append(headers, auth_hdr.c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, "https://api.dropboxapi.com/2/files/create_folder_v2");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        error_out = std::string("Erro de rede ao criar pasta: ") + curl_easy_strerror(res);
        return false;
    }
    // 200 = created; 409 with "conflict" = folder already exists (reuse it!)
    if (http_code == 200) return true;
    if (http_code == 409 && response.find("conflict") != std::string::npos) return true;
    if (http_code == 401 || http_code == 403 || response.find("missing_scope") != std::string::npos) {
        error_out = "Sem permissao files.content.write. Marque no Dropbox e aperte [-] para reconectar.";
        return false;
    }
    error_out = "Erro ao criar pasta Dropbox (HTTP " + std::to_string(http_code) + ")";
    return false;
}

bool DropboxClient::uploadFile(const std::string& dropbox_path, const std::string& local_path, std::string& error_out) {
    FILE* fp = fopen(local_path.c_str(), "rb");
    if (!fp) {
        error_out = "Nao foi possivel ler ZIP temporario do save.";
        return false;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(fp);
        error_out = "ZIP de save vazio.";
        return false;
    }
    std::string file_data(static_cast<size_t>(sz), '\0');
    size_t rd = fread(&file_data[0], 1, static_cast<size_t>(sz), fp);
    fclose(fp);
    file_data.resize(rd);

    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string response;
    struct curl_slist* headers = nullptr;
    std::string auth_hdr = "Authorization: Bearer " + cfg_.access_token;
    std::string api_arg = "Dropbox-API-Arg: {\"path\":" + jsonEscape(dropbox_path) +
                          ",\"mode\":\"overwrite\",\"autorename\":false,\"mute\":true}";
    headers = curl_slist_append(headers, auth_hdr.c_str());
    headers = curl_slist_append(headers, api_arg.c_str());
    headers = curl_slist_append(headers, "Content-Type: application/octet-stream");

    curl_easy_setopt(curl, CURLOPT_URL, "https://content.dropboxapi.com/2/files/upload");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, file_data.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(file_data.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        error_out = std::string("Erro de rede no upload: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code == 401 || http_code == 403 || response.find("missing_scope") != std::string::npos) {
        error_out = "Sem permissao files.content.write. Marque no Dropbox e aperte [-] para reconectar.";
        return false;
    }
    if (http_code != 200) {
        error_out = "Upload Dropbox falhou (HTTP " + std::to_string(http_code) + ")";
        return false;
    }
    return true;
}

bool DropboxClient::getTemporaryLink(const std::string& dropbox_path, std::string& url_out, std::string& error_out) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string body = "{\"path\":" + jsonEscape(dropbox_path) + "}";
    std::string response;
    struct curl_slist* headers = nullptr;
    std::string auth_hdr = "Authorization: Bearer " + cfg_.access_token;
    headers = curl_slist_append(headers, auth_hdr.c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, "https://api.dropboxapi.com/2/files/get_temporary_link");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || http_code != 200) {
        error_out = "Erro ao gerar link de streaming Dropbox (HTTP " + std::to_string(http_code) + ")";
        return false;
    }

    json_error_t jerr;
    json_t* root = json_loads(response.c_str(), 0, &jerr);
    if (!root) {
        error_out = "JSON invalido do Dropbox.";
        return false;
    }
    json_t* link = json_object_get(root, "link");
    if (!link || !json_is_string(link)) {
        json_decref(root);
        error_out = "Link temporario ausente.";
        return false;
    }
    url_out = json_string_value(link);
    json_decref(root);
    return true;
}
