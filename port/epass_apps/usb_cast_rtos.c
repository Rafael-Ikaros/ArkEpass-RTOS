/*
 * ArkEPass FreeRTOS Next — "USB 副屏投屏" (Low-Latency USB Screen Cast App)
 *
 * Receives framed stream over USB RNDIS TCP :9000 from the unified ArkEPass
 * Desktop Toolbox in two seamless modes:
 *   1. CAST_FMT_H264 (Hardware Cedrus VE + SDROT 90deg): 30-60 FPS low latency,
 *      zero-copy DEBE Layer 0 scanout (great for video / Bilibili / Cloud Genshin!)
 *   2. CAST_FMT_RGB565_TILE (Zero-Dependency RLE565 dirty-rect tiles): works out
 *      of the box on every Windows PC without ffmpeg, rendered to full-screen LVGL canvas.
 *
 * Automatically switches USB to temporary RNDIS on launch and restores the user's
 * previous USB mode cleanly on exit.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_cedrus.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_timer.h"
#include "cast_proto.h"
#include "hal_input.h"
#include "net_service.h"
#include "ui/font_registry.h"
#include "usb_service.h"
#include "vdec/h264_dpb.h"
#include "vdec/h264_parser.h"
#include "vdec/nalu.h"

extern bool hal_freertos_stop_requested(void);

#define CAST_BG_MAIN   0x0B1018U
#define CAST_BG_CARD   0x141E2DU
#define CAST_BORDER    0x2A3B52U
#define CAST_CYAN      0x38BDF8U
#define CAST_AMBER     0xFFB74DU
#define CAST_GREEN     0x4ADE80U
#define CAST_TEXT_PRI  0xF1F5F9U
#define CAST_TEXT_SEC  0x94A3B8U

typedef enum {
    CAST_MODE_IDLE = 0,
    CAST_MODE_H264 = 1,
    CAST_MODE_TILE = 2,
} cast_active_mode_t;

typedef struct {
    atomic_int           stop_req;
    atomic_int           rot_override;  /* 0=auto, 1=force 0, 2=force 90, 3=force 270 */
    atomic_int           active_mode;
    atomic_int           tile_dirty;
    atomic_uint          fps_x10;
    atomic_uint          kbps;
    atomic_uint          frame_w;
    atomic_uint          frame_h;
    atomic_uint          frames_total;

    TaskHandle_t         rx_task;
    atomic_uint          ctrl_seq;

    /* Cedrus H.264 decoder state (owned strictly by rx_task) */
    bsp_cedrus_session_t cedrus;
    struct h264_parser   parser;
    struct h264_dpb      dpb;
    void                *rot_bufs[2];
    uint32_t             rot_buf_size;
    int                  rot_toggle;
    int                  last_shown_slot;
    bool                 cedrus_open;
    bool                 dpb_configured;
    int                  dpb_max_ref;
    int                  dpb_max_fnum;
    bool                 logged_first_h264;
    bool                 decode_nack_sent;
    uint64_t             last_ack_us;
    uint32_t             h264_err_cnt;
    uint16_t             cedrus_w;
    uint16_t             cedrus_h;

    /* RGB565 Tile canvas buffer (dynamic panel size) */
    uint32_t             scr_w;
    uint32_t             scr_h;
    uint16_t            *tile_fb;
    lv_image_dsc_t       tile_dsc;

    /* LVGL UI objects (owned strictly by ui_task) */
    lv_obj_t            *root;
    lv_obj_t            *tile_img;
    lv_obj_t            *wait_card;
    lv_obj_t            *wait_status;
    lv_obj_t            *hud_pill;
    lv_obj_t            *hud_lbl;
    bool                 hud_visible;
} usb_cast_ctx_t;

static const lv_font_t *cast_font_title(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *cast_font_body(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz);
    return f ? f : lv_font_get_default();
}

