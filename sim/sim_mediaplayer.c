#define _GNU_SOURCE
#include "render/mediaplayer.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "romfs_assets.h"
#include "sim_internal.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
} romfs_avio_ctx_t;

typedef struct {
    atomic_bool     stop_req;
    atomic_bool     background_covered;
    pthread_mutex_t bg_mtx;
    pthread_cond_t  bg_cv;
} sim_mp_priv_t;

static int romfs_avio_read(void *opaque, uint8_t *buf, int buf_size)
{
    romfs_avio_ctx_t *c = (romfs_avio_ctx_t *)opaque;
    if (!c || c->pos >= c->size) return AVERROR_EOF;
    size_t rem = c->size - c->pos;
    size_t n = ((size_t)buf_size < rem) ? (size_t)buf_size : rem;
    memcpy(buf, c->data + c->pos, n);
    c->pos += n;
    return (int)n;
}

static int64_t romfs_avio_seek(void *opaque, int64_t offset, int whence)
{
    romfs_avio_ctx_t *c = (romfs_avio_ctx_t *)opaque;
    if (!c) return -1;
    if (whence == AVSEEK_SIZE) return (int64_t)c->size;
    int64_t np = 0;
    if (whence == SEEK_SET) np = offset;
    else if (whence == SEEK_CUR) np = (int64_t)c->pos + offset;
    else if (whence == SEEK_END) np = (int64_t)c->size + offset;
    else return -1;
    if (np < 0) np = 0;
    if ((size_t)np > c->size) np = (int64_t)c->size;
    c->pos = (size_t)np;
    return np;
}

static void sim_sleep_us(uint64_t us)
{
    if (us == 0ULL) return;
    struct timespec ts;
    ts.tv_sec = (time_t)(us / 1000000ULL);
    ts.tv_nsec = (long)((us % 1000000ULL) * 1000ULL);
    nanosleep(&ts, NULL);
}

