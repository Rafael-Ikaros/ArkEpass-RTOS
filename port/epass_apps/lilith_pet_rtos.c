/*
 * ArkEPass RTOS Dynamic Native App (.epapp) — 莉莉丝互动桌宠 (lilith_pet)
 *
 * Plan A: 60 FPS Hardware Cedrus VE H.264 State-Machine Clips (LPK1) +
 *         LVGL 9.6 Transparent Interactive Overlay (DEBE Layer 0 + Layer 2).
 *
 * Strictly uses ONLY the 345 already-exported firmware symbols in epapp_symtab.c
 * so the built .epapp can be hot-installed onto existing v1.4.0 firmware with
 * zero unresolved symbols and zero firmware rebuilds.
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_cedrus.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "hal_input.h"
#include "lilith_pack.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "vdec/h264_dpb.h"
#include "vdec/h264_parser.h"
#include "vdec/nalu.h"

extern bool hal_freertos_stop_requested(void);
extern syscfg_data_t *vfs_get_syscfg(void);

#define LP_BG_DARK       0x0B1018U
#define LP_BG_CARD       0x131C2BU
#define LP_BG_PILL       0x0E1522U
#define LP_BORDER_PINK   0xF472B6U
#define LP_BORDER_DIM    0x334155U
#define LP_ACCENT_PINK   0xF9A8D4U
#define LP_ACCENT_CYAN   0x38BDF8U
#define LP_ACCENT_GREEN  0x4ADE80U
#define LP_ACCENT_AMBER  0xFBBF24U
#define LP_TEXT_PRI      0xF8FAFCU
#define LP_TEXT_SEC      0x94A3B8U

#define LP_MAX_AU_BYTES     (192U * 1024U)
#define LP_BUBBLE_SHOW_US   3500000ULL
#define LP_MENU_VISIBLE     6
#define LP_EXTRA_MENU_ITEMS 2 /* Auto-schedule + HUD toggle */

typedef struct {
    const char *id_substr;
    const char *lines[3];
    int         count;
} lilith_quote_group_t;

static const lilith_quote_group_t s_quotes[] = {
    { "rub_head",   { "唔……再摸头的话，头发会被你揉乱的啦。", "嗯？你的手好暖和……再多摸一会儿也可以哦。", "呼呼~ 真是拿你没办法呢。" }, 3 },
    { "shy",        { "才、才不是因为开心才笑的呢！", "别一直盯着我看啦，怪不好意思的……", "笨蛋，突然这样人家会害羞的。" }, 3 },
    { "blush",      { "脸、脸红才不是因为你呢！", "喂！离得太近啦……心脏都要跳出来了。", "哼，就知道欺负我。" }, 3 },
    { "greet",      { "欢迎回来！今天也辛苦啦~", "呀吼！你终于来看莉莉丝啦！", "随时都在等你哦，接下来打算做什么？" }, 3 },
    { "pout",       { "哼，刚才是不是又在看别人了？", "不理你了……除非你再哄哄我。", "人家也是会吃醋的哦。" }, 3 },
    { "angry",      { "喂！太过分了啦！我要真的生气了哦！", "哼哼，这笔账先记在小本本上！", "再捉弄我的话，今晚就不陪你熬夜了！" }, 3 },
    { "flirt",      { "猜猜我现在在想什么？嘻嘻，保密~", "怎么啦，被莉莉丝迷住了吗？", "今天也只许看着我一个人哦。" }, 3 },
    { "confetti",   { "锵锵——！今日份的好运全部送给你！", "庆祝时刻！要一直开开心心的哦！", "太棒啦，值得好好纪念一下！" }, 3 },
    { "yawn",       { "哈啊……有点犯困了呢，你也别太累哦。", "稍微伸个懒腰，休息五分钟吧？", "困困的……要一起打个盹吗？" }, 3 },
    { "sit",        { "沙发软绵绵的，一起坐会儿吧~", "忙累了就靠过来歇一歇。", "这个角度看你刚刚好呢。" }, 3 },
    { "sleep",      { "晚安……梦里也要见到你哦。", "呼……别太晚睡，记得盖好被子……", "已经很晚啦，莉莉丝先睡一步~" }, 3 },
    { "stand",      { "精神满满！随时准备听你差遣~", "站姿模式切换完成，今天也要元气十足！", "嗯哼，有什么想一起做的事吗？" }, 3 },
};

static const char *s_fallback_quotes[] = {
    "莉莉丝随时都在你身边哦~",
    "点一下 KEY1 摸摸头，KEY2 可以换姿态哦！",
    "今天也要好好照顾自己呀。",
};

