/*
 * ArkEPass RTOS Dynamic Native App (.epapp) — 莉莉丝互动桌宠完整版 (lilith_pet)
 *
 * Full-Featured 60.0 FPS Hardware Cedrus VE H.264 State-Machine Pet Engine
 * (Plan A: Native Spine Zero-Clipping Base Pack + Hot-Swappable outfits/*.lpack):
 *   - Unified base pack (lilith_base.lpack / lilith.lpack / packs/*.lpack) + up to 16
 *     native zero-clipping outfit packs (outfits/*.lpack) hot-switched at runtime with
 *     zero restart and race-free decoder pause/resume handoff
 *   - 5-slot Cedrus DPB + VSYNC-before-release-old-slot tear-free 60.0 fps
 *   - Persistent FatFs save.dat v3 (affection, active outfit pack, sofa/bedding, settings)
 *   - 16-step seamless action queue (15-act Opening Theater, 3-act Birthday,
 *     Afternoon Tea, full posture transition chains)
 *   - Posture-aware KEY1 interaction, idle Neglect Peek-a-Boo, Ambient drift,
 *     time-based auto schedule, and crisp 2-level bottom menu
 *
 * Strictly uses ONLY the existing v1.4.0 345 exported symbols (0 new symbols).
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

#include "ff.h"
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

/* Avoid FatFs DIR vs POSIX DIR typedef clash while calling exported opendir/readdir/closedir */
struct lp_dirent {
    uint8_t d_type;
    char    d_name[256];
};
typedef struct rtos_dir_s lp_posix_dir_t;
extern lp_posix_dir_t   *opendir(const char *name);
extern struct lp_dirent *readdir(lp_posix_dir_t *dirp);
extern int               closedir(lp_posix_dir_t *dirp);

#define LP_BG_DARK          0x0B1018U
#define LP_BG_CARD          0x131C2BU
#define LP_BG_PILL          0x0E1522U
#define LP_BORDER_PINK      0xF472B6U
#define LP_BORDER_DIM       0x334155U
#define LP_ACCENT_PINK      0xF9A8D4U
#define LP_ACCENT_CYAN      0x38BDF8U
#define LP_ACCENT_AMBER     0xFBBF24U
#define LP_TEXT_PRI         0xF8FAFCU
#define LP_TEXT_SEC         0x94A3B8U

#define LP_MAX_AU_BYTES     (192U * 1024U)
#define LP_BUBBLE_SHOW_US   3800000ULL
#define LP_NEGLECT_IDLE_US  75000000ULL  /* 75s without key triggers peek-a-boo */
#define LP_MENU_VISIBLE     6
#define LP_QUEUE_MAX        16
#define LP_MAX_MENU_ITEMS   128

typedef enum {
    LP_POSTURE_STAND        = 0,
    LP_POSTURE_SIT          = 1,
    LP_POSTURE_PAJAMA_STAND = 2,
    LP_POSTURE_LIE          = 3,
    LP_POSTURE_SLEEP        = 4,
    LP_POSTURE_COUNT        = 5,
} lp_posture_t;

typedef enum {
    LP_MODE_NONE          = 0,
    LP_MODE_THEATER       = 1, /* 15-act Opening Theater */
    LP_MODE_BIRTHDAY_WISH = 2, /* Waiting KEY1 to blow out candles */
    LP_MODE_DESSERT       = 3, /* Afternoon tea loop */
    LP_MODE_NEGLECT       = 4, /* Idle peek-a-boo */
    LP_MODE_MUSIC         = 5, /* Music rhythm loop */
} lp_special_mode_t;

typedef enum {
    LP_MENU_CLOSED         = 0,
    LP_MENU_ROOT           = 1, /* 6 main entries */
    LP_MENU_CLOSET_CATS    = 2, /* Wardrobe categories */
    LP_MENU_CLOSET_OUTFITS = 3, /* Native zero-clipping outfits/*.lpack picker */
    LP_MENU_CLOSET_ITEMS   = 4, /* Sofa / Bedding / legacy clip closet items */
    LP_MENU_CLOSET_MAIN    = 5, /* Main outfit toggle (casual / pajamas) */
    LP_MENU_INTERACT       = 6, /* Interactions, emotions, walk, music */
    LP_MENU_THEATER        = 7, /* Opening, birthday, dessert, shows */
    LP_MENU_POSTURE        = 8, /* 5 postures + auto schedule */
    LP_MENU_PROFILE        = 9, /* Affection, rank, base + outfit stats, unlock_all */
    LP_MENU_SETTINGS       = 10, /* Auto schedule, neglect, ambient, HUD */
} lp_menu_page_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    int32_t  affection;
    uint32_t interact_count;
    uint8_t  opening_done;
    uint8_t  unlock_all;
    uint8_t  auto_schedule;
    uint8_t  neglect_enabled;
    uint8_t  ambient_enabled;
    uint8_t  hud_visible;
    uint8_t  reserved[2];
    char     equipped_hat_id[24];
    char     equipped_glasses_id[24];
    char     equipped_sofa_id[24];
    char     equipped_bedding_id[24];
    char     active_idle_id[24];
    char     active_outfit_file[32]; /* Persistent selected outfits/*.lpack filename */
    uint32_t checksum;
} lilith_save_t;

typedef struct {
    char         path[128];
    lpk_header_t hdr;
} lilith_pack_info_t;

typedef struct {
    uint8_t          pack_idx;
    lpk_clip_entry_t entry;
} lilith_clip_ref_t;

typedef struct {
    char     path[128];
    char     filename[48];
    char     pack_name[36];
    uint32_t clip_count;
} lilith_outfit_info_t;

typedef struct {
    int16_t     clip_idx;
    uint8_t     loop_mode; /* 0 = play once, 1 = loop until interrupted */
    uint8_t     pad;
    const char *quote;     /* Optional custom quote override (NULL = auto) */
} lp_qstep_t;

typedef struct {
    char    text[72];
    int16_t action;  /* Meaning depends on current menu page */
    int16_t param;   /* Clip/outfit index or sub-action */
    uint8_t locked;
} lp_menu_item_t;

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
    { "stretch",    { "伸个大大的懒腰——感觉精神多了！", "久坐可不好哦，你也起来活动一下吧。", "呼——舒服！" }, 3 },
    { "think",      { "唔……让莉莉丝认真想想看。", "嗯？你好像在打什么主意呢。", "今天晚上吃点什么好呢……" }, 3 },
    { "confuse",    { "诶？刚才那是怎么回事呀？", "歪头……有点没听懂你的意思呢。", "嗯？再跟我说一遍嘛。" }, 3 },
    { "wave",       { "拜拜——不对，你可不许真的走掉哦！", "挥挥手~ 我一直在这里等你。", "哈喽哈喽，注意到我了吗？" }, 3 },
    { "cake",       { "今天是特别的日子，蛋糕已经准备好啦！", "快许个愿吧，莉莉丝会帮你保密的~", "烛光摇曳着呢，真浪漫呀。" }, 3 },
    { "dessert",    { "下午茶时间到！小甜点分你一半~", "甜丝丝的味道，心情一下子变好了呢。", "忙完手头的事就一起来吃点心吧！" }, 3 },
    { "music",      { "[音乐] 跟着节奏轻轻摇摆，心情超棒！", "[音乐] 这首曲子的旋律我好喜欢呀~", "[音乐] 要不要和莉莉丝一起听完这首歌？" }, 3 },
    { "walk",       { "在屏幕里散散步，巡逻一下领地~", "哒哒哒……今天也没有偷懒哦！", "走一走活动活动筋骨。" }, 3 },
    { "peek",       { "偷偷瞄一眼……你有没有在认真看我呀？", "哼，藏在这里观察你很久了哦！", "唔，被发现了吗……" }, 3 },
    { "hide",       { "这么久都不理我，我先躲起来啦！", "哼，等你来找我为止都不出来！", "先藏到角落里看看你的反应~" }, 3 },
    { "mumble",     { "唔姆……蛋糕……分你一口……", "别走……再陪我一会儿嘛……呼……", "zzz……莉莉丝才没有说梦话……" }, 3 },
    { "rub_eyes",   { "唔……揉揉眼睛，天亮了吗？", "困呼呼的……再睡五分钟嘛。", "眼睛还睁不开呢……" }, 3 },
    { "blanket",    { "把被子掖好，这样就暖暖的啦~", "踢被子可是会着凉的哦。", "软乎乎的被窝最舒服了。" }, 3 },
    { "shake_leg",  { "晃晃小脚丫，悠闲自在~", "坐在这里看你忙来忙去也挺有意思的。", "嗯哼~ 今天节奏刚刚好。" }, 3 },
    { "doubt",      { "嗯？沙发这边有什么好玩的吗？", "歪头看你……是不是想偷懒啦？", "有什么心事可以跟我说说哦。" }, 3 },
    { "turnhead",   { "嗯？叫我吗？我在这里哦~", "回头就看到你，真好呀。", "怎么啦，突然拍我一下。" }, 3 },
    { "lie",        { "趴在被窝里软绵绵的，超惬意~", "快来一起躺平休息一会儿吧！", "这个姿势看你刚刚好呢。" }, 3 },
    { "sit",        { "沙发软绵绵的，一起坐会儿吧~", "忙累了就靠过来歇一歇。", "挑一张最喜欢的沙发坐下啦！" }, 3 },
    { "sleep",      { "晚安……梦里也要见到你哦。", "呼……别太晚睡，记得盖好被子……", "已经很晚啦，莉莉丝先睡一步~" }, 3 },
    { "emo_",       { "我的心情，你有没有看出来呀？", "表情藏不住心里的小心思呢。", "只要你在身边，心情就会放晴哦！" }, 3 },
    { "hat",        { "换上新头饰啦！是不是超级可爱？", "这顶帽子和今天的我超搭的吧！", "嘻嘻，给你看看我的新造型~" }, 3 },
    { "gls",        { "戴上眼镜是不是看起来更知性了？", "换个脸饰换种心情，好看吗？", "透过镜片看你，感觉也不错呢！" }, 3 },
    { "glasses",    { "戴上眼镜是不是看起来更知性了？", "换个脸饰换种心情，好看吗？", "透过镜片看你，感觉也不错呢！" }, 3 },
    { "sofa",       { "换了新沙发，坐起来更舒服啦~", "这张沙发的风格我很喜欢哦！", "快夸夸我的挑家具眼光吧！" }, 3 },
    { "bed",        { "换上新床品，今晚一定能做个好梦~", "被窝香香软软的，超治愈！", "新被褥铺好啦，随时可以休息~" }, 3 },
    { "stand",      { "精神满满！随时准备听你差遣~", "站姿模式切换完成，今天也要元气十足！", "嗯哼，有什么想一起做的事吗？" }, 3 },
};

static const char *const s_fallback_quotes[] = {
    "莉莉丝随时都在你身边哦~",
    "KEY1 互动 · KEY2 换姿态 · KEY3 完整菜单",
    "今天也要好好照顾自己呀。",
};

/* 15-act Opening Theater story beats (matched to show_01 .. show_014) */
static const struct {
    const char *id;
    const char *alt_id;
    const char *line;
} s_opening_acts[] = {
    { "show_01",      NULL,      "[第 1 幕] 黑暗中微微亮起微光，谁在呼唤着我的名字？" },
    { "show_02",      NULL,      "[第 2 幕] 缓缓睁开双眼……这里是属于我们的新世界吗？" },
    { "show_03",      NULL,      "[第 3 幕] 初次见面，我叫莉莉丝。请多指教哦。" },
    { "show_03_idle", NULL,      "[第 4 幕] 轻轻注视着你，确认这一刻不是梦境……" },
    { "show_04",      NULL,      "[第 5 幕] 原来屏幕的另一边，一直有你在看着我呢。" },
    { "show_05",      NULL,      "[第 6 幕] 试着向前迈出一步，拉近我们之间的距离。" },
    { "show_06",      NULL,      "[第 7 幕] 你愿意把日常的喜怒哀乐都分享给我吗？" },
    { "show_07",      NULL,      "[第 8 幕] 嗯哼，不管是忙碌还是发呆，我都会陪着你。" },
    { "show_08",      NULL,      "[第 9 幕] 偶尔我也会撒娇、会害羞、会偷偷躲起来哦。" },
    { "show_09",      NULL,      "[第 10 幕] 记得多来摸摸我的头，我会很开心的！" },
    { "show_010",     "show_10", "[第 11 幕] 白天元气满满，傍晚在沙发上聊聊天……" },
    { "show_011",     "show_11", "[第 12 幕] 到了深夜就换上睡衣，互道一声晚安。" },
    { "show_012",     "show_12", "[第 13 幕] 我们的约定从现在正式开始，拉钩上吊！" },
    { "show_013",     "show_13", "[第 14 幕] 准备好迎接和莉莉丝在一起的每一天了吗？" },
    { "show_014",     "show_14", "[终幕] 欢迎来到我的身边——今后也请一直陪伴着我吧！" },
};