static void *sim_decode_thread(void *arg)
{
    mediaplayer_t *mp = (mediaplayer_t *)arg;
    sim_mp_priv_t *priv = (sim_mp_priv_t *)mp->priv;

    AVFormatContext *fmt = NULL;
    AVIOContext *avio = NULL;
    uint8_t *avio_buf = NULL;
    romfs_avio_ctx_t rctx = {0};

    const romfs_entry_t *rom = romfs_assets_find(mp->input_path);
    char host_path[512];
    if (rom) {
        rctx.data = rom->data;
        rctx.size = rom->size;
        rctx.pos = 0;
        avio_buf = (uint8_t *)av_malloc(32768);
        avio = avio_alloc_context(avio_buf, 32768, 0, &rctx, romfs_avio_read, NULL, romfs_avio_seek);
        fmt = avformat_alloc_context();
        fmt->pb = avio;
        fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
        if (avformat_open_input(&fmt, NULL, NULL, NULL) < 0) {
            fprintf(stderr, "[sim_mp] Failed to open ROMFS video: %s\n", mp->input_path);
            goto fail;
        }
    } else {
        const char *open_path = mp->input_path;
        if (sim_vfs_map_host_path(mp->input_path, host_path, sizeof(host_path))) {
            open_path = host_path;
        }
        if (avformat_open_input(&fmt, open_path, NULL, NULL) < 0) {
            fprintf(stderr, "[sim_mp] Failed to open video: %s (mapped=%s)\n", mp->input_path, open_path);
            goto fail;
        }
    }

    if (avformat_find_stream_info(fmt, NULL) < 0) {
        goto fail;
    }

    int vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vidx < 0) goto fail;

    AVStream *st = fmt->streams[vidx];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) goto fail;

    AVCodecContext *dec = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(dec, st->codecpar);
    if (avcodec_open2(dec, codec, NULL) < 0) {
        avcodec_free_context(&dec);
        goto fail;
    }

    double fps = av_q2d(st->avg_frame_rate);
    if (fps < 1.0 || fps > 120.0) fps = 30.0;
    uint32_t frame_us = (uint32_t)(1000000.0 / fps);
    mp->frame_duration_us = frame_us;

    struct SwsContext *sws = sws_getContext(
        dec->width, dec->height, dec->pix_fmt,
        360, 640, AV_PIX_FMT_RGBA,
        SWS_BILINEAR, NULL, NULL, NULL);

    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    /* Allocate with 64-byte safety padding for sws_scale SIMD writes */
    uint8_t *rgba = (uint8_t *)av_malloc(360U * 640U * 4U + 64U);
    uint8_t *dst_data[4] = { rgba, NULL, NULL, NULL };
    int dst_linesize[4] = { 360 * 4, 0, 0, 0 };

    bsp_disp_video_enable(true);
    uint64_t next_frame_us = bsp_timer_get_us64();
    bool loop_video = mp->prts_owned;

    while (!atomic_load(&priv->stop_req) && !sim_should_quit()) {
        int r = av_read_frame(fmt, pkt);
        if (r < 0) {
            if (loop_video) {
                av_seek_frame(fmt, vidx, 0, AVSEEK_FLAG_BACKWARD);
                avcodec_flush_buffers(dec);
                continue;
            } else {
                /* Flush decoder and stay on last frame until caller stops */
                avcodec_send_packet(dec, NULL);
                while (avcodec_receive_frame(dec, frame) == 0) {
                    if (sws && rgba) {
                        extern bool epass_apps_is_running(void);
                        extern bool epass_theme_launch_anim_is_active(void);
                        sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize,
                                  0, dec->height, dst_data, dst_linesize);
                        if (!epass_apps_is_running() || epass_theme_launch_anim_is_active()) {
                            sim_disp_present_video_rgba(rgba, 360U, 640U);
                        }
                        atomic_fetch_add(&mp->presented_frames, 1U);
                    }
                    av_frame_unref(frame);
                }
                while (!atomic_load(&priv->stop_req) && !sim_should_quit()) {
                    sim_sleep_us(20000ULL);
                }
                break;
            }
        }
        if (pkt->stream_index != vidx) {
            av_packet_unref(pkt);
            continue;
        }
        if (avcodec_send_packet(dec, pkt) == 0) {
            while (avcodec_receive_frame(dec, frame) == 0) {
                if (atomic_load(&priv->stop_req) || sim_should_quit()) {
                    av_frame_unref(frame);
                    break;
                }
                if (sws && rgba) {
                    extern bool epass_apps_is_running(void);
                    extern bool epass_theme_launch_anim_is_active(void);
                    sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize,
                              0, dec->height, dst_data, dst_linesize);
                    if (!epass_apps_is_running() || epass_theme_launch_anim_is_active()) {
                        sim_disp_present_video_rgba(rgba, 360U, 640U);
                    }
                    uint32_t n = atomic_fetch_add(&mp->presented_frames, 1U) + 1U;
                    if (n == 1U && mp->drm_warpper) {
                        atomic_store(&mp->drm_warpper->startup_fallback_first_frame_visible, 1);
                        drm_warpper_mark_prts_first_content_ready(mp->drm_warpper);
                    }
                }
                av_frame_unref(frame);

                next_frame_us += frame_us;
                uint64_t now = bsp_timer_get_us64();
                if (next_frame_us > now) {
                    uint64_t rem = next_frame_us - now;
                    if (rem > 100000ULL) rem = 100000ULL;
                    sim_sleep_us(rem);
                } else if (now - next_frame_us > 200000ULL) {
                    next_frame_us = now;
                }
            }
        }
        av_packet_unref(pkt);
    }

    av_free(rgba);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    if (sws) sws_freeContext(sws);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    if (avio) {
        av_freep(&avio->buffer);
        avio_context_free(&avio);
    }
    atomic_store(&mp->running, 0);
    return NULL;