typedef struct {
    FILE             *fp;
    lpk_header_t      hdr;
    lpk_clip_entry_t  clips[LPK_MAX_CLIPS];
    uint32_t         *frame_lens[LPK_MAX_CLIPS];
    char              pack_path[96];

    /* Runtime control & shared atomics */
    atomic_int        stop_req;
    atomic_int        req_clip_idx;     /* >=0 requests immediate seamless switch */
    atomic_int        idle_clip_idx;    /* target idle clip when non-loop clip ends */
    atomic_int        cur_clip_idx;     /* currently playing clip */
    atomic_uint       fps_x10;
    atomic_int        dec_ready;

    TaskHandle_t      dec_task;

    /* Cedrus decoder state (owned exclusively by dec_task) */
    bsp_cedrus_session_t cedrus;
    struct h264_parser   parser;
    struct h264_dpb      dpb;
    bool                 cedrus_open;
    bool                 dpb_configured;
    int                  dpb_max_ref;
    int                  dpb_max_fnum;
    int                  last_shown_slot;

    /* Display geometry */
    uint32_t          scr_w;
    uint32_t          scr_h;
    int               sc;

    /* Interactive state (owned by UI thread) */
    int               affection;
    int               last_interact_clip;
    int               idle_stand_idx;
    int               idle_sit_idx;
    int               idle_sleep_idx;
    int               cur_idle_stage;   /* 0=stand, 1=sit, 2=sleep */
    bool              auto_schedule;
    bool              hud_visible;
    bool              menu_open;
    int               menu_sel;
    int               menu_scroll;
    uint64_t          bubble_until_us;
    uint64_t          last_sched_us;
    int               last_sched_stage;
    uint32_t          quote_rng;

    /* LVGL 9.6 UI objects */
    lv_obj_t         *root;
    lv_obj_t         *hud_pill;
    lv_obj_t         *hud_lbl;
    lv_obj_t         *bubble_card;
    lv_obj_t         *bubble_lbl;
    lv_obj_t         *menu_card;
    lv_obj_t         *menu_title;
    lv_obj_t         *menu_rows[LP_MENU_VISIBLE];
    lv_obj_t         *menu_row_lbls[LP_MENU_VISIBLE];
    lv_obj_t         *menu_hint;
} lilith_ctx_t;

static const lv_font_t *lp_font_title(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *lp_font_body(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz);
    return f ? f : lv_font_get_default();
}

