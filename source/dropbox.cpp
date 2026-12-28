#include "dropbox.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include <curl/curl.h>
#include <jansson.h>

namespace {

size_t writeToString(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(static_cast<char*>(ptr), size * nmemb);
    return size * nmemb;
}

struct FileDownloadCtx {
    FILE* fp = nullptr;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point last_ui;
    ProgressCallback on_progress;
};

size_t writeToFile(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<FileDownloadCtx*>(userdata);
    size_t bytes = size * nmemb;
    size_t written = fwrite(ptr, 1, bytes, ctx->fp);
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

} // namespace

bool DropboxClient::loadConfig(const std::string& config_path, std::string& error_out) {
    json_error_t jerr;
    json_t* root = json_load_file(config_path.c_str(), 0, &jerr);
    if (!root) {
        error_out = "Nao foi possivel ler " + config_path + " (" + jerr.text + ")";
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

    if (cfg_.access_token.empty() &&
        (cfg_.refresh_token.empty() || cfg_.app_key.empty() || cfg_.app_secret.empty())) {
        error_out = "config.json incompleto: preencha refresh_token+app_key+app_secret (ou access_token).";
        return false;
    }
    return true;
}

bool DropboxClient::refreshAccessToken(std::string& error_out) {
    CURL* curl = curl_easy_init();
    if (!curl) {
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    std::string response;
    std::string post_fields = "grant_type=refresh_token&refresh_token=" + cfg_.refresh_token +
                              "&client_id=" + cfg_.app_key +
                              "&client_secret=" + cfg_.app_secret;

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
    if (!cfg_.refresh_token.empty() && !cfg_.app_key.empty() && !cfg_.app_secret.empty()) {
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
    FILE* fp = fopen(local_path.c_str(), "wb");
    if (!fp) {
        error_out = "Nao foi possivel criar arquivo temporario: " + local_path;
        return false;
    }

    // Buffer de 256 KB para gravacao mais rapida no SD FAT32
    static char io_buf[256 * 1024];
    setvbuf(fp, io_buf, _IOFBF, sizeof(io_buf));

    CURL* curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    FileDownloadCtx ctx;
    ctx.fp = fp;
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
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 128 * 1024L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    fclose(fp);

    if (res != CURLE_OK) {
        remove(local_path.c_str());
        error_out = std::string("Falha no download: ") + curl_easy_strerror(res);
        return false;
    }
    if (http_code != 200) {
        remove(local_path.c_str());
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
