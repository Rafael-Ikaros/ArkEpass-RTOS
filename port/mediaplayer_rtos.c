#include "render/mediaplayer.h"
#include "bsp_cedrus.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_timer.h"
#include "config.h"
#include "power_gov.h"
#include "utils/log.h"
#include "vdec/f1base.h"
#include "vdec/h264_dpb.h"
#include "vdec/h264_parser.h"
#include "vdec/mp4_demux.h"
#include "vdec/nalu.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern buffer_object_t g_video_buf;

typedef struct {
    struct mp4_demux     demux;
    bool                 demux_open;
    struct h264_parser   parser;
    struct h264_dpb      dpb;
    bsp_cedrus_session_t cedrus;
    bool                 video_plane_parked;
    atomic_bool          background_covered;
    int                  cap_count;
    /* VE 0x501 secondary 1/2 hardware downscale buffers (1:1 with DPB cap slots) */
    atomic_bool          sd_half_active;
    uint32_t             sd_width;
    uint32_t             sd_height;
    uint32_t             sd_stride;
    uint32_t             sd_uv_offset;
    uint32_t             sd_buf_size;
    void                *sd_bufs[BSP_CEDRUS_MAX_CAP_BUFS];
    /* Runtime right-side black bar detection (384->360, 768->720, etc.) */
    uint32_t             active_w;
    uint32_t             crop_checks;
    uint32_t             decoded_frames;
    /* Last emitted frame metadata for seamless handoff (e.g. one-shot ceremony -> loop.mp4) */
    atomic_bool          preserve_next_stop_frame;
    int                  last_emitted_slot;
    bool                 last_use_sd;
    uint32_t             last_w;
    uint32_t             last_h;
    uint32_t             last_stride;
    uint32_t             last_uv_off;
    /* Static per-slot queue items (1:1 with DPB cap slots -> zero per-frame calloc/free) */
    drm_warpper_queue_item_t slot_items[BSP_CEDRUS_MAX_CAP_BUFS];
} mp_rtos_priv_t;

static void mp_free_sd_bufs(mp_rtos_priv_t *p)
{
    if (!p) {
        return;
    }
    bsp_cedrus_h264_set_secondary_out(&p->cedrus, NULL, 0U, 0U);
    for (uint32_t i = 0U; i < BSP_CEDRUS_MAX_CAP_BUFS; i++) {
        if (p->sd_bufs[i]) {
            bsp_dma_pool_free(p->sd_bufs[i]);
            p->sd_bufs[i] = NULL;
        }
    }
    atomic_store(&p->sd_half_active, false);
    p->sd_width = 0U;
    p->sd_height = 0U;
    p->sd_stride = 0U;
    p->sd_uv_offset = 0U;
    p->sd_buf_size = 0U;
}

static inline void *slot_to_userdata(mediaplayer_t *mp, int slot)
{
    return (void *)(uintptr_t)(((uintptr_t)mp->session_gen << 8) | (uint32_t)(slot + 1));
}

static void mp_reclaim_free_items(mediaplayer_t *mp)
{
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    drm_warpper_queue_item_t *item = NULL;

    while (drm_warpper_try_dequeue_free_item(mp->drm_warpper,
                                             DRM_WARPPER_LAYER_VIDEO, &item) == 0 && item) {
        uintptr_t ud = (uintptr_t)item->userdata;
        int slot = (int)(ud & 0xFFU) - 1;
        bool mine = (ud >> 8) == mp->session_gen;
        if (slot >= 0 && mine) {
            h264_dpb_set_on_screen(&p->dpb, slot, false);
        }
        mp->items_in_flight--;
    }
}