typedef struct {
    /* Shared base pack snapshot (immutable after discovery) */
    lilith_pack_info_t   base_packs[LPK_MAX_PACKS];
    uint32_t             base_pack_count;
    lilith_clip_ref_t    base_clips[LPK_MAX_TOTAL_CLIPS];
    uint32_t             base_clip_count;

    /* Active merged pack & clip table (base + active outfit override) */
    lilith_pack_info_t   packs[LPK_MAX_PACKS + 1U];
    uint32_t             pack_count;
    lilith_clip_ref_t    clips[LPK_MAX_TOTAL_CLIPS];
    uint32_t             clip_count;

    /* Discovered native zero-clipping outfits under outfits/*.lpack */
    lilith_outfit_info_t outfits[LPK_MAX_OUTFITS];
    uint32_t             outfit_count;
    int                  active_outfit_idx; /* -1 = base default, >=0 = outfits[idx] */

    char                 save_dir[96];

    /* Persistent save data (v3) */
    lilith_save_t        save;
    bool                 save_dirty;

    /* Shared decoder/UI control & seamless queue */
    atomic_int           stop_req;
    atomic_int           dec_pause_req; /* UI requests decoder pause during outfit swap */
    atomic_int           dec_paused;    /* Decoder confirms fp closed & table untouched */
    atomic_int           idle_clip_idx;
    atomic_int           cur_clip_idx;
    atomic_uint          fps_x10;
    atomic_int           dec_ready;

    volatile int         req_pending;
    int                  req_clip_idx;
    uint8_t              req_loop_mode;
    lp_qstep_t           q_items[LP_QUEUE_MAX];
    int                  q_head;
    int                  q_tail;
    volatile int         ui_step_notify;
    int                  ui_step_clip;
    const char          *ui_step_quote;
    volatile int         ui_returned_idle;

    TaskHandle_t         dec_task;

    /* Cedrus decoder state (owned exclusively by dec_task) */
    FILE                *fp;
    int                  open_pack_idx;
    uint32_t            *cur_frame_lens;
    uint32_t             cur_frame_cap;
    bsp_cedrus_session_t cedrus;
    struct h264_parser   parser;
    struct h264_dpb      dpb;
    bool                 cedrus_open;
    uint16_t             cedrus_w;
    uint16_t             cedrus_h;
    bool                 dpb_configured;
    int                  dpb_max_ref;
    int                  dpb_max_fnum;
    int                  last_shown_slot;

    /* Display geometry */
    uint32_t             scr_w;
    uint32_t             scr_h;
    int                  sc;

    /* Interactive & state-machine fields (owned by UI thread) */
    lp_posture_t         posture;
    lp_special_mode_t    special_mode;
    int                  last_interact_clip;
    int                  last_sched_stage;
    int                  manual_override_stage; /* Temporary user override within current schedule stage */
    uint64_t             bubble_until_us;
    uint64_t             last_key_us;
    uint64_t             last_ambient_us;
    uint64_t             ambient_interval_us;
    uint64_t             last_sched_us;
    uint32_t             rng;

    /* 2-level menu state */
    lp_menu_page_t       menu_page;
    int                  closet_cat_sel; /* 0=hat, 1=glasses, 2=sofa, 3=bedding */
    int                  menu_sel;
    int                  menu_scroll;
    int                  menu_count;
    lp_menu_item_t       menu_items[LP_MAX_MENU_ITEMS];

    /* LVGL 9.6 UI objects */
    lv_obj_t            *root;
    lv_obj_t            *hud_pill;
    lv_obj_t            *hud_lbl;
    lv_obj_t            *bubble_card;
    lv_obj_t            *bubble_lbl;
    lv_obj_t            *menu_card;
    lv_obj_t            *menu_title;
    lv_obj_t            *menu_rows[LP_MENU_VISIBLE];
    lv_obj_t            *menu_row_lbls[LP_MENU_VISIBLE];
    lv_obj_t            *menu_hint;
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

static uint32_t lp_next_rng(lilith_ctx_t *c)
{
    uint32_t x = c->rng ? c->rng : 0xA511E9B3U;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    c->rng = x;
    return x;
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

static int lp_schedule_stage(int hh, int mm, lp_posture_t *out_posture, const char **out_name)
{
    int mins = hh * 60 + mm;
    if (mins >= 7 * 60 && mins < 8 * 60 + 30) {
        if (out_posture) *out_posture = LP_POSTURE_PAJAMA_STAND;
        if (out_name) *out_name = "早安睡衣";
        return 0;
    }
    if (mins >= 8 * 60 + 30 && mins < 19 * 60) {
        if (out_posture) *out_posture = LP_POSTURE_STAND;
        if (out_name) *out_name = "日间便服";
        return 1;
    }
    if (mins >= 19 * 60 && mins < 22 * 60) {
        if (out_posture) *out_posture = LP_POSTURE_SIT;
        if (out_name) *out_name = "晚间沙发";
        return 2;
    }
    if (mins >= 22 * 60 && mins < 23 * 60) {
        if (out_posture) *out_posture = LP_POSTURE_LIE;
        if (out_name) *out_name = "睡前被窝";
        return 3;
    }
    if (out_posture) *out_posture = LP_POSTURE_SLEEP;
    if (out_name) *out_name = "深夜晚安";
    return 4;
}

static void lp_mark_manual_posture_override(lilith_ctx_t *c)
{
    int hh = 0, mm = 0;
    if (lp_get_local_hm(&hh, &mm)) {
        c->manual_override_stage = lp_schedule_stage(hh, mm, NULL, NULL);
    }
}

static const char *lp_affection_rank(int aff)
{
    if (aff >= 120) return "灵魂伴侣";
    if (aff >= 60)  return "羁绊";
    if (aff >= 25)  return "信赖";
    if (aff >= 8)   return "熟悉";
    return "初见";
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
    if (!c->bubble_card || !c->bubble_lbl || !text || !text[0]) return;
    lv_label_set_text(c->bubble_lbl, text);
    if (c->menu_page == LP_MENU_CLOSED) {
        lv_obj_set_hidden(c->bubble_card, false);
    }
    c->bubble_until_us = bsp_timer_get_us64() + LP_BUBBLE_SHOW_US;
}

/* ---- Persistent Save v3 (FatFs f_open / f_read / f_write / f_close) ---- */

static uint32_t lp_save_checksum(const lilith_save_t *s)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t len = offsetof(lilith_save_t, checksum);
    uint32_t h = 2166136261U;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= 16777619U;
    }
    return h;
}

static void lp_save_defaults(lilith_save_t *s)
{
    memset(s, 0, sizeof(*s));
    s->magic           = LPK_SAVE_MAGIC;
    s->version         = LPK_SAVE_VERSION;
    s->affection       = 0;
    s->interact_count  = 0;
    s->opening_done    = 0;
    s->unlock_all      = 1;
    s->auto_schedule   = 1;
    s->neglect_enabled = 1;
    s->ambient_enabled = 1;
    s->hud_visible     = 1;
}

static void lp_save_load(lilith_ctx_t *c)
{
    lp_save_defaults(&c->save);
    if (!c->save_dir[0]) return;

    char path[128];
    snprintf(path, sizeof(path), "%s/save.dat", c->save_dir);
    FIL fil;
    if (f_open(&fil, path, FA_READ) != FR_OK) {
        return;
    }
    lilith_save_t tmp;
    UINT br = 0;
    FRESULT fr = f_read(&fil, &tmp, sizeof(tmp), &br);
    f_close(&fil);
    if (fr == FR_OK && br == sizeof(tmp) &&
        tmp.magic == LPK_SAVE_MAGIC &&
        tmp.version == LPK_SAVE_VERSION &&
        tmp.checksum == lp_save_checksum(&tmp)) {
        tmp.equipped_hat_id[sizeof(tmp.equipped_hat_id) - 1U] = '\0';
        tmp.equipped_glasses_id[sizeof(tmp.equipped_glasses_id) - 1U] = '\0';
        tmp.equipped_sofa_id[sizeof(tmp.equipped_sofa_id) - 1U] = '\0';
        tmp.equipped_bedding_id[sizeof(tmp.equipped_bedding_id) - 1U] = '\0';
        tmp.active_idle_id[sizeof(tmp.active_idle_id) - 1U] = '\0';
        tmp.active_outfit_file[sizeof(tmp.active_outfit_file) - 1U] = '\0';
        c->save = tmp;
        printf("[lilith] save v3 loaded: aff=%ld interacts=%lu outfit='%s'\n",
               (long)c->save.affection, (unsigned long)c->save.interact_count,
               c->save.active_outfit_file);
    }
}

static void lp_save_flush(lilith_ctx_t *c)
{
    if (!c->save_dir[0]) return;
    c->save.magic = LPK_SAVE_MAGIC;
    c->save.version = LPK_SAVE_VERSION;
    c->save.checksum = lp_save_checksum(&c->save);

    (void)f_mkdir(c->save_dir);
    char path[128];
    snprintf(path, sizeof(path), "%s/save.dat", c->save_dir);
    FIL fil;
    if (f_open(&fil, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        return;
    }
    UINT bw = 0;
    (void)f_write(&fil, &c->save, sizeof(c->save), &bw);
    (void)f_close(&fil);
    c->save_dirty = false;
}

/* ---- Base Pack + outfits/*.lpack Scanner & Zero-Race Hot-Switch Engine ---- */

static bool lp_ends_with_lpack(const char *name)
{
    size_t n = strlen(name);
    if (n < 7U) return false;
    return strcasecmp(name + n - 6U, ".lpack") == 0;
}

static int lp_cmp_name_str(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

static bool lp_read_lpk_header(const char *path, lpk_header_t *out_hdr)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    lpk_header_t hdr;
    bool ok = (fread(&hdr, 1, sizeof(hdr), fp) == sizeof(hdr) &&
               hdr.magic == LPK_MAGIC &&
               hdr.version == LPK_VERSION &&
               hdr.clip_count > 0U &&
               hdr.clip_count <= LPK_MAX_CLIPS &&
               hdr.width >= 64U && hdr.height >= 64U &&
               hdr.width <= 1280U && hdr.height <= 1280U);
    fclose(fp);
    if (ok) {
        hdr.pack_name[sizeof(hdr.pack_name) - 1U] = '\0';
        *out_hdr = hdr;
    }
    return ok;
}

static bool lp_register_base_pack(lilith_ctx_t *c, const char *path)
{
    if (c->base_pack_count >= LPK_MAX_PACKS || c->base_clip_count >= LPK_MAX_TOTAL_CLIPS) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    lpk_header_t hdr;
    if (fread(&hdr, 1, sizeof(hdr), fp) != sizeof(hdr) ||
        hdr.magic != LPK_MAGIC ||
        hdr.version != LPK_VERSION ||
        hdr.clip_count == 0U ||
        hdr.clip_count > LPK_MAX_CLIPS ||
        hdr.width < 64U || hdr.height < 64U ||
        hdr.width > 1280U || hdr.height > 1280U) {
        fclose(fp);
        return false;
    }

    lpk_clip_entry_t *entries = (lpk_clip_entry_t *)malloc(hdr.clip_count * sizeof(lpk_clip_entry_t));
    if (!entries) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, (long)hdr.table_offset, SEEK_SET) != 0 ||
        fread(entries, sizeof(lpk_clip_entry_t), hdr.clip_count, fp) != hdr.clip_count) {
        free(entries);
        fclose(fp);
        return false;
    }
    fclose(fp);

    uint8_t pidx = (uint8_t)c->base_pack_count;
    snprintf(c->base_packs[pidx].path, sizeof(c->base_packs[pidx].path), "%s", path);
    hdr.pack_name[sizeof(hdr.pack_name) - 1U] = '\0';
    c->base_packs[pidx].hdr = hdr;
    c->base_pack_count++;

    for (uint32_t i = 0; i < hdr.clip_count && c->base_clip_count < LPK_MAX_TOTAL_CLIPS; i++) {
        entries[i].id[sizeof(entries[i].id) - 1U] = '\0';
        entries[i].label[sizeof(entries[i].label) - 1U] = '\0';
        if (entries[i].frame_count == 0U) continue;
        c->base_clips[c->base_clip_count].pack_idx = pidx;
        c->base_clips[c->base_clip_count].entry = entries[i];
        c->base_clip_count++;
    }
    free(entries);
    return true;
}