static void lp_fit_rect(uint32_t src_w, uint32_t src_h,
                        uint32_t scr_w, uint32_t scr_h,
                        uint32_t *dx, uint32_t *dy,
                        uint32_t *dw, uint32_t *dh)
{
    if (src_w == 0U || src_h == 0U) {
        *dx = 0U; *dy = 0U; *dw = scr_w; *dh = scr_h;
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

/* Pure integer HH:MM from time(NULL) + syscfg tz_offset_hours (no localtime) */
static bool lp_get_local_hm(int *out_hour, int *out_min)
{
    time_t now_t = time(NULL);
    if (now_t < (time_t)1700000000L) {
        return false;
    }
    int tz_h = 8;
    syscfg_data_t *cfg = vfs_get_syscfg();
    if (cfg && cfg->tz_offset_hours >= -12 && cfg->tz_offset_hours <= 14) {
        tz_h = (int)cfg->tz_offset_hours;
    }
    int64_t sec = (int64_t)now_t + (int64_t)tz_h * 3600LL;
    int64_t sod = sec % 86400LL;
    if (sod < 0) sod += 86400LL;
    if (out_hour) *out_hour = (int)(sod / 3600LL);
    if (out_min)  *out_min  = (int)((sod % 3600LL) / 60LL);
    return true;
}

static uint32_t lp_next_rng(lilith_ctx_t *c)
{
    uint32_t x = c->quote_rng ? c->quote_rng : 0xA511E9B3U;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    c->quote_rng = x;
    return x;
}

static const char *lp_pick_quote(lilith_ctx_t *c, const char *clip_id)
{
    uint32_t r = lp_next_rng(c);
    if (clip_id && clip_id[0]) {
        for (size_t i = 0; i < sizeof(s_quotes) / sizeof(s_quotes[0]); i++) {
            if (strstr(clip_id, s_quotes[i].id_substr) != NULL) {
                return s_quotes[i].lines[r % (uint32_t)s_quotes[i].count];
            }
        }
    }
    return s_fallback_quotes[r % (sizeof(s_fallback_quotes) / sizeof(s_fallback_quotes[0]))];
}

static void lp_show_bubble(lilith_ctx_t *c, const char *text)
{
    if (!c->bubble_card || !c->bubble_lbl || !text) return;
    lv_label_set_text(c->bubble_lbl, text);
    lv_obj_set_hidden(c->bubble_card, false);
    c->bubble_until_us = bsp_timer_get_us64() + LP_BUBBLE_SHOW_US;
}

static void lp_close_pack(lilith_ctx_t *c)
{
    for (uint32_t i = 0; i < LPK_MAX_CLIPS; i++) {
        if (c->frame_lens[i]) {
            free(c->frame_lens[i]);
            c->frame_lens[i] = NULL;
        }
    }
    if (c->fp) {
        fclose(c->fp);
        c->fp = NULL;
    }
}

static bool lp_open_pack(lilith_ctx_t *c)
{
    static const char *const k_paths[] = {
        "0:/apps/lilith_pet/lilith.lpack",
        "1:/apps/lilith_pet/lilith.lpack",
        "0:/lilith/lilith.lpack",
        "1:/lilith/lilith.lpack",
        "/mnt/epass-data/apps/lilith_pet/lilith.lpack",
        "/mnt/epass-data/lilith/lilith.lpack",
    };

    FILE *fp = NULL;
    const char *found = NULL;
    for (size_t i = 0; i < sizeof(k_paths) / sizeof(k_paths[0]); i++) {
        fp = fopen(k_paths[i], "rb");
        if (fp) {
            found = k_paths[i];
            break;
        }
    }
    if (!fp) {
        return false;
    }

    if (fread(&c->hdr, 1, sizeof(c->hdr), fp) != sizeof(c->hdr) ||
        c->hdr.magic != LPK_MAGIC ||
        c->hdr.version != LPK_VERSION ||
        c->hdr.clip_count == 0U ||
        c->hdr.clip_count > LPK_MAX_CLIPS ||
        c->hdr.width < 64U || c->hdr.height < 64U ||
        c->hdr.width > 1280U || c->hdr.height > 1280U) {
        printf("[lilith] invalid LPK1 header in %s\n", found);
        fclose(fp);
        return false;
    }

    if (fseek(fp, (long)c->hdr.table_offset, SEEK_SET) != 0 ||
        fread(c->clips, sizeof(lpk_clip_entry_t), c->hdr.clip_count, fp) != c->hdr.clip_count) {
        printf("[lilith] failed reading clip table from %s\n", found);
        fclose(fp);
        return false;
    }

    for (uint32_t i = 0; i < c->hdr.clip_count; i++) {
        lpk_clip_entry_t *e = &c->clips[i];
        e->id[sizeof(e->id) - 1U] = '\0';
        e->label[sizeof(e->label) - 1U] = '\0';
        if (e->frame_count == 0U) {
            lp_close_pack(c);
            fclose(fp);
            return false;
        }
        uint32_t *lens = (uint32_t *)malloc((size_t)e->frame_count * sizeof(uint32_t));
        if (!lens) {
            lp_close_pack(c);
            fclose(fp);
            return false;
        }
        if (fseek(fp, (long)e->frame_table_off, SEEK_SET) != 0 ||
            fread(lens, sizeof(uint32_t), e->frame_count, fp) != e->frame_count) {
            free(lens);
            lp_close_pack(c);
            fclose(fp);
            return false;
        }
        c->frame_lens[i] = lens;
    }

    c->fp = fp;
    snprintf(c->pack_path, sizeof(c->pack_path), "%s", found);

    c->idle_stand_idx = -1;
    c->idle_sit_idx   = -1;
    c->idle_sleep_idx = -1;
    for (uint32_t i = 0; i < c->hdr.clip_count; i++) {
        uint8_t cat = c->clips[i].category;
        if (cat == LPK_CAT_IDLE_STAND && c->idle_stand_idx < 0) c->idle_stand_idx = (int)i;
        if (cat == LPK_CAT_IDLE_SIT   && c->idle_sit_idx   < 0) c->idle_sit_idx   = (int)i;
        if (cat == LPK_CAT_IDLE_SLEEP && c->idle_sleep_idx < 0) c->idle_sleep_idx = (int)i;
    }
    if (c->idle_stand_idx < 0) c->idle_stand_idx = 0;
    if (c->idle_sit_idx   < 0) c->idle_sit_idx   = c->idle_stand_idx;
    if (c->idle_sleep_idx < 0) c->idle_sleep_idx = c->idle_stand_idx;

    printf("[lilith] loaded %s: %ux%u @ %u/%ufps, %lu clips\n",
           c->pack_path, (unsigned)c->hdr.width, (unsigned)c->hdr.height,
           (unsigned)c->hdr.fps_num, (unsigned)c->hdr.fps_den,
           (unsigned long)c->hdr.clip_count);
    return true;
}

static bool lp_decode_au(lilith_ctx_t *c, const uint8_t *au, uint32_t au_len, bool wait_vsync)
{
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

    while (nalu_next_annexb(au, au_len, &cursor, &n)) {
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
            if (decode_failed) continue;
            struct h264_slice_hdr shdr;
            struct vdec_h264_ctrls ctrls;
            if (h264_parser_parse_slice(&c->parser, &n, &shdr) != 0) {
                decode_failed = true;
                continue;
            }
            if (!frame_started) {
                h264_parser_compute_poc(&c->parser, &shdr, &frame_poc);
                first_shdr = shdr;
                if (h264_parser_fill_controls(&c->parser, &shdr, &frame_poc, &ctrls) != 0) {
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
                        decode_failed = true;
                        continue;
                    }
                }
                first_ctrls = ctrls;
                frame_started = true;
            } else {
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
                decode_failed = true;
                continue;
            }
            slice_idx++;
        }
    }

    if (!frame_started) return false;
    if (decode_failed) {
        h264_dpb_abort_frame(&c->dpb);
        return false;
    }

    h264_dpb_end_frame(&c->dpb, &first_shdr);
    int out = h264_dpb_next_output(&c->dpb, true);
    if (out >= 0) {
        const uint8_t *fb = (const uint8_t *)c->cedrus.cap_bufs[out];
        uint32_t dx = 0U, dy = 0U, dw = c->scr_w, dh = c->scr_h;
        lp_fit_rect(c->cedrus.width, c->cedrus.height, c->scr_w, c->scr_h, &dx, &dy, &dw, &dh);
        bsp_disp_video_set_fb(c->cedrus.width, c->cedrus.height, dx, dy, dw, dh,
                              c->cedrus.cap_stride, fb, fb + c->cedrus.cap_uv_offset);
        if (wait_vsync) {
            /* Wait for DEFE/TCON to latch new frame before returning previous DPB slot */
            (void)bsp_disp_wait_vsync(20U);
        }
        if (c->last_shown_slot >= 0 && c->last_shown_slot != out) {
            h264_dpb_set_on_screen(&c->dpb, c->last_shown_slot, false);
        }
        h264_dpb_set_on_screen(&c->dpb, out, true);
        h264_dpb_mark_displayed(&c->dpb, out);
        c->last_shown_slot = out;
        return true;
    }
    return false;
}