static drm_warpper_queue_item_t *mp_make_frame_item(mediaplayer_t *mp, int slot)
{
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    if (!p || slot < 0 || slot >= (int)BSP_CEDRUS_MAX_CAP_BUFS) {
        return NULL;
    }
    drm_warpper_queue_item_t *item = &p->slot_items[slot];
    memset(item, 0, sizeof(*item));
    bool use_sd = (atomic_load(&p->sd_half_active) && p->sd_bufs[slot] != NULL);
    const uint8_t *y = use_sd ? (const uint8_t *)p->sd_bufs[slot]
                              : (const uint8_t *)p->cedrus.cap_bufs[slot];
    uint32_t uv_off = use_sd ? p->sd_uv_offset : p->cedrus.cap_uv_offset;
    uint32_t buf_w  = use_sd ? p->sd_width     : p->cedrus.width;
    uint32_t buf_h  = use_sd ? p->sd_height    : p->cedrus.height;
    uint32_t stride = use_sd ? p->sd_stride    : p->cedrus.cap_stride;

    /* Lazily detect baked-in right-side black bar on first bright frame + spot-check 3 more */
    if ((uint64_t)buf_w * 16ULL <= (uint64_t)buf_h * 9ULL) {
        p->active_w = buf_w;
        p->crop_checks = 4U;
    } else if (p->active_w == 0U || (p->crop_checks < 4U && (p->decoded_frames % 15U) == 0U)) {
        uint32_t det = bsp_disp_detect_st12_right_bar(y, buf_w, buf_h, stride);
        if (det > 0U) {
            p->crop_checks++;
            if (det > p->active_w) {
                p->active_w = det;
                if (det < buf_w) {
                    log_info("mediaplayer: detected right black bar %ux%u -> active_w=%u",
                             buf_w, buf_h, det);
                }
            }
        }
    }
    p->decoded_frames++;
    uint32_t send_active_w = (p->active_w > 0U && p->active_w <= buf_w) ? p->active_w : buf_w;

    item->mount.type = DRM_SRGN_ATOMIC_COMMIT_MOUNT_FB_YUV;
    item->mount.layer_id = (send_active_w < buf_w) ? send_active_w : 0U;
    item->mount.arg0 = (uint32_t)(uintptr_t)y;
    item->mount.arg1 = (uint32_t)(uintptr_t)(y + uv_off);
    item->mount.arg2 = ((uint32_t)buf_h << 16) | (uint32_t)buf_w;
    item->userdata = slot_to_userdata(mp, slot);
    item->on_heap = false;
    item->is_real_content_frame = true;

    h264_dpb_set_on_screen(&p->dpb, slot, true);
    h264_dpb_mark_displayed(&p->dpb, slot);
    p->last_emitted_slot = slot;
    p->last_use_sd       = use_sd;
    p->last_w            = buf_w;
    p->last_h            = buf_h;
    p->last_stride       = stride;
    p->last_uv_off       = uv_off;
    mp->items_in_flight++;
    return item;
}

static bool mp_pace_wait(mediaplayer_t *mp, f1_pacer *pacer)
{
    uint32_t wait_us = f1_wait(pacer, bsp_timer_get_us64());
    while (wait_us > 0U) {
        pthread_rwlock_rdlock(&mp->thread.rwlock);
        int stop = mp->thread.requested_stop;
        pthread_rwlock_unlock(&mp->thread.rwlock);
        if (stop) {
            return false;
        }
        uint32_t slice = (wait_us > 10000U) ? 10000U : wait_us;
        usleep((useconds_t)slice);
        wait_us -= slice;
    }
    return true;
}

static void mp_emit_frame(mediaplayer_t *mp, int slot, f1_pacer *pacer, uint64_t *last_present_us)
{
    if (!mp_pace_wait(mp, pacer)) {
        return;
    }

    uint64_t now = bsp_timer_get_us64();
    if (power_gov_is_video_eco_active() &&
        *last_present_us != 0ULL &&
        (now - *last_present_us) < 66667ULL) {
        /* Eco 15 Hz presentation throttle: keep decoding refs, skip DEBE scanout commit */
        mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
        h264_dpb_mark_displayed(&p->dpb, slot);
        return;
    }

    drm_warpper_queue_item_t *item = mp_make_frame_item(mp, slot);
    if (!item) {
        return;
    }

    if (drm_warpper_enqueue_display_item(mp->drm_warpper,
                                         DRM_WARPPER_LAYER_VIDEO, item) != 0) {
        mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
        h264_dpb_set_on_screen(&p->dpb, slot, false);
        mp->items_in_flight--;
        return;
    }
    *last_present_us = now;
    atomic_fetch_add(&mp->presented_frames, 1U);

    if (!atomic_exchange(&mp->startup_first_frame_notified, 1)) {
        drm_warpper_note_startup_fallback_video_ready(mp->drm_warpper);
        drm_warpper_request_prts_first_content_ready(mp->drm_warpper);
        drm_warpper_mark_prts_first_content_ready(mp->drm_warpper);
    }
}