static bool lp_scan_base_packs_dir(lilith_ctx_t *c, const char *dir_path, const char *save_dir)
{
    lp_posix_dir_t *d = opendir(dir_path);
    if (!d) return false;

    char names[LPK_MAX_PACKS][64];
    int count = 0;
    struct lp_dirent *ent;
    while ((ent = readdir(d)) != NULL && count < (int)LPK_MAX_PACKS) {
        if (ent->d_name[0] == '.' || !lp_ends_with_lpack(ent->d_name)) continue;
        snprintf(names[count], sizeof(names[count]), "%s", ent->d_name);
        count++;
    }
    closedir(d);
    if (count == 0) return false;

    qsort(names, (size_t)count, sizeof(names[0]), lp_cmp_name_str);
    for (int i = 0; i < count; i++) {
        char full[128];
        snprintf(full, sizeof(full), "%s/%s", dir_path, names[i]);
        (void)lp_register_base_pack(c, full);
    }
    if (c->base_clip_count > 0U) {
        snprintf(c->save_dir, sizeof(c->save_dir), "%s", save_dir);
        return true;
    }
    return false;
}

static void lp_scan_outfits_dir(lilith_ctx_t *c, const char *dir_path, const char *fallback_save_dir)
{
    lp_posix_dir_t *d = opendir(dir_path);
    if (!d) return;

    char names[LPK_MAX_OUTFITS][48];
    int count = 0;
    struct lp_dirent *ent;
    while ((ent = readdir(d)) != NULL && count < (int)LPK_MAX_OUTFITS) {
        if (ent->d_name[0] == '.' || !lp_ends_with_lpack(ent->d_name)) continue;
        snprintf(names[count], sizeof(names[count]), "%s", ent->d_name);
        count++;
    }
    closedir(d);
    if (count == 0) return;

    qsort(names, (size_t)count, sizeof(names[0]), lp_cmp_name_str);
    for (int i = 0; i < count && c->outfit_count < LPK_MAX_OUTFITS; i++) {
        /* Deduplicate by filename (TF card 0: takes precedence over Flash 1:) */
        bool dup = false;
        for (uint32_t j = 0; j < c->outfit_count; j++) {
            if (strcasecmp(c->outfits[j].filename, names[i]) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        char full[128];
        snprintf(full, sizeof(full), "%s/%s", dir_path, names[i]);
        lpk_header_t hdr;
        if (!lp_read_lpk_header(full, &hdr)) continue;

        lilith_outfit_info_t *o = &c->outfits[c->outfit_count++];
        snprintf(o->path, sizeof(o->path), "%s", full);
        snprintf(o->filename, sizeof(o->filename), "%s", names[i]);
        if (hdr.pack_name[0]) {
            snprintf(o->pack_name, sizeof(o->pack_name), "%s", hdr.pack_name);
        } else {
            size_t stem = strlen(names[i]);
            if (stem > 6U) stem -= 6U;
            if (stem >= sizeof(o->pack_name)) stem = sizeof(o->pack_name) - 1U;
            memcpy(o->pack_name, names[i], stem);
            o->pack_name[stem] = '\0';
        }
        o->clip_count = hdr.clip_count;
        if (!c->save_dir[0] && fallback_save_dir && fallback_save_dir[0]) {
            snprintf(c->save_dir, sizeof(c->save_dir), "%s", fallback_save_dir);
        }
    }
}

static int lp_find_clip_by_id(const lilith_ctx_t *c, const char *id)
{
    if (!id || !id[0]) return -1;
    for (uint32_t i = 0; i < c->clip_count; i++) {
        if (strcmp(c->clips[i].entry.id, id) == 0) return (int)i;
    }
    size_t len = strlen(id);
    if (len >= 23U) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            if (strncmp(c->clips[i].entry.id, id, 23U) == 0) return (int)i;
        }
    }
    return -1;
}

static int lp_find_clip_by_cat(const lilith_ctx_t *c, uint8_t cat)
{
    for (uint32_t i = 0; i < c->clip_count; i++) {
        if (c->clips[i].entry.category == cat) return (int)i;
    }
    return -1;
}

static int lp_find_clip_substr(const lilith_ctx_t *c, const char *sub)
{
    if (!sub || !sub[0]) return -1;
    for (uint32_t i = 0; i < c->clip_count; i++) {
        if (strstr(c->clips[i].entry.id, sub) != NULL) return (int)i;
    }
    return -1;
}

static int lp_resolve_idle_for_posture(const lilith_ctx_t *c, lp_posture_t p)
{
    int idx = -1;
    if (p == LP_POSTURE_STAND) {
        if (c->active_outfit_idx < 0) {
            if (c->save.equipped_hat_id[0]) idx = lp_find_clip_by_id(c, c->save.equipped_hat_id);
            if (idx < 0 && c->save.equipped_glasses_id[0]) idx = lp_find_clip_by_id(c, c->save.equipped_glasses_id);
        }
        if (idx < 0) idx = lp_find_clip_by_id(c, "stand_casual_idle");
        if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_IDLE_STAND);
    } else if (p == LP_POSTURE_SIT) {
        if (c->save.equipped_sofa_id[0]) idx = lp_find_clip_by_id(c, c->save.equipped_sofa_id);
        if (idx < 0) idx = lp_find_clip_by_id(c, "sit_casual_sofa_idle");
        if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_IDLE_SIT);
    } else if (p == LP_POSTURE_PAJAMA_STAND) {
        idx = lp_find_clip_by_id(c, "stand_pajamas_idle");
        if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_IDLE_PAJAMA_STAND);
    } else if (p == LP_POSTURE_LIE) {
        idx = lp_find_clip_by_id(c, "lie_pajamas_idle");
        if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_IDLE_LIE);
    } else if (p == LP_POSTURE_SLEEP) {
        if (c->save.equipped_bedding_id[0]) idx = lp_find_clip_by_id(c, c->save.equipped_bedding_id);
        if (idx < 0) idx = lp_find_clip_by_id(c, "sleep_pajamas_idle");
        if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_IDLE_SLEEP);
    }
    if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_IDLE_STAND);
    return (idx >= 0) ? idx : 0;
}

/* Safely hot-switch active outfit pack (-1 = base default, >=0 = outfits[outfit_idx]).
 * Pauses decoder thread first so clips[] / packs[] / FILE* are never accessed concurrently. */