static void lp_reset_dpb_for_switch(lilith_ctx_t *c)
{
    int max_ref = c->dpb_configured ? c->dpb_max_ref : 1;
    int max_fnum = c->dpb_configured ? c->dpb_max_fnum : 16;
    h264_dpb_init(&c->dpb, (int)c->cedrus.cap_count, max_ref, max_fnum, 0);
    c->last_shown_slot = -1;
}

static void lilith_dec_task_entry(void *arg)
{
    lilith_ctx_t *c = (lilith_ctx_t *)arg;
    uint8_t *au_buf = NULL;
    uint32_t au_cap = 0U;

    if (bsp_cedrus_session_open(&c->cedrus, c->hdr.width, c->hdr.height, 5U, LP_MAX_AU_BYTES) != 0) {
        printf("[lilith] bsp_cedrus_session_open(%ux%u) failed\n",
               (unsigned)c->hdr.width, (unsigned)c->hdr.height);
        c->dec_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    c->cedrus_open = true;
    h264_parser_init(&c->parser);
    h264_dpb_init(&c->dpb, (int)c->cedrus.cap_count, 1, 16, 0);
    c->dpb_configured = false;
    c->dpb_max_ref = 1;
    c->dpb_max_fnum = 16;
    c->last_shown_slot = -1;

    /* Pre-size AU buffer to largest frame in pack (clamped to LP_MAX_AU_BYTES) */
    uint32_t max_fl = 32768U;
    for (uint32_t i = 0; i < c->hdr.clip_count; i++) {
        for (uint16_t f = 0; f < c->clips[i].frame_count; f++) {
            uint32_t fl = c->frame_lens[i][f];
            if (fl > max_fl && fl <= LP_MAX_AU_BYTES) max_fl = fl;
        }
    }
    au_buf = (uint8_t *)malloc(max_fl);
    au_cap = au_buf ? max_fl : 0U;

    uint32_t fps_num = c->hdr.fps_num ? (uint32_t)c->hdr.fps_num : 60U;
    uint32_t fps_den = c->hdr.fps_den ? (uint32_t)c->hdr.fps_den : 1U;
    uint64_t frame_us = ((uint64_t)fps_den * 1000000ULL) / (uint64_t)fps_num;
    bool use_vsync_60 = (fps_num >= 55U && fps_den == 1U);

    int cur_clip = atomic_load(&c->idle_clip_idx);
    if (cur_clip < 0 || (uint32_t)cur_clip >= c->hdr.clip_count) cur_clip = 0;
    atomic_store(&c->cur_clip_idx, cur_clip);

    uint32_t fidx = 0U;
    uint32_t cur_off = c->clips[cur_clip].data_offset;
    (void)fseek(c->fp, (long)cur_off, SEEK_SET);

    uint64_t stat_t0 = bsp_timer_get_us64();
    uint32_t stat_frames = 0U;
    uint64_t next_frame_us = stat_t0;

    while (!atomic_load(&c->stop_req) && au_buf != NULL) {
        int req = atomic_exchange(&c->req_clip_idx, -1);
        if (req >= 0 && (uint32_t)req < c->hdr.clip_count) {
            cur_clip = req;
            fidx = 0U;
            cur_off = c->clips[cur_clip].data_offset;
            lp_reset_dpb_for_switch(c);
            (void)fseek(c->fp, (long)cur_off, SEEK_SET);
            atomic_store(&c->cur_clip_idx, cur_clip);
        }

        const lpk_clip_entry_t *clip = &c->clips[cur_clip];
        if (fidx >= clip->frame_count) {
            if ((clip->flags & LPK_FLAG_LOOP) != 0U) {
                fidx = 0U;
            } else {
                int back = atomic_load(&c->idle_clip_idx);
                if (back < 0 || (uint32_t)back >= c->hdr.clip_count) back = 0;
                cur_clip = back;
                clip = &c->clips[cur_clip];
                fidx = 0U;
                atomic_store(&c->cur_clip_idx, cur_clip);
            }
            cur_off = clip->data_offset;
            lp_reset_dpb_for_switch(c);
            (void)fseek(c->fp, (long)cur_off, SEEK_SET);
        }

        uint32_t flen = c->frame_lens[cur_clip][fidx];
        if (flen > au_cap && flen <= LP_MAX_AU_BYTES) {
            uint8_t *nb = (uint8_t *)realloc(au_buf, flen);
            if (nb) {
                au_buf = nb;
                au_cap = flen;
            }
        }
        bool presented = false;
        if (flen > 0U && flen <= au_cap) {
            if (fread(au_buf, 1, flen, c->fp) == flen) {
                if (lp_decode_au(c, au_buf, flen, use_vsync_60)) {
                    atomic_store(&c->dec_ready, 1);
                    stat_frames++;
                    presented = true;
                }
            } else {
                /* Re-sync clip start on unexpected short read */
                fidx = clip->frame_count;
                continue;
            }
        } else {
            (void)fseek(c->fp, (long)flen, SEEK_CUR);
        }
        fidx++;

        if (use_vsync_60) {
            if (!presented) {
                (void)bsp_disp_wait_vsync(20U);
            }
        } else {
            next_frame_us += frame_us;
            uint64_t now_p = bsp_timer_get_us64();
            if (next_frame_us > now_p) {
                uint32_t wait_ms = (uint32_t)((next_frame_us - now_p) / 1000ULL);
                if (wait_ms > 0U) vTaskDelay(pdMS_TO_TICKS(wait_ms));
            } else {
                next_frame_us = now_p;
            }
        }

        uint64_t now = bsp_timer_get_us64();
        if (now - stat_t0 >= 1000000ULL) {
            uint32_t dt_ms = (uint32_t)((now - stat_t0) / 1000ULL);
            if (dt_ms > 0U) {
                atomic_store(&c->fps_x10, (stat_frames * 10000U) / dt_ms);
            }
            stat_frames = 0U;
            stat_t0 = now;
        }
    }

    if (c->cedrus_open) {
        bsp_disp_video_enable(false);
        bsp_cedrus_session_close(&c->cedrus);
        c->cedrus_open = false;
    }
    if (au_buf) free(au_buf);
    c->dec_task = NULL;
    vTaskDelete(NULL);
}

static void lp_request_clip(lilith_ctx_t *c, int clip_idx, bool show_quote)
{
    if (clip_idx < 0 || (uint32_t)clip_idx >= c->hdr.clip_count) return;
    atomic_store(&c->req_clip_idx, clip_idx);
    if (show_quote) {
        lp_show_bubble(c, lp_pick_quote(c, c->clips[clip_idx].id));
    }
}

static void lp_set_idle_stage(lilith_ctx_t *c, int stage, bool announce)
{
    c->cur_idle_stage = stage % 3;
    int target = c->idle_stand_idx;
    if (c->cur_idle_stage == 1) target = c->idle_sit_idx;
    else if (c->cur_idle_stage == 2) target = c->idle_sleep_idx;
    atomic_store(&c->idle_clip_idx, target);
    lp_request_clip(c, target, announce);
}

static int lp_pick_random_interact(lilith_ctx_t *c)
{
    int cands[LPK_MAX_CLIPS];
    int n = 0;
    for (uint32_t i = 0; i < c->hdr.clip_count; i++) {
        uint8_t cat = c->clips[i].category;
        if (cat == LPK_CAT_INTERACT || cat == LPK_CAT_SHOW) {
            cands[n++] = (int)i;
        }
    }
    if (n == 0) return c->idle_stand_idx;
    if (n == 1) return cands[0];
    int pick = cands[lp_next_rng(c) % (uint32_t)n];
    if (pick == c->last_interact_clip) {
        pick = cands[(lp_next_rng(c) + 1U) % (uint32_t)n];
        if (pick == c->last_interact_clip) {
            for (int i = 0; i < n; i++) {
                if (cands[i] != c->last_interact_clip) {
                    pick = cands[i];
                    break;
                }
            }
        }
    }
    c->last_interact_clip = pick;
    return pick;
}

static int lp_menu_total_items(const lilith_ctx_t *c)
{
    return (int)c->hdr.clip_count + LP_EXTRA_MENU_ITEMS;
}

static void lp_refresh_menu(lilith_ctx_t *c)
{
    if (!c->menu_card) return;
    int total = lp_menu_total_items(c);
    if (c->menu_sel < 0) c->menu_sel = total - 1;
    if (c->menu_sel >= total) c->menu_sel = 0;
    if (c->menu_sel < c->menu_scroll) c->menu_scroll = c->menu_sel;
    if (c->menu_sel >= c->menu_scroll + LP_MENU_VISIBLE) {
        c->menu_scroll = c->menu_sel - LP_MENU_VISIBLE + 1;
    }

    int cur_playing = atomic_load(&c->cur_clip_idx);
    for (int r = 0; r < LP_MENU_VISIBLE; r++) {
        int idx = c->menu_scroll + r;
        if (idx >= total) {
            lv_obj_set_hidden(c->menu_rows[r], true);
            continue;
        }
        lv_obj_set_hidden(c->menu_rows[r], false);
        bool sel = (idx == c->menu_sel);
        lv_obj_set_style_bg_color(c->menu_rows[r],
                                  lv_color_hex(sel ? 0x3B1D38U : 0x182235U), 0);
        lv_obj_set_style_border_color(c->menu_rows[r],
                                      lv_color_hex(sel ? LP_BORDER_PINK : LP_BORDER_DIM), 0);

        char line[72];
        if (idx == 0) {
            snprintf(line, sizeof(line), "按时间自动作息：%s", c->auto_schedule ? "开启" : "关闭");
        } else if (idx == 1) {
            snprintf(line, sizeof(line), "顶部 HUD / FPS：%s", c->hud_visible ? "显示" : "隐藏");
        } else {
            int ci = idx - LP_EXTRA_MENU_ITEMS;
            const char *mark = (ci == cur_playing) ? "> " : "  ";
            const char *lbl = c->clips[ci].label[0] ? c->clips[ci].label : c->clips[ci].id;
            snprintf(line, sizeof(line), "%s%s (%u帧)", mark, lbl, (unsigned)c->clips[ci].frame_count);
        }
        lv_label_set_text(c->menu_row_lbls[r], line);
        lv_obj_set_style_text_color(c->menu_row_lbls[r],
                                    lv_color_hex(sel ? LP_ACCENT_PINK : LP_TEXT_PRI), 0);
    }
}

static void lp_refresh_hud(lilith_ctx_t *c)
{
    if (!c->hud_pill || !c->hud_lbl) return;
    lv_obj_set_hidden(c->hud_pill, !c->hud_visible);
    if (!c->hud_visible) return;

    int cur = atomic_load(&c->cur_clip_idx);
    const char *act = (cur >= 0 && (uint32_t)cur < c->hdr.clip_count)
                          ? (c->clips[cur].label[0] ? c->clips[cur].label : c->clips[cur].id)
                          : "待机";
    uint32_t fx10 = atomic_load(&c->fps_x10);
    int hh = 0, mm = 0;
    char buf[96];
    if (lp_get_local_hm(&hh, &mm)) {
        snprintf(buf, sizeof(buf), "%02d:%02d · 好感%d · %s · %lu.%lufps",
                 hh, mm, c->affection, act,
                 (unsigned long)(fx10 / 10U), (unsigned long)(fx10 % 10U));
    } else {
        snprintf(buf, sizeof(buf), "好感%d · %s · %lu.%lufps",
                 c->affection, act,
                 (unsigned long)(fx10 / 10U), (unsigned long)(fx10 % 10U));
    }
    lv_label_set_text(c->hud_lbl, buf);
}

static void lp_build_missing_ui(lilith_ctx_t *c)
{
    const int sc = c->sc;
    c->root = lv_screen_active();
    lv_obj_clean(c->root);
    lv_obj_set_style_bg_color(c->root, lv_color_hex(LP_BG_DARK), 0);
    lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(c->root, false);

    int32_t cw = (int32_t)c->scr_w - 28 * sc;
    int32_t ch = (int32_t)c->scr_h - 80 * sc;
    lv_obj_t *card = lv_obj_create(c->root);
    lv_obj_remove_style_all(card);
    lv_obj_set_pos(card, 14 * sc, 40 * sc);
    lv_obj_set_size(card, cw, ch);
    lv_obj_set_style_bg_color(card, lv_color_hex(LP_BG_CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(LP_BORDER_PINK), 0);
    lv_obj_set_style_border_width(card, sc, 0);
    lv_obj_set_style_radius(card, 14 * sc, 0);
    lv_obj_set_style_pad_all(card, 16 * sc, 0);

    lv_obj_t *t = lv_label_create(card);
    lv_label_set_text(t, "莉莉丝桌宠 · 缺少资源包");
    lv_obj_set_style_text_font(t, lp_font_title(20 * sc), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(LP_ACCENT_PINK), 0);
    lv_obj_set_pos(t, 0, 4 * sc);

    lv_obj_t *body = lv_label_create(card);
    lv_label_set_text(body,
        "未检测到 60 FPS 硬件视频包 lilith.lpack。\n\n"
        "请通过桌面工具箱或 WebUSB 在线管理台\n"
        "将 lilith.lpack 推送到以下任意位置：\n"
        "• 0:/apps/lilith_pet/lilith.lpack (TF卡)\n"
        "• 1:/apps/lilith_pet/lilith.lpack (板载)\n"
        "• 0:/lilith/lilith.lpack\n"
        "• 1:/lilith/lilith.lpack\n\n"
        "使用仓库 tools/bake_lilith_pack.py\n"
        "即可一键烘焙 60 FPS 莉莉丝资源包。");
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(body, cw - 36 * sc);
    lv_obj_set_style_text_font(body, lp_font_body(13 * sc), 0);
    lv_obj_set_style_text_color(body, lv_color_hex(LP_TEXT_PRI), 0);
    lv_obj_set_style_text_line_space(body, 6 * sc, 0);
    lv_obj_set_pos(body, 0, 46 * sc);

    lv_obj_t *foot = lv_label_create(card);
    lv_label_set_text(foot, "按 KEY4 返回主页");
    lv_obj_set_style_text_font(foot, lp_font_body(14 * sc), 0);
    lv_obj_set_style_text_color(foot, lv_color_hex(LP_ACCENT_AMBER), 0);
    lv_obj_set_pos(foot, 0, ch - 60 * sc);
}

static void lp_build_pet_ui(lilith_ctx_t *c)
{
    const int sc = c->sc;
    c->root = lv_screen_active();
    lv_obj_clean(c->root);
    /* Transparent root reveals DEBE Layer 0 60 FPS hardware H.264 video */
    lv_obj_set_style_bg_color(c->root, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_bg_opa(c->root, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollable(c->root, false);

    /* Top translucent status capsule */
    c->hud_pill = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->hud_pill);
    lv_obj_align(c->hud_pill, LV_ALIGN_TOP_MID, 0, 8 * sc);
    lv_obj_set_size(c->hud_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c->hud_pill, lv_color_hex(LP_BG_PILL), 0);
    lv_obj_set_style_bg_opa(c->hud_pill, 190, 0);
    lv_obj_set_style_border_color(c->hud_pill, lv_color_hex(LP_BORDER_PINK), 0);
    lv_obj_set_style_border_width(c->hud_pill, sc, 0);
    lv_obj_set_style_radius(c->hud_pill, 12 * sc, 0);
    lv_obj_set_style_pad_hor(c->hud_pill, 10 * sc, 0);
    lv_obj_set_style_pad_ver(c->hud_pill, 5 * sc, 0);

    c->hud_lbl = lv_label_create(c->hud_pill);
    lv_obj_set_style_text_font(c->hud_lbl, lp_font_body(12 * sc), 0);
    lv_obj_set_style_text_color(c->hud_lbl, lv_color_hex(LP_TEXT_PRI), 0);
    lv_label_set_text(c->hud_lbl, "好感0 · 莉莉丝");

    /* Bottom translucent dialogue bubble */
    int32_t bw = (int32_t)c->scr_w - 24 * sc;
    c->bubble_card = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->bubble_card);
    lv_obj_align(c->bubble_card, LV_ALIGN_BOTTOM_MID, 0, -14 * sc);
    lv_obj_set_size(c->bubble_card, bw, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c->bubble_card, lv_color_hex(LP_BG_PILL), 0);
    lv_obj_set_style_bg_opa(c->bubble_card, 215, 0);
    lv_obj_set_style_border_color(c->bubble_card, lv_color_hex(LP_BORDER_PINK), 0);
    lv_obj_set_style_border_width(c->bubble_card, sc, 0);
    lv_obj_set_style_radius(c->bubble_card, 12 * sc, 0);
    lv_obj_set_style_pad_hor(c->bubble_card, 12 * sc, 0);
    lv_obj_set_style_pad_ver(c->bubble_card, 10 * sc, 0);
    lv_obj_set_hidden(c->bubble_card, true);

    c->bubble_lbl = lv_label_create(c->bubble_card);
    lv_obj_set_width(c->bubble_lbl, bw - 26 * sc);
    lv_label_set_long_mode(c->bubble_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(c->bubble_lbl, lp_font_body(14 * sc), 0);
    lv_obj_set_style_text_color(c->bubble_lbl, lv_color_hex(LP_TEXT_PRI), 0);
    lv_obj_set_style_text_line_space(c->bubble_lbl, 4 * sc, 0);
    lv_label_set_text(c->bubble_lbl, "");

    /* Bottom action & settings menu (toggled by KEY3) */
    int32_t mw = (int32_t)c->scr_w - 20 * sc;
    int32_t row_h = 34 * sc;
    int32_t mh = 34 * sc + LP_MENU_VISIBLE * (row_h + 4 * sc) + 28 * sc;
    c->menu_card = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->menu_card);
    lv_obj_align(c->menu_card, LV_ALIGN_BOTTOM_MID, 0, -10 * sc);
    lv_obj_set_size(c->menu_card, mw, mh);
    lv_obj_set_style_bg_color(c->menu_card, lv_color_hex(LP_BG_CARD), 0);
    lv_obj_set_style_bg_opa(c->menu_card, 232, 0);
    lv_obj_set_style_border_color(c->menu_card, lv_color_hex(LP_BORDER_PINK), 0);
    lv_obj_set_style_border_width(c->menu_card, sc, 0);
    lv_obj_set_style_radius(c->menu_card, 12 * sc, 0);
    lv_obj_set_style_pad_all(c->menu_card, 8 * sc, 0);
    lv_obj_set_hidden(c->menu_card, true);

    c->menu_title = lv_label_create(c->menu_card);
    lv_label_set_text(c->menu_title, "莉莉丝动作点播与设置");
    lv_obj_set_style_text_font(c->menu_title, lp_font_title(15 * sc), 0);
    lv_obj_set_style_text_color(c->menu_title, lv_color_hex(LP_ACCENT_PINK), 0);
    lv_obj_set_pos(c->menu_title, 4 * sc, 2 * sc);

    for (int r = 0; r < LP_MENU_VISIBLE; r++) {
        lv_obj_t *row = lv_obj_create(c->menu_card);
        lv_obj_remove_style_all(row);
        lv_obj_set_pos(row, 2 * sc, 28 * sc + r * (row_h + 4 * sc));
        lv_obj_set_size(row, mw - 22 * sc, row_h);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x182235U), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(LP_BORDER_DIM), 0);
        lv_obj_set_style_border_width(row, sc, 0);
        lv_obj_set_style_radius(row, 7 * sc, 0);
        lv_obj_set_style_pad_hor(row, 8 * sc, 0);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_width(lbl, mw - 40 * sc);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(lbl, lp_font_body(13 * sc), 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(LP_TEXT_PRI), 0);
        lv_label_set_text(lbl, "");

        c->menu_rows[r] = row;
        c->menu_row_lbls[r] = lbl;
    }

    c->menu_hint = lv_label_create(c->menu_card);
    lv_label_set_text(c->menu_hint, "1/2 选择 · 3 确认 · 4 关闭");
    lv_obj_set_style_text_font(c->menu_hint, lp_font_body(11 * sc), 0);
    lv_obj_set_style_text_color(c->menu_hint, lv_color_hex(LP_TEXT_SEC), 0);
    lv_obj_align(c->menu_hint, LV_ALIGN_BOTTOM_MID, 0, -2 * sc);

    lp_refresh_hud(c);
}

