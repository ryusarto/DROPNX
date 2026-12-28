#include "video_player.hpp"
#include "gfx.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <curl/curl.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

bool isVideoFile(const std::string& filename) {
    auto dot = filename.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = filename.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
    return ext == ".mp4" || ext == ".mkv" || ext == ".avi" || ext == ".mov" ||
           ext == ".webm" || ext == ".flv" || ext == ".ts" || ext == ".m4v" ||
           ext == ".wmv" || ext == ".ogv" || ext == ".mpg" || ext == ".mpeg" ||
           ext == ".3gp" || ext == ".m2ts";
}

namespace {

constexpr size_t HTTP_CHUNK_SIZE = 1024 * 1024; // 1 MB range fetch cache
constexpr int AUDIO_BUF_COUNT = 6;
constexpr size_t AUDIO_BUF_BYTES = 32768; // multiple of 0x1000, ~170ms at 48kHz stereo S16

struct CurlStreamCtx {
    CURL* curl = nullptr;
    struct curl_slist* headers = nullptr;
    std::string url;
    int64_t total_size = -1;
    int64_t pos = 0;

    std::vector<uint8_t> cache;
    int64_t cache_start = 0;
    int64_t cache_end = 0;
};

size_t curlWriteVec(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* vec = static_cast<std::vector<uint8_t>*>(userdata);
    size_t bytes = size * nmemb;
    size_t old_sz = vec->size();
    vec->resize(old_sz + bytes);
    memcpy(vec->data() + old_sz, ptr, bytes);
    return bytes;
}

bool fetchHttpRange(CurlStreamCtx* ctx, int64_t start_pos) {
    if (ctx->total_size > 0 && start_pos >= ctx->total_size) return false;

    int64_t end_pos = start_pos + static_cast<int64_t>(HTTP_CHUNK_SIZE) - 1;
    if (ctx->total_size > 0 && end_pos >= ctx->total_size) {
        end_pos = ctx->total_size - 1;
    }

    char range_str[64];
    snprintf(range_str, sizeof(range_str), "%lld-%lld",
             static_cast<long long>(start_pos), static_cast<long long>(end_pos));

    ctx->cache.clear();
    ctx->cache.reserve(HTTP_CHUNK_SIZE);

    curl_easy_setopt(ctx->curl, CURLOPT_URL, ctx->url.c_str());
    curl_easy_setopt(ctx->curl, CURLOPT_HTTPHEADER, ctx->headers);
    curl_easy_setopt(ctx->curl, CURLOPT_RANGE, range_str);
    curl_easy_setopt(ctx->curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(ctx->curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(ctx->curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(ctx->curl, CURLOPT_WRITEFUNCTION, curlWriteVec);
    curl_easy_setopt(ctx->curl, CURLOPT_WRITEDATA, &ctx->cache);
    curl_easy_setopt(ctx->curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(ctx->curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(ctx->curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode res = curl_easy_perform(ctx->curl);
    long http_code = 0;
    curl_easy_getinfo(ctx->curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (res != CURLE_OK || (http_code != 206 && http_code != 200) || ctx->cache.empty()) {
        ctx->cache.clear();
        ctx->cache_start = ctx->cache_end = 0;
        return false;
    }

    if (http_code == 200 && start_pos == 0) {
        ctx->cache_start = 0;
        ctx->cache_end = static_cast<int64_t>(ctx->cache.size());
    } else {
        ctx->cache_start = start_pos;
        ctx->cache_end = start_pos + static_cast<int64_t>(ctx->cache.size());
    }
    return true;
}

int avioReadPacket(void* opaque, uint8_t* buf, int buf_size) {
    auto* ctx = static_cast<CurlStreamCtx*>(opaque);
    if (ctx->total_size > 0 && ctx->pos >= ctx->total_size) {
        return AVERROR_EOF;
    }

    if (ctx->pos < ctx->cache_start || ctx->pos >= ctx->cache_end) {
        if (!fetchHttpRange(ctx, ctx->pos)) {
            return AVERROR_EOF;
        }
    }

    int64_t avail = ctx->cache_end - ctx->pos;
    if (avail <= 0) return AVERROR_EOF;

    int to_copy = static_cast<int>(std::min<int64_t>(avail, buf_size));
    memcpy(buf, ctx->cache.data() + (ctx->pos - ctx->cache_start), static_cast<size_t>(to_copy));
    ctx->pos += to_copy;
    return to_copy;
}

int64_t avioSeek(void* opaque, int64_t offset, int whence) {
    auto* ctx = static_cast<CurlStreamCtx*>(opaque);
    if (whence == AVSEEK_SIZE) {
        return ctx->total_size;
    }
    int64_t new_pos = ctx->pos;
    if (whence == SEEK_SET) new_pos = offset;
    else if (whence == SEEK_CUR) new_pos = ctx->pos + offset;
    else if (whence == SEEK_END) {
        if (ctx->total_size < 0) return -1;
        new_pos = ctx->total_size + offset;
    } else {
        return -1;
    }
    if (new_pos < 0) return -1;
    if (ctx->total_size > 0 && new_pos > ctx->total_size) new_pos = ctx->total_size;
    ctx->pos = new_pos;
    return ctx->pos;
}

std::string fmtTime(double secs) {
    if (secs < 0.0) secs = 0.0;
    int s = static_cast<int>(secs);
    int h = s / 3600;
    int m = (s % 3600) / 60;
    int r = s % 60;
    char buf[32];
    if (h > 0) snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, r);
    else snprintf(buf, sizeof(buf), "%02d:%02d", m, r);
    return buf;
}

void drawLoadingOverlay(const std::string& title, const std::string& subtitle) {
    gfx_begin_frame();
    gfx_clear(gfx_rgb(10, 12, 18));
    gfx_text_centered(GFX_W / 2, GFX_H / 2 - 28, 24.0f, gfx_rgb(245, 248, 255), title.c_str());
    gfx_text_centered(GFX_W / 2, GFX_H / 2 + 12, 16.0f, gfx_rgb(156, 163, 175), subtitle.c_str());
    gfx_end_frame();
}

void drawPlayerHud(const std::string& title, double cur_sec, double dur_sec, bool paused) {
    // Top translucent bar
    gfx_rect(0, 0, GFX_W, 56, gfx_rgba(8, 12, 20, 195));
    gfx_text_clipped(28, 15, GFX_W - 56, 20.0f, gfx_rgb(248, 250, 252), title.c_str());

    // Bottom translucent bar
    int by = GFX_H - 96;
    gfx_rect(0, by, GFX_W, 96, gfx_rgba(8, 12, 20, 205));

    // Progress bar
    int px = 28, py = by + 18, pw = GFX_W - 56, ph = 8;
    gfx_rounded_rect(px, py, pw, ph, 4, gfx_rgb(55, 65, 81));
    if (dur_sec > 0.1) {
        double ratio = std::clamp(cur_sec / dur_sec, 0.0, 1.0);
        int fill = static_cast<int>(pw * ratio);
        if (fill > 0) gfx_rounded_rect(px, py, fill, ph, 4, gfx_rgb(59, 130, 246));
        gfx_circle(px + fill, py + ph / 2, 7, gfx_rgb(255, 255, 255));
    }

    // State + timestamp
    std::string left = std::string(paused ? "PAUSADO" : "REPRODUZINDO") + "   •   " +
                       fmtTime(cur_sec) + " / " + (dur_sec > 0.1 ? fmtTime(dur_sec) : "--:--");
    gfx_text(28, by + 40, 17.0f, gfx_rgb(241, 245, 249), left.c_str());

    // Controls hint
    const char* controls = "[A] Play/Pause   [<-/->] ±10s   [L/R] ±60s   [Y] HUD   [B] Sair";
    int cw = gfx_text_width(controls, 15.0f);
    gfx_text(GFX_W - cw - 28, by + 42, 15.0f, gfx_rgb(180, 190, 205), controls);
}

struct AudioOutMgr {
    bool active = false;
    AudioOutBuffer bufs[AUDIO_BUF_COUNT] = {};
    void* mem[AUDIO_BUF_COUNT] = {};
    bool queued[AUDIO_BUF_COUNT] = {};
    std::vector<uint8_t> pending;

    bool init() {
        if (R_FAILED(audoutInitialize())) return false;
        if (R_FAILED(audoutStartAudioOut())) {
            audoutExit();
            return false;
        }
        for (int i = 0; i < AUDIO_BUF_COUNT; i++) {
            mem[i] = aligned_alloc(0x1000, AUDIO_BUF_BYTES);
            if (!mem[i]) {
                shutdown();
                return false;
            }
            memset(mem[i], 0, AUDIO_BUF_BYTES);
            bufs[i].next = nullptr;
            bufs[i].buffer = mem[i];
            bufs[i].buffer_size = AUDIO_BUF_BYTES;
            bufs[i].data_size = AUDIO_BUF_BYTES;
            bufs[i].data_offset = 0;
            queued[i] = false;
        }
        active = true;
        return true;
    }

    void reclaim() {
        if (!active) return;
        AudioOutBuffer* released = nullptr;
        u32 count = 0;
        if (R_SUCCEEDED(audoutGetReleasedAudioOutBuffer(&released, &count)) && released) {
            for (u32 k = 0; k < count; k++) {
                for (int i = 0; i < AUDIO_BUF_COUNT; i++) {
                    if (&bufs[i] == released) {
                        queued[i] = false;
                        break;
                    }
                }
                released = released->next;
                if (!released) break;
            }
        }
    }

    void pushPcm(const uint8_t* data, size_t len) {
        if (!active || len == 0) return;
        size_t old_sz = pending.size();
        pending.resize(old_sz + len);
        memcpy(pending.data() + old_sz, data, len);

        reclaim();
        while (pending.size() >= AUDIO_BUF_BYTES) {
            int free_idx = -1;
            for (int i = 0; i < AUDIO_BUF_COUNT; i++) {
                if (!queued[i]) { free_idx = i; break; }
            }
            if (free_idx < 0) {
                // Wait briefly for a buffer if queue is full
                AudioOutBuffer* rel = nullptr;
                u32 cnt = 0;
                audoutWaitPlayFinish(&rel, &cnt, 20000000ULL);
                reclaim();
                for (int i = 0; i < AUDIO_BUF_COUNT; i++) {
                    if (!queued[i]) { free_idx = i; break; }
                }
                if (free_idx < 0) break;
            }
            memcpy(mem[free_idx], pending.data(), AUDIO_BUF_BYTES);
            bufs[free_idx].data_size = AUDIO_BUF_BYTES;
            if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&bufs[free_idx]))) {
                queued[free_idx] = true;
            }
            pending.erase(pending.begin(), pending.begin() + AUDIO_BUF_BYTES);
        }
    }

    void clearPending() {
        pending.clear();
    }

    void shutdown() {
        if (active) {
            audoutStopAudioOut();
            audoutExit();
            active = false;
        }
        for (int i = 0; i < AUDIO_BUF_COUNT; i++) {
            free(mem[i]);
            mem[i] = nullptr;
            queued[i] = false;
        }
        pending.clear();
    }
};

} // namespace

bool playVideoStream(const std::string& url,
                     const std::string& bearer_token,
                     uint64_t known_size,
                     const std::string& title,
                     PadState& pad,
                     std::string& error_out) {
    drawLoadingOverlay("Abrindo streaming de vídeo...", title);

    CurlStreamCtx stream_ctx;
    stream_ctx.url = url;
    stream_ctx.total_size = (known_size > 0) ? static_cast<int64_t>(known_size) : -1;
    stream_ctx.curl = curl_easy_init();
    if (!stream_ctx.curl) {
        error_out = "Falha ao inicializar libcurl para streaming.";
        return false;
    }
    if (!bearer_token.empty()) {
        std::string auth = "Authorization: Bearer " + bearer_token;
        stream_ctx.headers = curl_slist_append(stream_ctx.headers, auth.c_str());
    }

    // Allocate custom AVIO context
    const size_t avio_buf_sz = 64 * 1024;
    auto* avio_buf = static_cast<uint8_t*>(av_malloc(avio_buf_sz));
    AVIOContext* avio_ctx = avio_alloc_context(avio_buf, static_cast<int>(avio_buf_sz), 0,
                                               &stream_ctx, avioReadPacket, nullptr, avioSeek);
    AVFormatContext* fmt_ctx = avformat_alloc_context();
    if (!avio_ctx || !fmt_ctx) {
        if (avio_ctx) avio_context_free(&avio_ctx);
        else av_free(avio_buf);
        if (fmt_ctx) avformat_free_context(fmt_ctx);
        curl_slist_free_all(stream_ctx.headers);
        curl_easy_cleanup(stream_ctx.curl);
        error_out = "Sem memória para abrir stream.";
        return false;
    }
    fmt_ctx->pb = avio_ctx;
    fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;

    if (avformat_open_input(&fmt_ctx, nullptr, nullptr, nullptr) < 0) {
        avformat_free_context(fmt_ctx);
        avio_context_free(&avio_ctx);
        curl_slist_free_all(stream_ctx.headers);
        curl_easy_cleanup(stream_ctx.curl);
        error_out = "Não foi possível abrir o stream de vídeo.";
        return false;
    }

    if (avformat_find_stream_info(fmt_ctx, nullptr) < 0) {
        avformat_close_input(&fmt_ctx);
        avio_context_free(&avio_ctx);
        curl_slist_free_all(stream_ctx.headers);
        curl_easy_cleanup(stream_ctx.curl);
        error_out = "Não foi possível ler informações do vídeo.";
        return false;
    }

    int v_idx = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    int a_idx = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (v_idx < 0) {
        avformat_close_input(&fmt_ctx);
        avio_context_free(&avio_ctx);
        curl_slist_free_all(stream_ctx.headers);
        curl_easy_cleanup(stream_ctx.curl);
        error_out = "Nenhuma faixa de vídeo encontrada neste arquivo.";
        return false;
    }

    // Setup Video Decoder
    AVStream* v_stream = fmt_ctx->streams[v_idx];
    const AVCodec* v_codec = avcodec_find_decoder(v_stream->codecpar->codec_id);
    AVCodecContext* v_dec = v_codec ? avcodec_alloc_context3(v_codec) : nullptr;
    if (!v_dec || avcodec_parameters_to_context(v_dec, v_stream->codecpar) < 0) {
        if (v_dec) avcodec_free_context(&v_dec);
        avformat_close_input(&fmt_ctx);
        avio_context_free(&avio_ctx);
        curl_slist_free_all(stream_ctx.headers);
        curl_easy_cleanup(stream_ctx.curl);
        error_out = "Codec de vídeo não suportado.";
        return false;
    }
    v_dec->thread_count = 3;
    v_dec->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if (avcodec_open2(v_dec, v_codec, nullptr) < 0) {
        avcodec_free_context(&v_dec);
        avformat_close_input(&fmt_ctx);
        avio_context_free(&avio_ctx);
        curl_slist_free_all(stream_ctx.headers);
        curl_easy_cleanup(stream_ctx.curl);
        error_out = "Falha ao inicializar decoder de vídeo.";
        return false;
    }

    // Compute aspect-preserving 720p target size
    int src_w = v_dec->width > 0 ? v_dec->width : 1280;
    int src_h = v_dec->height > 0 ? v_dec->height : 720;
    double scale = std::min(static_cast<double>(GFX_W) / src_w, static_cast<double>(GFX_H) / src_h);
    int dst_w = std::max(2, static_cast<int>(src_w * scale) & ~1);
    int dst_h = std::max(2, static_cast<int>(src_h * scale) & ~1);
    int dst_x = (GFX_W - dst_w) / 2;
    int dst_y = (GFX_H - dst_h) / 2;

    SwsContext* sws = sws_getContext(src_w, src_h, v_dec->pix_fmt,
                                     dst_w, dst_h, AV_PIX_FMT_RGBA,
                                     SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    std::vector<uint8_t> rgba_buf(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4);
    uint8_t* rgba_planes[4] = { rgba_buf.data(), nullptr, nullptr, nullptr };
    int rgba_strides[4] = { dst_w * 4, 0, 0, 0 };

    // Setup Audio Decoder + SwrContext + Switch audout (optional if audio present)
    AVCodecContext* a_dec = nullptr;
    SwrContext* swr = nullptr;
    AudioOutMgr audio;
    if (a_idx >= 0) {
        AVStream* a_stream = fmt_ctx->streams[a_idx];
        const AVCodec* a_codec = avcodec_find_decoder(a_stream->codecpar->codec_id);
        if (a_codec) {
            a_dec = avcodec_alloc_context3(a_codec);
            if (a_dec && avcodec_parameters_to_context(a_dec, a_stream->codecpar) >= 0 &&
                avcodec_open2(a_dec, a_codec, nullptr) >= 0) {
                AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_STEREO;
                if (swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_S16, 48000,
                                        &a_dec->ch_layout, a_dec->sample_fmt, a_dec->sample_rate,
                                        0, nullptr) >= 0 && swr_init(swr) >= 0) {
                    audio.init();
                } else {
                    if (swr) swr_free(&swr);
                }
            } else {
                if (a_dec) avcodec_free_context(&a_dec);
            }
        }
    }

    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* aframe = av_frame_alloc();
    std::vector<uint8_t> pcm_tmp(65536);

    double duration_sec = (fmt_ctx->duration > 0) ? (static_cast<double>(fmt_ctx->duration) / AV_TIME_BASE) : 0.0;
    double v_tb = av_q2d(v_stream->time_base);
    double cur_sec = 0.0;
    bool paused = false;
    bool show_hud = true;
    u64 hud_hide_tick = armGetSystemTick() + armNsToTicks(4000000000ULL);
    u64 playback_base_tick = armGetSystemTick();
    double playback_base_pts = 0.0;
    bool has_base = false;
    bool has_frame = false;

    auto performSeek = [&](double delta_sec) {
        double target = std::max(0.0, cur_sec + delta_sec);
        if (duration_sec > 0.1 && target > duration_sec - 1.0) target = std::max(0.0, duration_sec - 1.0);
        int64_t ts = static_cast<int64_t>(target * AV_TIME_BASE);
        if (av_seek_frame(fmt_ctx, -1, ts, delta_sec < 0 ? AVSEEK_FLAG_BACKWARD : 0) >= 0) {
            avcodec_flush_buffers(v_dec);
            if (a_dec) avcodec_flush_buffers(a_dec);
            audio.clearPending();
            cur_sec = target;
            has_base = false;
        }
        show_hud = true;
        hud_hide_tick = armGetSystemTick() + armNsToTicks(4000000000ULL);
    };

    bool running = true;
    while (appletMainLoop() && running) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            running = false;
            break;
        }
        if (kDown & HidNpadButton_A) {
            paused = !paused;
            has_base = false;
            show_hud = true;
            hud_hide_tick = armGetSystemTick() + armNsToTicks(4000000000ULL);
        }
        if (kDown & HidNpadButton_Y) {
            show_hud = !show_hud;
            if (show_hud) hud_hide_tick = armGetSystemTick() + armNsToTicks(4000000000ULL);
        }
        if (kDown & HidNpadButton_AnyRight) performSeek(10.0);
        if (kDown & HidNpadButton_AnyLeft)  performSeek(-10.0);
        if (kDown & HidNpadButton_R)        performSeek(60.0);
        if (kDown & HidNpadButton_L)        performSeek(-60.0);

        if (show_hud && !paused && armGetSystemTick() > hud_hide_tick) {
            show_hud = false;
        }

        if (paused) {
            gfx_begin_frame();
            gfx_clear(gfx_rgb(0, 0, 0));
            if (has_frame) gfx_blit_rgba(rgba_buf.data(), dst_w, dst_h, dst_w * 4, dst_x, dst_y);
            if (show_hud) drawPlayerHud(title, cur_sec, duration_sec, true);
            gfx_end_frame();
            svcSleepThread(30000000ULL);
            continue;
        }

        int rret = av_read_frame(fmt_ctx, pkt);
        if (rret < 0) {
            // End of stream
            break;
        }

        if (pkt->stream_index == v_idx) {
            if (avcodec_send_packet(v_dec, pkt) >= 0) {
                while (avcodec_receive_frame(v_dec, frame) == 0) {
                    int64_t best_pts = frame->best_effort_timestamp;
                    if (best_pts != AV_NOPTS_VALUE) {
                        cur_sec = best_pts * v_tb;
                        if (!has_base) {
                            playback_base_pts = cur_sec;
                            playback_base_tick = armGetSystemTick();
                            has_base = true;
                        } else {
                            double elapsed = static_cast<double>(armTicksToNs(armGetSystemTick() - playback_base_tick)) / 1e9;
                            double diff = (cur_sec - playback_base_pts) - elapsed;
                            if (diff > 0.004 && diff < 0.5) {
                                svcSleepThread(static_cast<u64>(diff * 1e9));
                            } else if (diff < -0.25) {
                                // Resync clock if decoder fell behind
                                playback_base_pts = cur_sec;
                                playback_base_tick = armGetSystemTick();
                            }
                        }
                    }

                    if (sws) {
                        sws_scale(sws, frame->data, frame->linesize, 0, src_h, rgba_planes, rgba_strides);
                        has_frame = true;
                        gfx_begin_frame();
                        gfx_clear(gfx_rgb(0, 0, 0));
                        gfx_blit_rgba(rgba_buf.data(), dst_w, dst_h, dst_w * 4, dst_x, dst_y);
                        if (show_hud) drawPlayerHud(title, cur_sec, duration_sec, false);
                        gfx_end_frame();
                    }
                }
            }
        } else if (a_dec && swr && pkt->stream_index == a_idx) {
            if (avcodec_send_packet(a_dec, pkt) >= 0) {
                while (avcodec_receive_frame(a_dec, aframe) == 0) {
                    int max_out = swr_get_out_samples(swr, aframe->nb_samples);
                    size_t need = static_cast<size_t>(max_out) * 4;
                    if (pcm_tmp.size() < need) pcm_tmp.resize(need);
                    uint8_t* out_ptr = pcm_tmp.data();
                    int got = swr_convert(swr, &out_ptr, max_out,
                                          const_cast<const uint8_t**>(aframe->data), aframe->nb_samples);
                    if (got > 0) {
                        audio.pushPcm(pcm_tmp.data(), static_cast<size_t>(got) * 4);
                    }
                }
            }
        }

        av_packet_unref(pkt);
    }

    audio.shutdown();
    av_frame_free(&aframe);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    if (swr) swr_free(&swr);
    if (a_dec) avcodec_free_context(&a_dec);
    if (sws) sws_freeContext(sws);
    avcodec_free_context(&v_dec);
    avformat_close_input(&fmt_ctx);
    avio_context_free(&avio_ctx);
    curl_slist_free_all(stream_ctx.headers);
    curl_easy_cleanup(stream_ctx.curl);
    return true;
}