static bool lp_activate_outfit(lilith_ctx_t *c, int outfit_idx, bool switch_now)
{
    if (outfit_idx >= (int)c->outfit_count) return false;
    if (outfit_idx < 0 && c->base_clip_count == 0U) {
        if (c->outfit_count > 0U) outfit_idx = 0;
        else return false;
    }

    /* Pre-load outfit header & clip entries before pausing decoder (keeps pause < 5 ms) */
    lpk_header_t ov_hdr;
    lpk_clip_entry_t *ov_entries = NULL;
    uint32_t ov_count = 0U;
    if (outfit_idx >= 0) {
        FILE *fp = fopen(c->outfits[outfit_idx].path, "rb");
        if (!fp) return false;
        if (fread(&ov_hdr, 1, sizeof(ov_hdr), fp) != sizeof(ov_hdr) ||
            ov_hdr.magic != LPK_MAGIC ||
            ov_hdr.version != LPK_VERSION ||
            ov_hdr.clip_count == 0U ||
            ov_hdr.clip_count > LPK_MAX_CLIPS) {
            fclose(fp);
            return false;
        }
        ov_entries = (lpk_clip_entry_t *)malloc(ov_hdr.clip_count * sizeof(lpk_clip_entry_t));
        if (!ov_entries) {
            fclose(fp);
            return false;
        }
        if (fseek(fp, (long)ov_hdr.table_offset, SEEK_SET) != 0 ||
            fread(ov_entries, sizeof(lpk_clip_entry_t), ov_hdr.clip_count, fp) != ov_hdr.clip_count) {
            free(ov_entries);
            fclose(fp);
            return false;
        }
        fclose(fp);
        ov_hdr.pack_name[sizeof(ov_hdr.pack_name) - 1U] = '\0';
        ov_count = ov_hdr.clip_count;
    }

    /* 1. Pause decoder thread if running so packs[] / clips[] mutation is 100% race-free */
    bool paused_dec = false;
    if (c->dec_task != NULL) {
        atomic_store(&c->dec_pause_req, 1);
        for (int i = 0; i < 80; i++) {
            if (atomic_load(&c->dec_paused)) {
                paused_dec = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (!paused_dec) {
            atomic_store(&c->dec_pause_req, 0);
            if (ov_entries) free(ov_entries);
            return false;
        }
    }

    /* 2. Rebuild active packs[] & clips[] from immutable base snapshot + outfit override */
    c->pack_count = c->base_pack_count;
    if (c->base_pack_count > 0U) {
        memcpy(c->packs, c->base_packs, c->base_pack_count * sizeof(lilith_pack_info_t));
    }
    c->clip_count = c->base_clip_count;
    if (c->base_clip_count > 0U) {
        memcpy(c->clips, c->base_clips, c->base_clip_count * sizeof(lilith_clip_ref_t));
    }

    if (outfit_idx >= 0 && ov_entries) {
        uint8_t ov_pidx = (uint8_t)c->pack_count;
        snprintf(c->packs[ov_pidx].path, sizeof(c->packs[ov_pidx].path),
                 "%s", c->outfits[outfit_idx].path);
        c->packs[ov_pidx].hdr = ov_hdr;
        c->pack_count++;

        for (uint32_t i = 0; i < ov_count; i++) {
            ov_entries[i].id[sizeof(ov_entries[i].id) - 1U] = '\0';
            ov_entries[i].label[sizeof(ov_entries[i].label) - 1U] = '\0';
            if (ov_entries[i].frame_count == 0U) continue;
            int existing = lp_find_clip_by_id(c, ov_entries[i].id);
            if (existing >= 0) {
                /* Override matching clip in-place to point to the selected native outfit pack */
                c->clips[existing].pack_idx = ov_pidx;
                c->clips[existing].entry = ov_entries[i];
            } else if (c->clip_count < LPK_MAX_TOTAL_CLIPS) {
                c->clips[c->clip_count].pack_idx = ov_pidx;
                c->clips[c->clip_count].entry = ov_entries[i];
                c->clip_count++;
            }
        }
    }
    if (ov_entries) free(ov_entries);

    c->active_outfit_idx = outfit_idx;
    if (outfit_idx >= 0) {
        snprintf(c->save.active_outfit_file, sizeof(c->save.active_outfit_file),
                 "%s", c->outfits[outfit_idx].filename);
        if (switch_now) {
            c->save.equipped_sofa_id[0] = '\0';
            c->save.equipped_bedding_id[0] = '\0';
            c->save.equipped_hat_id[0] = '\0';
            c->save.equipped_glasses_id[0] = '\0';
        }
    } else {
        c->save.active_outfit_file[0] = '\0';
    }

    /* 3. Resolve posture idle clip & push immediate switch request before resuming decoder */
    int new_idle = lp_resolve_idle_for_posture(c, c->posture);
    atomic_store(&c->idle_clip_idx, new_idle);
    if (switch_now) {
        c->special_mode = LP_MODE_NONE;
        taskENTER_CRITICAL();
        c->q_head = 0;
        c->q_tail = 0;
        c->ui_step_notify = 0;
        c->ui_returned_idle = 0;
        c->req_clip_idx = new_idle;
        c->req_loop_mode = 1U;
        c->req_pending = 1;
        taskEXIT_CRITICAL();
    }

    if (paused_dec) {
        atomic_store(&c->dec_pause_req, 0);
    }
    printf("[lilith] active outfit=%d ('%s'), merged clips=%lu\n",
           outfit_idx,
           (outfit_idx >= 0) ? c->outfits[outfit_idx].pack_name : "经典默认",
           (unsigned long)c->clip_count);
    return true;
}

static bool lp_discover_all_packs(lilith_ctx_t *c)
{
    c->base_pack_count = 0U;
    c->base_clip_count = 0U;
    c->pack_count = 0U;
    c->clip_count = 0U;
    c->outfit_count = 0U;
    c->active_outfit_idx = -1;
    c->save_dir[0] = '\0';

    /* 1. Mount shared base pack: prefer lilith_base.lpack, then lilith.lpack, then packs/*.lpack */
    static const struct {
        const char *pack_path;
        const char *save_dir;
    } k_primary_base[] = {
        { "0:/apps/lilith_pet/lilith_base.lpack", "0:/apps/lilith_pet" },
        { "1:/apps/lilith_pet/lilith_base.lpack", "1:/apps/lilith_pet" },
        { "0:/apps/lilith_pet/lilith.lpack",      "0:/apps/lilith_pet" },
        { "1:/apps/lilith_pet/lilith.lpack",      "1:/apps/lilith_pet" },
    };
    bool has_base = false;
    for (size_t i = 0; i < sizeof(k_primary_base) / sizeof(k_primary_base[0]); i++) {
        if (lp_register_base_pack(c, k_primary_base[i].pack_path)) {
            snprintf(c->save_dir, sizeof(c->save_dir), "%s", k_primary_base[i].save_dir);
            has_base = true;
            printf("[lilith] base pack mounted: %s (%lu clips)\n",
                   k_primary_base[i].pack_path, (unsigned long)c->base_clip_count);
            break;
        }
    }
    if (!has_base) {
        if (lp_scan_base_packs_dir(c, "0:/apps/lilith_pet/packs", "0:/apps/lilith_pet") ||
            lp_scan_base_packs_dir(c, "1:/apps/lilith_pet/packs", "1:/apps/lilith_pet")) {
            has_base = true;
            printf("[lilith] modular base packs mounted: %lu packs (%lu clips)\n",
                   (unsigned long)c->base_pack_count, (unsigned long)c->base_clip_count);
        }
    }
    if (!has_base) {
        static const struct {
            const char *pack_path;
            const char *save_dir;
        } k_legacy[] = {
            { "0:/lilith/lilith.lpack",                       "0:/lilith" },
            { "1:/lilith/lilith.lpack",                       "1:/lilith" },
            { "/mnt/epass-data/apps/lilith_pet/lilith.lpack", "1:/apps/lilith_pet" },
        };
        for (size_t i = 0; i < sizeof(k_legacy) / sizeof(k_legacy[0]); i++) {
            if (lp_register_base_pack(c, k_legacy[i].pack_path)) {
                snprintf(c->save_dir, sizeof(c->save_dir), "%s", k_legacy[i].save_dir);
                has_base = true;
                printf("[lilith] fallback base pack mounted: %s (%lu clips)\n",
                       k_legacy[i].pack_path, (unsigned long)c->base_clip_count);
                break;
            }
        }
    }

    /* 2. Scan native zero-clipping outfits/*.lpack (TF card first, then onboard Flash) */
    lp_scan_outfits_dir(c, "0:/apps/lilith_pet/outfits", "0:/apps/lilith_pet");
    lp_scan_outfits_dir(c, "1:/apps/lilith_pet/outfits", "1:/apps/lilith_pet");
    printf("[lilith] discovered %lu native outfit pack(s)\n", (unsigned long)c->outfit_count);

    /* 3. Standalone outfit fallback if no base pack is installed */
    if (!has_base && c->outfit_count == 0U) {
        return false;
    }
    return lp_activate_outfit(c, has_base ? -1 : 0, false);
}

/* ---- Seamless Queue Control (UI -> Decoder) ---- */

static void lp_queue_start(lilith_ctx_t *c, const lp_qstep_t *steps, int count,
                           lp_special_mode_t mode, bool show_first_quote)
{
    if (!steps || count <= 0) return;
    if (count > LP_QUEUE_MAX) count = LP_QUEUE_MAX;

    c->special_mode = mode;

    taskENTER_CRITICAL();
    c->req_clip_idx = steps[0].clip_idx;
    c->req_loop_mode = steps[0].loop_mode;
    c->q_head = 0;
    c->q_tail = 0;
    for (int i = 1; i < count; i++) {
        c->q_items[c->q_tail++] = steps[i];
    }
    c->ui_step_notify = 0;
    c->ui_returned_idle = 0;
    c->req_pending = 1;
    taskEXIT_CRITICAL();

    if (show_first_quote) {
        const char *q = steps[0].quote ? steps[0].quote
                                       : lp_pick_quote(c, c->clips[steps[0].clip_idx].entry.id);
        lp_show_bubble(c, q);
    }
}

static void lp_play_single(lilith_ctx_t *c, int clip_idx, uint8_t loop_mode,
                           lp_special_mode_t mode, const char *quote_override, bool show_quote)
{
    if (clip_idx < 0 || (uint32_t)clip_idx >= c->clip_count) return;
    lp_qstep_t st = { (int16_t)clip_idx, loop_mode, 0, quote_override };
    lp_queue_start(c, &st, 1, mode, show_quote);
}

static bool lp_queue_skip_next(lilith_ctx_t *c)
{
    lp_qstep_t next;
    bool has = false;
    taskENTER_CRITICAL();
    if (c->q_head < c->q_tail) {
        next = c->q_items[c->q_head++];
        c->req_clip_idx = next.clip_idx;
        c->req_loop_mode = next.loop_mode;
        c->req_pending = 1;
        has = true;
    }
    taskEXIT_CRITICAL();
    if (has) {
        const char *q = next.quote ? next.quote : lp_pick_quote(c, c->clips[next.clip_idx].entry.id);
        lp_show_bubble(c, q);
    }
    return has;
}

static void lp_switch_posture(lilith_ctx_t *c, lp_posture_t target_p, bool announce)
{
    lp_posture_t prev_p = c->posture;
    int target_idle = lp_resolve_idle_for_posture(c, target_p);
    c->posture = target_p;
    atomic_store(&c->idle_clip_idx, target_idle);
    snprintf(c->save.active_idle_id, sizeof(c->save.active_idle_id),
             "%s", c->clips[target_idle].entry.id);
    c->save_dirty = true;

    lp_qstep_t seq[4];
    int n = 0;

    if (prev_p != target_p) {
        if ((prev_p == LP_POSTURE_STAND || prev_p == LP_POSTURE_PAJAMA_STAND) &&
            target_p == LP_POSTURE_SIT) {
            int tr = lp_find_clip_by_id(c, "stand_casual_to_sofa");
            if (tr < 0) tr = lp_find_clip_substr(c, "to_sofa");
            if (tr < 0) tr = lp_find_clip_substr(c, "sit_down");
            if (tr >= 0) seq[n++] = (lp_qstep_t){ (int16_t)tr, 0, 0, NULL };
        } else if (prev_p == LP_POSTURE_SIT &&
                   (target_p == LP_POSTURE_STAND || target_p == LP_POSTURE_PAJAMA_STAND)) {
            int tr = lp_find_clip_by_id(c, "sit_get_off_sofa");
            if (tr < 0) tr = lp_find_clip_by_id(c, "sit_casual_get_off_sofa");
            if (tr < 0) tr = lp_find_clip_substr(c, "get_off_sofa");
            if (tr >= 0) seq[n++] = (lp_qstep_t){ (int16_t)tr, 0, 0, NULL };
        } else if (prev_p != LP_POSTURE_SLEEP && target_p == LP_POSTURE_SLEEP) {
            int tr1 = lp_find_clip_by_id(c, "sleep_lie_down");
            if (tr1 < 0) tr1 = lp_find_clip_substr(c, "lie_down");
            int tr2 = lp_find_clip_by_id(c, "sleep_cover_blanket");
            if (tr2 < 0) tr2 = lp_find_clip_substr(c, "cover_blanket");
            if (tr1 >= 0) seq[n++] = (lp_qstep_t){ (int16_t)tr1, 0, 0, NULL };
            if (tr2 >= 0) seq[n++] = (lp_qstep_t){ (int16_t)tr2, 0, 0, NULL };
        } else if (prev_p != LP_POSTURE_LIE && target_p == LP_POSTURE_LIE) {
            int tr = lp_find_clip_by_id(c, "sleep_lie_down");
            if (tr < 0) tr = lp_find_clip_substr(c, "lie_down");
            if (tr >= 0) seq[n++] = (lp_qstep_t){ (int16_t)tr, 0, 0, NULL };
        } else if ((prev_p == LP_POSTURE_SLEEP || prev_p == LP_POSTURE_LIE) &&
                   (target_p == LP_POSTURE_STAND || target_p == LP_POSTURE_PAJAMA_STAND)) {
            int tr = lp_find_clip_by_id(c, "sleep_stand_up");
            if (tr < 0) tr = lp_find_clip_substr(c, "stand_up");
            if (tr >= 0) seq[n++] = (lp_qstep_t){ (int16_t)tr, 0, 0, NULL };
        }
    }

    seq[n++] = (lp_qstep_t){ (int16_t)target_idle, 1, 0, NULL };
    lp_queue_start(c, seq, n, LP_MODE_NONE, announce);
}

/* ---- Cedrus 60.0 FPS Hardware Decoder Thread (5-slot DPB + Tear-Free VSYNC) ---- */

static void lp_reset_dpb_for_switch(lilith_ctx_t *c)
{
    int max_ref = c->dpb_configured ? c->dpb_max_ref : 1;
    int max_fnum = c->dpb_configured ? c->dpb_max_fnum : 16;
    h264_dpb_init(&c->dpb, (int)c->cedrus.cap_count, max_ref, max_fnum, 0);
    c->last_shown_slot = -1;
}

static bool lp_ensure_cedrus_open(lilith_ctx_t *c, uint16_t w, uint16_t h)
{
    if (c->cedrus_open && c->cedrus_w == w && c->cedrus_h == h) {
        return true;
    }
    if (c->cedrus_open) {
        bsp_disp_video_enable(false);
        bsp_cedrus_session_close(&c->cedrus);
        c->cedrus_open = false;
    }
    if (bsp_cedrus_session_open(&c->cedrus, w, h, 5U, LP_MAX_AU_BYTES) != 0) {
        printf("[lilith] bsp_cedrus_session_open(%ux%u) failed\n", (unsigned)w, (unsigned)h);
        return false;
    }
    c->cedrus_open = true;
    c->cedrus_w = w;
    c->cedrus_h = h;
    h264_parser_init(&c->parser);
    h264_dpb_init(&c->dpb, (int)c->cedrus.cap_count, 1, 16, 0);
    c->dpb_configured = false;
    c->dpb_max_ref = 1;
    c->dpb_max_fnum = 16;
    c->last_shown_slot = -1;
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
            /* Latch new frame on DEFE/TCON before returning old DPB slot (zero tearing) */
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

/* Open target pack (only 1 FILE* open at any time) and load current clip's frame_len[] on demand */
static bool lp_dec_prepare_clip(lilith_ctx_t *c, int clip_idx)
{
    if (clip_idx < 0 || (uint32_t)clip_idx >= c->clip_count) return false;
    const lilith_clip_ref_t *ref = &c->clips[clip_idx];
    const lilith_pack_info_t *pk = &c->packs[ref->pack_idx];

    if (c->open_pack_idx != (int)ref->pack_idx || c->fp == NULL) {
        if (c->fp) {
            fclose(c->fp);
            c->fp = NULL;
        }
        c->open_pack_idx = -1;
        c->fp = fopen(pk->path, "rb");
        if (!c->fp) {
            printf("[lilith] failed to open pack %s\n", pk->path);
            return false;
        }
        c->open_pack_idx = (int)ref->pack_idx;
    }

    if (!lp_ensure_cedrus_open(c, pk->hdr.width, pk->hdr.height)) {
        return false;
    }

    uint32_t fcnt = ref->entry.frame_count;
    if (fcnt > c->cur_frame_cap) {
        uint32_t *nl = (uint32_t *)realloc(c->cur_frame_lens, (size_t)fcnt * sizeof(uint32_t));
        if (!nl) return false;
        c->cur_frame_lens = nl;
        c->cur_frame_cap = fcnt;
    }

    if (fseek(c->fp, (long)ref->entry.frame_table_off, SEEK_SET) != 0 ||
        fread(c->cur_frame_lens, sizeof(uint32_t), fcnt, c->fp) != fcnt) {
        return false;
    }

    lp_reset_dpb_for_switch(c);
    if (fseek(c->fp, (long)ref->entry.data_offset, SEEK_SET) != 0) {
        return false;
    }
    atomic_store(&c->cur_clip_idx, clip_idx);
    return true;
}

static void lilith_dec_task_entry(void *arg)
{
    lilith_ctx_t *c = (lilith_ctx_t *)arg;
    uint8_t *au_buf = (uint8_t *)malloc(49152U);
    uint32_t au_cap = au_buf ? 49152U : 0U;

    c->fp = NULL;
    c->open_pack_idx = -1;
    c->cur_frame_lens = NULL;
    c->cur_frame_cap = 0U;

    int cur_clip = atomic_load(&c->idle_clip_idx);
    if (cur_clip < 0 || (uint32_t)cur_clip >= c->clip_count) cur_clip = 0;
    uint8_t cur_loop = 1U;
    uint32_t fidx = 0U;
    bool clip_ok = lp_dec_prepare_clip(c, cur_clip);

    uint64_t stat_t0 = bsp_timer_get_us64();
    uint32_t stat_frames = 0U;
    uint64_t next_frame_us = stat_t0;

    while (!atomic_load(&c->stop_req) && au_buf != NULL) {
        /* Safe handshake pause during live outfit hot-swap (closes FILE* & yields) */
        if (atomic_load(&c->dec_pause_req)) {
            if (c->fp) {
                fclose(c->fp);
                c->fp = NULL;
            }
            c->open_pack_idx = -1;
            clip_ok = false;
            atomic_store(&c->dec_paused, 1);
            while (atomic_load(&c->dec_pause_req) && !atomic_load(&c->stop_req)) {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            atomic_store(&c->dec_paused, 0);
            if (atomic_load(&c->stop_req)) break;
            stat_t0 = bsp_timer_get_us64();
            stat_frames = 0U;
            next_frame_us = stat_t0;
        }

        bool got_req = false;
        int req_idx = -1;
        uint8_t req_loop = 0U;
        taskENTER_CRITICAL();
        if (c->req_pending) {
            c->req_pending = 0;
            req_idx = c->req_clip_idx;
            req_loop = c->req_loop_mode;
            got_req = true;
        }
        taskEXIT_CRITICAL();

        if (got_req && req_idx >= 0 && (uint32_t)req_idx < c->clip_count) {
            cur_clip = req_idx;
            cur_loop = req_loop;
            fidx = 0U;
            clip_ok = lp_dec_prepare_clip(c, cur_clip);
        }

        if (!clip_ok) {
            vTaskDelay(pdMS_TO_TICKS(16));
            continue;
        }

        const lilith_clip_ref_t *ref = &c->clips[cur_clip];
        const lpk_header_t *phdr = &c->packs[ref->pack_idx].hdr;
        uint32_t fps_num = phdr->fps_num ? (uint32_t)phdr->fps_num : 60U;
        uint32_t fps_den = phdr->fps_den ? (uint32_t)phdr->fps_den : 1U;
        uint64_t frame_us = ((uint64_t)fps_den * 1000000ULL) / (uint64_t)fps_num;
        bool use_vsync_60 = (fps_num >= 55U && fps_den == 1U);

        if (fidx >= ref->entry.frame_count) {
            if (cur_loop) {
                fidx = 0U;
                lp_reset_dpb_for_switch(c);
                (void)fseek(c->fp, (long)ref->entry.data_offset, SEEK_SET);
            } else {
                lp_qstep_t nxt;
                bool has_nxt = false;
                taskENTER_CRITICAL();
                if (c->q_head < c->q_tail) {
                    nxt = c->q_items[c->q_head++];
                    c->ui_step_clip = nxt.clip_idx;
                    c->ui_step_quote = nxt.quote;
                    c->ui_step_notify = 1;
                    has_nxt = true;
                } else {
                    c->ui_returned_idle = 1;
                }
                taskEXIT_CRITICAL();

                if (has_nxt && nxt.clip_idx >= 0 && (uint32_t)nxt.clip_idx < c->clip_count) {
                    cur_clip = nxt.clip_idx;
                    cur_loop = nxt.loop_mode;
                } else {
                    int back = atomic_load(&c->idle_clip_idx);
                    if (back < 0 || (uint32_t)back >= c->clip_count) back = 0;
                    cur_clip = back;
                    cur_loop = 1U;
                }
                fidx = 0U;
                clip_ok = lp_dec_prepare_clip(c, cur_clip);
                continue;
            }
        }

        uint32_t flen = c->cur_frame_lens[fidx];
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
                fidx = ref->entry.frame_count;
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
    if (c->fp) {
        fclose(c->fp);
        c->fp = NULL;
    }
    if (c->cur_frame_lens) {
        free(c->cur_frame_lens);
        c->cur_frame_lens = NULL;
    }
    if (au_buf) free(au_buf);
    c->dec_task = NULL;
    vTaskDelete(NULL);
}

/* ---- Special Show Sequences (Opening 15-Act / Birthday / Dessert / Neglect / Ambient) ---- */

static bool lp_start_opening_theater(lilith_ctx_t *c)
{
    lp_qstep_t seq[LP_QUEUE_MAX];
    int n = 0;

    for (size_t i = 0; i < sizeof(s_opening_acts) / sizeof(s_opening_acts[0]) && n < LP_QUEUE_MAX; i++) {
        int idx = lp_find_clip_by_id(c, s_opening_acts[i].id);
        if (idx < 0 && s_opening_acts[i].alt_id) {
            idx = lp_find_clip_by_id(c, s_opening_acts[i].alt_id);
        }
        if (idx >= 0) {
            seq[n++] = (lp_qstep_t){ (int16_t)idx, 0, 0, s_opening_acts[i].line };
        }
    }
    if (n == 0) {
        for (uint32_t i = 0; i < c->clip_count && n < LP_QUEUE_MAX; i++) {
            if (c->clips[i].entry.category == LPK_CAT_SHOW) {
                seq[n++] = (lp_qstep_t){ (int16_t)i, 0, 0, NULL };
            }
        }
    }
    if (n == 0) {
        lp_show_bubble(c, "当前资源包未包含开场剧场切片，请安装基础包。");
        return false;
    }
    c->save.opening_done = 1;
    c->save_dirty = true;
    lp_queue_start(c, seq, n, LP_MODE_THEATER, true);
    return true;
}

static bool lp_start_birthday_theater(lilith_ctx_t *c)
{
    int up   = lp_find_clip_by_id(c, "stand_casual_cake_up");
    int idle = lp_find_clip_by_id(c, "stand_casual_cake_idle");
    if (idle < 0) idle = lp_find_clip_substr(c, "cake");
    if (up < 0 && idle < 0) {
        lp_show_bubble(c, "当前资源包未包含生日蛋糕切片。");
        return false;
    }
    lp_qstep_t seq[2];
    int n = 0;
    if (up >= 0) {
        seq[n++] = (lp_qstep_t){ (int16_t)up, 0, 0, "当当当——生日蛋糕端上来啦！" };
    }
    if (idle >= 0) {
        seq[n++] = (lp_qstep_t){ (int16_t)idle, 1, 0, "生日快乐！按 KEY1 吹蜡烛许愿吧~" };
    }
    lp_queue_start(c, seq, n, LP_MODE_BIRTHDAY_WISH, true);
    return true;
}

static void lp_trigger_birthday_blowout(lilith_ctx_t *c)
{
    int end_c = lp_find_clip_by_id(c, "stand_casual_cake_end");
    int conf  = lp_find_clip_by_id(c, "stand_casual_confetti");
    c->save.affection += 3;
    c->save.interact_count++;
    c->save_dirty = true;

    lp_qstep_t seq[2];
    int n = 0;
    if (end_c >= 0) seq[n++] = (lp_qstep_t){ (int16_t)end_c, 0, 0, "呼——蜡烛吹灭啦！愿望一定会实现的！" };
    if (conf >= 0)  seq[n++] = (lp_qstep_t){ (int16_t)conf,  0, 0, "锵锵——祝你岁岁平安、一直开开心心！" };
    if (n > 0) {
        lp_queue_start(c, seq, n, LP_MODE_NONE, true);
    } else {
        c->special_mode = LP_MODE_NONE;
        lp_switch_posture(c, c->posture, true);
    }
}

static bool lp_start_dessert_theater(lilith_ctx_t *c)
{
    int up   = lp_find_clip_by_id(c, "stand_dessert_up");
    if (up < 0) up = lp_find_clip_by_id(c, "stand_casual_dessert_up");
    int idle = lp_find_clip_by_id(c, "stand_dessert_idle");
    if (idle < 0) idle = lp_find_clip_by_id(c, "stand_casual_dessert_idle");
    if (idle < 0) idle = lp_find_clip_substr(c, "dessert");
    if (up < 0 && idle < 0) {
        lp_show_bubble(c, "当前资源包未包含下午茶甜点切片。");
        return false;
    }
    lp_qstep_t seq[2];
    int n = 0;
    if (up >= 0)   seq[n++] = (lp_qstep_t){ (int16_t)up,   0, 0, "下午茶时间到！把小甜点端出来啦~" };
    if (idle >= 0) seq[n++] = (lp_qstep_t){ (int16_t)idle, 1, 0, "甜甜的点心分你一半，按 KEY1 结束下午茶。" };
    lp_queue_start(c, seq, n, LP_MODE_DESSERT, true);
    return true;
}

static bool lp_start_music_mode(lilith_ctx_t *c)
{
    int idx = -1;
    if (c->posture == LP_POSTURE_PAJAMA_STAND || c->posture == LP_POSTURE_LIE || c->posture == LP_POSTURE_SLEEP) {
        idx = lp_find_clip_by_id(c, "stand_pajamas_music");
    }
    if (idx < 0) idx = lp_find_clip_by_id(c, "stand_casual_music");
    if (idx < 0) idx = lp_find_clip_by_cat(c, LPK_CAT_MUSIC);
    if (idx < 0) {
        lp_show_bubble(c, "当前资源包未包含听歌律动切片。");
        return false;
    }
    lp_play_single(c, idx, 1, LP_MODE_MUSIC, "[音乐] 正在和莉莉丝一起听歌律动~ 按 KEY1 停止", true);
    return true;
}

static void lp_trigger_neglect_peekaboo(lilith_ctx_t *c)
{
    int look   = lp_find_clip_by_id(c, "stand_look_around");
    if (look < 0) look = lp_find_clip_by_id(c, "stand_casual_look_around");
    int hide   = lp_find_clip_by_id(c, "stand_casual_hide");
    int peek1  = lp_find_clip_by_id(c, "stand_casual_peek_idle");
    int peek2  = lp_find_clip_by_id(c, "stand_screen_peek");
    if (peek2 < 0) peek2 = lp_find_clip_by_id(c, "stand_casual_screen_peek");
    int peek   = (peek1 >= 0 && peek2 >= 0) ? ((lp_next_rng(c) & 1U) ? peek1 : peek2)
                                            : (peek1 >= 0 ? peek1 : peek2);
    if (hide < 0 && peek < 0) return;

    lp_qstep_t seq[3];
    int n = 0;
    if (look >= 0) seq[n++] = (lp_qstep_t){ (int16_t)look, 0, 0, "咦……你怎么半天都不理人家呀？" };
    if (hide >= 0) seq[n++] = (lp_qstep_t){ (int16_t)hide, 0, 0, "哼，那我先躲起来好了！" };
    if (peek >= 0) seq[n++] = (lp_qstep_t){ (int16_t)peek, 1, 0, "偷偷扒着屏幕瞄一眼……还不快来按按键找我？" };
    if (n > 0) {
        lp_queue_start(c, seq, n, LP_MODE_NEGLECT, true);
    }
}

static void lp_catch_neglect(lilith_ctx_t *c)
{
    c->special_mode = LP_MODE_NONE;
    c->save.affection++;
    c->save.interact_count++;
    c->save_dirty = true;
    int end_c = lp_find_clip_by_id(c, "stand_casual_peek_end");
    if (end_c < 0) end_c = lp_find_clip_substr(c, "peek_end");
    if (end_c >= 0) {
        lp_play_single(c, end_c, 0, LP_MODE_NONE, "哇！被抓包啦！谁让你刚刚晾着我的！", true);
    } else {
        lp_switch_posture(c, c->posture, true);
    }
}

static int lp_pick_random_from_list(lilith_ctx_t *c, const int *cands, int n)
{
    if (n <= 0) return -1;
    if (n == 1) return cands[0];
    int pick = cands[lp_next_rng(c) % (uint32_t)n];
    if (pick == c->last_interact_clip) {
        for (int i = 0; i < n; i++) {
            int alt = cands[(i + (int)(lp_next_rng(c) % (uint32_t)n)) % n];
            if (alt != c->last_interact_clip) {
                pick = alt;
                break;
            }
        }
    }
    c->last_interact_clip = pick;
    return pick;
}

static void lp_trigger_posture_interact(lilith_ctx_t *c)
{
    int cands[LPK_MAX_TOTAL_CLIPS];
    int n = 0;

    if (c->posture == LP_POSTURE_SIT) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            if (c->clips[i].entry.category == LPK_CAT_SIT_INTERACT) cands[n++] = (int)i;
        }
    } else if (c->posture == LP_POSTURE_LIE) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            if (c->clips[i].entry.category == LPK_CAT_LIE_INTERACT) cands[n++] = (int)i;
        }
    } else if (c->posture == LP_POSTURE_SLEEP) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            if (c->clips[i].entry.category == LPK_CAT_SLEEP_INTERACT) cands[n++] = (int)i;
        }
    } else if (c->posture == LP_POSTURE_PAJAMA_STAND) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            uint8_t cat = c->clips[i].entry.category;
            if ((cat == LPK_CAT_INTERACT || cat == LPK_CAT_EMOTION) &&
                strstr(c->clips[i].entry.id, "pajamas") != NULL) {
                cands[n++] = (int)i;
            }
        }
    }

    if (n == 0) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            uint8_t cat = c->clips[i].entry.category;
            if (cat == LPK_CAT_INTERACT || cat == LPK_CAT_EMOTION) {
                cands[n++] = (int)i;
            }
        }
    }
    if (n == 0) {
        for (uint32_t i = 0; i < c->clip_count; i++) {
            if ((c->clips[i].entry.flags & LPK_FLAG_LOOP) == 0U) cands[n++] = (int)i;
        }
    }

    int pick = lp_pick_random_from_list(c, cands, n);
    c->save.affection++;
    c->save.interact_count++;
    c->save_dirty = true;
    if (pick >= 0) {
        lp_play_single(c, pick, 0, LP_MODE_NONE, NULL, true);
    } else {
        lp_show_bubble(c, lp_pick_quote(c, "rub_head"));
    }
}