static void lp_check_auto_schedule(lilith_ctx_t *c, bool force)
{
    if (!c->auto_schedule) return;
    uint64_t now = bsp_timer_get_us64();
    if (!force && (now - c->last_sched_us) < 15000000ULL) return;
    c->last_sched_us = now;

    int hh = 12, mm = 0;
    if (!lp_get_local_hm(&hh, &mm)) return;
    /* 07..18 stand, 19..22 sit, 23..06 sleep */
    int stage = 0;
    if (hh >= 19 && hh < 23) stage = 1;
    else if (hh >= 23 || hh < 7) stage = 2;

    if (stage != c->last_sched_stage) {
        c->last_sched_stage = stage;
        lp_set_idle_stage(c, stage, !force);
    }
}

int app_lilith_pet_main(void)
{
    lilith_ctx_t *c = (lilith_ctx_t *)calloc(1, sizeof(*c));
    if (!c) return -1;

    bsp_disp_get_safe_size(&c->scr_w, &c->scr_h);
    c->sc = (c->scr_w >= 640U) ? 2 : 1;
    c->last_interact_clip = -1;
    c->last_sched_stage = -1;
    c->auto_schedule = true;
    c->hud_visible = true;
    c->quote_rng = (uint32_t)(bsp_timer_get_us64() ^ 0x5A17C3D1ULL);

    atomic_store(&c->stop_req, 0);
    atomic_store(&c->req_clip_idx, -1);
    atomic_store(&c->idle_clip_idx, 0);
    atomic_store(&c->cur_clip_idx, 0);
    atomic_store(&c->fps_x10, 0U);
    atomic_store(&c->dec_ready, 0);

    hal_input_t in;
    hal_input_init(&in);

    bool has_pack = lp_open_pack(c);
    if (!has_pack) {
        lp_build_missing_ui(c);
        bool running = true;
        while (running && !hal_freertos_stop_requested()) {
            hal_input_event_t ev;
            while (hal_input_next_event(&in, &ev)) {
                if (ev.pressed && !ev.repeat && ev.key == HAL_KEY_4) {
                    running = false;
                    break;
                }
            }
            lv_timer_handler();
            vTaskDelay(pdMS_TO_TICKS(16));
        }
        hal_input_destroy(&in);
        if (c->root) lv_obj_clean(c->root);
        free(c);
        return 0;
    }

    /* Initial posture from clock if synced, else stand idle */
    atomic_store(&c->idle_clip_idx, c->idle_stand_idx);
    lp_check_auto_schedule(c, true);
    lp_build_pet_ui(c);
    lp_show_bubble(c, "欢迎回来！KEY1 摸头 · KEY2 换姿态 · KEY3 菜单");

    (void)xTaskCreate(lilith_dec_task_entry, "lilith_dec", 6144, c, 5, &c->dec_task);

    bool running = true;
    uint64_t last_hud_us = 0ULL;

    while (running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;
            if (!c->menu_open) {
                if (ev.key == HAL_KEY_1) {
                    int idx = lp_pick_random_interact(c);
                    c->affection++;
                    lp_request_clip(c, idx, true);
                    lp_refresh_hud(c);
                } else if (ev.key == HAL_KEY_2) {
                    c->auto_schedule = false;
                    lp_set_idle_stage(c, (c->cur_idle_stage + 1) % 3, true);
                    lp_refresh_hud(c);
                } else if (ev.key == HAL_KEY_3) {
                    c->menu_open = true;
                    lv_obj_set_hidden(c->bubble_card, true);
                    lv_obj_set_hidden(c->menu_card, false);
                    lp_refresh_menu(c);
                } else if (ev.key == HAL_KEY_4) {
                    running = false;
                    break;
                }
            } else {
                if (ev.key == HAL_KEY_1) {
                    c->menu_sel--;
                    lp_refresh_menu(c);
                } else if (ev.key == HAL_KEY_2) {
                    c->menu_sel++;
                    lp_refresh_menu(c);
                } else if (ev.key == HAL_KEY_3) {
                    if (c->menu_sel == 0) {
                        c->auto_schedule = !c->auto_schedule;
                        if (c->auto_schedule) {
                            c->last_sched_stage = -1;
                            lp_check_auto_schedule(c, true);
                        }
                        lp_refresh_menu(c);
                    } else if (c->menu_sel == 1) {
                        c->hud_visible = !c->hud_visible;
                        lp_refresh_hud(c);
                        lp_refresh_menu(c);
                    } else {
                        int ci = c->menu_sel - LP_EXTRA_MENU_ITEMS;
                        if (ci >= 0 && (uint32_t)ci < c->hdr.clip_count) {
                            uint8_t cat = c->clips[ci].category;
                            if (cat == LPK_CAT_IDLE_STAND || cat == LPK_CAT_IDLE_SIT || cat == LPK_CAT_IDLE_SLEEP) {
                                c->auto_schedule = false;
                                atomic_store(&c->idle_clip_idx, ci);
                            } else {
                                c->affection++;
                            }
                            c->menu_open = false;
                            lv_obj_set_hidden(c->menu_card, true);
                            lp_request_clip(c, ci, true);
                            lp_refresh_hud(c);
                        }
                    }
                } else if (ev.key == HAL_KEY_4) {
                    c->menu_open = false;
                    lv_obj_set_hidden(c->menu_card, true);
                }
            }
        }

        uint64_t now = bsp_timer_get_us64();
        if (c->bubble_until_us != 0ULL && now >= c->bubble_until_us) {
            c->bubble_until_us = 0ULL;
            lv_obj_set_hidden(c->bubble_card, true);
        }
        if (now - last_hud_us >= 500000ULL) {
            last_hud_us = now;
            lp_refresh_hud(c);
            lp_check_auto_schedule(c, false);
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    /* Clean teardown: stop decoder thread first, release Cedrus, LVGL & heap */
    atomic_store(&c->stop_req, 1);
    for (int i = 0; i < 80 && c->dec_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bsp_disp_video_enable(false);
    hal_input_destroy(&in);
    if (c->root) {
        lv_obj_clean(c->root);
        lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
    }
    lp_close_pack(c);
    free(c);
    return 0;
}