static void *mp_decode_thread(void *param)
{
    mediaplayer_t *mp = (mediaplayer_t *)param;
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    unsigned int sample_idx = 0;
    bool pending_flush = false;
    f1_pacer pacer;
    uint64_t last_present_us = 0ULL;
    f1_init(&pacer, mp->frame_duration_us, p->demux.fraction, p->demux.denominator);

    log_info("mediaplayer: decode start path=%s (%ux%u samples=%u dur=%luus frac=%lu/%lu)",
             mp->input_path, p->demux.width, p->demux.height,
             p->demux.samples_count, (unsigned long)mp->frame_duration_us,
             (unsigned long)p->demux.fraction, (unsigned long)p->demux.denominator);

    for (;;) {
        pthread_rwlock_rdlock(&mp->thread.rwlock);
        int stop = mp->thread.requested_stop;
        pthread_rwlock_unlock(&mp->thread.rwlock);
        if (stop) {
            break;
        }

        if (atomic_load(&p->background_covered)) {
            usleep(20000);
            mp_reclaim_free_items(mp);
            pacer.next = 0ULL;
            pacer.carry = 0U;
            last_present_us = 0ULL;
            continue;
        }

        mp_reclaim_free_items(mp);

        int out = h264_dpb_next_output(&p->dpb, pending_flush);
        if (pending_flush && out < 0) {
            pending_flush = false;
        }

        while (out < 0 && !pending_flush) {
            pthread_rwlock_rdlock(&mp->thread.rwlock);
            stop = mp->thread.requested_stop;
            pthread_rwlock_unlock(&mp->thread.rwlock);
            if (stop) {
                break;
            }

            if (sample_idx >= p->demux.samples_count) {
                if (!mp->prts_owned) {
                    /* One-shot playback (e.g. theme launch ceremony): flush remaining DPB
                     * frames, then hold on the final frame until caller requests stop. */
                    int fslot;
                    while ((fslot = h264_dpb_next_output(&p->dpb, true)) >= 0) {
                        mp_emit_frame(mp, fslot, &pacer, &last_present_us);
                        mp_reclaim_free_items(mp);
                    }
                    for (;;) {
                        pthread_rwlock_rdlock(&mp->thread.rwlock);
                        stop = mp->thread.requested_stop;
                        pthread_rwlock_unlock(&mp->thread.rwlock);
                        if (stop) {
                            goto exit_thread;
                        }
                        mp_reclaim_free_items(mp);
                        usleep(20000);
                    }
                }
                sample_idx = 0;
                pending_flush = true;
                out = h264_dpb_next_output(&p->dpb, true);
                break;
            }

            if (sample_idx > 0 && p->demux.samples[sample_idx].sync) {
                out = h264_dpb_next_output(&p->dpb, true);
                if (out >= 0) {
                    break;
                }
            }

            const uint8_t *au = NULL;
            uint32_t au_sz = 0;
            int rd = MP4_ERR_IO;
            /* Tolerate transient SPI-NAND bus glitches (e.g. accidental FEL press ~500ms) */
            for (int io_try = 0; io_try < 10; io_try++) {
                rd = mp4_read_sample(&p->demux, sample_idx, &au, &au_sz);
                if (rd == MP4_OK && au) break;
                if (rd != MP4_ERR_IO) break;
                pthread_rwlock_rdlock(&mp->thread.rwlock);
                stop = mp->thread.requested_stop;
                pthread_rwlock_unlock(&mp->thread.rwlock);
                if (stop) goto exit_thread;
                usleep(60000);
            }
            if (rd != MP4_OK || !au) {
                mediaplayer_set_error(mp, MEDIAPLAYER_ERROR_FATAL,
                                      (rd == MP4_ERR_IO) ? MP_PLAY_SOURCE_LOST : MP_PLAY_UNAVAILABLE);
                pthread_rwlock_wrlock(&mp->thread.rwlock);
                mp->thread.state |= MEDIAPLAYER_DECODER_ERROR |
                    ((rd == MP4_ERR_IO) ? MEDIAPLAYER_SOURCE_LOST : 0);
                pthread_rwlock_unlock(&mp->thread.rwlock);
                goto exit_thread;
            }

            unsigned int cursor = 0;
            struct nalu n, vcl = {0};
            struct h264_slice_hdr hdr;
            struct h264_poc poc;
            bool have_hdr = false;

            while (nalu_next_length_prefixed(au, au_sz, p->demux.nal_length_size, &cursor, &n)) {
                unsigned int t = nalu_h264_type(&n);
                if (t == H264_NAL_SPS || t == H264_NAL_PPS) {
                    h264_parser_parse_param_nal(&p->parser, &n);
                } else if ((t == H264_NAL_SLICE || t == H264_NAL_IDR) && !have_hdr) {
                    if (h264_parser_parse_slice(&p->parser, &n, &hdr) == 0) {
                        h264_parser_compute_poc(&p->parser, &hdr, &poc);
                        vcl = n;
                        have_hdr = true;
                    }
                }
            }

            sample_idx++;
            if (!have_hdr) {
                continue;
            }

            struct vdec_h264_ctrls ctrls;
            if (h264_parser_fill_controls(&p->parser, &hdr, &poc, &ctrls) != 0) {
                mediaplayer_set_error(mp, MEDIAPLAYER_ERROR_FATAL, MP_PLAY_UNAVAILABLE);
                goto exit_thread;
            }

            int slot = -1;
            uint64_t ts = 0;
            for (int retry = 0; retry < 120; ) {
                pthread_rwlock_rdlock(&mp->thread.rwlock);
                stop = mp->thread.requested_stop;
                pthread_rwlock_unlock(&mp->thread.rwlock);
                if (stop) {
                    goto exit_thread;
                }
                slot = h264_dpb_begin_frame(&p->dpb, &hdr, &poc, &ts, &ctrls);
                if (slot >= 0) break;
                usleep((useconds_t)f1_slot_delay((unsigned int)retry));
                mp_reclaim_free_items(mp);
                if (!atomic_load(&p->background_covered)) {
                    retry++;
                }
            }
            if (slot < 0) {
                log_warn("mediaplayer: DPB slot wait timeout for %s", mp->input_path);
                mediaplayer_set_error(mp, MEDIAPLAYER_ERROR_FATAL, MP_PLAY_UNAVAILABLE);
                goto exit_thread;
            }

            if (atomic_load(&p->sd_half_active) && p->sd_bufs[slot] != NULL) {
                bsp_cedrus_h264_set_secondary_out(&p->cedrus, p->sd_bufs[slot],
                                                  p->sd_uv_offset, 0x00000501U);
            } else {
                bsp_cedrus_h264_set_secondary_out(&p->cedrus, NULL, 0U, 0U);
            }
            if (bsp_cedrus_h264_decode_slice(&p->cedrus, slot, ts,
                                             vcl.data, vcl.size, &ctrls, true) != 0) {
                h264_dpb_abort_frame(&p->dpb);
                log_warn("mediaplayer: Cedrus slice decode error for %s", mp->input_path);
                mediaplayer_set_error(mp, MEDIAPLAYER_ERROR_FATAL, MP_PLAY_UNAVAILABLE);
                goto exit_thread;
            }
            h264_dpb_end_frame(&p->dpb, &hdr);
            out = h264_dpb_next_output(&p->dpb, false);
        }

        if (out >= 0) {
            mp_emit_frame(mp, out, &pacer, &last_present_us);
        }
    }

exit_thread:
    pthread_rwlock_wrlock(&mp->thread.rwlock);
    mp->thread.state |= MEDIAPLAYER_DECODER_EXIT;
    pthread_rwlock_unlock(&mp->thread.rwlock);
    log_info("mediaplayer: decode ended");
    return NULL;
}