static void lp_trigger_ambient_drift(lilith_ctx_t *c)
{
    if (c->posture != LP_POSTURE_STAND) return;

    if ((lp_next_rng(c) % 10U) < 3U) {
        bool left = (lp_next_rng(c) & 1U) != 0U;
        int w1 = lp_find_clip_by_id(c, left ? "left_casual_walk" : "right_casual_walk");
        int w2 = lp_find_clip_by_id(c, left ? "left_casual_walkend" : "right_casual_walkend");
        if (w1 >= 0) {
            lp_qstep_t seq[2];
            int n = 0;
            seq[n++] = (lp_qstep_t){ (int16_t)w1, 0, 0, NULL };
            if (w2 >= 0) seq[n++] = (lp_qstep_t){ (int16_t)w2, 0, 0, NULL };
            lp_queue_start(c, seq, n, LP_MODE_NONE, false);
            return;
        }
    }

    static const char *const k_amb[] = {
        "stand_casual_yawn", "stand_casual_stretch", "stand_casual_think",
        "stand_casual_happy_sigh", "stand_casual_lazy_wave",
        "emo_smile", "emo_shy", "emo_blink"
    };
    int cands[16];
    int n = 0;
    for (size_t i = 0; i < sizeof(k_amb) / sizeof(k_amb[0]) && n < 16; i++) {
        int idx = lp_find_clip_by_id(c, k_amb[i]);
        if (idx >= 0) cands[n++] = idx;
    }
    if (n == 0) {
        for (uint32_t i = 0; i < c->clip_count && n < 16; i++) {
            if (c->clips[i].entry.category == LPK_CAT_EMOTION) cands[n++] = (int)i;
        }
    }
    int pick = lp_pick_random_from_list(c, cands, n);
    if (pick >= 0) {
        lp_play_single(c, pick, 0, LP_MODE_NONE, NULL, false);
    }
}

