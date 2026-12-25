/*
 * FreeRTOS Cedrus H.264 + SDROT Video Player engine for upstream video_player UI.
 * Symbols are prefixed vp_mp_* (mapped via -D when compiling video_player/src/ui/ui.c)
 * so there is zero symbol collision with PRTS's background mediaplayer_rtos.c.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bsp_cedrus.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_timer.h"
#include "vdec/f1base.h"
#include "vdec/h264_dpb.h"
#include "vdec/h264_parser.h"
#include "vdec/mp4_demux.h"
#include "vdec/nalu.h"

#include "applications/video_player/src/config.h"
#include "applications/video_player/src/player/mediaplayer.h"

typedef struct {
    struct mp4_demux     demux;
    bool                 demux_open;
    struct h264_parser   parser;
    struct h264_dpb      dpb;
    bsp_cedrus_session_t cedrus;
    void                *rot_bufs[2];
    uint32_t             rot_buf_size;
    int                  rot_toggle;
    int                  cap_count;
    int                  max_ref;
    int                  max_fnum;
    int                  reorder;
    TaskHandle_t         task;
    atomic_int           stop_req;
    atomic_int           status;
    int                  last_shown_slot;
} vp_mp_priv_t;

static void compute_fit_rect(uint32_t src_w, uint32_t src_h,
                             uint32_t scr_w, uint32_t scr_h,
                             uint32_t *dx, uint32_t *dy,
                             uint32_t *dw, uint32_t *dh)
{
    if (src_w == 0U || src_h == 0U) {
        *dx = 0; *dy = 0; *dw = scr_w; *dh = scr_h;
        return;
    }
    if ((uint64_t)src_w * scr_h >= (uint64_t)scr_w * src_h) {
        *dw = scr_w;
        *dh = (uint32_t)(((uint64_t)src_h * scr_w) / src_w);
    } else {
        *dh = scr_h;
        *dw = (uint32_t)(((uint64_t)src_w * scr_h) / src_h);
    }
    if (*dw < 16U) *dw = 16U;
    if (*dh < 16U) *dh = 16U;
    *dx = (scr_w > *dw) ? ((scr_w - *dw) / 2U) : 0U;
    *dy = (scr_h > *dh) ? ((scr_h - *dh) / 2U) : 0U;
}

static unsigned int find_sync_sample_for_ms(const struct mp4_demux *d,
                                            uint32_t frame_dur_us, uint32_t target_ms)
{
    if (!d || d->samples_count == 0U || frame_dur_us == 0U) {
        return 0U;
    }
    uint64_t target_idx = ((uint64_t)target_ms * 1000ULL) / (uint64_t)frame_dur_us;
    if (target_idx >= d->samples_count) {
        target_idx = d->samples_count - 1U;
    }
    unsigned int best_sync = 0U;
    for (unsigned int i = 0; i <= (unsigned int)target_idx && i < d->samples_count; i++) {
        if (d->samples[i].sync) {
            best_sync = i;
        }
    }
    return best_sync;
}

static uint32_t sample_to_ms(uint32_t frame_dur_us, unsigned int idx)
{
    return (uint32_t)(((uint64_t)idx * (uint64_t)frame_dur_us) / 1000ULL);
}

static void vp_present_slot(mediaplayer_t *mp, vp_mp_priv_t *p, int slot)
{
    int angle = atomic_load(&mp->rot_request);
    if (angle != 0 && angle != 90 && angle != 180 && angle != 270) {
        angle = 0;
    }
    atomic_store(&mp->rot_angle, angle);

    const uint8_t *src_buf = (const uint8_t *)p->cedrus.cap_bufs[slot];
    const uint8_t *disp_buf = src_buf;
    uint32_t disp_w = p->cedrus.width;
    uint32_t disp_h = p->cedrus.height;
    uint32_t disp_stride = p->cedrus.cap_stride;
    uint32_t disp_uv_off = p->cedrus.cap_uv_offset;

    /* Panel yflip is handled centrally in bsp_disp_video_set_fb() via hardware VE SDROT;
     * only run app-level SDROT here when a non-zero rotation angle is requested. */
    if (angle != 0) {
        uint32_t out_w = (angle == 90 || angle == 270) ? p->cedrus.height : p->cedrus.width;
        uint32_t out_h = (angle == 90 || angle == 270) ? p->cedrus.width : p->cedrus.height;
        uint32_t r_stride = 0, r_uv = 0, r_sz = 0;
        bsp_cedrus_st12_layout(out_w, out_h, &r_stride, &r_uv, &r_sz);
        if (r_sz > p->rot_buf_size) {
            for (int i = 0; i < 2; i++) {
                if (p->rot_bufs[i]) bsp_dma_pool_free(p->rot_bufs[i]);
                p->rot_bufs[i] = bsp_dma_pool_alloc(r_sz, 4096U);
            }
            p->rot_buf_size = (p->rot_bufs[0] && p->rot_bufs[1]) ? r_sz : 0U;
        }
        if (p->rot_buf_size >= r_sz) {
            void *dst = p->rot_bufs[p->rot_toggle & 1];
            p->rot_toggle ^= 1;
            if (bsp_cedrus_sdrot(src_buf, dst, p->cedrus.width, p->cedrus.height,
                                 (uint32_t)angle, false, false) == 0) {
                disp_buf = (const uint8_t *)dst;
                disp_w = out_w;
                disp_h = out_h;
                disp_stride = r_stride;
                disp_uv_off = r_uv;
            }
        }
    }

    uint32_t dx = 0, dy = 0, dw = (uint32_t)mp->screen_width, dh = (uint32_t)mp->screen_height;
    compute_fit_rect(disp_w, disp_h, (uint32_t)mp->screen_width, (uint32_t)mp->screen_height,
                     &dx, &dy, &dw, &dh);

    bsp_disp_video_set_fb(disp_w, disp_h, dx, dy, dw, dh,
                          disp_stride, disp_buf, disp_buf + disp_uv_off);
    (void)bsp_disp_wait_vsync(25U);

    if (p->last_shown_slot >= 0 && p->last_shown_slot != slot) {
        h264_dpb_set_on_screen(&p->dpb, p->last_shown_slot, false);
    }
    h264_dpb_set_on_screen(&p->dpb, slot, true);
    h264_dpb_mark_displayed(&p->dpb, slot);
    p->last_shown_slot = slot;
}