static int mp_open_and_spawn_locked(mediaplayer_t *mp)
{
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;

    if (p->demux_open) {
        mp4_close(&p->demux);
        p->demux_open = false;
    }
    int open_mp4_rc = -1;
    for (int open_try = 0; open_try < 4; open_try++) {
        open_mp4_rc = mp4_open(&p->demux, mp->input_path);
        if (open_mp4_rc == 0) break;
        if (open_try < 3) {
            usleep(80000);
        }
    }
    if (open_mp4_rc != 0) {
        log_error("mediaplayer: mp4_open failed: %s", mp->input_path);
        return MP_PLAY_SOURCE_LOST;
    }
    p->demux_open = true;

    if (p->demux.codec != MP4_CODEC_H264 || p->demux.width == 0U || p->demux.height == 0U) {
        mp4_close(&p->demux);
        p->demux_open = false;
        return MP_PLAY_UNSUPPORTED;
    }

    h264_parser_init(&p->parser);
    if (p->demux.extradata_size &&
        h264_parser_parse_avcc(&p->parser, p->demux.extradata, p->demux.extradata_size) != 0) {
        mp4_close(&p->demux);
        p->demux_open = false;
        return MP_PLAY_UNSUPPORTED;
    }

    const struct h264_sps *sps = h264_parser_get_sps(&p->parser, 0);
    int max_ref = (sps && sps->max_num_ref_frames) ? sps->max_num_ref_frames : 2;
    int reorder = (sps && sps->vui_reorder_valid) ? sps->vui_max_num_reorder_frames : max_ref;
    bool is_hd = ((uint32_t)p->demux.width * (uint32_t)p->demux.height) > (512U * 512U);
    bool tight_dma = (bsp_dma_pool_total() <= (14U * 1024U * 1024U));
    int cap_count = max_ref + reorder + ((is_hd && tight_dma) ? 1 : (is_hd ? 2 : 3));
    if (is_hd) {
        if (tight_dma) {
            if (cap_count < 4) cap_count = 4;
            if (cap_count > 6) cap_count = 6;
        } else {
            if (cap_count < 6) cap_count = 6;
            if (cap_count > 10) cap_count = 10;
        }
    } else {
        if (cap_count < 8) cap_count = 8;
        if (cap_count > 14) cap_count = 14;
    }

    uint32_t safe_w = DISP_SAFE_WIDTH, safe_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&safe_w, &safe_h);
    bool want_half = (p->demux.width >= safe_w * 2U && p->demux.height >= safe_h * 2U &&
                      p->demux.width >= 64U && p->demux.height >= 64U);

    bool can_reuse = p->cedrus.active &&
                     p->cedrus.width == p->demux.width &&
                     p->cedrus.height == p->demux.height &&
                     p->cedrus.cap_count >= (uint32_t)cap_count &&
                     p->cedrus.max_nal_size >= p->demux.max_sample_size + 64U;
    if (!can_reuse) {
        mp_free_sd_bufs(p);
        if (p->cedrus.active) {
            bsp_cedrus_session_close(&p->cedrus);
        }
        uint32_t alloc_nal = p->demux.max_sample_size;
        if (alloc_nal < 128U * 1024U) alloc_nal = 128U * 1024U;
        int open_rc = bsp_cedrus_session_open(&p->cedrus, p->demux.width, p->demux.height,
                                              (uint32_t)cap_count, alloc_nal);
        /* On tight-memory F1C100s (32 MiB), gracefully step down HD capture slots on OOM */
        while (open_rc != 0 && is_hd && cap_count > 4) {
            cap_count--;
            open_rc = bsp_cedrus_session_open(&p->cedrus, p->demux.width, p->demux.height,
                                              (uint32_t)cap_count, alloc_nal);
        }
        if (open_rc != 0) {
            log_error("mediaplayer: Cedrus session open failed (%ux%u cap=%d)",
                      p->demux.width, p->demux.height, cap_count);
            mp4_close(&p->demux);
            p->demux_open = false;
            return MP_PLAY_UNAVAILABLE;
        }
    } else {
        memset(p->cedrus.cap_ts, 0, sizeof(p->cedrus.cap_ts));
    }

    p->cap_count = (int)p->cedrus.cap_count;
    if (want_half) {
        uint32_t sd_w = (p->demux.width >> 1) & ~1U;
        uint32_t sd_h = (p->demux.height >> 1) & ~1U;
        uint32_t sd_stride = 0U, sd_uv = 0U, sd_sz = 0U;
        bsp_cedrus_st12_layout(sd_w, sd_h, &sd_stride, &sd_uv, &sd_sz);
        if (!atomic_load(&p->sd_half_active) || p->sd_width != sd_w || p->sd_height != sd_h ||
            p->sd_buf_size < sd_sz) {
            mp_free_sd_bufs(p);
            bool ok = (sd_sz > 0U && p->cap_count <= (int)BSP_CEDRUS_MAX_CAP_BUFS);
            for (int i = 0; ok && i < p->cap_count; i++) {
                p->sd_bufs[i] = bsp_dma_pool_alloc(sd_sz, 4096U);
                if (!p->sd_bufs[i]) {
                    ok = false;
                }
            }
            if (ok) {
                p->sd_width = sd_w;
                p->sd_height = sd_h;
                p->sd_stride = sd_stride;
                p->sd_uv_offset = sd_uv;
                p->sd_buf_size = sd_sz;
                atomic_store(&p->sd_half_active, true);
                log_info("mediaplayer: VE 0x501 1/2 scale enabled (%ux%u -> %ux%u, %d bufs)",
                         p->demux.width, p->demux.height, sd_w, sd_h, p->cap_count);
            } else {
                mp_free_sd_bufs(p);
            }
        }
    } else if (atomic_load(&p->sd_half_active)) {
        mp_free_sd_bufs(p);
    }

    p->active_w = 0U;
    p->crop_checks = 0U;
    p->decoded_frames = 0U;
    p->last_emitted_slot = -1;
    int max_fnum = sps ? (1 << (sps->log2_max_frame_num_minus4 + 4)) : 16;
    h264_dpb_init(&p->dpb, p->cap_count, max_ref, max_fnum, reorder);

    mp->frame_duration_us = p->demux.frame_duration_us ? p->demux.frame_duration_us : 33333U;
    mp->session_gen++;
    if (mp->session_gen == 0U) mp->session_gen = 1U;
    mp->session_open = true;

    pthread_rwlock_wrlock(&mp->thread.rwlock);
    mp->thread.state = 0;
    mp->thread.requested_stop = 0;
    pthread_rwlock_unlock(&mp->thread.rwlock);

    drm_warpper_open_layer_fb_gate(mp->drm_warpper, DRM_WARPPER_LAYER_VIDEO);
    p->video_plane_parked = false;

    if (pthread_create(&mp->decode_thread, NULL, mp_decode_thread, mp) != 0) {
        return MP_PLAY_UNAVAILABLE;
    }
    mp->decode_thread_started = 1;
    atomic_store(&mp->running, 1);
    return 0;
}