/* ---- Clean 2-Level Bottom Menu Builder & Native Outfit Wardrobe ---- */

static void lp_menu_add(lilith_ctx_t *c, const char *text, int action, int param, uint8_t locked)
{
    if (c->menu_count >= LP_MAX_MENU_ITEMS) return;
    lp_menu_item_t *it = &c->menu_items[c->menu_count++];
    snprintf(it->text, sizeof(it->text), "%s", text);
    it->action = (int16_t)action;
    it->param  = (int16_t)param;
    it->locked = locked;
}

static uint32_t lp_count_cat_clips(const lilith_ctx_t *c, uint8_t cat)
{
    uint32_t cnt = 0U;
    for (uint32_t i = 0; i < c->clip_count; i++) {
        if (c->clips[i].entry.category == cat) cnt++;
    }
    return cnt;
}

static void lp_build_menu_page(lilith_ctx_t *c, lp_menu_page_t page)
{
    c->menu_page = page;
    c->menu_count = 0;
    c->menu_sel = 0;
    c->menu_scroll = 0;

    char buf[72];
    if (page == LP_MENU_ROOT) {
        lv_label_set_text(c->menu_title, "莉莉丝完整菜单");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 进入 · 4 关闭");
        if (c->outfit_count > 0U) {
            snprintf(buf, sizeof(buf), "1. 专属穿搭衣橱 (%lu 套)",
                     (unsigned long)(c->outfit_count + (c->base_clip_count > 0U ? 1U : 0U)));
        } else {
            snprintf(buf, sizeof(buf), "1. 专属穿搭衣橱");
        }
        lp_menu_add(c, buf, LP_MENU_CLOSET_CATS, 0, 0);
        lp_menu_add(c, "2. 互动与情绪", LP_MENU_INTERACT, 0, 0);
        lp_menu_add(c, "3. 剧场演出",   LP_MENU_THEATER,  0, 0);
        lp_menu_add(c, "4. 姿态与作息", LP_MENU_POSTURE,  0, 0);
        lp_menu_add(c, "5. 好感与档案", LP_MENU_PROFILE,  0, 0);
        lp_menu_add(c, "6. 系统设置",   LP_MENU_SETTINGS, 0, 0);
    } else if (page == LP_MENU_CLOSET_CATS) {
        lv_label_set_text(c->menu_title, "原生零穿帮衣橱");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 进入 · 4 返回");

        uint32_t n_outfits = c->outfit_count + (c->base_clip_count > 0U ? 1U : 0U);
        snprintf(buf, sizeof(buf), "1. 专属穿搭套装 (%lu 套)", (unsigned long)n_outfits);
        lp_menu_add(c, buf, 14, 0, 0);

        uint32_t n_sofa = lp_count_cat_clips(c, LPK_CAT_CLOSET_SOFA);
        if (n_sofa > 0U) {
            snprintf(buf, sizeof(buf), "2. 沙发样式 (%lu 款)", (unsigned long)n_sofa);
            lp_menu_add(c, buf, 10, 2, 0);
        }
        uint32_t n_bed = lp_count_cat_clips(c, LPK_CAT_CLOSET_BEDDING);
        if (n_bed > 0U) {
            snprintf(buf, sizeof(buf), "3. 床品被褥 (%lu 款)", (unsigned long)n_bed);
            lp_menu_add(c, buf, 10, 3, 0);
        }
        lp_menu_add(c, "4. 主服装切换 (便服 / 睡衣)", 14, 1, 0);

        /* Backward-compatible entries for legacy modular packs with hat/glasses clips */
        uint32_t n_hat = lp_count_cat_clips(c, LPK_CAT_CLOSET_HAT);
        if (n_hat > 0U) {
            snprintf(buf, sizeof(buf), "头饰与帽子 (%lu 款)", (unsigned long)n_hat);
            lp_menu_add(c, buf, 10, 0, 0);
        }
        uint32_t n_gls = lp_count_cat_clips(c, LPK_CAT_CLOSET_GLASSES);
        if (n_gls > 0U) {
            snprintf(buf, sizeof(buf), "眼镜与脸饰 (%lu 款)", (unsigned long)n_gls);
            lp_menu_add(c, buf, 10, 1, 0);
        }
    } else if (page == LP_MENU_CLOSET_OUTFITS) {
        lv_label_set_text(c->menu_title, "专属穿搭套装 (秒切)");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 换装 · 4 返回");

        if (c->base_clip_count > 0U) {
            snprintf(buf, sizeof(buf), "%s经典默认 (基础包)",
                     (c->active_outfit_idx < 0) ? "[当前] " : "");
            lp_menu_add(c, buf, 15, -1, 0);
        }
        for (uint32_t i = 0; i < c->outfit_count; i++) {
            bool cur = (c->active_outfit_idx == (int)i);
            snprintf(buf, sizeof(buf), "%s%s (%lu动作)",
                     cur ? "[当前] " : "",
                     c->outfits[i].pack_name,
                     (unsigned long)c->outfits[i].clip_count);
            lp_menu_add(c, buf, 15, (int)i, 0);
        }
        if (c->outfit_count == 0U) {
            lp_menu_add(c, "(推送 outfits/*.lpack 可扩展更多套装)", 0, 0, 0);
        }
    } else if (page == LP_MENU_CLOSET_MAIN) {
        lv_label_set_text(c->menu_title, "主服装切换");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 切换 · 4 返回");
        snprintf(buf, sizeof(buf), "%s便服站立", (c->posture == LP_POSTURE_STAND) ? "> " : "  ");
        lp_menu_add(c, buf, 40, LP_POSTURE_STAND, 0);
        snprintf(buf, sizeof(buf), "%s睡衣站立", (c->posture == LP_POSTURE_PAJAMA_STAND) ? "> " : "  ");
        lp_menu_add(c, buf, 40, LP_POSTURE_PAJAMA_STAND, 0);
    } else if (page == LP_MENU_CLOSET_ITEMS) {
        static const char *const k_titles[4] = {
            "衣橱 · 头饰帽子", "衣橱 · 眼镜脸饰", "衣橱 · 沙发样式", "衣橱 · 床品被褥"
        };
        int sel_cat = (c->closet_cat_sel >= 0 && c->closet_cat_sel < 4) ? c->closet_cat_sel : 2;
        lv_label_set_text(c->menu_title, k_titles[sel_cat]);
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 穿戴 · 4 返回");

        if (sel_cat == 0) lp_menu_add(c, "恢复默认无头饰", 11, 0, 0);
        if (sel_cat == 1) lp_menu_add(c, "恢复默认无眼镜", 11, 1, 0);

        int idx_in_cat = 0;
        for (uint32_t i = 0; i < c->clip_count; i++) {
            uint8_t cat = c->clips[i].entry.category;
            bool match = false;
            if (sel_cat == 0) match = (cat == LPK_CAT_CLOSET_HAT);
            else if (sel_cat == 1) match = (cat == LPK_CAT_CLOSET_GLASSES);
            else if (sel_cat == 2) match = (cat == LPK_CAT_CLOSET_SOFA || cat == LPK_CAT_IDLE_SIT);
            else match = (cat == LPK_CAT_CLOSET_BEDDING || cat == LPK_CAT_IDLE_SLEEP);
            if (!match) continue;

            int need_aff = idx_in_cat * 5;
            uint8_t locked = (!c->save.unlock_all && c->save.affection < need_aff) ? 1U : 0U;
            const char *lbl = c->clips[i].entry.label[0] ? c->clips[i].entry.label : c->clips[i].entry.id;
            const char *id = c->clips[i].entry.id;
            bool eq = (strcmp(id, c->save.equipped_hat_id) == 0 ||
                       strcmp(id, c->save.equipped_glasses_id) == 0 ||
                       strcmp(id, c->save.equipped_sofa_id) == 0 ||
                       strcmp(id, c->save.equipped_bedding_id) == 0);
            if (locked) {
                snprintf(buf, sizeof(buf), "[需好感%d] %s", need_aff, lbl);
            } else {
                snprintf(buf, sizeof(buf), "%s%s", eq ? "[已装备] " : "", lbl);
            }
            lp_menu_add(c, buf, 12, (int)i, locked);
            idx_in_cat++;
        }
        if (c->menu_count == 0) {
            lp_menu_add(c, "(该分类暂未安装切片)", 0, 0, 0);
        }
    } else if (page == LP_MENU_INTERACT) {
        lv_label_set_text(c->menu_title, "互动、情绪与律动");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 播放 · 4 返回");
        lp_menu_add(c, "听歌律动模式 (循环演出)", 20, 0, 0);
        for (uint32_t i = 0; i < c->clip_count; i++) {
            uint8_t cat = c->clips[i].entry.category;
            if (cat == LPK_CAT_INTERACT || cat == LPK_CAT_SIT_INTERACT ||
                cat == LPK_CAT_LIE_INTERACT || cat == LPK_CAT_SLEEP_INTERACT ||
                cat == LPK_CAT_EMOTION || cat == LPK_CAT_WALK_NEGLECT ||
                cat == LPK_CAT_MUSIC) {
                const char *lbl = c->clips[i].entry.label[0] ? c->clips[i].entry.label : c->clips[i].entry.id;
                snprintf(buf, sizeof(buf), "%s (%u帧)", lbl, (unsigned)c->clips[i].entry.frame_count);
                lp_menu_add(c, buf, 21, (int)i, 0);
            }
        }
    } else if (page == LP_MENU_THEATER) {
        lv_label_set_text(c->menu_title, "剧场与庆典演出");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 开始 · 4 返回");
        lp_menu_add(c, "完整开场剧场 (15 幕连播)", 30, 0, 0);
        lp_menu_add(c, "生日蛋糕庆祝 (三幕互动)",  30, 1, 0);
        lp_menu_add(c, "下午茶甜点时光",           30, 2, 0);
        lp_menu_add(c, "随机表演一段",             30, 3, 0);
        for (uint32_t i = 0; i < c->clip_count; i++) {
            uint8_t cat = c->clips[i].entry.category;
            if (cat == LPK_CAT_SHOW || cat == LPK_CAT_BIRTHDAY) {
                const char *lbl = c->clips[i].entry.label[0] ? c->clips[i].entry.label : c->clips[i].entry.id;
                lp_menu_add(c, lbl, 21, (int)i, 0);
            }
        }
    } else if (page == LP_MENU_POSTURE) {
        lv_label_set_text(c->menu_title, "姿态切换与作息");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 切换 · 4 返回");
        int hh = 0, mm = 0;
        if (lp_get_local_hm(&hh, &mm)) {
            const char *sname = "日间便服";
            (void)lp_schedule_stage(hh, mm, NULL, &sname);
            snprintf(buf, sizeof(buf), "立即同步作息 (%02d:%02d %s)", hh, mm, sname);
            lp_menu_add(c, buf, 41, 0, 0);
        } else {
            lp_menu_add(c, "设备未校时 (--:--) 请连工具箱/Wi-Fi", 0, 0, 0);
        }
        static const char *const k_pnames[LP_POSTURE_COUNT] = {
            "便服站立", "沙发坐姿", "睡衣站立", "被窝趴卧", "睡衣睡眠"
        };
        for (int p = 0; p < LP_POSTURE_COUNT; p++) {
            snprintf(buf, sizeof(buf), "%s%s", ((int)c->posture == p) ? "> " : "  ", k_pnames[p]);
            lp_menu_add(c, buf, 40, p, 0);
        }
        snprintf(buf, sizeof(buf), "按时间自动作息：%s", c->save.auto_schedule ? "开启" : "关闭");
        lp_menu_add(c, buf, 60, 0, 0);
    } else if (page == LP_MENU_PROFILE) {
        lv_label_set_text(c->menu_title, "莉莉丝好感与档案");
        lv_label_set_text(c->menu_hint, "1/2 浏览 · 3 切换解锁 · 4 返回");
        snprintf(buf, sizeof(buf), "亲密等级：%s", lp_affection_rank(c->save.affection));
        lp_menu_add(c, buf, 0, 0, 0);
        snprintf(buf, sizeof(buf), "当前好感度：%ld · 互动 %lu 次",
                 (long)c->save.affection, (unsigned long)c->save.interact_count);
        lp_menu_add(c, buf, 0, 0, 0);
        const char *cur_oname = (c->active_outfit_idx >= 0)
                                    ? c->outfits[c->active_outfit_idx].pack_name
                                    : "经典默认 (基础包)";
        snprintf(buf, sizeof(buf), "当前穿搭：%s", cur_oname);
        lp_menu_add(c, buf, 0, 0, 0);
        snprintf(buf, sizeof(buf), "基础 %lu 切片 · 已装穿搭 %lu 套",
                 (unsigned long)c->base_clip_count, (unsigned long)c->outfit_count);
        lp_menu_add(c, buf, 0, 0, 0);
        snprintf(buf, sizeof(buf), "全部衣橱解锁：%s", c->save.unlock_all ? "开启" : "成长解锁");
        lp_menu_add(c, buf, 50, 0, 0);
    } else if (page == LP_MENU_SETTINGS) {
        lv_label_set_text(c->menu_title, "系统设置");
        lv_label_set_text(c->menu_hint, "1/2 选择 · 3 开关 · 4 返回");
        snprintf(buf, sizeof(buf), "按时间自动作息：%s", c->save.auto_schedule ? "开启" : "关闭");
        lp_menu_add(c, buf, 60, 0, 0);
        snprintf(buf, sizeof(buf), "挂机疏忽躲猫猫：%s", c->save.neglect_enabled ? "开启" : "关闭");
        lp_menu_add(c, buf, 60, 1, 0);
        snprintf(buf, sizeof(buf), "空闲小动作漂移：%s", c->save.ambient_enabled ? "开启" : "关闭");
        lp_menu_add(c, buf, 60, 2, 0);
        snprintf(buf, sizeof(buf), "顶部 HUD / FPS：%s", c->save.hud_visible ? "显示" : "隐藏");
        lp_menu_add(c, buf, 60, 3, 0);
    }
}