static void vp_decode_task(void *arg)
{
    mediaplayer_t *mp = (mediaplayer_t *)arg;
    vp_mp_priv_t *p = (vp_mp_priv_t *)mp->priv;
    unsigned int sample_idx = 0;
    bool pending_flush = false;
    f1_pacer pacer;
    f1_init(&pacer, mp->frame_duration_us, p->demux.fraction, p->demux.denominator);

    while (!atomic_load(&p->stop_req)) {
        if (atomic_exchange(&mp->seek_pending, 0)) {
            uint32_t target = atomic_load(&mp->seek_target_ms);
            sample_idx = find_sync_sample_for_ms(&p->demux, mp->frame_duration_us, target);
            h264_dpb_init(&p->dpb, p->cap_count, p->max_ref, p->max_fnum, p->reorder);
            p->last_shown_slot = -1;
            pending_flush = false;
            pacer.next = 0ULL;
            pacer.carry = 0U;
            atomic_store(&mp->pos_ms, sample_to_ms(mp->frame_duration_us, sample_idx));
        }

        bool paused = atomic_load(&mp->paused) != 0;
        bool step = atomic_exchange(&mp->step_one, 0) != 0;
        if (paused && !step) {
            atomic_store(&p->status, MP_STATUS_PAUSED);
            /* Re-render current frame immediately if user changed rotation while paused */
            if (p->last_shown_slot >= 0 &&
                atomic_load(&mp->rot_request) != atomic_load(&mp->rot_angle)) {
                vp_present_slot(mp, p, p->last_shown_slot);
            }
            pacer.next = 0ULL;
            pacer.carry = 0U;
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        atomic_store(&p->status, paused ? MP_STATUS_PAUSED : MP_STATUS_PLAYING);

        int out = h264_dpb_next_output(&p->dpb, pending_flush);
        if (pending_flush && out < 0) {
            pending_flush = false;
        }

        while (out < 0 && !pending_flush && !atomic_load(&p->stop_req)) {
            if (sample_idx >= p->demux.samples_count) {
                sample_idx = 0;
                pending_flush = true;
                out = h264_dpb_next_output(&p->dpb, true);
                break;
            }
            if (sample_idx > 0 && p->demux.samples[sample_idx].sync) {
                out = h264_dpb_next_output(&p->dpb, true);
                if (out >= 0) break;
            }

            const uint8_t *au = NULL;
            uint32_t au_sz = 0;
            if (mp4_read_sample(&p->demux, sample_idx, &au, &au_sz) != MP4_OK || !au) {
                atomic_store(&p->status, MP_STATUS_ERROR);
                goto done;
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
            if (!have_hdr) continue;

            struct vdec_h264_ctrls ctrls;
            if (h264_parser_fill_controls(&p->parser, &hdr, &poc, &ctrls) != 0) {
                continue;
            }
            uint64_t ts = 0;
            int slot = h264_dpb_begin_frame(&p->dpb, &hdr, &poc, &ts, &ctrls);
            if (slot < 0) {
                if (p->last_shown_slot >= 0) {
                    h264_dpb_set_on_screen(&p->dpb, p->last_shown_slot, false);
                    p->last_shown_slot = -1;
                }
                slot = h264_dpb_begin_frame(&p->dpb, &hdr, &poc, &ts, &ctrls);
                if (slot < 0) continue;
            }
            if (bsp_cedrus_h264_decode_slice(&p->cedrus, slot, ts,
                                             vcl.data, (uint32_t)vcl.size, &ctrls, true) == 0) {
                h264_dpb_end_frame(&p->dpb, &hdr);
            } else {
                h264_dpb_abort_frame(&p->dpb);
            }
            out = h264_dpb_next_output(&p->dpb, false);
        }

        if (out >= 0) {
            if (!paused) {
                uint32_t wait_us = f1_wait(&pacer, bsp_timer_get_us64());
                while (wait_us > 0U &&
                       !atomic_load(&p->stop_req) &&
                       !atomic_load(&mp->seek_pending) &&
                       !atomic_load(&mp->paused)) {
                    uint32_t slice = (wait_us > 20000U) ? 20000U : wait_us;
                    usleep((useconds_t)slice);
                    wait_us -= slice;
                }
                if (atomic_load(&p->stop_req)) {
                    break;
                }
            }
            vp_present_slot(mp, p, out);
            atomic_store(&mp->pos_ms, sample_to_ms(mp->frame_duration_us, sample_idx));
        }
    }

done:
    bsp_disp_video_enable(false);
    p->task = NULL;
    vTaskDelete(NULL);
}

int vp_mp_init(mediaplayer_t *mp, hal_display_t *hal_display, int screen_width, int screen_height)
{
    if (!mp) return -1;
    memset(mp, 0, sizeof(*mp));
    vp_mp_priv_t *p = (vp_mp_priv_t *)calloc(1, sizeof(*p));
    if (!p) return -1;
    p->last_shown_slot = -1;
    atomic_store(&p->status, MP_STATUS_STOPPED);
    mp->priv = p;
    mp->hal_display = hal_display;
    mp->screen_width = screen_width;
    mp->screen_height = screen_height;
    return 0;
}

int vp_mp_play_video(mediaplayer_t *mp, const char *file)
{
    if (!mp || !mp->priv || !file) return -1;
    vp_mp_priv_t *p = (vp_mp_priv_t *)mp->priv;

    if (mp4_open(&p->demux, file) != MP4_OK || p->demux.codec != MP4_CODEC_H264) {
        printf("[vp] mp4_open failed: %s\n", file);
        if (p->demux.samples) mp4_close(&p->demux);
        return -1;
    }
    p->demux_open = true;
    h264_parser_init(&p->parser);
    if (p->demux.extradata_size &&
        h264_parser_parse_avcc(&p->parser, p->demux.extradata, p->demux.extradata_size) != 0) {
        mp4_close(&p->demux);
        p->demux_open = false;
        return -1;
    }

    const struct h264_sps *sps = h264_parser_get_sps(&p->parser, 0);
    p->max_ref  = (sps && sps->max_num_ref_frames) ? sps->max_num_ref_frames : 2;
    p->reorder  = (sps && sps->vui_reorder_valid) ? sps->vui_max_num_reorder_frames : p->max_ref;
    p->max_fnum = sps ? (1 << (sps->log2_max_frame_num_minus4 + 4)) : 16;
    p->cap_count = p->max_ref + p->reorder + 3;
    if (p->cap_count < 6) p->cap_count = 6;
    if (p->cap_count > 10) p->cap_count = 10;
    if (p->demux.width * p->demux.height > 480U * 854U && p->cap_count > 6) {
        p->cap_count = 6;
    }
    h264_dpb_init(&p->dpb, p->cap_count, p->max_ref, p->max_fnum, p->reorder);

    uint32_t alloc_nal = p->demux.max_sample_size;
    if (alloc_nal < 128U * 1024U) alloc_nal = 128U * 1024U;
    if (bsp_cedrus_session_open(&p->cedrus, p->demux.width, p->demux.height,
                                (uint32_t)p->cap_count, alloc_nal) != 0) {
        mp4_close(&p->demux);
        p->demux_open = false;
        return -1;
    }

    mp->frame_width = (int)p->demux.width;
    mp->frame_height = (int)p->demux.height;
    mp->frame_duration_us = p->demux.frame_duration_us ? p->demux.frame_duration_us : 33333U;
    if (mp->frame_duration_us < 10000U) mp->frame_duration_us = 10000U;
    if (mp->frame_duration_us > 100000U) mp->frame_duration_us = 100000U;
    uint32_t dur_ms = sample_to_ms(mp->frame_duration_us, p->demux.samples_count);
    atomic_store(&mp->duration_ms, dur_ms);
    atomic_store(&mp->pos_ms, 0U);

    /* Auto-rotate landscape video 90 deg CW on portrait screen */
    int init_rot = (p->demux.width > p->demux.height && mp->screen_height > mp->screen_width) ? 90 : 0;
    atomic_store(&mp->rot_request, init_rot);
    atomic_store(&mp->rot_angle, init_rot);
    atomic_store(&mp->paused, 0);
    atomic_store(&p->stop_req, 0);
    atomic_store(&p->status, MP_STATUS_PLAYING);

    if (xTaskCreate(vp_decode_task, "vp_dec", 8192, mp, 4, &p->task) != pdPASS) {
        bsp_cedrus_session_close(&p->cedrus);
        mp4_close(&p->demux);
        p->demux_open = false;
        return -1;
    }
    return 0;
}

int vp_mp_stop(mediaplayer_t *mp)
{
    if (!mp || !mp->priv) return 0;
    vp_mp_priv_t *p = (vp_mp_priv_t *)mp->priv;
    atomic_store(&p->stop_req, 1);
    for (int i = 0; i < 200 && p->task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bsp_disp_video_enable(false);
    for (int i = 0; i < 2; i++) {
        if (p->rot_bufs[i]) {
            bsp_dma_pool_free(p->rot_bufs[i]);
            p->rot_bufs[i] = NULL;
        }
    }
    p->rot_buf_size = 0;
    bsp_cedrus_session_close(&p->cedrus);
    if (p->demux_open) {
        mp4_close(&p->demux);
        p->demux_open = false;
    }
    atomic_store(&p->status, MP_STATUS_STOPPED);
    return 0;
}

int vp_mp_destroy(mediaplayer_t *mp)
{
    if (!mp) return 0;
    vp_mp_stop(mp);
    free(mp->priv);
    mp->priv = NULL;
    return 0;
}

mp_status_t vp_mp_get_status(mediaplayer_t *mp)
{
    extern bool hal_freertos_stop_requested(void);
    if (hal_freertos_stop_requested()) return MP_STATUS_STOPPED;
    if (!mp || !mp->priv) return MP_STATUS_STOPPED;
    return (mp_status_t)atomic_load(&((vp_mp_priv_t *)mp->priv)->status);
}

void vp_mp_set_paused(mediaplayer_t *mp, bool paused)
{
    if (mp) atomic_store(&mp->paused, paused ? 1 : 0);
}

bool vp_mp_get_paused(mediaplayer_t *mp)
{
    return mp && (atomic_load(&mp->paused) != 0);
}

int vp_mp_seek_ms(mediaplayer_t *mp, uint32_t target_ms)
{
    if (!mp) return -1;
    atomic_store(&mp->seek_target_ms, target_ms);
    atomic_store(&mp->seek_pending, 1);
    atomic_store(&mp->step_one, 1);
    return 0;
}

int vp_mp_set_rotation(mediaplayer_t *mp, int angle)
{
    if (!mp) return -1;
    angle = ((angle % 360) + 360) % 360;
    if (angle != 0 && angle != 90 && angle != 180 && angle != 270) return -1;
    atomic_store(&mp->rot_request, angle);
    return 0;
}

int vp_mp_get_rotation(mediaplayer_t *mp)
{
    return mp ? atomic_load(&mp->rot_angle) : 0;
}

uint32_t vp_mp_get_position_ms(mediaplayer_t *mp)
{
    return mp ? atomic_load(&mp->pos_ms) : 0U;
}

uint32_t vp_mp_get_duration_ms(mediaplayer_t *mp)
{
    return mp ? atomic_load(&mp->duration_ms) : 0U;
}