static int mp_stop_locked(mediaplayer_t *mp, bool keep_last_frame)
{
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    if (!mp->session_open && !mp->decode_thread_started) {
        return 0;
    }

    bool preserve = keep_last_frame || atomic_exchange(&p->preserve_next_stop_frame, false);

    pthread_rwlock_wrlock(&mp->thread.rwlock);
    mp->thread.requested_stop = 1;
    pthread_rwlock_unlock(&mp->thread.rwlock);

    if (mp->decode_thread_started) {
        pthread_join(mp->decode_thread, NULL);
        mp->decode_thread_started = 0;
    }

    drm_warpper_close_layer_fb_gate(mp->drm_warpper, DRM_WARPPER_LAYER_VIDEO);
    if (g_video_buf.vaddr != NULL) {
        bool parked_last = false;
        if (preserve && p->last_emitted_slot >= 0 &&
            p->last_emitted_slot < p->cap_count &&
            p->last_emitted_slot < (int)BSP_CEDRUS_MAX_CAP_BUFS) {
            const void *src_y = p->last_use_sd
                ? p->sd_bufs[p->last_emitted_slot]
                : p->cedrus.cap_bufs[p->last_emitted_slot];
            uint32_t aw = (p->last_w + 31U) & ~31U;
            uint32_t ah = (p->last_h + 31U) & ~31U;
            size_t copy_sz = ((size_t)aw * (size_t)ah * 3U) / 2U;
            if (src_y != NULL &&
                p->last_w > 0U && p->last_h > 0U &&
                p->last_w <= g_video_buf.width && p->last_h <= g_video_buf.height &&
                p->last_stride == aw && p->last_uv_off == aw * ah &&
                copy_sz > 0U && copy_sz <= g_video_buf.size) {
                memcpy(g_video_buf.vaddr, src_y, copy_sz);
                buffer_object_t snap = g_video_buf;
                snap.width  = p->last_w;
                snap.height = p->last_h;
                drm_warpper_park_video_buffer(mp->drm_warpper, &snap);
                parked_last = true;
            }
        }
        if (!parked_last) {
            uint32_t aw = (g_video_buf.width + 31U) & ~31U;
            uint32_t ah = (g_video_buf.height + 31U) & ~31U;
            bsp_disp_fill_tiled_nv12_black(g_video_buf.vaddr, aw, aw * ah, g_video_buf.size);
            drm_warpper_park_video_buffer(mp->drm_warpper, &g_video_buf);
        }
    }
    p->last_emitted_slot = -1;
    p->video_plane_parked = true;
    mp_reclaim_free_items(mp);

    if (p->demux_open) {
        mp4_close(&p->demux);
        p->demux_open = false;
    }

    mp->session_open = false;
    atomic_store(&mp->running, 0);
    return 0;
}