static void lp_render_menu(lilith_ctx_t *c)
{
    if (!c->menu_card || c->menu_page == LP_MENU_CLOSED) return;
    if (c->menu_count <= 0) return;

    if (c->menu_sel < 0) c->menu_sel = c->menu_count - 1;
    if (c->menu_sel >= c->menu_count) c->menu_sel = 0;
    if (c->menu_sel < c->menu_scroll) c->menu_scroll = c->menu_sel;
    if (c->menu_sel >= c->menu_scroll + LP_MENU_VISIBLE) {
        c->menu_scroll = c->menu_sel - LP_MENU_VISIBLE + 1;
    }

    int cur_playing = atomic_load(&c->cur_clip_idx);
    for (int r = 0; r < LP_MENU_VISIBLE; r++) {
        int idx = c->menu_scroll + r;
        if (idx >= c->menu_count) {
            lv_obj_set_hidden(c->menu_rows[r], true);
            continue;
        }
        lv_obj_set_hidden(c->menu_rows[r], false);
        bool sel = (idx == c->menu_sel);
        const lp_menu_item_t *it = &c->menu_items[idx];
        lv_obj_set_style_bg_color(c->menu_rows[r],
                                  lv_color_hex(sel ? 0x3B1D38U : 0x182235U), 0);
        lv_obj_set_style_border_color(c->menu_rows[r],
                                      lv_color_hex(sel ? LP_BORDER_PINK : LP_BORDER_DIM), 0);

        char line[80];
        bool is_now = ((it->action == 21 || it->action == 12) && it->param == cur_playing);
        snprintf(line, sizeof(line), "%s%s", is_now ? "> " : "", it->text);
        lv_label_set_text(c->menu_row_lbls[r], line);

        uint32_t col = it->locked ? LP_TEXT_SEC : (sel ? LP_ACCENT_PINK : LP_TEXT_PRI);
        lv_obj_set_style_text_color(c->menu_row_lbls[r], lv_color_hex(col), 0);
    }
}

static void lp_close_menu(lilith_ctx_t *c)
{
    c->menu_page = LP_MENU_CLOSED;
    if (c->menu_card) lv_obj_set_hidden(c->menu_card, true);
}

static void lp_refresh_hud(lilith_ctx_t *c)
{
    if (!c->hud_pill || !c->hud_lbl) return;
    lv_obj_set_hidden(c->hud_pill, !c->save.hud_visible);
    if (!c->save.hud_visible) return;

    int cur = atomic_load(&c->cur_clip_idx);
    const char *act = (cur >= 0 && (uint32_t)cur < c->clip_count)
                          ? (c->clips[cur].entry.label[0] ? c->clips[cur].entry.label : c->clips[cur].entry.id)
                          : "待机";
    uint32_t fx10 = atomic_load(&c->fps_x10);
    int hh = 0, mm = 0;
    char buf[96];
    if (lp_get_local_hm(&hh, &mm)) {
        snprintf(buf, sizeof(buf), "%02d:%02d · 好感%ld · %s · %lu.%lufps",
                 hh, mm, (long)c->save.affection, act,
                 (unsigned long)(fx10 / 10U), (unsigned long)(fx10 % 10U));
    } else {
        snprintf(buf, sizeof(buf), "好感%ld · %s · %lu.%lufps",
                 (long)c->save.affection, act,
                 (unsigned long)(fx10 / 10U), (unsigned long)(fx10 % 10U));
    }
    lv_label_set_text(c->hud_lbl, buf);
}

static void lp_check_auto_schedule(lilith_ctx_t *c, bool force)
{
    if (!c->save.auto_schedule || c->special_mode != LP_MODE_NONE) return;
    uint64_t now = bsp_timer_get_us64();
    if (!force && (now - c->last_sched_us) < 15000000ULL) return;
    c->last_sched_us = now;

    int hh = 0, mm = 0;
    if (!lp_get_local_hm(&hh, &mm)) return;

    lp_posture_t target_p = LP_POSTURE_STAND;
    int stage = lp_schedule_stage(hh, mm, &target_p, NULL);

    if (!force && c->manual_override_stage >= 0) {
        if (stage == c->manual_override_stage) {
            return;
        }
        /* Entered a new schedule stage: automatically clear temporary override */
        c->manual_override_stage = -1;
    }
    if (force) {
        c->manual_override_stage = -1;
    }

    if (force || stage != c->last_sched_stage) {
        c->last_sched_stage = stage;
        if (c->dec_task == NULL) {
            /* Boot-time pre-decoder init: land straight on scheduled posture with zero flash */
            c->posture = target_p;
            int tidle = lp_resolve_idle_for_posture(c, target_p);
            atomic_store(&c->idle_clip_idx, tidle);
            snprintf(c->save.active_idle_id, sizeof(c->save.active_idle_id),
                     "%s", c->clips[tidle].entry.id);
        } else {
            lp_switch_posture(c, target_p, !force);
        }
    }
}

static void lp_handle_menu_confirm(lilith_ctx_t *c)
{
    if (c->menu_sel < 0 || c->menu_sel >= c->menu_count) return;
    lp_menu_item_t it = c->menu_items[c->menu_sel];

    if (it.locked) {
        lp_show_bubble(c, "好感度还不够哦，多互动或在档案开启全部解锁吧！");
        return;
    }

    if (c->menu_page == LP_MENU_ROOT) {
        lp_build_menu_page(c, (lp_menu_page_t)it.action);
        lp_render_menu(c);
        return;
    }

    if (it.action == 10) {
        c->closet_cat_sel = it.param;
        lp_build_menu_page(c, LP_MENU_CLOSET_ITEMS);
        lp_render_menu(c);
    } else if (it.action == 14) {
        if (it.param == 0) lp_build_menu_page(c, LP_MENU_CLOSET_OUTFITS);
        else lp_build_menu_page(c, LP_MENU_CLOSET_MAIN);
        lp_render_menu(c);
    } else if (it.action == 15) {
        /* Instant hot-swap native zero-clipping outfit pack without restart */
        if (lp_activate_outfit(c, it.param, true)) {
            c->save_dirty = true;
            lp_save_flush(c);
            lp_close_menu(c);
            lp_show_bubble(c, "换上新穿搭啦！");
            lp_refresh_hud(c);
        }
    } else if (it.action == 11) {
        if (it.param == 0) c->save.equipped_hat_id[0] = '\0';
        else if (it.param == 1) c->save.equipped_glasses_id[0] = '\0';
        c->save_dirty = true;
        lp_save_flush(c);
        lp_close_menu(c);
        lp_switch_posture(c, LP_POSTURE_STAND, true);
    } else if (it.action == 12) {
        int ci = it.param;
        if (ci >= 0 && (uint32_t)ci < c->clip_count) {
            uint8_t cat = c->clips[ci].entry.category;
            const char *cid = c->clips[ci].entry.id;
            lp_posture_t dst_p = c->posture;
            if (cat == LPK_CAT_CLOSET_HAT) {
                snprintf(c->save.equipped_hat_id, sizeof(c->save.equipped_hat_id), "%s", cid);
                c->save.equipped_glasses_id[0] = '\0';
                dst_p = LP_POSTURE_STAND;
            } else if (cat == LPK_CAT_CLOSET_GLASSES) {
                snprintf(c->save.equipped_glasses_id, sizeof(c->save.equipped_glasses_id), "%s", cid);
                c->save.equipped_hat_id[0] = '\0';
                dst_p = LP_POSTURE_STAND;
            } else if (cat == LPK_CAT_CLOSET_SOFA || cat == LPK_CAT_IDLE_SIT) {
                snprintf(c->save.equipped_sofa_id, sizeof(c->save.equipped_sofa_id), "%s", cid);
                dst_p = LP_POSTURE_SIT;
            } else if (cat == LPK_CAT_CLOSET_BEDDING || cat == LPK_CAT_IDLE_SLEEP) {
                snprintf(c->save.equipped_bedding_id, sizeof(c->save.equipped_bedding_id), "%s", cid);
                dst_p = LP_POSTURE_SLEEP;
            } else if (cat == LPK_CAT_IDLE_PAJAMA_STAND) {
                dst_p = LP_POSTURE_PAJAMA_STAND;
            } else {
                dst_p = LP_POSTURE_STAND;
            }
            lp_mark_manual_posture_override(c);
            c->posture = dst_p;
            atomic_store(&c->idle_clip_idx, ci);
            snprintf(c->save.active_idle_id, sizeof(c->save.active_idle_id), "%s", cid);
            c->save_dirty = true;
            lp_save_flush(c);
            lp_close_menu(c);
            lp_play_single(c, ci, 1, LP_MODE_NONE, NULL, true);
            lp_refresh_hud(c);
        }
    } else if (it.action == 20) {
        lp_close_menu(c);
        (void)lp_start_music_mode(c);
        lp_refresh_hud(c);
    } else if (it.action == 21) {
        int ci = it.param;
        if (ci >= 0 && (uint32_t)ci < c->clip_count) {
            uint8_t loop = (c->clips[ci].entry.category == LPK_CAT_MUSIC) ? 1U : 0U;
            lp_special_mode_t m = loop ? LP_MODE_MUSIC : LP_MODE_NONE;
            c->save.affection++;
            c->save.interact_count++;
            c->save_dirty = true;
            lp_close_menu(c);
            lp_play_single(c, ci, loop, m, NULL, true);
            lp_refresh_hud(c);
        }
    } else if (it.action == 30) {
        lp_close_menu(c);
        if (it.param == 0) (void)lp_start_opening_theater(c);
        else if (it.param == 1) (void)lp_start_birthday_theater(c);
        else if (it.param == 2) (void)lp_start_dessert_theater(c);
        else lp_trigger_posture_interact(c);
        lp_refresh_hud(c);
    } else if (it.action == 40) {
        lp_mark_manual_posture_override(c);
        c->save_dirty = true;
        lp_close_menu(c);
        lp_switch_posture(c, (lp_posture_t)it.param, true);
        lp_save_flush(c);
        lp_refresh_hud(c);
    } else if (it.action == 41) {
        int hh = 0, mm = 0;
        if (lp_get_local_hm(&hh, &mm)) {
            lp_posture_t target_p = LP_POSTURE_STAND;
            const char *sname = "日间便服";
            int stage = lp_schedule_stage(hh, mm, &target_p, &sname);
            c->manual_override_stage = -1;
            c->last_sched_stage = stage;
            c->special_mode = LP_MODE_NONE;
            lp_close_menu(c);
            lp_switch_posture(c, target_p, false);
            char msg[72];
            snprintf(msg, sizeof(msg), "已同步当前作息：%02d:%02d %s~", hh, mm, sname);
            lp_show_bubble(c, msg);
            lp_refresh_hud(c);
        } else {
            lp_show_bubble(c, "设备尚未校时，请先连接桌面工具箱或 Wi-Fi 校时。");
        }
    } else if (it.action == 50) {
        c->save.unlock_all = c->save.unlock_all ? 0U : 1U;
        c->save_dirty = true;
        lp_save_flush(c);
        int keep = c->menu_sel;
        lp_build_menu_page(c, LP_MENU_PROFILE);
        c->menu_sel = keep;
        lp_render_menu(c);
    } else if (it.action == 60) {
        if (it.param == 0) {
            c->save.auto_schedule = c->save.auto_schedule ? 0U : 1U;
            if (c->save.auto_schedule) {
                c->manual_override_stage = -1;
                c->last_sched_stage = -1;
                lp_check_auto_schedule(c, true);
            }
        } else if (it.param == 1) {
            c->save.neglect_enabled = c->save.neglect_enabled ? 0U : 1U;
        } else if (it.param == 2) {
            c->save.ambient_enabled = c->save.ambient_enabled ? 0U : 1U;
        } else if (it.param == 3) {
            c->save.hud_visible = c->save.hud_visible ? 0U : 1U;
            lp_refresh_hud(c);
        }
        c->save_dirty = true;
        lp_save_flush(c);
        lp_menu_page_t cur_p = c->menu_page;
        int keep = c->menu_sel;
        lp_build_menu_page(c, cur_p);
        c->menu_sel = keep;
        lp_render_menu(c);
    }
}