static void cast_fit_rect(uint32_t src_w, uint32_t src_h,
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

static void cast_send_decode_ack(usb_cast_ctx_t *c, uint8_t ok)
{
    uint8_t ctrl[CAST_CTRL_SIZE];
    uint32_t seq = atomic_fetch_add(&c->ctrl_seq, 1U) + 1U;
    cast_proto_build_ctrl(ctrl, CAST_ACT_DECODE_ACK, ok, seq);
    (void)net_cast_send_ctrl(ctrl, sizeof(ctrl));
}

static void cast_cedrus_close(usb_cast_ctx_t *c)
{
    if (c->cedrus_open) {
        bsp_disp_video_enable(false);
        bsp_cedrus_session_close(&c->cedrus);
        c->cedrus_open = false;
        c->dpb_configured = false;
        c->dpb_max_ref = 0;
        c->dpb_max_fnum = 0;
        c->logged_first_h264 = false;
        c->decode_nack_sent = false;
        c->last_ack_us = 0ULL;
        c->cedrus_w = 0;
        c->cedrus_h = 0;
        c->last_shown_slot = -1;
    }
    for (int i = 0; i < 2; i++) {
        if (c->rot_bufs[i]) {
            bsp_dma_pool_free(c->rot_bufs[i]);
            c->rot_bufs[i] = NULL;
        }
    }
    c->rot_buf_size = 0;
}

static bool cast_cedrus_ensure_open(usb_cast_ctx_t *c, uint16_t w, uint16_t h)
{
    if (w < 64U || h < 64U || w > 1280U || h > 1280U) {
        return false;
    }
    if (c->cedrus_open && c->cedrus_w == w && c->cedrus_h == h) {
        return true;
    }
    cast_cedrus_close(c);

    /* Low-latency live stream: 4 capture slots fits comfortably inside 32 MiB F1C100s */
    uint32_t cap_cnt = (w * h > 480U * 854U) ? 4U : 5U;
    if (bsp_cedrus_session_open(&c->cedrus, w, h, cap_cnt, 192U * 1024U) != 0) {
        printf("[cast] cedrus_session_open(%ux%u) failed\n", (unsigned)w, (unsigned)h);
        return false;
    }
    h264_parser_init(&c->parser);
    h264_dpb_init(&c->dpb, (int)cap_cnt, 2, 16, 0);
    c->dpb_configured = false;
    c->dpb_max_ref = 2;
    c->dpb_max_fnum = 16;
    c->logged_first_h264 = false;
    c->h264_err_cnt = 0;
    c->last_shown_slot = -1;
    c->cedrus_w = w;
    c->cedrus_h = h;
    c->cedrus_open = true;
    printf("[cast] Cedrus live H.264 decoder ready: %ux%u (slots=%lu)\n",
           (unsigned)w, (unsigned)h, (unsigned long)cap_cnt);
    return true;
}

static void cast_present_h264_slot(usb_cast_ctx_t *c, int slot, uint8_t flags)
{
    int ov = atomic_load(&c->rot_override);
    int angle = 0;
    if (ov == 0) {
        /* Auto: rotate landscape stream (w > h or LANDSCAPE flag) by 90 deg to fill portrait panel */
        angle = ((flags & CAST_FLAG_LANDSCAPE) || (c->cedrus.width > c->cedrus.height)) ? 90 : 0;
    } else if (ov == 1) {
        angle = 0;
    } else if (ov == 2) {
        angle = 90;
    } else {
        angle = 270;
    }

    const uint8_t *src_buf = (const uint8_t *)c->cedrus.cap_bufs[slot];
    const uint8_t *disp_buf = src_buf;
    uint32_t disp_w = c->cedrus.width;
    uint32_t disp_h = c->cedrus.height;
    uint32_t disp_stride = c->cedrus.cap_stride;
    uint32_t disp_uv_off = c->cedrus.cap_uv_offset;

    /* Panel yflip is handled centrally in bsp_disp_video_set_fb() via hardware VE SDROT;
     * only run app-level SDROT here when a non-zero rotation angle is requested. */
    if (angle != 0) {
        uint32_t out_w = (angle == 90 || angle == 270) ? c->cedrus.height : c->cedrus.width;
        uint32_t out_h = (angle == 90 || angle == 270) ? c->cedrus.width : c->cedrus.height;
        uint32_t r_stride = 0, r_uv = 0, r_sz = 0;
        bsp_cedrus_st12_layout(out_w, out_h, &r_stride, &r_uv, &r_sz);
        if (r_sz > c->rot_buf_size) {
            for (int i = 0; i < 2; i++) {
                if (c->rot_bufs[i]) bsp_dma_pool_free(c->rot_bufs[i]);
                c->rot_bufs[i] = bsp_dma_pool_alloc(r_sz, 4096U);
            }
            c->rot_buf_size = (c->rot_bufs[0] && c->rot_bufs[1]) ? r_sz : 0U;
        }
        if (c->rot_buf_size >= r_sz) {
            void *dst = c->rot_bufs[c->rot_toggle & 1];
            c->rot_toggle ^= 1;
            if (bsp_cedrus_sdrot(src_buf, dst, c->cedrus.width, c->cedrus.height,
                                 (uint32_t)angle, false, false) == 0) {
                disp_buf = (const uint8_t *)dst;
                disp_w = out_w;
                disp_h = out_h;
                disp_stride = r_stride;
                disp_uv_off = r_uv;
            }
        }
    }

    uint32_t sw = c->scr_w ? c->scr_w : DISP_SAFE_WIDTH;
    uint32_t sh = c->scr_h ? c->scr_h : DISP_SAFE_HEIGHT;
    uint32_t dx = 0, dy = 0, dw = sw, dh = sh;
    cast_fit_rect(disp_w, disp_h, sw, sh, &dx, &dy, &dw, &dh);
    bsp_disp_video_set_fb(disp_w, disp_h, dx, dy, dw, dh,
                          disp_stride, disp_buf, disp_buf + disp_uv_off);

    if (c->last_shown_slot >= 0 && c->last_shown_slot != slot) {
        h264_dpb_set_on_screen(&c->dpb, c->last_shown_slot, false);
    }
    h264_dpb_set_on_screen(&c->dpb, slot, true);
    h264_dpb_mark_displayed(&c->dpb, slot);
    c->last_shown_slot = slot;
}

static void cast_decode_h264_au(usb_cast_ctx_t *c, const cast_frame_hdr_t *hdr,
                                const uint8_t *payload, uint32_t len)
{
    if (!cast_cedrus_ensure_open(c, hdr->width, hdr->height)) {
        if (!c->decode_nack_sent) {
            c->decode_nack_sent = true;
            cast_send_decode_ack(c, 0U);
        }
        return;
    }
    unsigned int cursor = 0;
    struct nalu n;
    struct h264_slice_hdr first_shdr;
    struct h264_poc frame_poc;
    struct vdec_h264_ctrls first_ctrls;
    bool frame_started = false;
    bool decode_failed = false;
    int slot = -1;
    uint64_t ts = 0;
    int slice_idx = 0;

    while (nalu_next_annexb(payload, len, &cursor, &n)) {
        unsigned int t = nalu_h264_type(&n);
        if (t == H264_NAL_SPS || t == H264_NAL_PPS) {
            if (h264_parser_parse_param_nal(&c->parser, &n) == 0 && t == H264_NAL_SPS) {
                const struct h264_sps *sps = h264_parser_get_sps(&c->parser, 0);
                if (sps) {
                    int max_ref = sps->max_num_ref_frames ? sps->max_num_ref_frames : 1;
                    int max_fnum = 1 << (sps->log2_max_frame_num_minus4 + 4);
                    if (max_ref > (int)c->cedrus.cap_count - 2) {
                        max_ref = (int)c->cedrus.cap_count - 2;
                        if (max_ref < 1) max_ref = 1;
                    }
                    if (!c->dpb_configured || c->dpb_max_ref != max_ref || c->dpb_max_fnum != max_fnum) {
                        h264_dpb_init(&c->dpb, (int)c->cedrus.cap_count, max_ref, max_fnum, 0);
                        c->last_shown_slot = -1;
                        c->dpb_configured = true;
                        c->dpb_max_ref = max_ref;
                        c->dpb_max_fnum = max_fnum;
                    }
                }
            }
        } else if (t == H264_NAL_SLICE || t == H264_NAL_IDR) {
            if (decode_failed) {
                continue;
            }
            struct h264_slice_hdr shdr;
            struct vdec_h264_ctrls ctrls;
            if (h264_parser_parse_slice(&c->parser, &n, &shdr) != 0) {
                if (c->h264_err_cnt++ < 5U) {
                    printf("[cast] h264 slice parse failed (nal=%u sz=%u)\n", t, n.size);
                }
                decode_failed = true;
                continue;
            }

            if (!frame_started) {
                h264_parser_compute_poc(&c->parser, &shdr, &frame_poc);
                first_shdr = shdr;
                if (h264_parser_fill_controls(&c->parser, &shdr, &frame_poc, &ctrls) != 0) {
                    if (c->h264_err_cnt++ < 5U) {
                        printf("[cast] h264 fill_controls failed\n");
                    }
                    decode_failed = true;
                    continue;
                }
                slot = h264_dpb_begin_frame(&c->dpb, &shdr, &frame_poc, &ts, &ctrls);
                if (slot < 0) {
                    if (c->last_shown_slot >= 0) {
                        h264_dpb_set_on_screen(&c->dpb, c->last_shown_slot, false);
                        c->last_shown_slot = -1;
                    }
                    slot = h264_dpb_begin_frame(&c->dpb, &shdr, &frame_poc, &ts, &ctrls);
                    if (slot < 0) {
                        if (c->h264_err_cnt++ < 5U) {
                            printf("[cast] h264 dpb_begin_frame returned %d\n", slot);
                        }
                        decode_failed = true;
                        continue;
                    }
                }
                first_ctrls = ctrls;
                frame_started = true;
            } else {
                /* Subsequent slice of same frame: refill slice header fields, keep DPB/ref lists */
                if (h264_parser_fill_controls(&c->parser, &shdr, &frame_poc, &ctrls) != 0) {
                    decode_failed = true;
                    continue;
                }
                ctrls.decode_params = first_ctrls.decode_params;
                memcpy(ctrls.slice_params.ref_pic_list0, first_ctrls.slice_params.ref_pic_list0,
                       sizeof(ctrls.slice_params.ref_pic_list0));
                memcpy(ctrls.slice_params.ref_pic_list1, first_ctrls.slice_params.ref_pic_list1,
                       sizeof(ctrls.slice_params.ref_pic_list1));
            }

            if (bsp_cedrus_h264_decode_slice(&c->cedrus, slot, ts,
                                             n.data, (uint32_t)n.size, &ctrls,
                                             (slice_idx == 0)) != 0) {
                if (c->h264_err_cnt++ < 5U) {
                    printf("[cast] cedrus decode_slice failed (slice=%d sz=%u)\n",
                           slice_idx, n.size);
                }
                decode_failed = true;
                continue;
            }
            slice_idx++;
        }
    }

    if (!frame_started) {
        return;
    }
    if (decode_failed) {
        h264_dpb_abort_frame(&c->dpb);
        if (!c->logged_first_h264 && c->h264_err_cnt >= 3U && !c->decode_nack_sent) {
            c->decode_nack_sent = true;
            cast_send_decode_ack(c, 0U);
        }
        return;
    }

    h264_dpb_end_frame(&c->dpb, &first_shdr);
    int out = h264_dpb_next_output(&c->dpb, true);
    if (out >= 0) {
        if (!c->logged_first_h264) {
            c->logged_first_h264 = true;
            printf("[cast] H264 live decode active: %ux%u slices=%d slot=%d\n",
                   (unsigned)hdr->width, (unsigned)hdr->height, slice_idx, out);
        }
        atomic_store(&c->active_mode, CAST_MODE_H264);
        cast_present_h264_slot(c, out, hdr->flags);
        uint64_t now_ack = bsp_timer_get_us64();
        if (c->last_ack_us == 0ULL || (now_ack - c->last_ack_us) >= 500000ULL) {
            c->last_ack_us = now_ack;
            c->decode_nack_sent = false;
            cast_send_decode_ack(c, 1U);
        }
    }
}

static void cast_decode_tiles(usb_cast_ctx_t *c, const cast_frame_hdr_t *hdr,
                              const uint8_t *payload, uint32_t len,
                              uint16_t *scratch, size_t scratch_pixels)
{
    if (!c->tile_fb) return;
    if (c->cedrus_open) {
        cast_cedrus_close(c);
    }

    size_t pos = 0;
    while (pos < len) {
        cast_tile_hdr_t th;
        if (!cast_proto_parse_tile_hdr(payload + pos, len - pos, &th)) {
            break;
        }
        pos += CAST_TILE_HDR_SIZE;
        const uint8_t *tdata = payload + pos;
        pos += th.byte_len;

        size_t npix = (size_t)th.w * (size_t)th.h;
        if (npix > scratch_pixels) continue;
        if (th.x >= c->scr_w || th.y >= c->scr_h) continue;

        bool ok = false;
        if (th.codec == CAST_TILE_CODEC_RLE565) {
            ok = cast_proto_decode_rle565(tdata, th.byte_len, scratch, npix);
        } else if (th.codec == CAST_TILE_CODEC_RAW && th.byte_len == npix * 2U) {
            for (size_t i = 0; i < npix; i++) {
                scratch[i] = cast_rd16(tdata + i * 2U);
            }
            ok = true;
        }
        if (!ok) continue;

        uint16_t max_w = (th.x + th.w <= c->scr_w) ? th.w : (uint16_t)(c->scr_w - th.x);
        uint16_t max_h = (th.y + th.h <= c->scr_h) ? th.h : (uint16_t)(c->scr_h - th.y);
        for (uint16_t row = 0; row < max_h; row++) {
            memcpy(c->tile_fb + (size_t)(th.y + row) * c->scr_w + th.x,
                   scratch + (size_t)row * th.w,
                   (size_t)max_w * sizeof(uint16_t));
        }
    }

    (void)hdr;
    atomic_store(&c->active_mode, CAST_MODE_TILE);
    atomic_store(&c->tile_dirty, 1);
}

static bool cast_recv_exact(usb_cast_ctx_t *c, uint8_t *dst, size_t need)
{
    size_t got = 0;
    while (got < need && !atomic_load(&c->stop_req)) {
        int r = net_cast_recv(dst + got, need - got, 100U);
        if (r < 0) return false;
        if (r == 0) continue;
        got += (size_t)r;
    }
    return got == need;
}

static void cast_rx_task_entry(void *arg)
{
    usb_cast_ctx_t *c = (usb_cast_ctx_t *)arg;
    uint8_t *payload = (uint8_t *)malloc(CAST_MAX_PAYLOAD);
    const size_t scratch_pix = 64U * 64U;
    uint16_t *scratch = (uint16_t *)malloc(scratch_pix * sizeof(uint16_t));

    uint64_t stat_t0 = bsp_timer_get_us64();
    uint32_t stat_frames = 0;
    uint32_t stat_bytes = 0;

    while (!atomic_load(&c->stop_req) && payload && scratch) {
        if (!net_cast_is_connected()) {
            if (atomic_load(&c->active_mode) != CAST_MODE_IDLE) {
                cast_cedrus_close(c);
                atomic_store(&c->active_mode, CAST_MODE_IDLE);
                atomic_store(&c->fps_x10, 0U);
                atomic_store(&c->kbps, 0U);
            }
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }

        uint8_t hbuf[CAST_HDR_SIZE];
        if (!cast_recv_exact(c, hbuf, CAST_HDR_SIZE)) {
            continue;
        }
        cast_frame_hdr_t hdr;
        if (!cast_proto_parse_hdr(hbuf, &hdr)) {
            printf("[cast] bad frame header, resync\n");
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (hdr.payload_len > 0U) {
            if (!cast_recv_exact(c, payload, hdr.payload_len)) {
                continue;
            }
        }

        if (hdr.fmt == CAST_FMT_PING) {
            continue;
        }

        atomic_store(&c->frame_w, hdr.width);
        atomic_store(&c->frame_h, hdr.height);

        if (hdr.fmt == CAST_FMT_H264) {
            cast_decode_h264_au(c, &hdr, payload, hdr.payload_len);
        } else if (hdr.fmt == CAST_FMT_RGB565_TILE) {
            cast_decode_tiles(c, &hdr, payload, hdr.payload_len, scratch, scratch_pix);
        }

        stat_frames++;
        stat_bytes += CAST_HDR_SIZE + hdr.payload_len;
        atomic_fetch_add(&c->frames_total, 1U);

        uint64_t now = bsp_timer_get_us64();
        if (now - stat_t0 >= 1000000ULL) {
            uint32_t dt_ms = (uint32_t)((now - stat_t0) / 1000ULL);
            if (dt_ms > 0U) {
                atomic_store(&c->fps_x10, (stat_frames * 10000U) / dt_ms);
                atomic_store(&c->kbps, (stat_bytes / dt_ms)); /* ~KB/s */
            }
            stat_frames = 0;
            stat_bytes = 0;
            stat_t0 = now;
        }
    }

    cast_cedrus_close(c);
    if (scratch) free(scratch);
    if (payload) free(payload);
    c->rx_task = NULL;
    vTaskDelete(NULL);
}

static void cast_build_ui(usb_cast_ctx_t *c)
{
    c->root = lv_screen_active();
    lv_obj_set_style_bg_color(c->root, lv_color_hex(CAST_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(c->root, LV_OBJ_FLAG_SCROLLABLE);

    /* Fullscreen RGB565 tile canvas image (hidden unless CAST_MODE_TILE) */
    c->tile_img = lv_image_create(c->root);
    lv_obj_set_pos(c->tile_img, 0, 0);
    lv_obj_set_size(c->tile_img, (int32_t)c->scr_w, (int32_t)c->scr_h);
    lv_image_set_src(c->tile_img, &c->tile_dsc);
    lv_obj_add_flag(c->tile_img, LV_OBJ_FLAG_HIDDEN);

    /* Waiting connection card (responsive 360x640 & 800x1280) */
    const int sc = (c->scr_w >= 640U) ? 2 : 1;
    int32_t card_w = (sc > 1) ? ((int32_t)c->scr_w - 72) : ((int32_t)c->scr_w - 28);
    int32_t card_h = (sc > 1) ? 980 : 530;
    int32_t card_x = ((int32_t)c->scr_w - card_w) / 2;
    int32_t card_y = (sc > 1) ? (((int32_t)c->scr_h - card_h) / 2) : 44;
    c->wait_card = lv_obj_create(c->root);
    lv_obj_set_pos(c->wait_card, card_x, card_y);
    lv_obj_set_size(c->wait_card, card_w, card_h);
    lv_obj_set_style_bg_color(c->wait_card, lv_color_hex(CAST_BG_CARD), 0);
    lv_obj_set_style_bg_opa(c->wait_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c->wait_card, lv_color_hex(CAST_BORDER), 0);
    lv_obj_set_style_border_width(c->wait_card, sc, 0);
    lv_obj_set_style_radius(c->wait_card, 12 * sc, 0);
    lv_obj_set_style_pad_all(c->wait_card, 16 * sc, 0);
    lv_obj_clear_flag(c->wait_card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(c->wait_card);
    lv_label_set_text(t, "USB 副屏投屏");
    lv_obj_set_style_text_font(t, cast_font_title(24 * sc), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(CAST_CYAN), 0);
    lv_obj_set_pos(t, 0, 8 * sc);

    lv_obj_t *sub = lv_label_create(c->wait_card);
    lv_label_set_text(sub, "Cedrus H.264 60FPS 硬解  ·  免驱 RLE565 副屏");
    lv_obj_set_style_text_font(sub, cast_font_body(13 * sc), 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(CAST_TEXT_SEC), 0);
    lv_obj_set_pos(sub, 0, 44 * sc);

    lv_obj_t *guide = lv_label_create(c->wait_card);
    lv_label_set_text(guide,
        "连接步骤：\n"
        "1. 已自动临时切换至免驱 USB RNDIS 模式\n"
        "2. 打开电脑端「ArkEPass 桌面工具箱」\n"
        "3. 切到「USB 副屏投屏」页选择显示器或\n"
        "   游戏/B站窗口，点击「开始投屏」\n\n"
        "投屏中按键：\n"
        "• KEY1  切换竖屏 / 横屏 90° 旋转\n"
        "• KEY2  切换电脑源显示器 / 窗口\n"
        "• KEY3  显示或隐藏右上角帧率浮层\n"
        "• KEY4  安全断开并恢复原 USB 模式");
    lv_label_set_long_mode(guide, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(guide, card_w - 36 * sc);
    lv_obj_set_style_text_font(guide, cast_font_body(14 * sc), 0);
    lv_obj_set_style_text_color(guide, lv_color_hex(CAST_TEXT_PRI), 0);
    lv_obj_set_style_text_line_space(guide, 6 * sc, 0);
    lv_obj_set_pos(guide, 0, 84 * sc);

    c->wait_status = lv_label_create(c->wait_card);
    lv_label_set_text(c->wait_status, "等待连接：192.168.7.1 : 9000 (TCP)");
    lv_label_set_long_mode(c->wait_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(c->wait_status, card_w - 36 * sc);
    lv_obj_set_style_text_font(c->wait_status, cast_font_body(13 * sc), 0);
    lv_obj_set_style_text_color(c->wait_status, lv_color_hex(CAST_AMBER), 0);
    lv_obj_set_pos(c->wait_status, 0, card_h - 90 * sc);

    /* Compact translucent HUD pill (shown on top of video/tile stream) */
    c->hud_pill = lv_obj_create(c->root);
    lv_obj_align(c->hud_pill, LV_ALIGN_TOP_RIGHT, -8 * sc, 8 * sc);
    lv_obj_set_size(c->hud_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c->hud_pill, lv_color_hex(0x0B1018U), 0);
    lv_obj_set_style_bg_opa(c->hud_pill, LV_OPA_70, 0);
    lv_obj_set_style_border_color(c->hud_pill, lv_color_hex(CAST_CYAN), 0);
    lv_obj_set_style_border_width(c->hud_pill, sc, 0);
    lv_obj_set_style_radius(c->hud_pill, 6 * sc, 0);
    lv_obj_set_style_pad_hor(c->hud_pill, 8 * sc, 0);
    lv_obj_set_style_pad_ver(c->hud_pill, 4 * sc, 0);
    lv_obj_add_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);

    c->hud_lbl = lv_label_create(c->hud_pill);
    lv_label_set_text(c->hud_lbl, "CAST");
    lv_obj_set_style_text_font(c->hud_lbl, cast_font_body(12 * sc), 0);
    lv_obj_set_style_text_color(c->hud_lbl, lv_color_hex(CAST_GREEN), 0);
}

int app_usb_cast_main(void)
{
    usb_cast_ctx_t *c = (usb_cast_ctx_t *)calloc(1, sizeof(*c));
    if (!c) return -1;

    c->last_shown_slot = -1;
    c->hud_visible = true;
    atomic_store(&c->stop_req, 0);
    atomic_store(&c->rot_override, 0);
    atomic_store(&c->active_mode, CAST_MODE_IDLE);
    atomic_store(&c->tile_dirty, 0);

    /* Allocate RGB565 tile framebuffer on cacheable heap */
    bsp_disp_get_safe_size(&c->scr_w, &c->scr_h);
    size_t fb_bytes = (size_t)c->scr_w * (size_t)c->scr_h * sizeof(uint16_t);
    c->tile_fb = (uint16_t *)calloc(1, fb_bytes);
    if (c->tile_fb) {
        memset(&c->tile_dsc, 0, sizeof(c->tile_dsc));
        c->tile_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        c->tile_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        c->tile_dsc.header.w = (uint32_t)c->scr_w;
        c->tile_dsc.header.h = (uint32_t)c->scr_h;
        c->tile_dsc.header.stride = c->scr_w * 2U;
        c->tile_dsc.data_size = (uint32_t)fb_bytes;
        c->tile_dsc.data = (const uint8_t *)c->tile_fb;
    }

    usb_svc_mode_t saved_usb = USB_SVC_MODE_MTP;
    (void)usb_service_enter_temp_rndis(&saved_usb);
    (void)net_cast_start();

    hal_input_t in;
    hal_input_init(&in);
    cast_build_ui(c);

    (void)xTaskCreate(cast_rx_task_entry, "usb_cast_rx", 6144, c, 4, &c->rx_task);

    bool running = true;
    int last_mode = CAST_MODE_IDLE;
    uint64_t last_hud_us = 0;

    while (running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;
            uint8_t ctrl[CAST_CTRL_SIZE];
            if (ev.key == HAL_KEY_1) {
                int ov = (atomic_load(&c->rot_override) + 1) % 4;
                atomic_store(&c->rot_override, ov);
                cast_proto_build_ctrl(ctrl, CAST_ACT_TOGGLE_ORIENT, (uint8_t)ov,
                                      atomic_fetch_add(&c->ctrl_seq, 1U) + 1U);
                (void)net_cast_send_ctrl(ctrl, sizeof(ctrl));
            } else if (ev.key == HAL_KEY_2) {
                cast_proto_build_ctrl(ctrl, CAST_ACT_NEXT_SOURCE, 0,
                                      atomic_fetch_add(&c->ctrl_seq, 1U) + 1U);
                (void)net_cast_send_ctrl(ctrl, sizeof(ctrl));
            } else if (ev.key == HAL_KEY_3) {
                c->hud_visible = !c->hud_visible;
                if (last_mode != CAST_MODE_IDLE) {
                    if (c->hud_visible) lv_obj_clear_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
                    else lv_obj_add_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
                }
            } else if (ev.key == HAL_KEY_4) {
                cast_proto_build_ctrl(ctrl, CAST_ACT_EXIT, 0,
                                      atomic_fetch_add(&c->ctrl_seq, 1U) + 1U);
                (void)net_cast_send_ctrl(ctrl, sizeof(ctrl));
                running = false;
                break;
            }
        }

        int cur_mode = atomic_load(&c->active_mode);
        if (cur_mode != last_mode) {
            last_mode = cur_mode;
            if (cur_mode == CAST_MODE_IDLE) {
                lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
                lv_obj_add_flag(c->tile_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(c->wait_card, LV_OBJ_FLAG_HIDDEN);
            } else if (cur_mode == CAST_MODE_H264) {
                /* Transparent LVGL layer lets DEBE Layer 0 hardware H.264 show through */
                lv_obj_set_style_bg_opa(c->root, LV_OPA_TRANSP, 0);
                lv_obj_add_flag(c->wait_card, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(c->tile_img, LV_OBJ_FLAG_HIDDEN);
                if (c->hud_visible) lv_obj_clear_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
            } else if (cur_mode == CAST_MODE_TILE) {
                lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
                lv_obj_add_flag(c->wait_card, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(c->tile_img, LV_OBJ_FLAG_HIDDEN);
                if (c->hud_visible) lv_obj_clear_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(c->hud_pill, LV_OBJ_FLAG_HIDDEN);
            }
            lv_obj_invalidate(c->root);
        }

        if (cur_mode == CAST_MODE_TILE && atomic_exchange(&c->tile_dirty, 0)) {
            lv_obj_invalidate(c->tile_img);
        }

        uint64_t now = bsp_timer_get_us64();
        if (now - last_hud_us >= 500000ULL) {
            last_hud_us = now;
            if (cur_mode == CAST_MODE_IDLE) {
                net_status_t ns;
                net_service_get_status(&ns);
                char sb[128];
                snprintf(sb, sizeof(sb), "USB：%s (%s : 9000)",
                         ns.link_up ? "RNDIS 已就绪，等待推流" : "正在枚举 RNDIS 网卡...",
                         ns.ip_str);
                lv_label_set_text(c->wait_status, sb);
            } else if (c->hud_visible) {
                uint32_t fx10 = atomic_load(&c->fps_x10);
                uint32_t kb = atomic_load(&c->kbps);
                char hb[64];
                snprintf(hb, sizeof(hb), "%s %lu.%lufps · %luKB/s",
                         cur_mode == CAST_MODE_H264 ? "H264" : "TILE",
                         (unsigned long)(fx10 / 10U), (unsigned long)(fx10 % 10U),
                         (unsigned long)kb);
                lv_label_set_text(c->hud_lbl, hb);
            }
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    /* Clean teardown */
    atomic_store(&c->stop_req, 1);
    net_cast_stop();
    for (int i = 0; i < 60 && c->rx_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bsp_disp_video_enable(false);
    hal_input_destroy(&in);
    usb_service_restore_temp_mode(saved_usb);
    if (c->tile_fb) free(c->tile_fb);
    free(c);
    return 0;
}