int mediaplayer_init(mediaplayer_t *mp, drm_warpper_t *drm_warpper)
{
    if (!mp || !drm_warpper) return -1;
    memset(mp, 0, sizeof(*mp));
    mp->drm_warpper = drm_warpper;
    mp->priv = calloc(1, sizeof(mp_rtos_priv_t));
    if (!mp->priv) return -1;
    atomic_store(&((mp_rtos_priv_t *)mp->priv)->preserve_next_stop_frame, false);
    ((mp_rtos_priv_t *)mp->priv)->last_emitted_slot = -1;
    pthread_mutex_init(&mp->state_mutex, NULL);
    pthread_rwlock_init(&mp->thread.rwlock, NULL);
    mp->session_gen = 1;
    return 0;
}

int mediaplayer_destroy(mediaplayer_t *mp)
{
    if (!mp) return 0;
    mediaplayer_stop(mp);
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    if (p) {
        mp_free_sd_bufs(p);
        if (p->cedrus.active) {
            bsp_cedrus_session_close(&p->cedrus);
        }
        free(p);
        mp->priv = NULL;
    }
    pthread_rwlock_destroy(&mp->thread.rwlock);
    pthread_mutex_destroy(&mp->state_mutex);
    return 0;
}

int mediaplayer_set_video(mediaplayer_t *mp, const char *path)
{
    if (!mp || !path) return -1;
    pthread_mutex_lock(&mp->state_mutex);
    snprintf(mp->input_path, sizeof(mp->input_path), "%s", path);
    snprintf(mp->video_path, sizeof(mp->video_path), "%s", path);
    pthread_mutex_unlock(&mp->state_mutex);
    return 0;
}