fail:
    if (fmt) avformat_close_input(&fmt);
    if (avio) {
        av_freep(&avio->buffer);
        avio_context_free(&avio);
    }
    mediaplayer_set_error(mp, MEDIAPLAYER_ERROR_FATAL, MP_PLAY_ERROR);
    atomic_store(&mp->running, 0);
    return NULL;
}

int mediaplayer_init(mediaplayer_t *mp, drm_warpper_t *drm_warpper)
{
    if (!mp) return -1;
    memset(mp, 0, sizeof(*mp));
    mp->drm_warpper = drm_warpper;
    pthread_mutex_init(&mp->state_mutex, NULL);
    sim_mp_priv_t *priv = (sim_mp_priv_t *)calloc(1, sizeof(*priv));
    if (!priv) return -1;
    pthread_mutex_init(&priv->bg_mtx, NULL);
    pthread_cond_init(&priv->bg_cv, NULL);
    mp->priv = priv;
    return 0;
}

int mediaplayer_destroy(mediaplayer_t *mp)
{
    if (!mp) return 0;
    mediaplayer_stop(mp);
    sim_mp_priv_t *priv = (sim_mp_priv_t *)mp->priv;
    if (priv) {
        pthread_cond_destroy(&priv->bg_cv);
        pthread_mutex_destroy(&priv->bg_mtx);
        free(priv);
        mp->priv = NULL;
    }
    pthread_mutex_destroy(&mp->state_mutex);
    return 0;
}

static int mp_stop_locked(mediaplayer_t *mp)
{
    sim_mp_priv_t *priv = (sim_mp_priv_t *)mp->priv;
    if (priv) atomic_store(&priv->stop_req, true);
    if (mp->decode_thread_started) {
        pthread_t tid = mp->decode_thread;
        mp->decode_thread_started = 0;
        pthread_mutex_unlock(&mp->state_mutex);
        pthread_join(tid, NULL);
        pthread_mutex_lock(&mp->state_mutex);
    }
    atomic_store(&mp->running, 0);
    return 0;
}

int mediaplayer_play_video(mediaplayer_t *mp, const char *file, bool prts_owned)
{
    if (!mp || !file) return MP_PLAY_ERROR;
    if (atomic_load(&mp->held)) return MP_PLAY_BUSY;

    pthread_mutex_lock(&mp->state_mutex);
    mp_stop_locked(mp);
    mediaplayer_clear_error(mp);
    sim_mp_priv_t *priv = (sim_mp_priv_t *)mp->priv;
    atomic_store(&priv->stop_req, false);
    mp->prts_owned = prts_owned;
    snprintf(mp->input_path, sizeof(mp->input_path), "%s", file);
    snprintf(mp->video_path, sizeof(mp->video_path), "%s", file);
    atomic_store(&mp->running, 1);
    mp->session_gen++;
    if (pthread_create(&mp->decode_thread, NULL, sim_decode_thread, mp) != 0) {
        atomic_store(&mp->running, 0);
        pthread_mutex_unlock(&mp->state_mutex);
        return MP_PLAY_ERROR;
    }
    mp->decode_thread_started = 1;
    pthread_mutex_unlock(&mp->state_mutex);
    return 0;
}

int mediaplayer_switch_video(mediaplayer_t *mp, const char *file)
{
    return mediaplayer_play_video(mp, file, true);
}

int mediaplayer_stop(mediaplayer_t *mp)
{
    if (!mp) return 0;
    pthread_mutex_lock(&mp->state_mutex);
    int rc = mp_stop_locked(mp);
    pthread_mutex_unlock(&mp->state_mutex);
    return rc;
}

void mediaplayer_release_dma(mediaplayer_t *mp)
{
    (void)mediaplayer_stop(mp);
}

int mediaplayer_hold(mediaplayer_t *mp)
{
    if (!mp) return 0;
    atomic_store(&mp->held, 1);
    return mediaplayer_stop(mp);
}

void mediaplayer_release(mediaplayer_t *mp)
{
    if (mp) atomic_store(&mp->held, 0);
}

bool mediaplayer_playback_held(const mediaplayer_t *mp)
{
    return mp && atomic_load(&mp->held) != 0;
}