/* ---- LVGL 9.6 UI Builders ---- */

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
        "未检测到 60 FPS 硬件视频包 (.lpack)。\n\n"
        "请通过桌面工具箱或 WebUSB 在线管理台\n"
        "将资源包推送到以下任意位置：\n"
        "- 0:/apps/lilith_pet/lilith_base.lpack\n"
        "- 1:/apps/lilith_pet/lilith_base.lpack\n"
        "- 0:/apps/lilith_pet/outfits/*.lpack\n"
        "- 1:/apps/lilith_pet/outfits/*.lpack\n\n"
        "支持共享基础包 + 多套原生零穿帮穿搭秒切。");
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

    /* 2-Level bottom menu panel */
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
    lv_label_set_text(c->menu_title, "莉莉丝完整菜单");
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
    lv_label_set_text(c->menu_hint, "1/2 选择 · 3 进入 · 4 关闭");
    lv_obj_set_style_text_font(c->menu_hint, lp_font_body(11 * sc), 0);
    lv_obj_set_style_text_color(c->menu_hint, lv_color_hex(LP_TEXT_SEC), 0);
    lv_obj_align(c->menu_hint, LV_ALIGN_BOTTOM_MID, 0, -2 * sc);

    lp_refresh_hud(c);
}

/* ---- App Entry Point ---- */

int app_lilith_pet_main(void)
{
    lilith_ctx_t *c = (lilith_ctx_t *)calloc(1, sizeof(*c));
    if (!c) return -1;

    bsp_disp_get_safe_size(&c->scr_w, &c->scr_h);
    c->sc = (c->scr_w >= 640U) ? 2 : 1;
    c->last_interact_clip = -1;
    c->last_sched_stage = -1;
    c->manual_override_stage = -1;
    c->active_outfit_idx = -1;
    c->posture = LP_POSTURE_STAND;
    c->special_mode = LP_MODE_NONE;
    c->menu_page = LP_MENU_CLOSED;
    c->rng = (uint32_t)(bsp_timer_get_us64() ^ 0x5A17C3D1ULL);

    atomic_store(&c->stop_req, 0);
    atomic_store(&c->dec_pause_req, 0);
    atomic_store(&c->dec_paused, 0);
    atomic_store(&c->idle_clip_idx, 0);
    atomic_store(&c->cur_clip_idx, 0);
    atomic_store(&c->fps_x10, 0U);
    atomic_store(&c->dec_ready, 0);

    hal_input_t in;
    hal_input_init(&in);

    if (!lp_discover_all_packs(c)) {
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

    lp_save_load(c);

    /* Restore previously selected native outfit pack if still present */
    if (c->save.active_outfit_file[0]) {
        for (uint32_t i = 0; i < c->outfit_count; i++) {
            if (strcasecmp(c->outfits[i].filename, c->save.active_outfit_file) == 0) {
                (void)lp_activate_outfit(c, (int)i, false);
                break;
            }
        }
    }

    /* Restore last saved idle posture or stand default */
    int init_idle = -1;
    if (c->save.active_idle_id[0]) {
        init_idle = lp_find_clip_by_id(c, c->save.active_idle_id);
        if (init_idle >= 0) {
            uint8_t cat = c->clips[init_idle].entry.category;
            if (cat == LPK_CAT_IDLE_SIT || cat == LPK_CAT_CLOSET_SOFA) c->posture = LP_POSTURE_SIT;
            else if (cat == LPK_CAT_IDLE_PAJAMA_STAND) c->posture = LP_POSTURE_PAJAMA_STAND;
            else if (cat == LPK_CAT_IDLE_LIE) c->posture = LP_POSTURE_LIE;
            else if (cat == LPK_CAT_IDLE_SLEEP || cat == LPK_CAT_CLOSET_BEDDING) c->posture = LP_POSTURE_SLEEP;
            else c->posture = LP_POSTURE_STAND;
        }
    }
    if (init_idle < 0) {
        init_idle = lp_resolve_idle_for_posture(c, LP_POSTURE_STAND);
    }
    atomic_store(&c->idle_clip_idx, init_idle);

    /* Apply device-time schedule BEFORE starting decoder task so boot never flashes wrong posture */
    lp_check_auto_schedule(c, true);
    lp_build_pet_ui(c);
    lp_show_bubble(c, "欢迎回来！KEY1 互动 · KEY2 换姿态 · KEY3 完整菜单");

    uint64_t t_boot = bsp_timer_get_us64();
    c->last_key_us = t_boot;
    c->last_ambient_us = t_boot;
    c->ambient_interval_us = (35ULL + (lp_next_rng(c) % 16ULL)) * 1000000ULL;

    (void)xTaskCreate(lilith_dec_task_entry, "lilith_dec", 6144, c, 5, &c->dec_task);

    bool running = true;
    uint64_t last_hud_us = 0ULL;
    uint64_t last_save_us = t_boot;

    while (running && !hal_freertos_stop_requested()) {
        bool step_hit = false;
        bool back_idle = false;
        int step_clip = -1;
        const char *step_quote = NULL;
        taskENTER_CRITICAL();
        if (c->ui_step_notify) {
            c->ui_step_notify = 0;
            step_hit = true;
            step_clip = c->ui_step_clip;
            step_quote = c->ui_step_quote;
        }
        if (c->ui_returned_idle) {
            c->ui_returned_idle = 0;
            back_idle = true;
        }
        taskEXIT_CRITICAL();

        if (step_hit && step_clip >= 0 && (uint32_t)step_clip < c->clip_count) {
            const char *q = step_quote ? step_quote : lp_pick_quote(c, c->clips[step_clip].entry.id);
            lp_show_bubble(c, q);
            lp_refresh_hud(c);
        }
        if (back_idle && c->special_mode == LP_MODE_THEATER) {
            c->special_mode = LP_MODE_NONE;
            lp_show_bubble(c, "开场剧场播完啦，今后也请多多指教！");
            lp_refresh_hud(c);
        }

        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;
            uint64_t now_k = bsp_timer_get_us64();
            c->last_key_us = now_k;
            c->last_ambient_us = now_k;

            if (c->menu_page == LP_MENU_CLOSED) {
                if (c->special_mode == LP_MODE_NEGLECT) {
                    lp_catch_neglect(c);
                    lp_refresh_hud(c);
                    continue;
                }
                if (c->special_mode == LP_MODE_THEATER) {
                    if (ev.key == HAL_KEY_3 || ev.key == HAL_KEY_1 || ev.key == HAL_KEY_2) {
                        if (!lp_queue_skip_next(c)) {
                            c->special_mode = LP_MODE_NONE;
                            lp_switch_posture(c, c->posture, true);
                        }
                    } else if (ev.key == HAL_KEY_4) {
                        c->special_mode = LP_MODE_NONE;
                        lp_switch_posture(c, c->posture, true);
                    }
                    lp_refresh_hud(c);
                    continue;
                }

                if (ev.key == HAL_KEY_1) {
                    if (c->special_mode == LP_MODE_BIRTHDAY_WISH) {
                        lp_trigger_birthday_blowout(c);
                    } else if (c->special_mode == LP_MODE_MUSIC || c->special_mode == LP_MODE_DESSERT) {
                        c->special_mode = LP_MODE_NONE;
                        lp_switch_posture(c, c->posture, true);
                    } else {
                        lp_trigger_posture_interact(c);
                    }
                    lp_refresh_hud(c);
                } else if (ev.key == HAL_KEY_2) {
                    lp_mark_manual_posture_override(c);
                    c->special_mode = LP_MODE_NONE;
                    lp_posture_t nxt = (lp_posture_t)(((int)c->posture + 1) % LP_POSTURE_COUNT);
                    lp_switch_posture(c, nxt, true);
                    lp_refresh_hud(c);
                } else if (ev.key == HAL_KEY_3) {
                    lv_obj_set_hidden(c->bubble_card, true);
                    lv_obj_set_hidden(c->menu_card, false);
                    lp_build_menu_page(c, LP_MENU_ROOT);
                    lp_render_menu(c);
                } else if (ev.key == HAL_KEY_4) {
                    running = false;
                    break;
                }
            } else {
                if (ev.key == HAL_KEY_1) {
                    c->menu_sel--;
                    lp_render_menu(c);
                } else if (ev.key == HAL_KEY_2) {
                    c->menu_sel++;
                    lp_render_menu(c);
                } else if (ev.key == HAL_KEY_3) {
                    lp_handle_menu_confirm(c);
                } else if (ev.key == HAL_KEY_4) {
                    if (c->menu_page == LP_MENU_ROOT) {
                        lp_close_menu(c);
                    } else if (c->menu_page == LP_MENU_CLOSET_ITEMS ||
                               c->menu_page == LP_MENU_CLOSET_OUTFITS ||
                               c->menu_page == LP_MENU_CLOSET_MAIN) {
                        lp_build_menu_page(c, LP_MENU_CLOSET_CATS);
                        lp_render_menu(c);
                    } else {
                        lp_build_menu_page(c, LP_MENU_ROOT);
                        lp_render_menu(c);
                    }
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

            if (c->save.neglect_enabled &&
                c->menu_page == LP_MENU_CLOSED &&
                c->special_mode == LP_MODE_NONE &&
                c->posture == LP_POSTURE_STAND &&
                (now - c->last_key_us) >= LP_NEGLECT_IDLE_US) {
                lp_trigger_neglect_peekaboo(c);
            } else if (c->save.ambient_enabled &&
                       c->menu_page == LP_MENU_CLOSED &&
                       c->special_mode == LP_MODE_NONE &&
                       (now - c->last_ambient_us) >= c->ambient_interval_us) {
                c->last_ambient_us = now;
                c->ambient_interval_us = (35ULL + (lp_next_rng(c) % 16ULL)) * 1000000ULL;
                lp_trigger_ambient_drift(c);
            }

            if (c->save_dirty && (now - last_save_us) >= 10000000ULL) {
                last_save_us = now;
                lp_save_flush(c);
            }
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    /* Clean teardown: stop decoder thread first, persist save, release LVGL & heap */
    atomic_store(&c->stop_req, 1);
    atomic_store(&c->dec_pause_req, 0);
    for (int i = 0; i < 80 && c->dec_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bsp_disp_video_enable(false);
    if (c->save_dirty) {
        lp_save_flush(c);
    }
    hal_input_destroy(&in);
    if (c->root) {
        lv_obj_clean(c->root);
        lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
    }
    free(c);
    return 0;
}