int mediaplayer_start(mediaplayer_t *mp)
{
    if (!mp || !mp->input_path[0]) return -1;
    if (atomic_load(&mp->held)) return MP_PLAY_BUSY;
    pthread_mutex_lock(&mp->state_mutex);
    mp_stop_locked(mp, false);
    mediaplayer_clear_error(mp);
    int rc = mp_open_and_spawn_locked(mp);
    pthread_mutex_unlock(&mp->state_mutex);
    return rc;
}

int mediaplayer_play_video(mediaplayer_t *mp, const char *file, bool prts_owned)
{
    if (!mp || !file) return MP_PLAY_ERROR;
    if (atomic_load(&mp->held)) return MP_PLAY_BUSY;
    pthread_mutex_lock(&mp->state_mutex);
    bool keep_last = (mp->session_open && !mp->prts_owned);
    mp_stop_locked(mp, keep_last);
    if (mp->priv) {
        ((mp_rtos_priv_t *)mp->priv)->last_emitted_slot = -1;
    }
    mediaplayer_clear_error(mp);
    mp->prts_owned = prts_owned;
    snprintf(mp->input_path, sizeof(mp->input_path), "%s", file);
    snprintf(mp->video_path, sizeof(mp->video_path), "%s", file);
    int rc = mp_open_and_spawn_locked(mp);
    pthread_mutex_unlock(&mp->state_mutex);
    return rc;
}

int mediaplayer_switch_video(mediaplayer_t *mp, const char *file)
{
    return mediaplayer_play_video(mp, file, true);
}

void mediaplayer_preserve_next_stop_frame(mediaplayer_t *mp)
{
    if (mp && mp->priv) {
        atomic_store(&((mp_rtos_priv_t *)mp->priv)->preserve_next_stop_frame, true);
    }
}