int mediaplayer_has_fatal_error(mediaplayer_t *mp)
{
    return mp ? (atomic_load(&mp->error_level) == MEDIAPLAYER_ERROR_FATAL) : 0;
}

void mediaplayer_clear_error(mediaplayer_t *mp)
{
    if (!mp) return;
    atomic_store(&mp->fatal_error, 0);
    atomic_store(&mp->error_level, MEDIAPLAYER_ERROR_NONE);
    atomic_store(&mp->error_code, 0);
}

void mediaplayer_set_error(mediaplayer_t *mp, mediaplayer_error_level_t level, int code)
{
    if (!mp) return;
    atomic_store(&mp->error_code, code);
    atomic_store(&mp->error_level, level);
    atomic_store(&mp->fatal_error, level == MEDIAPLAYER_ERROR_FATAL ? 1 : 0);
}

mediaplayer_error_level_t mediaplayer_get_error_level(mediaplayer_t *mp)
{
    return mp ? (mediaplayer_error_level_t)atomic_load(&mp->error_level) : MEDIAPLAYER_ERROR_NONE;
}

int mediaplayer_reap_decode_error(mediaplayer_t *mp, char *prts_path, size_t path_size)
{
    if (prts_path && path_size > 0U) prts_path[0] = '\0';
    if (!mp || atomic_load(&mp->error_level) == MEDIAPLAYER_ERROR_NONE) return 0;
    int code = atomic_exchange(&mp->error_code, 0);
    atomic_store(&mp->error_level, MEDIAPLAYER_ERROR_NONE);
    atomic_store(&mp->fatal_error, 0);
    if (mp->prts_owned && prts_path && path_size > 0U) {
        snprintf(prts_path, path_size, "%s", mp->input_path);
    }
    return code;
}

void mediaplayer_set_background_covered(mediaplayer_t *mp, bool covered)
{
    if (!mp || !mp->priv) return;
    sim_mp_priv_t *priv = (sim_mp_priv_t *)mp->priv;
    atomic_store(&priv->background_covered, covered);
}

void mediaplayer_update_background(mediaplayer_t *mp) { (void)mp; }

void mediaplayer_wait_for_background_change(mediaplayer_t *mp, unsigned int timeout_ms)
{
    (void)mp;
    sim_sleep_us((uint64_t)timeout_ms * 1000ULL);
}

int mediaplayer_set_video(mediaplayer_t *mp, const char *path)
{
    if (!mp || !path) return -1;
    snprintf(mp->input_path, sizeof(mp->input_path), "%s", path);
    snprintf(mp->video_path, sizeof(mp->video_path), "%s", path);
    return 0;
}

int mediaplayer_start(mediaplayer_t *mp)
{
    if (!mp || !mp->input_path[0]) return -1;
    return mediaplayer_play_video(mp, mp->input_path, true);
}

void mediaplayer_start_startup_cma_quiet(mediaplayer_t *mp, const char *reason) { (void)mp; (void)reason; }
void mediaplayer_end_startup_cma_quiet(mediaplayer_t *mp, const char *reason) { (void)mp; (void)reason; }
void mediaplayer_preserve_next_stop_frame(mediaplayer_t *mp) { (void)mp; }

mp_status_t mediaplayer_get_status(mediaplayer_t *mp)
{
    if (!mp) return MP_STATUS_STOPPED;
    if (atomic_load(&mp->error_level) == MEDIAPLAYER_ERROR_FATAL) return MP_STATUS_ERROR;
    return atomic_load(&mp->running) ? MP_STATUS_PLAYING : MP_STATUS_STOPPED;
}

bool mediaplayer_source_lost(mediaplayer_t *mp) { (void)mp; return false; }

uint32_t mediaplayer_get_presented_frames(const mediaplayer_t *mp)
{
    return mp ? atomic_load(&mp->presented_frames) : 0U;
}

bool mediaplayer_is_high_load(const mediaplayer_t *mp) { (void)mp; return false; }