int mediaplayer_stop(mediaplayer_t *mp)
{
    if (!mp) return 0;
    pthread_mutex_lock(&mp->state_mutex);
    int rc = mp_stop_locked(mp, false);
    pthread_mutex_unlock(&mp->state_mutex);
    return rc;
}

void mediaplayer_release_dma(mediaplayer_t *mp)
{
    if (!mp) return;
    pthread_mutex_lock(&mp->state_mutex);
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    if (p) {
        atomic_store(&p->preserve_next_stop_frame, false);
    }
    mp_stop_locked(mp, false);
    if (p) {
        mp_free_sd_bufs(p);
        if (p->cedrus.active) {
            bsp_cedrus_session_close(&p->cedrus);
        }
    }
    pthread_mutex_unlock(&mp->state_mutex);
}

int mediaplayer_hold(mediaplayer_t *mp)
{
    if (!mp) return 0;
    atomic_store(&mp->held, 1);
    return mediaplayer_stop(mp);
}

void mediaplayer_release(mediaplayer_t *mp)
{
    if (mp) {
        atomic_store(&mp->held, 0);
    }
}

bool mediaplayer_playback_held(const mediaplayer_t *mp)
{
    return mp && atomic_load(&mp->held) != 0;
}

int mediaplayer_reap_decode_error(mediaplayer_t *mp, char *prts_path, size_t path_size)
{
    if (prts_path && path_size > 0U) {
        prts_path[0] = '\0';
    }
    if (!mp) return 0;
    if (atomic_load(&mp->error_level) == MEDIAPLAYER_ERROR_NONE) {
        return 0;
    }
    int code = atomic_exchange(&mp->error_code, 0);
    atomic_store(&mp->error_level, MEDIAPLAYER_ERROR_NONE);
    atomic_store(&mp->fatal_error, 0);
    if (mp->prts_owned && prts_path && path_size > 0U) {
        snprintf(prts_path, path_size, "%s", mp->input_path);
    }
    return code;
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

void mediaplayer_set_background_covered(mediaplayer_t *mp, bool covered)
{
    if (!mp || !mp->priv) return;
    mp_rtos_priv_t *p = (mp_rtos_priv_t *)mp->priv;
    atomic_store(&p->background_covered, covered);
}

void mediaplayer_update_background(mediaplayer_t *mp) { (void)mp; }
void mediaplayer_wait_for_background_change(mediaplayer_t *mp, unsigned int timeout_ms) {
    (void)mp; (void)timeout_ms;
}
void mediaplayer_start_startup_cma_quiet(mediaplayer_t *mp, const char *reason) {
    (void)mp; (void)reason;
}
void mediaplayer_end_startup_cma_quiet(mediaplayer_t *mp, const char *reason) {
    (void)mp; (void)reason;
}

mp_status_t mediaplayer_get_status(mediaplayer_t *mp)
{
    if (!mp) return MP_STATUS_STOPPED;
    if (mediaplayer_has_fatal_error(mp)) return MP_STATUS_ERROR;
    return atomic_load(&mp->running) ? MP_STATUS_PLAYING : MP_STATUS_STOPPED;
}

bool mediaplayer_source_lost(mediaplayer_t *mp)
{
    if (!mp) return false;
    return (mp->thread.state & MEDIAPLAYER_SOURCE_LOST) != 0;
}

uint32_t mediaplayer_get_presented_frames(const mediaplayer_t *mp)
{
    if (!mp) return 0U;
    return atomic_load(&mp->presented_frames);
}

bool mediaplayer_is_high_load(const mediaplayer_t *mp)
{
    if (!mp || !mp->priv || !atomic_load(&mp->running)) {
        return false;
    }
    const mp_rtos_priv_t *p = (const mp_rtos_priv_t *)mp->priv;
    if (atomic_load(&p->background_covered)) {
        return false;
    }
    if (p->cedrus.active) {
        bool sd_active = atomic_load(&p->sd_half_active);
        uint32_t eff_w = sd_active ? p->sd_width  : p->cedrus.width;
        uint32_t eff_h = sd_active ? p->sd_height : p->cedrus.height;
        if (eff_w * eff_h > (512U * 512U)) {
            return true;
        }
    }
    return false;
}
