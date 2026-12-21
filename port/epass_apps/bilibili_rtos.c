/*
 * ArkEPass FreeRTOS Next — "bilibili" (Mobile-Style On-Device mbedTLS Client)
 *
 * Pure on-device HTTPS (mbedTLS 2.28 LTS TLS 1.2 + LwIP) Bilibili client:
 *   - Mobile Bilibili 2x2 Cover Waterfall Feed: live CDN cover thumbnails
 *     (@164w_102h_1c.jpg via fast HTTP + stbi_load_from_memory RGB565),
 *     play-count & duration corner badges, 2-line title & UP name
 *   - 8 Channel Tabs: 推荐 / 热门 / 排行 / 动态 / 历史 / 稍后 / 收藏 / 我的
 *   - Account Center: Nickname, UID, Level, Coins, VIP, Cache drive info,
 *     default quality & danmaku toggles, Logout & Re-login QR flow
 *   - Video Detail Page: 16:9 full-width cover banner, full stats/desc,
 *     quality selector (360P / 480P / 720P with auto-downgrade), Like /
 *     Coin / Watch-Later interactions (CSRF authenticated)
 *   - Dynamic Cache Limit (TF card preferred up to 64 MiB, Flash up to 40 MiB)
 *     + true instant cancel on KEY4
 *   - Full Landscape 90° Hardware Player: real-time progress bar & MM:SS HUD,
 *     ±10s seek (KEY1/KEY2), pause toolbar (Continue / Rotate / Danmaku /
 *     Like / Coin / Back), and live rolling colored XML danmaku overlay!
 */

#include <ctype.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_lradc.h"
#include "bsp_timer.h"
#include "ff.h"
#include "hal_input.h"
#include "net_service.h"
#include "ui/font_registry.h"
#include "ui_host.h"
#include "usb_service.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"

#include "bili_proto.h"
#include "applications/video_player/src/player/mediaplayer.h"

extern bool hal_freertos_stop_requested(void);
extern int  vp_mp_init(mediaplayer_t *mp, hal_display_t *hal_display, int screen_width, int screen_height);
extern void vp_mp_destroy(mediaplayer_t *mp);
extern int  vp_mp_play_video(mediaplayer_t *mp, const char *file);
extern void vp_mp_stop(mediaplayer_t *mp);
extern void vp_mp_set_paused(mediaplayer_t *mp, bool paused);
extern bool vp_mp_get_paused(mediaplayer_t *mp);
extern int  vp_mp_seek_ms(mediaplayer_t *mp, uint32_t target_ms);
extern int  vp_mp_set_rotation(mediaplayer_t *mp, int angle_deg);
extern int  vp_mp_get_rotation(mediaplayer_t *mp);
extern uint32_t vp_mp_get_position_ms(mediaplayer_t *mp);
extern uint32_t vp_mp_get_duration_ms(mediaplayer_t *mp);
extern char *stbi_zlib_decode_malloc_guesssize_headerflag(
    const char *buffer, int len, int initial_size, int *outlen, int parse_header);
extern unsigned char *stbi_load_from_memory(
    const unsigned char *buffer, int len, int *x, int *y, int *channels_in_file, int desired_channels);
extern void stbi_image_free(void *retval_from_stbi_load);

/* Hardware entropy source for mbedTLS CTR-DRBG on bare-metal ARM926 */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    uint32_t s = (uint32_t)bsp_timer_get_us64() ^ ((uint32_t)bsp_lradc_read_raw() << 16) ^ 0xA5C35A3CU;
    for (size_t i = 0; i < len; i++) {
        uint64_t t = bsp_timer_get_us64();
        s ^= (uint32_t)(t & 0xFFFFFFFFULL);
        s = s * 1664525UL + 1013904223UL;
        s ^= (s >> 13) ^ (uint32_t)bsp_lradc_read_raw();
        output[i] = (unsigned char)((s >> 16) & 0xFFU);
    }
    *olen = len;
    return 0;
}

#define BILI_COOKIE_PATH       "1:/bili_cookie.txt"
#define BILI_CACHE_SD_FF       "0:/.bili_cache.mp4"
#define BILI_CACHE_SD_VFS      "/sd/.bili_cache.mp4"
#define BILI_CACHE_FLASH_FF    "1:/.bili_cache.mp4"
#define BILI_CACHE_FLASH_VFS   "/mnt/epass-data/.bili_cache.mp4"

#define BILI_FEED_VISIBLE      4
#define BILI_THUMB_W           164
#define BILI_THUMB_H           102
#define BILI_BANNER_W          336
#define BILI_BANNER_H          136

#define BILI_TAB_COUNT         8
#define BILI_DETAIL_ACT_COUNT  5
#define BILI_ACC_ACT_COUNT     4
#define BILI_PLAY_BTN_COUNT    6
#define BILI_DM_POOL_SIZE      8
#define BILI_DM_LANE_COUNT     6

#define BL_BG_MAIN    0x0B1018U
#define BL_BG_HDR     0x111A2BU
#define BL_BG_CARD    0x141E2DU
#define BL_BG_SEL     0x18344DU
#define BL_BORDER     0x2A3B52U
#define BL_PINK       0xFB7299U
#define BL_CYAN       0x38BDF8U
#define BL_AMBER      0xFFB74DU
#define BL_GREEN      0x4ADE80U
#define BL_TEXT_PRI   0xF1F5F9U
#define BL_TEXT_SEC   0x94A3B8U
#define BL_TEXT_MUTED 0x64748BU

typedef enum {
    BILI_SCR_QR = 0,
    BILI_SCR_FEED,
    BILI_SCR_ACCOUNT,
    BILI_SCR_DETAIL,
    BILI_SCR_DOWNLOAD,
    BILI_SCR_PLAY,
} bili_scr_t;

typedef enum {
    BILI_TAB_RCMD = 0,
    BILI_TAB_POPULAR,
    BILI_TAB_RANK,
    BILI_TAB_DYNAMIC,
    BILI_TAB_HISTORY,
    BILI_TAB_TOVIEW,
    BILI_TAB_FAV,
    BILI_TAB_ACCOUNT,
} bili_tab_t;

typedef enum {
    BILI_JOB_NONE = 0,
    BILI_JOB_QR_GEN,
    BILI_JOB_QR_POLL,
    BILI_JOB_FETCH_NAV,
    BILI_JOB_FETCH_TAB,
    BILI_JOB_FETCH_THUMBS,
    BILI_JOB_FETCH_DETAIL,
    BILI_JOB_ACTION_LIKE,
    BILI_JOB_ACTION_COIN,
    BILI_JOB_ACTION_TOVIEW,
    BILI_JOB_DL_VIDEO,
} bili_job_t;

typedef struct {
    bool      active;
    int       lane;
    float     x;
    float     speed;
    int       est_w;
    lv_obj_t *lbl;
} bili_dm_slot_t;

static const char *const k_tab_names[BILI_TAB_COUNT] = {
    "推荐", "热门", "排行", "动态",
    "历史", "稍后", "收藏", "我的"
};

static const int k_qn_values[3] = { 16, 32, 64 };
static const char *const k_qn_names[3] = { "360P", "480P", "720P" };

typedef struct {
    atomic_int   stop_req;
    atomic_int   dl_cancel;
    atomic_int   job;
    atomic_int   job_busy;
    atomic_int   ui_dirty;
    atomic_int   dl_pct;
    atomic_uint  dl_kb;
    atomic_uint  dl_total_kb;
    atomic_int   dl_ready;

    TaskHandle_t net_task;

    bili_scr_t   scr;
    int          cur_tab;
    int          tab_cursor;
    bool         feed_focus_tabs;
    int          page_num;
    int          grid_page_start; /* first index of visible 4-card page (0, 4, 8, ...) */

    /* Auth & Account */
    bool            logged_in;
    char            cookie_hdr[512];
    char            buvid3[96];
    bili_nav_info_t nav;
    uint64_t        fav_media_id;

    char            qr_url[256];
    char            qr_key[96];
    char            status_msg[192];
    char            action_toast[128];

    /* Preferences */
    int             qn_idx;
    int             actual_qn_idx;
    bool            dm_enabled;

    /* Cache target info */
    bool            cache_use_sd;
    uint32_t        cache_free_mb;
    uint32_t        cache_max_bytes;
    char            cache_ff_path[48];
    char            cache_vfs_path[64];

    /* Feed items */
    bili_video_item_t items[BILI_MAX_ITEMS];
    int               item_count;
    int               sel_idx; /* 0..item_count-1 = video card, item_count = refresh/next page bar */

    /* Cover thumbnail RGB565 buffers (4 visible 2x2 cards + 1 detail banner) */
    uint16_t       *thumb_bufs[BILI_FEED_VISIBLE];
    lv_image_dsc_t  thumb_dsc[BILI_FEED_VISIBLE];
    char            thumb_bvid[BILI_FEED_VISIBLE][24];
    atomic_int      thumb_ready[BILI_FEED_VISIBLE];

    uint16_t       *banner_buf;
    lv_image_dsc_t  banner_dsc;
    char            banner_bvid[24];
    atomic_int      banner_ready;

    /* Video detail */
    bili_video_detail_t detail;
    bool                detail_loaded;
    int                 detail_sel;
    int                 acc_sel;

    /* Danmaku store & live overlay */
    bili_dm_item_t  dms[BILI_MAX_DM];
    int             dm_count;
    int             dm_next_idx;
    uint32_t        dm_last_pos_ms;
    bili_dm_slot_t  dm_slots[BILI_DM_POOL_SIZE];
    int             dm_lane_right[BILI_DM_LANE_COUNT];

    /* Player state */
    mediaplayer_t   mp;
    bool            mp_active;
    bool            play_landscape;
    bool            play_toolbar;
    int             play_btn_sel;
    uint64_t        hud_hide_at_us;
    uint64_t        toast_hide_at_us;

    /* LVGL widgets */
    lv_obj_t    *root;
    lv_obj_t    *hdr_bar;
    lv_obj_t    *hdr_badge;
    lv_obj_t    *footer_lbl;

    /* 8-channel tab strip */
    lv_obj_t    *tab_bar;
    lv_obj_t    *tab_btns[BILI_TAB_COUNT];
    lv_obj_t    *tab_lbls[BILI_TAB_COUNT];

    /* QR screen */
    lv_obj_t    *qr_cont;
    lv_obj_t    *qr_box;
    lv_obj_t    *qr_widget;
    lv_obj_t    *qr_status_lbl;

    /* Mobile 2x2 Cover Waterfall Feed */
    lv_obj_t    *feed_cont;
    lv_obj_t    *feed_status_lbl;
    lv_obj_t    *feed_cards[BILI_FEED_VISIBLE];
    lv_obj_t    *feed_imgs[BILI_FEED_VISIBLE];
    lv_obj_t    *feed_views[BILI_FEED_VISIBLE];
    lv_obj_t    *feed_durs[BILI_FEED_VISIBLE];
    lv_obj_t    *feed_titles[BILI_FEED_VISIBLE];
    lv_obj_t    *feed_authors[BILI_FEED_VISIBLE];
    lv_obj_t    *feed_more_btn;
    lv_obj_t    *feed_more_lbl;

    /* Account center screen */
    lv_obj_t    *acc_cont;
    lv_obj_t    *acc_profile_lbl;
    lv_obj_t    *acc_storage_lbl;
    lv_obj_t    *acc_rows[BILI_ACC_ACT_COUNT];
    lv_obj_t    *acc_row_lbls[BILI_ACC_ACT_COUNT];

    /* Detail screen with 16:9 cover banner */
    lv_obj_t    *det_cont;
    lv_obj_t    *det_banner_img;
    lv_obj_t    *det_banner_dur;
    lv_obj_t    *det_title_lbl;
    lv_obj_t    *det_meta_lbl;
    lv_obj_t    *det_desc_lbl;
    lv_obj_t    *det_toast_lbl;
    lv_obj_t    *det_btns[BILI_DETAIL_ACT_COUNT];
    lv_obj_t    *det_btn_lbls[BILI_DETAIL_ACT_COUNT];

    /* Download screen */
    lv_obj_t    *dl_cont;
    lv_obj_t    *dl_title_lbl;
    lv_obj_t    *dl_bar;
    lv_obj_t    *dl_info_lbl;

    /* Play HUD */
    lv_obj_t    *play_top_bar;
    lv_obj_t    *play_top_lbl;
    lv_obj_t    *play_btm_bar;
    lv_obj_t    *play_prog_bar;
    lv_obj_t    *play_time_lbl;
    lv_obj_t    *play_hint_lbl;
    lv_obj_t    *play_toast_lbl;
    lv_obj_t    *play_btns[BILI_PLAY_BTN_COUNT];
    lv_obj_t    *play_btn_lbls[BILI_PLAY_BTN_COUNT];
} bili_ctx_t;

static int bili_scale(void)
{
    uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw, &sh);
    return (sw >= 640U && sh >= 1000U) ? 2 : 1;
}

static const lv_font_t *bl_font_title(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * bili_scale());
    return f ? f : lv_font_get_default();
}

static const lv_font_t *bl_font_body(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * bili_scale());
    return f ? f : lv_font_get_default();
}

/* ---------- Persistent Cookie & Dynamic Storage Detection ---------- */

static bool bili_load_cookie(bili_ctx_t *b)
{
    FIL f;
    if (f_open(&f, BILI_COOKIE_PATH, FA_READ) != FR_OK) {
        return false;
    }
    UINT br = 0;
    memset(b->cookie_hdr, 0, sizeof(b->cookie_hdr));
    (void)f_read(&f, b->cookie_hdr, sizeof(b->cookie_hdr) - 1U, &br);
    f_close(&f);
    while (br > 0U && (b->cookie_hdr[br - 1U] == '\r' || b->cookie_hdr[br - 1U] == '\n')) {
        b->cookie_hdr[--br] = '\0';
    }
    return strstr(b->cookie_hdr, "SESSDATA=") != NULL;
}

static void bili_save_cookie(const char *cookie)
{
    FIL f;
    if (f_open(&f, BILI_COOKIE_PATH, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        return;
    }
    UINT bw = 0;
    (void)f_write(&f, cookie, (UINT)strlen(cookie), &bw);
    f_close(&f);
}

static void bili_clear_cookie(bili_ctx_t *b)
{
    (void)f_unlink(BILI_COOKIE_PATH);
    b->cookie_hdr[0] = '\0';
    b->logged_in = false;
    memset(&b->nav, 0, sizeof(b->nav));
    b->fav_media_id = 0ULL;
}

static uint64_t bili_volume_free_bytes(const char *drive)
{
    FATFS *fs = NULL;
    DWORD fre_clust = 0;
    if (f_getfree(drive, &fre_clust, &fs) != FR_OK || !fs) {
        return 0ULL;
    }
    /* SPI-NAND FatFs (1:) uses 2048-byte sectors; SD card (0:) uses 512-byte sectors. */
    uint64_t sect_sz = (drive && drive[0] == '1') ? 2048ULL : 512ULL;
    return (uint64_t)fre_clust * (uint64_t)fs->csize * sect_sz;
}

static void bili_refresh_cache_storage(bili_ctx_t *b)
{
    (void)f_unlink(BILI_CACHE_SD_FF);
    (void)f_unlink(BILI_CACHE_FLASH_FF);

    uint64_t sd_free = bili_volume_free_bytes("0:");
    if (sd_free >= 16ULL * 1024ULL * 1024ULL) {
        b->cache_use_sd = true;
        b->cache_free_mb = (uint32_t)(sd_free / (1024ULL * 1024ULL));
        uint64_t lim = sd_free - (10ULL * 1024ULL * 1024ULL);
        if (lim > 96ULL * 1024ULL * 1024ULL) lim = 96ULL * 1024ULL * 1024ULL;
        b->cache_max_bytes = (uint32_t)lim;
        snprintf(b->cache_ff_path, sizeof(b->cache_ff_path), "%s", BILI_CACHE_SD_FF);
        snprintf(b->cache_vfs_path, sizeof(b->cache_vfs_path), "%s", BILI_CACHE_SD_VFS);
        return;
    }

    uint64_t fl_free = bili_volume_free_bytes("1:");
    b->cache_use_sd = false;
    b->cache_free_mb = (uint32_t)(fl_free / (1024ULL * 1024ULL));
    uint64_t lim = (fl_free > 10ULL * 1024ULL * 1024ULL) ? (fl_free - 10ULL * 1024ULL * 1024ULL)
                                                        : (8ULL * 1024ULL * 1024ULL);
    if (lim > 56ULL * 1024ULL * 1024ULL) lim = 56ULL * 1024ULL * 1024ULL;
    if (lim < 6ULL * 1024ULL * 1024ULL)  lim = 6ULL * 1024ULL * 1024ULL;
    b->cache_max_bytes = (uint32_t)lim;
    snprintf(b->cache_ff_path, sizeof(b->cache_ff_path), "%s", BILI_CACHE_FLASH_FF);
    snprintf(b->cache_vfs_path, sizeof(b->cache_vfs_path), "%s", BILI_CACHE_FLASH_VFS);
}

/* ---------- On-Device mbedTLS + LwIP Dual-Path HTTP/HTTPS Client ---------- */

static int bili_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    bili_ctx_t *b = (bili_ctx_t *)ctx;
    if (b && (atomic_load(&b->stop_req) || atomic_load(&b->dl_cancel))) {
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    }
    int r = net_tcp_send(buf, len, 6000U);
    if (r < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return r;
}

static int bili_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    bili_ctx_t *b = (bili_ctx_t *)ctx;
    if (b && (atomic_load(&b->stop_req) || atomic_load(&b->dl_cancel))) {
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    }
    int r = net_tcp_recv(buf, len, 8000U);
    if (r == -2) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (r < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return r;
}

static int bili_tcp_dial(const char *host, uint16_t port)
{
    if (net_tunnel_acquire(2500U) == 0) {
        char req[256];
        int n = snprintf(req, sizeof(req),
                         "CONNECT %s:%u HTTP/1.1\r\nHost: %s:%u\r\n\r\n",
                         host, (unsigned)port, host, (unsigned)port);
        if (net_tcp_send((const uint8_t *)req, (size_t)n, 3000U) == n) {
            char resp[128];
            size_t rlen = 0;
            bool ok = false;
            while (rlen + 1U < sizeof(resp)) {
                int r = net_tcp_recv((uint8_t *)resp + rlen, 1U, 5000U);
                if (r <= 0) break;
                rlen++;
                resp[rlen] = '\0';
                if (rlen >= 4U && strcmp(resp + rlen - 4U, "\r\n\r\n") == 0) {
                    ok = (strstr(resp, " 200 ") != NULL);
                    break;
                }
            }
            if (ok) return 0;
        }
        net_tcp_close();
    }
    return net_tcp_connect(host, port, 5000U);
}

typedef struct {
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context  entropy;
    bool                     use_tls;
} bili_conn_t;

static int bili_conn_open(bili_conn_t *c, bili_ctx_t *app, const char *host, uint16_t port, bool use_tls)
{
    memset(c, 0, sizeof(*c));
    c->use_tls = use_tls;

    if (bili_tcp_dial(host, port) != 0) return -1;
    if (!use_tls) return 0;

    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_ctr_drbg_init(&c->drbg);
    mbedtls_entropy_init(&c->entropy);

    const char *pers = "arkepass_bili";
    if (mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0) {
        goto fail;
    }
    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        goto fail;
    }
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
    if (mbedtls_ssl_setup(&c->ssl, &c->conf) != 0) goto fail;
    if (mbedtls_ssl_set_hostname(&c->ssl, host) != 0) goto fail;
    mbedtls_ssl_set_bio(&c->ssl, app, bili_bio_send, bili_bio_recv, NULL);

    int ret;
    while ((ret = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            printf("[bili] mbedtls handshake(%s) failed: -0x%04X\n", host, (unsigned)(-ret));
            goto fail;
        }
        if (app && (atomic_load(&app->stop_req) || atomic_load(&app->dl_cancel))) goto fail;
    }
    return 0;

fail:
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_ctr_drbg_free(&c->drbg);
    mbedtls_entropy_free(&c->entropy);
    net_tcp_close();
    return -2;
}

static int bili_conn_write(bili_conn_t *c, const uint8_t *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int r = c->use_tls
            ? mbedtls_ssl_write(&c->ssl, buf + sent, len - sent)
            : net_tcp_send(buf + sent, len - sent, 6000U);
        if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) continue;
        if (r <= 0) return -1;
        sent += (size_t)r;
    }
    return (int)sent;
}

static int bili_conn_read(bili_conn_t *c, uint8_t *buf, size_t cap)
{
    for (;;) {
        int r = c->use_tls
            ? mbedtls_ssl_read(&c->ssl, buf, cap)
            : net_tcp_recv(buf, cap, 6000U);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        return r;
    }
}

static void bili_conn_close(bili_conn_t *c)
{
    if (c->use_tls) {
        (void)mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
    }
    net_tcp_close();
}

static void bili_build_cookie_line(const bili_ctx_t *b, char *out, size_t cap)
{
    out[0] = '\0';
    if (b->cookie_hdr[0] && b->buvid3[0]) {
        snprintf(out, cap, "Cookie: %s; buvid3=%s\r\n", b->cookie_hdr, b->buvid3);
    } else if (b->cookie_hdr[0]) {
        snprintf(out, cap, "Cookie: %s\r\n", b->cookie_hdr);
    } else if (b->buvid3[0]) {
        snprintf(out, cap, "Cookie: buvid3=%s\r\n", b->buvid3);
    }
}

static int bili_http_request_ex(bili_ctx_t *b, const char *method,
                                const char *host, uint16_t port, bool use_tls,
                                const char *path, const char *post_form,
                                bool send_cookie,
                                char *out_hdrs, size_t hdr_cap,
                                uint8_t *out_body, size_t body_cap)
{
    bili_conn_t conn;
    if (bili_conn_open(&conn, b, host, port, use_tls) != 0) {
        return -1;
    }

    char cookie_line[640];
    cookie_line[0] = '\0';
    if (send_cookie) {
        bili_build_cookie_line(b, cookie_line, sizeof(cookie_line));
    }

    char req[1600];
    int rlen = 0;
    if (post_form && post_form[0]) {
        size_t plen = strlen(post_form);
        rlen = snprintf(req, sizeof(req),
            "%s %s HTTP/1.1\r\n"
            "Host: %s\r\n"
            "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n"
            "Referer: https://www.bilibili.com/\r\n"
            "Origin: https://www.bilibili.com\r\n"
            "Content-Type: application/x-www-form-urlencoded\r\n"
            "Content-Length: %lu\r\n"
            "Accept: application/json\r\n"
            "Accept-Encoding: identity\r\n"
            "%s"
            "Connection: close\r\n\r\n"
            "%s",
            method, path, host, (unsigned long)plen, cookie_line, post_form);
    } else {
        rlen = snprintf(req, sizeof(req),
            "%s %s HTTP/1.1\r\n"
            "Host: %s\r\n"
            "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n"
            "Referer: https://www.bilibili.com/\r\n"
            "Accept: */*\r\n"
            "Accept-Encoding: identity\r\n"
            "%s"
            "Connection: close\r\n\r\n",
            method, path, host, cookie_line);
    }

    if (rlen <= 0 || rlen >= (int)sizeof(req) ||
        bili_conn_write(&conn, (const uint8_t *)req, (size_t)rlen) < 0) {
        bili_conn_close(&conn);
        return -2;
    }

    size_t raw_cap = body_cap + 2048U;
    uint8_t *raw = (uint8_t *)malloc(raw_cap);
    if (!raw) {
        bili_conn_close(&conn);
        return -3;
    }

    size_t total = 0;
    while (total + 1U < raw_cap && !atomic_load(&b->stop_req) && !atomic_load(&b->dl_cancel)) {
        int r = bili_conn_read(&conn, raw + total, raw_cap - 1U - total);
        if (r <= 0) break;
        total += (size_t)r;
    }
    raw[total] = '\0';
    bili_conn_close(&conn);

    size_t hlen = 0;
    bool found_sep = false;
    for (size_t i = 0; i + 3U < total; i++) {
        if (raw[i] == '\r' && raw[i + 1U] == '\n' &&
            raw[i + 2U] == '\r' && raw[i + 3U] == '\n') {
            hlen = i;
            found_sep = true;
            break;
        }
    }
    if (!found_sep) {
        free(raw);
        return -4;
    }

    raw[hlen] = '\0';
    if (out_hdrs && hdr_cap > 0U) {
        size_t cp = (hlen < hdr_cap - 1U) ? hlen : (hdr_cap - 1U);
        memcpy(out_hdrs, raw, cp);
        out_hdrs[cp] = '\0';
    }

    bool chunked = false;
    for (char *p = (char *)raw; *p; p++) {
        if ((p == (char *)raw || p[-1] == '\n') &&
            strncasecmp(p, "transfer-encoding:", 18) == 0 &&
            strstr(p, "chunked") != NULL) {
            chunked = true;
            break;
        }
    }

    const uint8_t *body_src = raw + hlen + 4U;
    size_t body_raw_len = total - (hlen + 4U);
    size_t out_len = 0;

    if (!chunked) {
        out_len = (body_raw_len < body_cap - 1U) ? body_raw_len : (body_cap - 1U);
        memcpy(out_body, body_src, out_len);
    } else {
        size_t pos = 0;
        while (pos < body_raw_len && out_len + 1U < body_cap) {
            const uint8_t *cr = NULL;
            for (size_t k = pos; k + 1U < body_raw_len; k++) {
                if (body_src[k] == '\r' && body_src[k + 1U] == '\n') {
                    cr = body_src + k;
                    break;
                }
            }
            if (!cr) break;
            char hexbuf[24];
            size_t hl = (size_t)(cr - (body_src + pos));
            if (hl >= sizeof(hexbuf)) hl = sizeof(hexbuf) - 1U;
            memcpy(hexbuf, body_src + pos, hl);
            hexbuf[hl] = '\0';
            unsigned long csz = strtoul(hexbuf, NULL, 16);
            pos = (size_t)((cr + 2) - body_src);
            if (csz == 0UL) break;
            if (pos + csz > body_raw_len) csz = (unsigned long)(body_raw_len - pos);
            size_t cp = (out_len + csz < body_cap - 1U) ? (size_t)csz : (body_cap - 1U - out_len);
            memcpy(out_body + out_len, body_src + pos, cp);
            out_len += cp;
            pos += (size_t)csz + 2U;
        }
    }
    out_body[out_len] = '\0';
    free(raw);
    return (int)out_len;
}

static int bili_https_request(bili_ctx_t *b, const char *method,
                              const char *host, const char *path,
                              const char *post_form,
                              char *out_hdrs, size_t hdr_cap,
                              uint8_t *out_body, size_t body_cap)
{
    return bili_http_request_ex(b, method, host, 443U, true, path, post_form, true,
                                out_hdrs, hdr_cap, out_body, body_cap);
}

static int bili_https_get_json(bili_ctx_t *b, const char *host, const char *path,
                               char *out_hdrs, size_t hdr_cap,
                               char *out_body, size_t body_cap)
{
    return bili_https_request(b, "GET", host, path, NULL,
                              out_hdrs, hdr_cap, (uint8_t *)out_body, body_cap);
}

/* ---------- Fast Cover Thumbnail Downloader & RGB565 Decoder ---------- */

static void bili_fill_placeholder(uint16_t *dst, int w, int h)
{
    if (!dst) return;
    /* Sleek dark slate gradient placeholder (RGB565) */
    for (int y = 0; y < h; y++) {
        uint16_t r = (uint16_t)(20 + (y * 12) / h);
        uint16_t g = (uint16_t)(30 + (y * 16) / h);
        uint16_t b = (uint16_t)(46 + (y * 20) / h);
        uint16_t px = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        uint16_t *row = dst + y * w;
        for (int x = 0; x < w; x++) row[x] = px;
    }
}

static void bili_scale_rgb565(const uint16_t *src, int sw, int sh,
                              uint16_t *dst, int dw, int dh)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    for (int y = 0; y < dh; y++) {
        int sy = (y * sh) / dh;
        const uint16_t *srow = src + sy * sw;
        uint16_t *drow = dst + y * dw;
        for (int x = 0; x < dw; x++) {
            drow[x] = srow[(x * sw) / dw];
        }
    }
}

/* Downloads resized Bilibili CDN cover JPEG (@<w>w_<h>h_1c.jpg) via fast HTTP and decodes to RGB565 */
static bool bili_fetch_cover_rgb565(bili_ctx_t *b, const char *pic_url,
                                    uint16_t *dst_rgb565, int dw, int dh)
{
    if (!pic_url || !pic_url[0] || !dst_rgb565) return false;
    bili_url_t u;
    if (!bili_parse_url(pic_url, &u)) return false;

    char resized_path[560];
    if (strchr(u.path, '@') != NULL || strchr(u.path, '?') != NULL) {
        snprintf(resized_path, sizeof(resized_path), "%s", u.path);
    } else {
        snprintf(resized_path, sizeof(resized_path), "%s@%dw_%dh_1c.jpg", u.path, dw, dh);
    }

    const size_t jpg_cap = (bili_scale() > 1) ? (128U * 1024U) : (36U * 1024U);
    uint8_t *jbuf = (uint8_t *)malloc(jpg_cap);
    if (!jbuf) return false;

    /* Plain HTTP port 80 on Bilibili image CDN (i0/i1/i2.hdslb.com) avoids 4x TLS handshakes! */
    int jlen = bili_http_request_ex(b, "GET", u.host, 80U, false, resized_path, NULL, false,
                                    NULL, 0, jbuf, jpg_cap);
    if (jlen < 100 || jbuf[0] != 0xFF || jbuf[1] != 0xD8) {
        /* Fallback to HTTPS if HTTP blocked or redirected */
        jlen = bili_http_request_ex(b, "GET", u.host, 443U, true, resized_path, NULL, false,
                                    NULL, 0, jbuf, jpg_cap);
    }

    bool ok = false;
    if (jlen >= 100 && !atomic_load(&b->stop_req)) {
        int iw = 0, ih = 0, ch = 0;
        unsigned char *rgb = stbi_load_from_memory(jbuf, jlen, &iw, &ih, &ch, 3);
        if (rgb && iw > 0 && ih > 0) {
            for (int y = 0; y < dh; y++) {
                int sy = (y * ih) / dh;
                const unsigned char *srow = rgb + (size_t)sy * (size_t)iw * 3U;
                uint16_t *drow = dst_rgb565 + y * dw;
                for (int x = 0; x < dw; x++) {
                    int sx = (x * iw) / dw;
                    const unsigned char *px = srow + (size_t)sx * 3U;
                    drow[x] = (uint16_t)((((uint16_t)px[0] & 0xF8U) << 8) |
                                         (((uint16_t)px[1] & 0xFCU) << 3) |
                                         ((uint16_t)px[2] >> 3));
                }
            }
            stbi_image_free(rgb);
            ok = true;
        }
    }
    free(jbuf);
    return ok;
}

static int bili_download_mp4(bili_ctx_t *b, const char *url_str, uint32_t *out_clen_mb)
{
    bili_url_t u;
    if (out_clen_mb) *out_clen_mb = 0U;
    if (!bili_parse_url(url_str, &u)) return -1;

    bili_conn_t conn;
    if (bili_conn_open(&conn, b, u.host, u.port, u.is_https) != 0) {
        return atomic_load(&b->dl_cancel) ? -9 : -2;
    }

    char req[1024];
    int rlen = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36\r\n"
        "Referer: https://www.bilibili.com/\r\n"
        "Connection: close\r\n\r\n",
        u.path, u.host);
    if (bili_conn_write(&conn, (const uint8_t *)req, (size_t)rlen) < 0) {
        bili_conn_close(&conn);
        return atomic_load(&b->dl_cancel) ? -9 : -3;
    }

    uint8_t *buf = (uint8_t *)malloc(8192U);
    if (!buf) {
        bili_conn_close(&conn);
        return -4;
    }

    size_t hgot = 0;
    char *hdr_end = NULL;
    while (hgot < 4096U && !atomic_load(&b->stop_req) && !atomic_load(&b->dl_cancel)) {
        int r = bili_conn_read(&conn, buf + hgot, 4096U - hgot);
        if (r <= 0) break;
        hgot += (size_t)r;
        buf[hgot] = '\0';
        hdr_end = strstr((char *)buf, "\r\n\r\n");
        if (hdr_end) break;
    }
    if (atomic_load(&b->dl_cancel)) {
        free(buf);
        bili_conn_close(&conn);
        return -9;
    }
    if (!hdr_end) {
        free(buf);
        bili_conn_close(&conn);
        return -5;
    }

    uint32_t content_len = 0;
    *hdr_end = '\0';
    for (char *p = (char *)buf; *p; p++) {
        if ((p == (char *)buf || p[-1] == '\n') &&
            strncasecmp(p, "content-length:", 15) == 0) {
            content_len = (uint32_t)strtoul(p + 15, NULL, 10);
            break;
        }
    }
    if (out_clen_mb) {
        *out_clen_mb = (content_len + 1024U * 1024U - 1U) / (1024U * 1024U);
    }
    if (content_len > b->cache_max_bytes) {
        free(buf);
        bili_conn_close(&conn);
        return -6;
    }

    FIL f;
    if (f_open(&f, b->cache_ff_path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        free(buf);
        bili_conn_close(&conn);
        return -7;
    }

    size_t hdr_bytes = (size_t)((hdr_end + 4) - (char *)buf);
    size_t init_body = hgot - hdr_bytes;
    uint32_t written = 0;
    UINT bw = 0;
    if (init_body > 0U) {
        if (f_write(&f, buf + hdr_bytes, (UINT)init_body, &bw) == FR_OK) {
            written += bw;
        }
    }

    atomic_store(&b->dl_total_kb, content_len / 1024U);
    while (!atomic_load(&b->stop_req) && !atomic_load(&b->dl_cancel)) {
        int r = bili_conn_read(&conn, buf, 8192U);
        if (r <= 0) break;
        if (written + (uint32_t)r > b->cache_max_bytes) {
            f_close(&f);
            (void)f_unlink(b->cache_ff_path);
            free(buf);
            bili_conn_close(&conn);
            return -6;
        }
        if (f_write(&f, buf, (UINT)r, &bw) != FR_OK) break;
        written += bw;
        atomic_store(&b->dl_kb, written / 1024U);
        if (content_len > 0U) {
            int pct = (int)(((uint64_t)written * 100ULL) / content_len);
            if (pct > 100) pct = 100;
            atomic_store(&b->dl_pct, pct);
        }
        if (content_len > 0U && written >= content_len) break;
    }

    f_close(&f);
    free(buf);
    bili_conn_close(&conn);

    if (atomic_load(&b->dl_cancel) || atomic_load(&b->stop_req)) {
        (void)f_unlink(b->cache_ff_path);
        return -9;
    }
    return (written >= 16384U) ? 0 : -8;
}

static void bili_fetch_danmaku(bili_ctx_t *b, uint64_t cid)
{
    b->dm_count = 0;
    if (!b->dm_enabled || cid == 0ULL || atomic_load(&b->dl_cancel)) return;

    char path[96];
    snprintf(path, sizeof(path), "/%llu.xml", (unsigned long long)cid);
    const size_t raw_cap = 65536U;
    uint8_t *zbuf = (uint8_t *)malloc(raw_cap);
    if (!zbuf) return;

    int zlen = bili_https_request(b, "GET", "comment.bilibili.com", path, NULL,
                                  NULL, 0, zbuf, raw_cap);
    int xml_len = 0;
    if (zlen > 8 && !atomic_load(&b->dl_cancel)) {
        char *xml = stbi_zlib_decode_malloc_guesssize_headerflag(
            (const char *)zbuf, zlen, 65536, &xml_len, 0);
        if (xml && xml_len > 16) {
            char *xml_str = (char *)malloc((size_t)xml_len + 1U);
            if (xml_str) {
                memcpy(xml_str, xml, (size_t)xml_len);
                xml_str[xml_len] = '\0';
                b->dm_count = bili_parse_danmaku_xml(xml_str, b->dms, BILI_MAX_DM);
                free(xml_str);
            }
        }
        if (xml) free(xml);
    }
    free(zbuf);
    printf("[bili] dm cid=%llu zlen=%d xml=%d parsed=%d\n",
           (unsigned long long)cid, zlen, xml_len, b->dm_count);
}

/* ---------- Background Worker Task ---------- */

static void bili_ensure_buvid3(bili_ctx_t *b, char *hdrs, char *body, size_t body_cap)
{
    if (b->buvid3[0]) return;
    int n = bili_https_get_json(b, "api.bilibili.com", "/x/frontend/finger/spi",
                                hdrs, 2048U, body, body_cap);
    if (n > 0) {
        (void)bili_parse_spi_buvid3(body, b->buvid3, sizeof(b->buvid3));
    }
}

static void bili_do_fetch_nav(bili_ctx_t *b, char *hdrs, char *body, size_t body_cap)
{
    if (!b->logged_in) {
        memset(&b->nav, 0, sizeof(b->nav));
        return;
    }
    int n = bili_https_get_json(b, "api.bilibili.com", "/x/web-interface/nav",
                                hdrs, 2048U, body, body_cap);
    if (n > 0) {
        bili_nav_info_t info;
        if (bili_parse_nav(body, &info)) {
            b->nav = info;
            if (!info.is_login) {
                bili_clear_cookie(b);
            }
        }
    }
}

static void bili_do_fetch_visible_thumbs(bili_ctx_t *b)
{
    int start = b->grid_page_start;
    if (start < 0) start = 0;
    for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
        if (atomic_load(&b->stop_req) || atomic_load(&b->job) != BILI_JOB_NONE) {
            break; /* yield immediately if user triggered a new action */
        }
        int idx = start + i;
        if (idx >= b->item_count || !b->thumb_bufs[i]) continue;
        const bili_video_item_t *v = &b->items[idx];
        if (strcmp(b->thumb_bvid[i], v->bvid) == 0 && atomic_load(&b->thumb_ready[i]) == 1) {
            continue;
        }
        if (bili_fetch_cover_rgb565(b, v->pic, b->thumb_bufs[i], BILI_THUMB_W, BILI_THUMB_H)) {
            snprintf(b->thumb_bvid[i], sizeof(b->thumb_bvid[i]), "%s", v->bvid);
            atomic_store(&b->thumb_ready[i], 1);
            atomic_store(&b->ui_dirty, 1);
        }
    }
}

static void bili_do_fetch_tab(bili_ctx_t *b, char *hdrs, char *body, size_t body_cap)
{
    int tab = b->cur_tab;
    int pn  = (b->page_num < 1) ? 1 : b->page_num;

    if (tab == BILI_TAB_ACCOUNT) {
        bili_refresh_cache_storage(b);
        bili_do_fetch_nav(b, hdrs, body, body_cap);
        atomic_store(&b->ui_dirty, 1);
        return;
    }

    if ((tab == BILI_TAB_DYNAMIC || tab == BILI_TAB_HISTORY ||
         tab == BILI_TAB_TOVIEW  || tab == BILI_TAB_FAV) && !b->logged_in) {
        b->item_count = 0;
        b->sel_idx = 0;
        b->grid_page_start = 0;
        snprintf(b->status_msg, sizeof(b->status_msg),
                 "「%s」需要登录 · 请切到「我的」扫码登录", k_tab_names[tab]);
        atomic_store(&b->ui_dirty, 1);
        return;
    }

    snprintf(b->status_msg, sizeof(b->status_msg),
             "正在加载「%s」第 %d 页...", k_tab_names[tab], pn);
    atomic_store(&b->ui_dirty, 1);

    int cnt = -1;
    int n = -1;
    char path[256];

    if (tab == BILI_TAB_RCMD) {
        if (!b->logged_in) {
            bili_ensure_buvid3(b, hdrs, body, body_cap);
        }
        snprintf(path, sizeof(path),
                 "/x/web-interface/index/top/rcmd?fresh_type=3&version=1&ps=12&fresh_idx=%d", pn);
        n = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
        if (n > 0) cnt = bili_parse_rcmd_list(body, b->items, BILI_MAX_ITEMS);
        if (cnt <= 0) {
            snprintf(path, sizeof(path), "/x/web-interface/popular?ps=12&pn=%d", pn);
            n = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
            if (n > 0) cnt = bili_parse_popular_list(body, b->items, BILI_MAX_ITEMS);
        }
    } else if (tab == BILI_TAB_POPULAR) {
        snprintf(path, sizeof(path), "/x/web-interface/popular?ps=12&pn=%d", pn);
        n = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
        if (n > 0) cnt = bili_parse_popular_list(body, b->items, BILI_MAX_ITEMS);
    } else if (tab == BILI_TAB_RANK) {
        n = bili_https_get_json(b, "api.bilibili.com",
                                "/x/web-interface/ranking/v2?rid=0&type=all",
                                hdrs, 2048U, body, body_cap);
        if (n > 0) cnt = bili_parse_popular_list(body, b->items, BILI_MAX_ITEMS);
    } else if (tab == BILI_TAB_DYNAMIC) {
        n = bili_https_get_json(b, "api.bilibili.com",
                                "/x/polymer/web-dynamic/v1/feed/all?type=video",
                                hdrs, 2048U, body, body_cap);
        if (n > 0) cnt = bili_parse_dynamic_list(body, b->items, BILI_MAX_ITEMS);
    } else if (tab == BILI_TAB_HISTORY) {
        n = bili_https_get_json(b, "api.bilibili.com",
                                "/x/web-interface/history/cursor?type=archive&ps=14",
                                hdrs, 2048U, body, body_cap);
        if (n > 0) cnt = bili_parse_history_list(body, b->items, BILI_MAX_ITEMS);
    } else if (tab == BILI_TAB_TOVIEW) {
        n = bili_https_get_json(b, "api.bilibili.com",
                                "/x/v2/history/toview",
                                hdrs, 2048U, body, body_cap);
        if (n > 0) cnt = bili_parse_popular_list(body, b->items, BILI_MAX_ITEMS);
    } else if (tab == BILI_TAB_FAV) {
        if (b->nav.mid == 0ULL) bili_do_fetch_nav(b, hdrs, body, body_cap);
        if (b->fav_media_id == 0ULL && b->nav.mid != 0ULL) {
            snprintf(path, sizeof(path),
                     "/x/v3/fav/folder/created/list-all?up_mid=%llu",
                     (unsigned long long)b->nav.mid);
            int fn = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
            if (fn > 0) (void)bili_parse_fav_folder_id(body, &b->fav_media_id);
        }
        if (b->fav_media_id != 0ULL) {
            snprintf(path, sizeof(path),
                     "/x/v3/fav/resource/list?media_id=%llu&ps=12&pn=%d",
                     (unsigned long long)b->fav_media_id, pn);
            n = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
            if (n > 0) cnt = bili_parse_fav_list(body, b->items, BILI_MAX_ITEMS);
        }
    }

    for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
        b->thumb_bvid[i][0] = '\0';
        atomic_store(&b->thumb_ready[i], 0);
        bili_fill_placeholder(b->thumb_bufs[i], BILI_THUMB_W, BILI_THUMB_H);
    }

    if (cnt > 0) {
        b->item_count = cnt;
        b->sel_idx = 0;
        b->grid_page_start = 0;
        snprintf(b->status_msg, sizeof(b->status_msg),
                 "%s · 第%d页 · 共%d条 (KEY4切频道)",
                 k_tab_names[tab], pn, cnt);
        atomic_store(&b->ui_dirty, 1);
        /* Immediately populate covers for the first 4 visible 2x2 cards! */
        bili_do_fetch_visible_thumbs(b);
    } else if (cnt == 0) {
        b->item_count = 0;
        b->sel_idx = 0;
        b->grid_page_start = 0;
        snprintf(b->status_msg, sizeof(b->status_msg), "「%s」暂无视频内容", k_tab_names[tab]);
        atomic_store(&b->ui_dirty, 1);
    } else {
        b->item_count = 0;
        b->sel_idx = 0;
        b->grid_page_start = 0;
        snprintf(b->status_msg, sizeof(b->status_msg),
                 "加载「%s」失败 (err=%d)，请确认桌面工具箱在线", k_tab_names[tab], n);
        atomic_store(&b->ui_dirty, 1);
    }
}

static void bili_do_action_post(bili_ctx_t *b, int job, char *hdrs, char *body, size_t body_cap)
{
    if (!b->logged_in) {
        snprintf(b->action_toast, sizeof(b->action_toast), "请先在「我的」扫码登录后操作");
        b->toast_hide_at_us = bsp_timer_get_us64() + 3000000ULL;
        atomic_store(&b->ui_dirty, 1);
        return;
    }
    char csrf[96];
    if (!bili_extract_cookie_from_hdr(b->cookie_hdr, "bili_jct", csrf, sizeof(csrf))) {
        snprintf(b->action_toast, sizeof(b->action_toast), "缺少登录凭证 (bili_jct)，请重新扫码");
        b->toast_hide_at_us = bsp_timer_get_us64() + 3000000ULL;
        atomic_store(&b->ui_dirty, 1);
        return;
    }

    const char *path = NULL;
    char form[256];
    const char *ok_msg = "操作成功！";

    if (job == BILI_JOB_ACTION_LIKE) {
        path = "/x/web-interface/archive/like";
        snprintf(form, sizeof(form), "bvid=%s&like=1&csrf=%s", b->detail.bvid, csrf);
        ok_msg = "点赞成功！";
    } else if (job == BILI_JOB_ACTION_COIN) {
        path = "/x/web-interface/coin/add";
        snprintf(form, sizeof(form), "bvid=%s&multiply=1&select_like=1&csrf=%s", b->detail.bvid, csrf);
        ok_msg = "投币 +1 并点赞成功！";
    } else {
        path = "/x/v2/history/toview/add";
        snprintf(form, sizeof(form), "bvid=%s&csrf=%s", b->detail.bvid, csrf);
        ok_msg = "已加入「稍后再看」";
    }

    int n = bili_https_request(b, "POST", "api.bilibili.com", path, form,
                               hdrs, 2048U, (uint8_t *)body, body_cap);
    if (n > 0) {
        char msg[80] = {0};
        int code = bili_parse_api_code(body, msg, sizeof(msg));
        if (code == 0) {
            snprintf(b->action_toast, sizeof(b->action_toast), "%s", ok_msg);
            if (job == BILI_JOB_ACTION_LIKE) b->detail.likes++;
            if (job == BILI_JOB_ACTION_COIN) b->detail.coins++;
        } else if (code == 65006) {
            snprintf(b->action_toast, sizeof(b->action_toast), "已经点过赞啦");
        } else if (code == 34005) {
            snprintf(b->action_toast, sizeof(b->action_toast), "该视频投币已达上限");
        } else {
            snprintf(b->action_toast, sizeof(b->action_toast),
                     "操作提示 (%d): %s", code, msg[0] ? msg : "失败");
        }
    } else {
        snprintf(b->action_toast, sizeof(b->action_toast), "网络请求失败 (err=%d)", n);
    }
    b->toast_hide_at_us = bsp_timer_get_us64() + 3000000ULL;
    atomic_store(&b->ui_dirty, 1);
}

static void bili_net_task(void *arg)
{
    bili_ctx_t *b = (bili_ctx_t *)arg;
    const size_t body_cap = 65536U;
    char *body = (char *)malloc(body_cap);
    char *hdrs = (char *)malloc(2048U);

    while (!atomic_load(&b->stop_req) && body && hdrs) {
        int job = atomic_exchange(&b->job, BILI_JOB_NONE);
        if (job == BILI_JOB_NONE) {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        atomic_store(&b->job_busy, 1);
        atomic_store(&b->dl_cancel, 0);

        if (job == BILI_JOB_QR_GEN) {
            snprintf(b->status_msg, sizeof(b->status_msg), "正在通过 mbedTLS 申请登录二维码...");
            atomic_store(&b->ui_dirty, 1);
            int n = bili_https_get_json(b, "passport.bilibili.com",
                                        "/x/passport-login/web/qrcode/generate",
                                        hdrs, 2048U, body, body_cap);
            if (n > 0 && bili_parse_qr_generate(body, b->qr_url, sizeof(b->qr_url),
                                                b->qr_key, sizeof(b->qr_key))) {
                snprintf(b->status_msg, sizeof(b->status_msg),
                         "请用哔哩哔哩 App 扫码登录\n(按 KEY2 可直接游客浏览)");
            } else {
                snprintf(b->status_msg, sizeof(b->status_msg),
                         "连接 B 站失败 (err=%d)\n请打开电脑端「ArkEPass 桌面工具箱」自动建立免驱隧道", n);
            }
            atomic_store(&b->ui_dirty, 1);
        } else if (job == BILI_JOB_QR_POLL && b->qr_key[0]) {
            char path[192];
            snprintf(path, sizeof(path),
                     "/x/passport-login/web/qrcode/poll?qrcode_key=%s", b->qr_key);
            int n = bili_https_get_json(b, "passport.bilibili.com", path,
                                        hdrs, 2048U, body, body_cap);
            if (n > 0) {
                char msg[64];
                int st = bili_parse_qr_poll(body, msg, sizeof(msg));
                if (st == 0) {
                    char sess[160] = {0}, jct[96] = {0}, uid[32] = {0};
                    bili_extract_cookie_kv(hdrs, "SESSDATA", sess, sizeof(sess));
                    bili_extract_cookie_kv(hdrs, "bili_jct", jct, sizeof(jct));
                    bili_extract_cookie_kv(hdrs, "DedeUserID", uid, sizeof(uid));
                    if (sess[0]) {
                        snprintf(b->cookie_hdr, sizeof(b->cookie_hdr),
                                 "SESSDATA=%s; bili_jct=%s; DedeUserID=%s", sess, jct, uid);
                        bili_save_cookie(b->cookie_hdr);
                        b->logged_in = true;
                        b->fav_media_id = 0ULL;
                        bili_do_fetch_nav(b, hdrs, body, body_cap);
                        b->scr = BILI_SCR_FEED;
                        b->cur_tab = BILI_TAB_RCMD;
                        b->tab_cursor = BILI_TAB_RCMD;
                        b->feed_focus_tabs = false;
                        b->page_num = 1;
                        bili_do_fetch_tab(b, hdrs, body, body_cap);
                    }
                } else if (st == 86090) {
                    snprintf(b->status_msg, sizeof(b->status_msg), "已扫码，请在手机端确认登录...");
                } else if (st == 86038) {
                    snprintf(b->status_msg, sizeof(b->status_msg), "二维码已过期，按 KEY3 刷新");
                    b->qr_key[0] = '\0';
                }
                atomic_store(&b->ui_dirty, 1);
            }
        } else if (job == BILI_JOB_FETCH_NAV) {
            snprintf(b->status_msg, sizeof(b->status_msg), "正在验证账号并拉取推荐...");
            atomic_store(&b->ui_dirty, 1);
            bili_refresh_cache_storage(b);
            bili_do_fetch_nav(b, hdrs, body, body_cap);
            bili_do_fetch_tab(b, hdrs, body, body_cap);
        } else if (job == BILI_JOB_FETCH_TAB) {
            bili_do_fetch_tab(b, hdrs, body, body_cap);
        } else if (job == BILI_JOB_FETCH_THUMBS) {
            bili_do_fetch_visible_thumbs(b);
        } else if (job == BILI_JOB_FETCH_DETAIL) {
            char path[128];
            snprintf(path, sizeof(path), "/x/web-interface/view?bvid=%s", b->detail.bvid);
            int n = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
            if (n > 0) {
                bili_video_detail_t vd;
                if (bili_parse_video_view(body, &vd)) {
                    b->detail = vd;
                }
            }
            b->detail_loaded = true;
            atomic_store(&b->ui_dirty, 1);
            /* Upgrade detail cover banner to sharp 336x136 if not already cached */
            if (b->banner_buf && b->detail.pic[0] &&
                strcmp(b->banner_bvid, b->detail.bvid) != 0 &&
                atomic_load(&b->job) == BILI_JOB_NONE) {
                if (bili_fetch_cover_rgb565(b, b->detail.pic, b->banner_buf,
                                            BILI_BANNER_W, BILI_BANNER_H)) {
                    snprintf(b->banner_bvid, sizeof(b->banner_bvid), "%s", b->detail.bvid);
                    atomic_store(&b->banner_ready, 1);
                    atomic_store(&b->ui_dirty, 1);
                }
            }
        } else if (job == BILI_JOB_ACTION_LIKE ||
                   job == BILI_JOB_ACTION_COIN ||
                   job == BILI_JOB_ACTION_TOVIEW) {
            bili_do_action_post(b, job, hdrs, body, body_cap);
        } else if (job == BILI_JOB_DL_VIDEO) {
            atomic_store(&b->dl_pct, 0);
            atomic_store(&b->dl_kb, 0);
            atomic_store(&b->dl_total_kb, 0);
            atomic_store(&b->dl_ready, 0);
            b->dm_count = 0;

            bili_refresh_cache_storage(b);

            if (b->detail.cid == 0ULL && b->detail.bvid[0]) {
                snprintf(b->status_msg, sizeof(b->status_msg), "正在获取视频 CID...");
                atomic_store(&b->ui_dirty, 1);
                char vpath[128];
                snprintf(vpath, sizeof(vpath), "/x/web-interface/view?bvid=%s", b->detail.bvid);
                int vn = bili_https_get_json(b, "api.bilibili.com", vpath, hdrs, 2048U, body, body_cap);
                if (vn > 0) {
                    bili_video_detail_t vd;
                    if (bili_parse_video_view(body, &vd)) b->detail = vd;
                }
            }

            if (atomic_load(&b->dl_cancel)) {
                atomic_store(&b->job_busy, 0);
                continue;
            }

            int try_qn = b->qn_idx;
            if (try_qn < 0 || try_qn > 2) try_qn = 1;
            int final_rc = -1;
            uint32_t last_clen_mb = 0;

            for (; try_qn >= 0 && !atomic_load(&b->dl_cancel) && !atomic_load(&b->stop_req); try_qn--) {
                b->actual_qn_idx = try_qn;
                snprintf(b->status_msg, sizeof(b->status_msg),
                         "正在解析 %s H.264 直链 (%s上限 %luMB)...",
                         k_qn_names[try_qn],
                         b->cache_use_sd ? "TF卡" : "Flash",
                         (unsigned long)(b->cache_max_bytes / (1024U * 1024U)));
                atomic_store(&b->ui_dirty, 1);

                char path[256];
                snprintf(path, sizeof(path),
                         "/x/player/playurl?bvid=%s&cid=%llu&qn=%d&fnval=0&platform=html5",
                         b->detail.bvid, (unsigned long long)b->detail.cid, k_qn_values[try_qn]);
                int n = bili_https_get_json(b, "api.bilibili.com", path, hdrs, 2048U, body, body_cap);
                char mp4_url[640] = {0};
                if (n <= 0 || !bili_parse_playurl_mp4(body, mp4_url, sizeof(mp4_url))) {
                    final_rc = -10;
                    continue;
                }

                snprintf(b->status_msg, sizeof(b->status_msg),
                         "正在缓存 %s MP4 -> %s...",
                         k_qn_names[try_qn], b->cache_use_sd ? "TF卡" : "Flash");
                atomic_store(&b->ui_dirty, 1);

                int rc = bili_download_mp4(b, mp4_url, &last_clen_mb);
                final_rc = rc;
                if (rc == 0 || rc == -9) break;
                if (rc == -6 && try_qn > 0) {
                    snprintf(b->status_msg, sizeof(b->status_msg),
                             "%s 体积 %luMB 超限，自动降档至 %s...",
                             k_qn_names[try_qn], (unsigned long)last_clen_mb, k_qn_names[try_qn - 1]);
                    atomic_store(&b->ui_dirty, 1);
                    vTaskDelay(pdMS_TO_TICKS(300));
                    continue;
                }
                break;
            }

            if (final_rc == 0 && !atomic_load(&b->dl_cancel)) {
                if (b->dm_enabled && b->detail.cid != 0ULL) {
                    snprintf(b->status_msg, sizeof(b->status_msg), "正在拉取并解压弹幕...");
                    atomic_store(&b->ui_dirty, 1);
                    bili_fetch_danmaku(b, b->detail.cid);
                }
                if (!atomic_load(&b->dl_cancel)) atomic_store(&b->dl_ready, 1);
            } else if (final_rc == -9 || atomic_load(&b->dl_cancel)) {
                atomic_store(&b->dl_ready, 0);
            } else if (final_rc == -6) {
                snprintf(b->status_msg, sizeof(b->status_msg),
                         "该视频最低 360P 仍需 %luMB，超出当前 %s 上限 (%luMB)\n建议插 TF 卡或使用 USB 投屏",
                         (unsigned long)last_clen_mb,
                         b->cache_use_sd ? "TF卡" : "Flash",
                         (unsigned long)(b->cache_max_bytes / (1024U * 1024U)));
                atomic_store(&b->dl_ready, -1);
            } else if (final_rc == -10) {
                snprintf(b->status_msg, sizeof(b->status_msg),
                         "无法获取 H.264 单流 (可能限流或版权受限)，按 KEY4 返回");
                atomic_store(&b->dl_ready, -1);
            } else {
                snprintf(b->status_msg, sizeof(b->status_msg),
                         "下载失败 (err=%d)，按 KEY4 返回", final_rc);
                atomic_store(&b->dl_ready, -1);
            }
            atomic_store(&b->ui_dirty, 1);
        }

        atomic_store(&b->job_busy, 0);
    }

    if (hdrs) free(hdrs);
    if (body) free(body);
    b->net_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- Danmaku & Player Layout Helpers ---------- */

static void bili_dm_clear(bili_ctx_t *b)
{
    for (int i = 0; i < BILI_DM_POOL_SIZE; i++) {
        b->dm_slots[i].active = false;
        if (b->dm_slots[i].lbl) lv_obj_add_flag(b->dm_slots[i].lbl, LV_OBJ_FLAG_HIDDEN);
    }
    for (int i = 0; i < BILI_DM_LANE_COUNT; i++) b->dm_lane_right[i] = 0;
}

static void bili_dm_resync_idx(bili_ctx_t *b, uint32_t pos_ms)
{
    int lo = 0, hi = b->dm_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (b->dms[mid].time_ms < pos_ms) lo = mid + 1;
        else hi = mid;
    }
    b->dm_next_idx = lo;
    b->dm_last_pos_ms = pos_ms;
}

static void bili_dm_tick(bili_ctx_t *b, uint32_t pos_ms, uint32_t dt_ms, bool paused)
{
    if (!b->dm_enabled || b->dm_count <= 0) {
        bili_dm_clear(b);
        return;
    }

    int scr_w = b->play_landscape ? (int)DISP_SAFE_HEIGHT : (int)DISP_SAFE_WIDTH;
    int top_y = b->play_landscape ? 44 : 58;
    int lane_h = 28;

    if (pos_ms + 800U < b->dm_last_pos_ms || pos_ms > b->dm_last_pos_ms + 3000U) {
        bili_dm_clear(b);
        bili_dm_resync_idx(b, pos_ms);
        return;
    }
    b->dm_last_pos_ms = pos_ms;
    if (paused) return;

    for (int l = 0; l < BILI_DM_LANE_COUNT; l++) b->dm_lane_right[l] = -1000;
    float dt_s = (float)dt_ms / 1000.0f;
    for (int i = 0; i < BILI_DM_POOL_SIZE; i++) {
        bili_dm_slot_t *s = &b->dm_slots[i];
        if (!s->active) continue;
        s->x -= s->speed * dt_s;
        int ix = (int)s->x;
        if (ix + s->est_w < -20) {
            s->active = false;
            lv_obj_add_flag(s->lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_set_pos(s->lbl, ix, top_y + s->lane * lane_h);
            int right_edge = ix + s->est_w;
            if (right_edge > b->dm_lane_right[s->lane]) b->dm_lane_right[s->lane] = right_edge;
        }
    }

    int spawned = 0;
    while (b->dm_next_idx < b->dm_count &&
           b->dms[b->dm_next_idx].time_ms <= pos_ms &&
           spawned < 2) {
        const bili_dm_item_t *dm = &b->dms[b->dm_next_idx++];
        if (pos_ms > dm->time_ms + 1800U) continue;

        int slot_idx = -1;
        for (int i = 0; i < BILI_DM_POOL_SIZE; i++) {
            if (!b->dm_slots[i].active) { slot_idx = i; break; }
        }
        if (slot_idx < 0) break;

        int best_lane = 0;
        int min_right = b->dm_lane_right[0];
        for (int l = 1; l < BILI_DM_LANE_COUNT; l++) {
            if (b->dm_lane_right[l] < min_right) {
                min_right = b->dm_lane_right[l];
                best_lane = l;
            }
        }
        if (min_right > scr_w - 28) continue;

        bili_dm_slot_t *s = &b->dm_slots[slot_idx];
        s->active = true;
        s->lane = best_lane;
        s->x = (float)scr_w;
        int clen = (int)strlen(dm->text);
        s->est_w = clen * 6 + 24;
        if (s->est_w < 60) s->est_w = 60;
        if (s->est_w > 340) s->est_w = 340;
        s->speed = (float)(scr_w + s->est_w) / 5.8f;

        lv_label_set_text(s->lbl, dm->text);
        lv_obj_set_style_text_color(s->lbl, lv_color_hex(dm->color), 0);
        lv_obj_set_pos(s->lbl, (int)s->x, top_y + best_lane * lane_h);
        lv_obj_clear_flag(s->lbl, LV_OBJ_FLAG_HIDDEN);
        b->dm_lane_right[best_lane] = scr_w + s->est_w;
        spawned++;
    }
}

static void bili_layout_play_hud(bili_ctx_t *b)
{
    uint32_t phys_w = DISP_SAFE_WIDTH, phys_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&phys_w, &phys_h);
    const int sc = (phys_w >= 640U && phys_h >= 1000U) ? 2 : 1;
    int sw = b->play_landscape ? (int)phys_h : (int)phys_w;
    int sh = b->play_landscape ? (int)phys_w : (int)phys_h;
    int pad = 14 * sc;

    lv_obj_set_pos(b->play_top_bar, 0, 0);
    lv_obj_set_size(b->play_top_bar, sw, 36 * sc);
    lv_obj_set_width(b->play_top_lbl, sw - 24 * sc);
    lv_obj_set_pos(b->play_top_lbl, 12 * sc, 9 * sc);

    int btm_h = b->play_toolbar ? (104 * sc) : (62 * sc);
    lv_obj_set_pos(b->play_btm_bar, 0, sh - btm_h);
    lv_obj_set_size(b->play_btm_bar, sw, btm_h);

    int time_w = 118 * sc;
    lv_obj_set_pos(b->play_prog_bar, pad, 10 * sc);
    lv_obj_set_size(b->play_prog_bar, sw - pad - time_w - 8 * sc, 8 * sc);
    lv_obj_set_pos(b->play_time_lbl, sw - time_w, 5 * sc);

    lv_obj_set_pos(b->play_hint_lbl, pad, 30 * sc);
    lv_obj_set_width(b->play_hint_lbl, sw - 2 * pad);

    lv_obj_align(b->play_toast_lbl, LV_ALIGN_CENTER, 0, 0);

    int btn_gap = 6 * sc;
    int btn_w = (sw - 2 * pad - (BILI_PLAY_BTN_COUNT - 1) * btn_gap) / BILI_PLAY_BTN_COUNT;
    for (int i = 0; i < BILI_PLAY_BTN_COUNT; i++) {
        lv_obj_set_pos(b->play_btns[i], pad + i * (btn_w + btn_gap), 52 * sc);
        lv_obj_set_size(b->play_btns[i], btn_w, 36 * sc);
    }
}

static void bili_refresh_play_hud(bili_ctx_t *b, uint64_t now)
{
    bool paused = b->mp_active && vp_mp_get_paused(&b->mp);
    bool show_hud = b->play_toolbar || paused || (now < b->hud_hide_at_us);

    if (b->action_toast[0] && now < b->toast_hide_at_us) {
        lv_label_set_text(b->play_toast_lbl, b->action_toast);
        lv_obj_clear_flag(b->play_toast_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(b->play_toast_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    if (!show_hud) {
        lv_obj_add_flag(b->play_top_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(b->play_btm_bar, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    bili_layout_play_hud(b);
    lv_obj_clear_flag(b->play_top_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(b->play_btm_bar, LV_OBJ_FLAG_HIDDEN);

    char top_buf[160];
    snprintf(top_buf, sizeof(top_buf), "%s  [%s · %s · 弹幕:%s]",
             b->detail.title,
             k_qn_names[b->actual_qn_idx],
             b->play_landscape ? "横屏90°" : "竖屏0°",
             b->dm_enabled ? "开" : "关");
    lv_label_set_text(b->play_top_lbl, top_buf);

    uint32_t pos_ms = b->mp_active ? vp_mp_get_position_ms(&b->mp) : 0U;
    uint32_t dur_ms = b->mp_active ? vp_mp_get_duration_ms(&b->mp) : (b->detail.duration_s * 1000U);
    if (dur_ms == 0U) dur_ms = 1000U;
    int prog = (int)(((uint64_t)pos_ms * 1000ULL) / dur_ms);
    if (prog > 1000) prog = 1000;
    lv_bar_set_value(b->play_prog_bar, prog, LV_ANIM_OFF);

    uint32_t ps = pos_ms / 1000U, ds = dur_ms / 1000U;
    char tbuf[48];
    snprintf(tbuf, sizeof(tbuf), "%s %02lu:%02lu/%02lu:%02lu",
             paused ? "暂停" : "播放",
             (unsigned long)(ps / 60U), (unsigned long)(ps % 60U),
             (unsigned long)(ds / 60U), (unsigned long)(ds % 60U));
    lv_label_set_text(b->play_time_lbl, tbuf);

    if (b->play_toolbar) {
        lv_label_set_text(b->play_hint_lbl, "KEY1/2 选择工具 · KEY3 执行 · KEY4 继续播放");
        const char *labels[BILI_PLAY_BTN_COUNT] = {
            paused ? "继续" : "暂停",
            b->play_landscape ? "竖屏" : "横屏",
            b->dm_enabled ? "弹幕开" : "弹幕关",
            "点赞",
            "投币",
            "退出"
        };
        for (int i = 0; i < BILI_PLAY_BTN_COUNT; i++) {
            bool sel = (i == b->play_btn_sel);
            lv_label_set_text(b->play_btn_lbls[i], labels[i]);
            lv_obj_set_style_bg_color(b->play_btns[i],
                                      lv_color_hex(sel ? BL_PINK : BL_BG_CARD), 0);
            lv_obj_set_style_border_color(b->play_btns[i],
                                          lv_color_hex(sel ? 0xFFFFFFU : BL_BORDER), 0);
            lv_obj_clear_flag(b->play_btns[i], LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_label_set_text(b->play_hint_lbl, "KEY1 快退10s · KEY2 快进10s · KEY3 暂停/工具栏 · KEY4 返回");
        for (int i = 0; i < BILI_PLAY_BTN_COUNT; i++) {
            lv_obj_add_flag(b->play_btns[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* ---------- LVGL UI Refresh ---------- */

static void bili_refresh_ui(bili_ctx_t *b)
{
    uint64_t now = bsp_timer_get_us64();
    bool is_play = (b->scr == BILI_SCR_PLAY);

    if (b->logged_in && b->nav.uname[0]) {
        char ub[64];
        snprintf(ub, sizeof(ub), "%s · LV%d", b->nav.uname, b->nav.level);
        lv_label_set_text(b->hdr_badge, ub);
    } else {
        lv_label_set_text(b->hdr_badge, b->logged_in ? "已登录" : "游客");
    }
    lv_obj_set_style_text_color(b->hdr_badge,
                                lv_color_hex(b->logged_in ? BL_GREEN : BL_TEXT_SEC), 0);

    lv_obj_set_style_bg_opa(b->root, is_play ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    if (is_play) {
        lv_obj_add_flag(b->hdr_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(b->tab_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(b->footer_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(b->hdr_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(b->footer_lbl, LV_OBJ_FLAG_HIDDEN);
        if (b->scr == BILI_SCR_FEED || b->scr == BILI_SCR_ACCOUNT) {
            lv_obj_clear_flag(b->tab_bar, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(b->tab_bar, LV_OBJ_FLAG_HIDDEN);
        }
    }

    lv_obj_t *conts[5] = { b->qr_cont, b->feed_cont, b->acc_cont, b->det_cont, b->dl_cont };
    for (int i = 0; i < 5; i++) {
        if ((int)b->scr == i) lv_obj_clear_flag(conts[i], LV_OBJ_FLAG_HIDDEN);
        else                  lv_obj_add_flag(conts[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (!is_play) {
        lv_obj_add_flag(b->play_top_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(b->play_btm_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(b->play_toast_lbl, LV_OBJ_FLAG_HIDDEN);
        bili_dm_clear(b);
    }

    if (b->scr == BILI_SCR_FEED || b->scr == BILI_SCR_ACCOUNT) {
        for (int i = 0; i < BILI_TAB_COUNT; i++) {
            bool active = (i == b->cur_tab);
            bool focused = b->feed_focus_tabs && (i == b->tab_cursor);
            uint32_t bg = focused ? BL_PINK : (active ? BL_BG_SEL : BL_BG_CARD);
            uint32_t bd = focused ? 0xFFFFFFU : (active ? BL_PINK : BL_BORDER);
            uint32_t tc = (focused || active) ? 0xFFFFFFU : BL_TEXT_SEC;
            lv_obj_set_style_bg_color(b->tab_btns[i], lv_color_hex(bg), 0);
            lv_obj_set_style_border_color(b->tab_btns[i], lv_color_hex(bd), 0);
            lv_obj_set_style_text_color(b->tab_lbls[i], lv_color_hex(tc), 0);
        }
    }

    if (b->scr == BILI_SCR_QR) {
        if (b->qr_url[0]) {
            lv_qrcode_update(b->qr_widget, b->qr_url, (uint32_t)strlen(b->qr_url));
            lv_obj_clear_flag(b->qr_box, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(b->qr_box, LV_OBJ_FLAG_HIDDEN);
        }
        lv_label_set_text(b->qr_status_lbl, b->status_msg);
        lv_label_set_text(b->footer_lbl, "KEY2 游客浏览 · KEY3 刷新码 · KEY4 退出");
    } else if (b->scr == BILI_SCR_FEED) {
        /* Keep visible 2x2 page aligned to multiples of 4 */
        int page_start = 0;
        if (b->item_count > 0) {
            int cur_v = (b->sel_idx < b->item_count) ? b->sel_idx : (b->item_count - 1);
            page_start = (cur_v / BILI_FEED_VISIBLE) * BILI_FEED_VISIBLE;
        }
        if (page_start != b->grid_page_start) {
            b->grid_page_start = page_start;
            for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
                b->thumb_bvid[i][0] = '\0';
                atomic_store(&b->thumb_ready[i], 0);
                bili_fill_placeholder(b->thumb_bufs[i], BILI_THUMB_W, BILI_THUMB_H);
            }
            if (!atomic_load(&b->job_busy) && b->item_count > 0) {
                atomic_store(&b->job, BILI_JOB_FETCH_THUMBS);
            }
        }

        if (b->item_count > 0) {
            int end_n = page_start + BILI_FEED_VISIBLE;
            if (end_n > b->item_count) end_n = b->item_count;
            char st[96];
            snprintf(st, sizeof(st), "%s · 第%d页 · %d-%d/%d",
                     k_tab_names[b->cur_tab], b->page_num, page_start + 1, end_n, b->item_count);
            lv_label_set_text(b->feed_status_lbl, st);
        } else {
            lv_label_set_text(b->feed_status_lbl, b->status_msg);
        }

        for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
            int idx = page_start + i;
            if (idx < b->item_count) {
                const bili_video_item_t *v = &b->items[idx];
                bool sel = (!b->feed_focus_tabs && idx == b->sel_idx);
                lv_obj_clear_flag(b->feed_cards[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_bg_color(b->feed_cards[i],
                                          lv_color_hex(sel ? BL_BG_SEL : BL_BG_CARD), 0);
                lv_obj_set_style_border_color(b->feed_cards[i],
                                              lv_color_hex(sel ? BL_PINK : BL_BORDER), 0);
                lv_obj_set_style_border_width(b->feed_cards[i], sel ? 2 : 1, 0);

                lv_obj_invalidate(b->feed_imgs[i]);

                char vc[20], dc[16];
                bili_fmt_count(v->views, vc, sizeof(vc));
                snprintf(dc, sizeof(dc), "%u:%02u",
                         (unsigned)(v->duration_s / 60U),
                         (unsigned)(v->duration_s % 60U));
                lv_label_set_text(b->feed_views[i], vc);
                lv_label_set_text(b->feed_durs[i], dc);
                lv_label_set_text(b->feed_titles[i], v->title);

                char upb[64];
                snprintf(upb, sizeof(upb), "UP %s", v->author[0] ? v->author : "B站");
                lv_label_set_text(b->feed_authors[i], upb);
            } else {
                lv_obj_add_flag(b->feed_cards[i], LV_OBJ_FLAG_HIDDEN);
            }
        }

        bool more_sel = (!b->feed_focus_tabs && b->sel_idx >= b->item_count);
        lv_obj_set_style_bg_color(b->feed_more_btn,
                                  lv_color_hex(more_sel ? BL_PINK : BL_BG_CARD), 0);
        lv_obj_set_style_border_color(b->feed_more_btn,
                                      lv_color_hex(more_sel ? 0xFFFFFFU : BL_BORDER), 0);
        lv_label_set_text(b->feed_more_lbl,
                          b->item_count > 0 ? "换一批 / 加载下一页" : "重新加载当前频道");
        lv_label_set_text(b->footer_lbl,
                          b->feed_focus_tabs
                              ? "KEY1/2 切频道 · KEY3 进入 · KEY4 退出B站"
                              : "KEY1/2 选片 · KEY3 详情 · KEY4 切频道");
    } else if (b->scr == BILI_SCR_ACCOUNT) {
        char pbuf[192];
        if (b->logged_in) {
            snprintf(pbuf, sizeof(pbuf),
                     "%s%s\nUID: %llu · LV%d · 硬币: %d.%d",
                     b->nav.uname[0] ? b->nav.uname : "B站用户",
                     b->nav.vip_status ? " [大会员]" : "",
                     (unsigned long long)b->nav.mid,
                     b->nav.level,
                     b->nav.money_x10 / 10, b->nav.money_x10 % 10);
        } else {
            snprintf(pbuf, sizeof(pbuf),
                     "当前：游客模式（未登录）\n登录后解锁动态、历史、收藏、点赞与投币");
        }
        lv_label_set_text(b->acc_profile_lbl, pbuf);

        char sbuf[128];
        snprintf(sbuf, sizeof(sbuf), "缓存盘：%s (剩余 %luMB · 上限 %luMB)",
                 b->cache_use_sd ? "TF 卡优先" : "Flash 数据盘",
                 (unsigned long)b->cache_free_mb,
                 (unsigned long)(b->cache_max_bytes / (1024U * 1024U)));
        lv_label_set_text(b->acc_storage_lbl, sbuf);

        char r0[64], r1[64];
        snprintf(r0, sizeof(r0), "默认清晰度：%s (超限自动降档)", k_qn_names[b->qn_idx]);
        snprintf(r1, sizeof(r1), "播放滚动弹幕：%s", b->dm_enabled ? "开启" : "关闭");
        const char *row_txt[BILI_ACC_ACT_COUNT] = {
            r0,
            r1,
            b->logged_in ? "退出登录并重新扫码" : "前往二维码扫码登录",
            "安全退出 bilibili 应用"
        };
        for (int i = 0; i < BILI_ACC_ACT_COUNT; i++) {
            bool sel = (!b->feed_focus_tabs && i == b->acc_sel);
            lv_label_set_text(b->acc_row_lbls[i], row_txt[i]);
            lv_obj_set_style_bg_color(b->acc_rows[i],
                                      lv_color_hex(sel ? BL_BG_SEL : BL_BG_CARD), 0);
            lv_obj_set_style_border_color(b->acc_rows[i],
                                          lv_color_hex(sel ? BL_PINK : BL_BORDER), 0);
        }
        lv_label_set_text(b->footer_lbl,
                          b->feed_focus_tabs
                              ? "KEY1/2 切频道 · KEY3 进入 · KEY4 退出B站"
                              : "KEY1/2 选择 · KEY3 确认 · KEY4 切频道");
    } else if (b->scr == BILI_SCR_DETAIL) {
        lv_obj_invalidate(b->det_banner_img);
        char dbuf[16];
        snprintf(dbuf, sizeof(dbuf), "%u:%02u",
                 (unsigned)(b->detail.duration_s / 60U),
                 (unsigned)(b->detail.duration_s % 60U));
        lv_label_set_text(b->det_banner_dur, dbuf);

        lv_label_set_text(b->det_title_lbl, b->detail.title);
        char v1[20], v2[20], v3[20], v4[20];
        bili_fmt_count(b->detail.views, v1, sizeof(v1));
        bili_fmt_count(b->detail.likes, v2, sizeof(v2));
        bili_fmt_count(b->detail.coins, v3, sizeof(v3));
        bili_fmt_count(b->detail.danmaku, v4, sizeof(v4));
        char mb[140];
        snprintf(mb, sizeof(mb), "UP %s · %s播放 · %s赞 · %s币 · %s弹幕",
                 b->detail.author[0] ? b->detail.author : "UP", v1, v2, v3, v4);
        lv_label_set_text(b->det_meta_lbl, mb);
        lv_label_set_text(b->det_desc_lbl,
                          b->detail.desc[0]
                              ? b->detail.desc
                              : (b->detail_loaded ? "（UP 主未填写简介）" : "（正在加载完整简介与统计...）"));
        if (b->action_toast[0] && now < b->toast_hide_at_us) {
            lv_label_set_text(b->det_toast_lbl, b->action_toast);
        } else {
            lv_label_set_text(b->det_toast_lbl, "");
        }

        char b0[64], b1[64];
        snprintf(b0, sizeof(b0), "立即硬解播放 (%s · 弹幕%s)",
                 k_qn_names[b->qn_idx], b->dm_enabled ? "开" : "关");
        snprintf(b1, sizeof(b1), "切换清晰度：当前 %s", k_qn_names[b->qn_idx]);
        const char *bt[BILI_DETAIL_ACT_COUNT] = {
            b0, b1, "点赞支持", "投币支持 (+1)", "加入稍后再看"
        };
        for (int i = 0; i < BILI_DETAIL_ACT_COUNT; i++) {
            bool sel = (i == b->detail_sel);
            lv_label_set_text(b->det_btn_lbls[i], bt[i]);
            lv_obj_set_style_bg_color(b->det_btns[i],
                                      lv_color_hex(sel ? (i == 0 ? BL_PINK : BL_BG_SEL) : BL_BG_CARD), 0);
            lv_obj_set_style_border_color(b->det_btns[i],
                                          lv_color_hex(sel ? 0xFFFFFFU : BL_BORDER), 0);
        }
        lv_label_set_text(b->footer_lbl, "KEY1/2 选择 · KEY3 确认 · KEY4 返回列表");
    } else if (b->scr == BILI_SCR_DOWNLOAD) {
        lv_label_set_text(b->dl_title_lbl, b->detail.title);
        lv_bar_set_value(b->dl_bar, atomic_load(&b->dl_pct), LV_ANIM_OFF);
        char ib[256];
        snprintf(ib, sizeof(ib), "%s\n已下载 %lu / %lu KB (%d%%)",
                 b->status_msg,
                 (unsigned long)atomic_load(&b->dl_kb),
                 (unsigned long)atomic_load(&b->dl_total_kb),
                 atomic_load(&b->dl_pct));
        lv_label_set_text(b->dl_info_lbl, ib);
        lv_label_set_text(b->footer_lbl, "缓存中 · 按 KEY4 立即取消下载");
    } else if (is_play) {
        bili_refresh_play_hud(b, now);
    }
}

/* ---------- LVGL UI Construction ---------- */

static void bili_init_img_dsc(lv_image_dsc_t *dsc, uint16_t *buf, uint32_t w, uint32_t h)
{
    memset(dsc, 0, sizeof(*dsc));
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    dsc->header.w = w;
    dsc->header.h = h;
    dsc->header.stride = w * 2U;
    dsc->data_size = w * h * 2U;
    dsc->data = (const uint8_t *)buf;
}

static void bili_build_ui(bili_ctx_t *b)
{
    uint32_t sw_u = DISP_SAFE_WIDTH, sh_u = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&sw_u, &sh_u);
    const int sc = (sw_u >= 640U && sh_u >= 1000U) ? 2 : 1;
    const int W = (int)sw_u;
    const int H = (int)sh_u;
    const int pad_x = (sc > 1) ? 28 : 12;
    const int cw = W - 2 * pad_x;

    b->root = lv_screen_active();
    lv_obj_set_style_bg_color(b->root, lv_color_hex(BL_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(b->root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(b->root, LV_OBJ_FLAG_SCROLLABLE);

    /* Header Bar */
    const int hdr_h = 44 * sc;
    b->hdr_bar = lv_obj_create(b->root);
    lv_obj_set_pos(b->hdr_bar, 0, 0);
    lv_obj_set_size(b->hdr_bar, W, hdr_h);
    lv_obj_set_style_bg_color(b->hdr_bar, lv_color_hex(BL_BG_HDR), 0);
    lv_obj_set_style_border_width(b->hdr_bar, 0, 0);
    lv_obj_set_style_radius(b->hdr_bar, 0, 0);
    lv_obj_set_style_pad_all(b->hdr_bar, 0, 0);
    lv_obj_clear_flag(b->hdr_bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *ht = lv_label_create(b->hdr_bar);
    lv_label_set_text(ht, "bilibili");
    lv_obj_set_style_text_font(ht, bl_font_title(20), 0);
    lv_obj_set_style_text_color(ht, lv_color_hex(BL_PINK), 0);
    lv_obj_set_pos(ht, pad_x, 9 * sc);

    b->hdr_badge = lv_label_create(b->hdr_bar);
    lv_label_set_text(b->hdr_badge, "游客");
    lv_obj_set_style_text_font(b->hdr_badge, bl_font_body(12), 0);
    lv_obj_align(b->hdr_badge, LV_ALIGN_RIGHT_MID, -pad_x, 0);

    /* 2x4 Channel Tab Strip */
    const int tab_y = hdr_h + 2 * sc;
    const int tab_h = 62 * sc;
    const int tab_gap = 6 * sc;
    const int tab_w = (cw - 3 * tab_gap) / 4;
    b->tab_bar = lv_obj_create(b->root);
    lv_obj_set_pos(b->tab_bar, 0, tab_y);
    lv_obj_set_size(b->tab_bar, W, tab_h);
    lv_obj_set_style_bg_opa(b->tab_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b->tab_bar, 0, 0);
    lv_obj_set_style_pad_all(b->tab_bar, 0, 0);
    lv_obj_clear_flag(b->tab_bar, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < BILI_TAB_COUNT; i++) {
        int col = i % 4;
        int row = i / 4;
        lv_obj_t *tb = lv_obj_create(b->tab_bar);
        lv_obj_set_pos(tb, pad_x + col * (tab_w + tab_gap), 2 * sc + row * (30 * sc));
        lv_obj_set_size(tb, tab_w, 25 * sc);
        lv_obj_set_style_bg_color(tb, lv_color_hex(BL_BG_CARD), 0);
        lv_obj_set_style_border_color(tb, lv_color_hex(BL_BORDER), 0);
        lv_obj_set_style_border_width(tb, sc, 0);
        lv_obj_set_style_radius(tb, 6 * sc, 0);
        lv_obj_set_style_pad_all(tb, 0, 0);
        lv_obj_clear_flag(tb, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *tl = lv_label_create(tb);
        lv_label_set_text(tl, k_tab_names[i]);
        lv_obj_set_style_text_font(tl, bl_font_body(12), 0);
        lv_obj_set_style_text_color(tl, lv_color_hex(BL_TEXT_SEC), 0);
        lv_obj_center(tl);
        b->tab_btns[i] = tb;
        b->tab_lbls[i] = tl;
    }

    /* QR Screen */
    const int ftr_h = 32 * sc;
    b->qr_cont = lv_obj_create(b->root);
    lv_obj_set_pos(b->qr_cont, 0, hdr_h + 6 * sc);
    lv_obj_set_size(b->qr_cont, W, H - hdr_h - ftr_h - 16 * sc);
    lv_obj_set_style_bg_opa(b->qr_cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b->qr_cont, 0, 0);
    lv_obj_clear_flag(b->qr_cont, LV_OBJ_FLAG_SCROLLABLE);

    int qr_box_sz = 240 * sc;
    b->qr_box = lv_obj_create(b->qr_cont);
    lv_obj_set_size(b->qr_box, qr_box_sz, qr_box_sz);
    lv_obj_align(b->qr_box, LV_ALIGN_TOP_MID, 0, 28 * sc);
    lv_obj_set_style_bg_color(b->qr_box, lv_color_hex(0xFFFFFFU), 0);
    lv_obj_set_style_bg_opa(b->qr_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b->qr_box, 12 * sc, 0);
    lv_obj_set_style_pad_all(b->qr_box, 12 * sc, 0);
    lv_obj_clear_flag(b->qr_box, LV_OBJ_FLAG_SCROLLABLE);

    b->qr_widget = lv_qrcode_create(b->qr_box);
    lv_qrcode_set_size(b->qr_widget, 212 * sc);
    lv_qrcode_set_dark_color(b->qr_widget, lv_color_hex(0x000000U));
    lv_qrcode_set_light_color(b->qr_widget, lv_color_hex(0xFFFFFFU));
    lv_obj_center(b->qr_widget);
    lv_obj_add_flag(b->qr_box, LV_OBJ_FLAG_HIDDEN);

    b->qr_status_lbl = lv_label_create(b->qr_cont);
    lv_label_set_text(b->qr_status_lbl, "初始化 RNDIS 网络...");
    lv_label_set_long_mode(b->qr_status_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(b->qr_status_lbl, W - 40 * sc);
    lv_obj_set_style_text_font(b->qr_status_lbl, bl_font_body(14), 0);
    lv_obj_set_style_text_color(b->qr_status_lbl, lv_color_hex(BL_TEXT_PRI), 0);
    lv_obj_set_style_text_align(b->qr_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(b->qr_status_lbl, LV_ALIGN_TOP_MID, 0, (28 + 240 + 26) * sc);

    /* Mobile Bilibili 2x2 Cover Waterfall Feed */
    const int feed_y = tab_y + tab_h + 2 * sc;
    const int feed_h = H - feed_y - ftr_h - 8 * sc;
    b->feed_cont = lv_obj_create(b->root);
    lv_obj_set_pos(b->feed_cont, 0, feed_y);
    lv_obj_set_size(b->feed_cont, W, feed_h);
    lv_obj_set_style_bg_opa(b->feed_cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b->feed_cont, 0, 0);
    lv_obj_set_style_pad_all(b->feed_cont, 0, 0);
    lv_obj_clear_flag(b->feed_cont, LV_OBJ_FLAG_SCROLLABLE);

    b->feed_status_lbl = lv_label_create(b->feed_cont);
    lv_label_set_text(b->feed_status_lbl, "加载中...");
    lv_obj_set_width(b->feed_status_lbl, cw);
    lv_label_set_long_mode(b->feed_status_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(b->feed_status_lbl, bl_font_body(11), 0);
    lv_obj_set_style_text_color(b->feed_status_lbl, lv_color_hex(BL_CYAN), 0);
    lv_obj_set_pos(b->feed_status_lbl, pad_x, 1);

    const int more_h = 38 * sc;
    const int more_y = feed_h - more_h - 8 * sc;
    const int grid_top = 20 * sc;
    const int col_gap = 8 * sc;
    const int row_gap = 8 * sc;
    const int card_w = (cw - col_gap) / 2;
    const int card_h = (more_y - grid_top - 12 * sc - row_gap) / 2;
    const int thumb_h = (card_w * 102) / 166;

    for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
        int col = i % 2;
        int row = i / 2;
        lv_obj_t *card = lv_obj_create(b->feed_cont);
        lv_obj_set_pos(card, pad_x + col * (card_w + col_gap), grid_top + row * (card_h + row_gap));
        lv_obj_set_size(card, card_w, card_h);
        lv_obj_set_style_bg_color(card, lv_color_hex(BL_BG_CARD), 0);
        lv_obj_set_style_border_color(card, lv_color_hex(BL_BORDER), 0);
        lv_obj_set_style_border_width(card, sc, 0);
        lv_obj_set_style_radius(card, 8 * sc, 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_set_style_clip_corner(card, true, 0);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *img = lv_image_create(card);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_set_size(img, card_w, thumb_h);
        lv_image_set_inner_align(img, LV_IMAGE_ALIGN_STRETCH);
        if (b->thumb_bufs[i]) {
            lv_image_set_src(img, &b->thumb_dsc[i]);
        }

        lv_obj_t *vl = lv_label_create(card);
        lv_obj_set_pos(vl, 4 * sc, thumb_h - 22 * sc);
        lv_obj_set_style_text_font(vl, bl_font_body(11), 0);
        lv_obj_set_style_text_color(vl, lv_color_hex(0xFFFFFFU), 0);
        lv_obj_set_style_bg_color(vl, lv_color_hex(0x000000U), 0);
        lv_obj_set_style_bg_opa(vl, LV_OPA_60, 0);
        lv_obj_set_style_radius(vl, 3 * sc, 0);
        lv_obj_set_style_pad_hor(vl, 4 * sc, 0);
        lv_obj_set_style_pad_ver(vl, sc, 0);

        lv_obj_t *dl = lv_label_create(card);
        lv_obj_align(dl, LV_ALIGN_TOP_RIGHT, -4 * sc, thumb_h - 22 * sc);
        lv_obj_set_style_text_font(dl, bl_font_body(11), 0);
        lv_obj_set_style_text_color(dl, lv_color_hex(0xFFFFFFU), 0);
        lv_obj_set_style_bg_color(dl, lv_color_hex(0x000000U), 0);
        lv_obj_set_style_bg_opa(dl, LV_OPA_60, 0);
        lv_obj_set_style_radius(dl, 3 * sc, 0);
        lv_obj_set_style_pad_hor(dl, 4 * sc, 0);
        lv_obj_set_style_pad_ver(dl, sc, 0);

        lv_obj_t *tl = lv_label_create(card);
        lv_obj_set_pos(tl, 6 * sc, thumb_h + 6 * sc);
        lv_obj_set_size(tl, card_w - 14 * sc, card_h - thumb_h - 42 * sc);
        lv_label_set_long_mode(tl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(tl, bl_font_body(12), 0);
        lv_obj_set_style_text_color(tl, lv_color_hex(BL_TEXT_PRI), 0);

        lv_obj_t *al = lv_label_create(card);
        lv_obj_set_pos(al, 6 * sc, card_h - 28 * sc);
        lv_obj_set_width(al, card_w - 14 * sc);
        lv_label_set_long_mode(al, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(al, bl_font_body(11), 0);
        lv_obj_set_style_text_color(al, lv_color_hex(BL_TEXT_SEC), 0);

        b->feed_cards[i]   = card;
        b->feed_imgs[i]    = img;
        b->feed_views[i]   = vl;
        b->feed_durs[i]    = dl;
        b->feed_titles[i]  = tl;
        b->feed_authors[i] = al;
    }

    b->feed_more_btn = lv_obj_create(b->feed_cont);
    lv_obj_set_pos(b->feed_more_btn, pad_x, more_y);
    lv_obj_set_size(b->feed_more_btn, cw, more_h);
    lv_obj_set_style_bg_color(b->feed_more_btn, lv_color_hex(BL_BG_CARD), 0);
    lv_obj_set_style_border_color(b->feed_more_btn, lv_color_hex(BL_BORDER), 0);
    lv_obj_set_style_border_width(b->feed_more_btn, sc, 0);
    lv_obj_set_style_radius(b->feed_more_btn, 8 * sc, 0);
    lv_obj_set_style_pad_all(b->feed_more_btn, 0, 0);
    lv_obj_clear_flag(b->feed_more_btn, LV_OBJ_FLAG_SCROLLABLE);

    b->feed_more_lbl = lv_label_create(b->feed_more_btn);
    lv_obj_set_style_text_font(b->feed_more_lbl, bl_font_body(13), 0);
    lv_obj_set_style_text_color(b->feed_more_lbl, lv_color_hex(BL_TEXT_PRI), 0);
    lv_obj_center(b->feed_more_lbl);

    /* Account Center Screen */
    b->acc_cont = lv_obj_create(b->root);
    lv_obj_set_pos(b->acc_cont, 0, tab_y + tab_h + 6 * sc);
    lv_obj_set_size(b->acc_cont, W, feed_h);
    lv_obj_set_style_bg_opa(b->acc_cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b->acc_cont, 0, 0);
    lv_obj_set_style_pad_all(b->acc_cont, 0, 0);
    lv_obj_clear_flag(b->acc_cont, LV_OBJ_FLAG_SCROLLABLE);

    int pcard_h = 128 * sc;
    lv_obj_t *pcard = lv_obj_create(b->acc_cont);
    lv_obj_set_pos(pcard, pad_x, 6 * sc);
    lv_obj_set_size(pcard, cw, pcard_h);
    lv_obj_set_style_bg_color(pcard, lv_color_hex(BL_BG_CARD), 0);
    lv_obj_set_style_border_color(pcard, lv_color_hex(BL_PINK), 0);
    lv_obj_set_style_border_width(pcard, sc, 0);
    lv_obj_set_style_radius(pcard, 10 * sc, 0);
    lv_obj_set_style_pad_all(pcard, 12 * sc, 0);
    lv_obj_clear_flag(pcard, LV_OBJ_FLAG_SCROLLABLE);

    b->acc_profile_lbl = lv_label_create(pcard);
    lv_obj_set_width(b->acc_profile_lbl, cw - 28 * sc);
    lv_label_set_long_mode(b->acc_profile_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(b->acc_profile_lbl, bl_font_body(15), 0);
    lv_obj_set_style_text_color(b->acc_profile_lbl, lv_color_hex(BL_TEXT_PRI), 0);
    lv_obj_set_pos(b->acc_profile_lbl, 0, 0);

    b->acc_storage_lbl = lv_label_create(pcard);
    lv_obj_set_width(b->acc_storage_lbl, cw - 28 * sc);
    lv_obj_set_style_text_font(b->acc_storage_lbl, bl_font_body(12), 0);
    lv_obj_set_style_text_color(b->acc_storage_lbl, lv_color_hex(BL_CYAN), 0);
    lv_obj_set_pos(b->acc_storage_lbl, 0, 74 * sc);

    for (int i = 0; i < BILI_ACC_ACT_COUNT; i++) {
        lv_obj_t *r = lv_obj_create(b->acc_cont);
        lv_obj_set_pos(r, pad_x, (150 + i * 62) * sc);
        lv_obj_set_size(r, cw, 52 * sc);
        lv_obj_set_style_bg_color(r, lv_color_hex(BL_BG_CARD), 0);
        lv_obj_set_style_border_color(r, lv_color_hex(BL_BORDER), 0);
        lv_obj_set_style_border_width(r, sc, 0);
        lv_obj_set_style_radius(r, 8 * sc, 0);
        lv_obj_set_style_pad_all(r, 0, 0);
        lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *rl = lv_label_create(r);
        lv_obj_set_style_text_font(rl, bl_font_body(14), 0);
        lv_obj_set_style_text_color(rl, lv_color_hex(BL_TEXT_PRI), 0);
        lv_obj_center(rl);
        b->acc_rows[i] = r;
        b->acc_row_lbls[i] = rl;
    }

    /* Video Detail Screen with Top 16:9 Cover Banner */
    b->det_cont = lv_obj_create(b->root);
    lv_obj_set_pos(b->det_cont, 0, hdr_h + 2 * sc);
    lv_obj_set_size(b->det_cont, W, H - hdr_h - ftr_h - 10 * sc);
    lv_obj_set_style_bg_opa(b->det_cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b->det_cont, 0, 0);
    lv_obj_set_style_pad_all(b->det_cont, 0, 0);
    lv_obj_clear_flag(b->det_cont, LV_OBJ_FLAG_SCROLLABLE);

    int banner_h = (cw * 136) / 336;
    lv_obj_t *bwrap = lv_obj_create(b->det_cont);
    lv_obj_set_pos(bwrap, pad_x, 4 * sc);
    lv_obj_set_size(bwrap, cw, banner_h);
    lv_obj_set_style_border_color(bwrap, lv_color_hex(BL_BORDER), 0);
    lv_obj_set_style_border_width(bwrap, sc, 0);
    lv_obj_set_style_radius(bwrap, 8 * sc, 0);
    lv_obj_set_style_pad_all(bwrap, 0, 0);
    lv_obj_set_style_clip_corner(bwrap, true, 0);
    lv_obj_clear_flag(bwrap, LV_OBJ_FLAG_SCROLLABLE);

    b->det_banner_img = lv_image_create(bwrap);
    lv_obj_set_pos(b->det_banner_img, 0, 0);
    lv_obj_set_size(b->det_banner_img, cw, banner_h);
    lv_image_set_inner_align(b->det_banner_img, LV_IMAGE_ALIGN_STRETCH);
    if (b->banner_buf) {
        lv_image_set_src(b->det_banner_img, &b->banner_dsc);
    }

    b->det_banner_dur = lv_label_create(bwrap);
    lv_obj_align(b->det_banner_dur, LV_ALIGN_BOTTOM_RIGHT, -6 * sc, -6 * sc);
    lv_obj_set_style_text_font(b->det_banner_dur, bl_font_body(12), 0);
    lv_obj_set_style_text_color(b->det_banner_dur, lv_color_hex(0xFFFFFFU), 0);
    lv_obj_set_style_bg_color(b->det_banner_dur, lv_color_hex(0x000000U), 0);
    lv_obj_set_style_bg_opa(b->det_banner_dur, LV_OPA_70, 0);
    lv_obj_set_style_radius(b->det_banner_dur, 4 * sc, 0);
    lv_obj_set_style_pad_hor(b->det_banner_dur, 6 * sc, 0);
    lv_obj_set_style_pad_ver(b->det_banner_dur, 2 * sc, 0);

    int dcard_y = 4 * sc + banner_h + 10 * sc;
    int dcard_h = 132 * sc;
    lv_obj_t *dcard = lv_obj_create(b->det_cont);
    lv_obj_set_pos(dcard, pad_x, dcard_y);
    lv_obj_set_size(dcard, cw, dcard_h);
    lv_obj_set_style_bg_color(dcard, lv_color_hex(BL_BG_CARD), 0);
    lv_obj_set_style_border_color(dcard, lv_color_hex(BL_BORDER), 0);
    lv_obj_set_style_border_width(dcard, sc, 0);
    lv_obj_set_style_radius(dcard, 8 * sc, 0);
    lv_obj_set_style_pad_all(dcard, 8 * sc, 0);
    lv_obj_clear_flag(dcard, LV_OBJ_FLAG_SCROLLABLE);

    b->det_title_lbl = lv_label_create(dcard);
    lv_obj_set_width(b->det_title_lbl, cw - 20 * sc);
    lv_obj_set_height(b->det_title_lbl, 40 * sc);
    lv_label_set_long_mode(b->det_title_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(b->det_title_lbl, bl_font_title(14), 0);
    lv_obj_set_style_text_color(b->det_title_lbl, lv_color_hex(BL_TEXT_PRI), 0);
    lv_obj_set_pos(b->det_title_lbl, 0, 0);

    b->det_meta_lbl = lv_label_create(dcard);
    lv_obj_set_width(b->det_meta_lbl, cw - 20 * sc);
    lv_label_set_long_mode(b->det_meta_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(b->det_meta_lbl, bl_font_body(11), 0);
    lv_obj_set_style_text_color(b->det_meta_lbl, lv_color_hex(BL_CYAN), 0);
    lv_obj_set_pos(b->det_meta_lbl, 0, 44 * sc);

    b->det_desc_lbl = lv_label_create(dcard);
    lv_obj_set_width(b->det_desc_lbl, cw - 20 * sc);
    lv_obj_set_height(b->det_desc_lbl, 48 * sc);
    lv_label_set_long_mode(b->det_desc_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(b->det_desc_lbl, bl_font_body(11), 0);
    lv_obj_set_style_text_color(b->det_desc_lbl, lv_color_hex(BL_TEXT_SEC), 0);
    lv_obj_set_pos(b->det_desc_lbl, 0, 66 * sc);

    int det_toast_y = dcard_y + dcard_h + 6 * sc;
    b->det_toast_lbl = lv_label_create(b->det_cont);
    lv_obj_set_width(b->det_toast_lbl, cw);
    lv_obj_set_style_text_font(b->det_toast_lbl, bl_font_body(12), 0);
    lv_obj_set_style_text_color(b->det_toast_lbl, lv_color_hex(BL_GREEN), 0);
    lv_obj_set_style_text_align(b->det_toast_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(b->det_toast_lbl, pad_x, det_toast_y);

    int det_btn_y0 = det_toast_y + 22 * sc;
    for (int i = 0; i < BILI_DETAIL_ACT_COUNT; i++) {
        lv_obj_t *btn = lv_obj_create(b->det_cont);
        lv_obj_set_pos(btn, pad_x, det_btn_y0 + i * (50 * sc));
        lv_obj_set_size(btn, cw, 44 * sc);
        lv_obj_set_style_bg_color(btn, lv_color_hex(BL_BG_CARD), 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(BL_BORDER), 0);
        lv_obj_set_style_border_width(btn, sc, 0);
        lv_obj_set_style_radius(btn, 8 * sc, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *bl = lv_label_create(btn);
        lv_obj_set_style_text_font(bl, bl_font_body(14), 0);
        lv_obj_set_style_text_color(bl, lv_color_hex(BL_TEXT_PRI), 0);
        lv_obj_center(bl);
        b->det_btns[i] = btn;
        b->det_btn_lbls[i] = bl;
    }

    /* Download Screen */
    b->dl_cont = lv_obj_create(b->root);
    lv_obj_set_pos(b->dl_cont, pad_x, 120 * sc);
    lv_obj_set_size(b->dl_cont, cw, 300 * sc);
    lv_obj_set_style_bg_color(b->dl_cont, lv_color_hex(BL_BG_CARD), 0);
    lv_obj_set_style_border_color(b->dl_cont, lv_color_hex(BL_BORDER), 0);
    lv_obj_set_style_border_width(b->dl_cont, sc, 0);
    lv_obj_set_style_radius(b->dl_cont, 12 * sc, 0);
    lv_obj_set_style_pad_all(b->dl_cont, 16 * sc, 0);
    lv_obj_clear_flag(b->dl_cont, LV_OBJ_FLAG_SCROLLABLE);

    b->dl_title_lbl = lv_label_create(b->dl_cont);
    lv_label_set_long_mode(b->dl_title_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(b->dl_title_lbl, cw - 36 * sc);
    lv_obj_set_style_text_font(b->dl_title_lbl, bl_font_title(16), 0);
    lv_obj_set_style_text_color(b->dl_title_lbl, lv_color_hex(BL_TEXT_PRI), 0);
    lv_obj_set_pos(b->dl_title_lbl, 0, 8 * sc);

    b->dl_bar = lv_bar_create(b->dl_cont);
    lv_obj_set_pos(b->dl_bar, 0, 110 * sc);
    lv_obj_set_size(b->dl_bar, cw - 36 * sc, 18 * sc);
    lv_bar_set_range(b->dl_bar, 0, 100);
    lv_obj_set_style_bg_color(b->dl_bar, lv_color_hex(BL_BG_MAIN), LV_PART_MAIN);
    lv_obj_set_style_bg_color(b->dl_bar, lv_color_hex(BL_PINK), LV_PART_INDICATOR);

    b->dl_info_lbl = lv_label_create(b->dl_cont);
    lv_label_set_long_mode(b->dl_info_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(b->dl_info_lbl, cw - 36 * sc);
    lv_obj_set_style_text_font(b->dl_info_lbl, bl_font_body(13), 0);
    lv_obj_set_style_text_color(b->dl_info_lbl, lv_color_hex(BL_TEXT_SEC), 0);
    lv_obj_set_pos(b->dl_info_lbl, 0, 146 * sc);

    /* Rolling Danmaku Label Pool */
    for (int i = 0; i < BILI_DM_POOL_SIZE; i++) {
        lv_obj_t *dl = lv_label_create(b->root);
        lv_obj_set_style_text_font(dl, bl_font_body(16), 0);
        lv_obj_set_style_text_color(dl, lv_color_hex(0xFFFFFFU), 0);
        lv_obj_set_style_bg_color(dl, lv_color_hex(0x000000U), 0);
        lv_obj_set_style_bg_opa(dl, LV_OPA_40, 0);
        lv_obj_set_style_radius(dl, 4 * sc, 0);
        lv_obj_set_style_pad_hor(dl, 5 * sc, 0);
        lv_obj_set_style_pad_ver(dl, sc, 0);
        lv_obj_add_flag(dl, LV_OBJ_FLAG_HIDDEN);
        b->dm_slots[i].lbl = dl;
    }

    /* Play Top Bar */
    b->play_top_bar = lv_obj_create(b->root);
    lv_obj_set_style_bg_color(b->play_top_bar, lv_color_hex(0x0B1018U), 0);
    lv_obj_set_style_bg_opa(b->play_top_bar, LV_OPA_70, 0);
    lv_obj_set_style_border_width(b->play_top_bar, 0, 0);
    lv_obj_set_style_radius(b->play_top_bar, 0, 0);
    lv_obj_set_style_pad_all(b->play_top_bar, 0, 0);
    lv_obj_clear_flag(b->play_top_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b->play_top_bar, LV_OBJ_FLAG_HIDDEN);

    b->play_top_lbl = lv_label_create(b->play_top_bar);
    lv_label_set_long_mode(b->play_top_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(b->play_top_lbl, bl_font_body(13), 0);
    lv_obj_set_style_text_color(b->play_top_lbl, lv_color_hex(BL_TEXT_PRI), 0);
    lv_obj_set_pos(b->play_top_lbl, 12 * sc, 9 * sc);

    /* Play Bottom Bar + Progress + Pause Toolbar */
    b->play_btm_bar = lv_obj_create(b->root);
    lv_obj_set_style_bg_color(b->play_btm_bar, lv_color_hex(0x0B1018U), 0);
    lv_obj_set_style_bg_opa(b->play_btm_bar, LV_OPA_80, 0);
    lv_obj_set_style_border_width(b->play_btm_bar, 0, 0);
    lv_obj_set_style_radius(b->play_btm_bar, 0, 0);
    lv_obj_set_style_pad_all(b->play_btm_bar, 0, 0);
    lv_obj_clear_flag(b->play_btm_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b->play_btm_bar, LV_OBJ_FLAG_HIDDEN);

    b->play_prog_bar = lv_bar_create(b->play_btm_bar);
    lv_bar_set_range(b->play_prog_bar, 0, 1000);
    lv_obj_set_style_bg_color(b->play_prog_bar, lv_color_hex(0x334155U), LV_PART_MAIN);
    lv_obj_set_style_bg_color(b->play_prog_bar, lv_color_hex(BL_PINK), LV_PART_INDICATOR);

    b->play_time_lbl = lv_label_create(b->play_btm_bar);
    lv_obj_set_style_text_font(b->play_time_lbl, bl_font_body(12), 0);
    lv_obj_set_style_text_color(b->play_time_lbl, lv_color_hex(BL_TEXT_PRI), 0);

    b->play_hint_lbl = lv_label_create(b->play_btm_bar);
    lv_obj_set_style_text_font(b->play_hint_lbl, bl_font_body(11), 0);
    lv_obj_set_style_text_color(b->play_hint_lbl, lv_color_hex(BL_TEXT_SEC), 0);

    for (int i = 0; i < BILI_PLAY_BTN_COUNT; i++) {
        lv_obj_t *pb = lv_obj_create(b->play_btm_bar);
        lv_obj_set_style_bg_color(pb, lv_color_hex(BL_BG_CARD), 0);
        lv_obj_set_style_border_color(pb, lv_color_hex(BL_BORDER), 0);
        lv_obj_set_style_border_width(pb, sc, 0);
        lv_obj_set_style_radius(pb, 6 * sc, 0);
        lv_obj_set_style_pad_all(pb, 0, 0);
        lv_obj_clear_flag(pb, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(pb, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *pl = lv_label_create(pb);
        lv_obj_set_style_text_font(pl, bl_font_body(12), 0);
        lv_obj_set_style_text_color(pl, lv_color_hex(BL_TEXT_PRI), 0);
        lv_obj_center(pl);
        b->play_btns[i] = pb;
        b->play_btn_lbls[i] = pl;
    }

    b->play_toast_lbl = lv_label_create(b->root);
    lv_obj_set_style_text_font(b->play_toast_lbl, bl_font_body(15), 0);
    lv_obj_set_style_text_color(b->play_toast_lbl, lv_color_hex(BL_GREEN), 0);
    lv_obj_set_style_bg_color(b->play_toast_lbl, lv_color_hex(0x0B1018U), 0);
    lv_obj_set_style_bg_opa(b->play_toast_lbl, LV_OPA_80, 0);
    lv_obj_set_style_radius(b->play_toast_lbl, 8 * sc, 0);
    lv_obj_set_style_pad_hor(b->play_toast_lbl, 14 * sc, 0);
    lv_obj_set_style_pad_ver(b->play_toast_lbl, 8 * sc, 0);
    lv_obj_add_flag(b->play_toast_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Footer */
    b->footer_lbl = lv_label_create(b->root);
    lv_obj_set_style_text_font(b->footer_lbl, bl_font_body(11), 0);
    lv_obj_set_style_text_color(b->footer_lbl, lv_color_hex(BL_TEXT_MUTED), 0);
    lv_obj_align(b->footer_lbl, LV_ALIGN_BOTTOM_MID, 0, -8 * sc);
}

static void bili_exit_play_to_detail(bili_ctx_t *b)
{
    if (b->mp_active) {
        vp_mp_stop(&b->mp);
        vp_mp_destroy(&b->mp);
        b->mp_active = false;
    }
    bili_dm_clear(b);
    b->play_toolbar = false;
    b->play_landscape = false;
    ui_host_set_landscape(false);
    b->scr = BILI_SCR_DETAIL;
    atomic_store(&b->ui_dirty, 1);
}

/* ---------- Main App Entry ---------- */

int app_bilibili_main(void)
{
    bili_ctx_t *b = (bili_ctx_t *)calloc(1, sizeof(*b));
    if (!b) return -1;

    /* Allocate 4 cover thumbnail buffers (33 KiB each) + 1 detail banner (91 KiB) */
    for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
        b->thumb_bufs[i] = (uint16_t *)malloc((size_t)BILI_THUMB_W * BILI_THUMB_H * sizeof(uint16_t));
        bili_fill_placeholder(b->thumb_bufs[i], BILI_THUMB_W, BILI_THUMB_H);
        if (b->thumb_bufs[i]) {
            bili_init_img_dsc(&b->thumb_dsc[i], b->thumb_bufs[i], BILI_THUMB_W, BILI_THUMB_H);
        }
    }
    b->banner_buf = (uint16_t *)malloc((size_t)BILI_BANNER_W * BILI_BANNER_H * sizeof(uint16_t));
    bili_fill_placeholder(b->banner_buf, BILI_BANNER_W, BILI_BANNER_H);
    if (b->banner_buf) {
        bili_init_img_dsc(&b->banner_dsc, b->banner_buf, BILI_BANNER_W, BILI_BANNER_H);
    }

    b->qn_idx = 1;
    b->actual_qn_idx = 1;
    b->dm_enabled = true;
    b->cur_tab = BILI_TAB_POPULAR;
    b->tab_cursor = BILI_TAB_POPULAR;
    b->page_num = 1;
    atomic_store(&b->stop_req, 0);
    atomic_store(&b->dl_cancel, 0);

    usb_svc_mode_t saved_usb = USB_SVC_MODE_MTP;
    (void)usb_service_enter_temp_rndis(&saved_usb);
    bili_refresh_cache_storage(b);

    b->logged_in = bili_load_cookie(b);
    b->scr = b->logged_in ? BILI_SCR_FEED : BILI_SCR_QR;
    if (b->logged_in) {
        b->cur_tab = BILI_TAB_RCMD;
        b->tab_cursor = BILI_TAB_RCMD;
    }
    snprintf(b->status_msg, sizeof(b->status_msg), "等待 RNDIS 网络与隧道就绪...");

    hal_input_t in;
    hal_input_init(&in);
    bili_build_ui(b);
    bili_refresh_ui(b);

    (void)xTaskCreate(bili_net_task, "bili_tls", 12288, b, 3, &b->net_task);

    bool initial_triggered = false;
    bool qr_retried = false;
    uint64_t t_start = bsp_timer_get_us64();
    uint64_t t_link_up = 0;
    uint64_t t_qr_retry_at = 0;
    uint64_t last_poll_us = 0;
    uint64_t last_dl_ui_us = 0;
    uint64_t last_play_tick_us = t_start;
    uint64_t last_hud_tick_us = 0;
    bool running = true;

    while (running && !hal_freertos_stop_requested()) {
        uint64_t now = bsp_timer_get_us64();

        if (!initial_triggered) {
            net_status_t ns;
            net_service_get_status(&ns);
            if (ns.link_up && t_link_up == 0ULL) t_link_up = now;
            bool ready = net_tunnel_has_peer() ||
                         (t_link_up != 0ULL && (now - t_link_up) >= 2200000ULL && ns.rx_packets >= 2U);
            if (ready || (now - t_start) > 4500000ULL) {
                initial_triggered = true;
                atomic_store(&b->job, b->logged_in ? BILI_JOB_FETCH_NAV : BILI_JOB_QR_GEN);
                t_qr_retry_at = now + 3500000ULL;
            }
        } else if (!qr_retried && b->scr == BILI_SCR_QR && !b->qr_key[0] &&
                   !atomic_load(&b->job_busy) && t_qr_retry_at != 0ULL && now >= t_qr_retry_at) {
            qr_retried = true;
            atomic_store(&b->job, BILI_JOB_QR_GEN);
        }

        if (b->scr == BILI_SCR_QR && b->qr_key[0] &&
            !atomic_load(&b->job_busy) && (now - last_poll_us) >= 2500000ULL) {
            last_poll_us = now;
            atomic_store(&b->job, BILI_JOB_QR_POLL);
        }

        if (b->scr == BILI_SCR_DOWNLOAD) {
            int dr = atomic_exchange(&b->dl_ready, 0);
            if (dr == 1 && !atomic_load(&b->dl_cancel)) {
                uint32_t mp_w = DISP_SAFE_WIDTH, mp_h = DISP_SAFE_HEIGHT;
                bsp_disp_get_safe_size(&mp_w, &mp_h);
                if (vp_mp_init(&b->mp, NULL, (int)mp_w, (int)mp_h) == 0 &&
                    vp_mp_play_video(&b->mp, b->cache_vfs_path) == 0) {
                    vp_mp_set_rotation(&b->mp, 90);
                    b->play_landscape = true;
                    ui_host_set_landscape(true);
                    b->mp_active = true;
                    b->play_toolbar = false;
                    b->play_btn_sel = 0;
                    b->hud_hide_at_us = now + 3800000ULL;
                    bili_dm_clear(b);
                    bili_dm_resync_idx(b, 0U);
                    b->scr = BILI_SCR_PLAY;
                    atomic_store(&b->ui_dirty, 1);
                } else {
                    vp_mp_destroy(&b->mp);
                    snprintf(b->status_msg, sizeof(b->status_msg),
                             "MP4 非 H.264 或解码打开失败，按 KEY4 返回");
                    atomic_store(&b->ui_dirty, 1);
                }
            } else if (now - last_dl_ui_us >= 250000ULL) {
                last_dl_ui_us = now;
                atomic_store(&b->ui_dirty, 1);
            }
        }

        if (b->scr == BILI_SCR_PLAY && b->mp_active) {
            uint32_t dt_ms = (uint32_t)((now - last_play_tick_us) / 1000ULL);
            if (dt_ms >= 30U) {
                if (dt_ms > 200U) dt_ms = 33U;
                last_play_tick_us = now;
                uint32_t pos_ms = vp_mp_get_position_ms(&b->mp);
                bool paused = vp_mp_get_paused(&b->mp);
                bili_dm_tick(b, pos_ms, dt_ms, paused);
            }
            if (now - last_hud_tick_us >= 250000ULL) {
                last_hud_tick_us = now;
                bili_refresh_play_hud(b, now);
            }
        } else {
            last_play_tick_us = now;
        }

        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;

            if (b->scr == BILI_SCR_QR) {
                if (ev.key == HAL_KEY_2) {
                    b->scr = BILI_SCR_FEED;
                    b->cur_tab = BILI_TAB_POPULAR;
                    b->tab_cursor = BILI_TAB_POPULAR;
                    b->feed_focus_tabs = false;
                    b->page_num = 1;
                    atomic_store(&b->job, BILI_JOB_FETCH_TAB);
                    atomic_store(&b->ui_dirty, 1);
                } else if (ev.key == HAL_KEY_3 && !atomic_load(&b->job_busy)) {
                    atomic_store(&b->job, BILI_JOB_QR_GEN);
                } else if (ev.key == HAL_KEY_4) {
                    running = false;
                    break;
                }
            } else if (b->scr == BILI_SCR_FEED || b->scr == BILI_SCR_ACCOUNT) {
                if (b->feed_focus_tabs) {
                    if (ev.key == HAL_KEY_1) {
                        b->tab_cursor = (b->tab_cursor + BILI_TAB_COUNT - 1) % BILI_TAB_COUNT;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_2) {
                        b->tab_cursor = (b->tab_cursor + 1) % BILI_TAB_COUNT;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_3) {
                        b->cur_tab = b->tab_cursor;
                        b->feed_focus_tabs = false;
                        b->page_num = 1;
                        b->sel_idx = 0;
                        b->grid_page_start = 0;
                        b->acc_sel = 0;
                        b->scr = (b->cur_tab == BILI_TAB_ACCOUNT) ? BILI_SCR_ACCOUNT : BILI_SCR_FEED;
                        atomic_store(&b->job, BILI_JOB_FETCH_TAB);
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_4) {
                        running = false;
                        break;
                    }
                } else if (b->scr == BILI_SCR_FEED) {
                    int total_rows = (b->item_count > 0) ? (b->item_count + 1) : 1;
                    if (ev.key == HAL_KEY_1) {
                        b->sel_idx = (b->sel_idx + total_rows - 1) % total_rows;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_2) {
                        b->sel_idx = (b->sel_idx + 1) % total_rows;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_3) {
                        if (b->sel_idx < b->item_count) {
                            const bili_video_item_t *v = &b->items[b->sel_idx];
                            memset(&b->detail, 0, sizeof(b->detail));
                            snprintf(b->detail.bvid, sizeof(b->detail.bvid), "%s", v->bvid);
                            b->detail.cid = v->cid;
                            snprintf(b->detail.title, sizeof(b->detail.title), "%s", v->title);
                            snprintf(b->detail.author, sizeof(b->detail.author), "%s", v->author);
                            snprintf(b->detail.pic, sizeof(b->detail.pic), "%s", v->pic);
                            b->detail.duration_s = v->duration_s;
                            b->detail.views = v->views;
                            b->detail.likes = v->likes;
                            b->detail_loaded = false;
                            b->detail_sel = 0;
                            b->action_toast[0] = '\0';

                            /* Instant preview: upscale card thumbnail into detail banner right away! */
                            int slot = b->sel_idx - b->grid_page_start;
                            b->banner_bvid[0] = '\0';
                            if (slot >= 0 && slot < BILI_FEED_VISIBLE &&
                                b->thumb_bufs[slot] && b->banner_buf &&
                                atomic_load(&b->thumb_ready[slot]) == 1) {
                                bili_scale_rgb565(b->thumb_bufs[slot], BILI_THUMB_W, BILI_THUMB_H,
                                                  b->banner_buf, BILI_BANNER_W, BILI_BANNER_H);
                            } else {
                                bili_fill_placeholder(b->banner_buf, BILI_BANNER_W, BILI_BANNER_H);
                            }
                            b->scr = BILI_SCR_DETAIL;
                            atomic_store(&b->job, BILI_JOB_FETCH_DETAIL);
                            atomic_store(&b->ui_dirty, 1);
                        } else {
                            if (b->item_count > 0) b->page_num++;
                            atomic_store(&b->job, BILI_JOB_FETCH_TAB);
                            atomic_store(&b->ui_dirty, 1);
                        }
                    } else if (ev.key == HAL_KEY_4) {
                        b->feed_focus_tabs = true;
                        b->tab_cursor = b->cur_tab;
                        atomic_store(&b->ui_dirty, 1);
                    }
                } else {
                    if (ev.key == HAL_KEY_1) {
                        b->acc_sel = (b->acc_sel + BILI_ACC_ACT_COUNT - 1) % BILI_ACC_ACT_COUNT;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_2) {
                        b->acc_sel = (b->acc_sel + 1) % BILI_ACC_ACT_COUNT;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (ev.key == HAL_KEY_3) {
                        if (b->acc_sel == 0) {
                            b->qn_idx = (b->qn_idx + 1) % 3;
                            atomic_store(&b->ui_dirty, 1);
                        } else if (b->acc_sel == 1) {
                            b->dm_enabled = !b->dm_enabled;
                            atomic_store(&b->ui_dirty, 1);
                        } else if (b->acc_sel == 2) {
                            bili_clear_cookie(b);
                            b->qr_url[0] = '\0';
                            b->qr_key[0] = '\0';
                            b->scr = BILI_SCR_QR;
                            atomic_store(&b->job, BILI_JOB_QR_GEN);
                            atomic_store(&b->ui_dirty, 1);
                        } else if (b->acc_sel == 3) {
                            running = false;
                            break;
                        }
                    } else if (ev.key == HAL_KEY_4) {
                        b->feed_focus_tabs = true;
                        b->tab_cursor = b->cur_tab;
                        atomic_store(&b->ui_dirty, 1);
                    }
                }
            } else if (b->scr == BILI_SCR_DETAIL) {
                if (ev.key == HAL_KEY_1) {
                    b->detail_sel = (b->detail_sel + BILI_DETAIL_ACT_COUNT - 1) % BILI_DETAIL_ACT_COUNT;
                    atomic_store(&b->ui_dirty, 1);
                } else if (ev.key == HAL_KEY_2) {
                    b->detail_sel = (b->detail_sel + 1) % BILI_DETAIL_ACT_COUNT;
                    atomic_store(&b->ui_dirty, 1);
                } else if (ev.key == HAL_KEY_3) {
                    if (b->detail_sel == 0) {
                        b->scr = BILI_SCR_DOWNLOAD;
                        atomic_store(&b->dl_cancel, 0);
                        atomic_store(&b->job, BILI_JOB_DL_VIDEO);
                        atomic_store(&b->ui_dirty, 1);
                    } else if (b->detail_sel == 1) {
                        b->qn_idx = (b->qn_idx + 1) % 3;
                        atomic_store(&b->ui_dirty, 1);
                    } else if (b->detail_sel == 2 && !atomic_load(&b->job_busy)) {
                        atomic_store(&b->job, BILI_JOB_ACTION_LIKE);
                    } else if (b->detail_sel == 3 && !atomic_load(&b->job_busy)) {
                        atomic_store(&b->job, BILI_JOB_ACTION_COIN);
                    } else if (b->detail_sel == 4 && !atomic_load(&b->job_busy)) {
                        atomic_store(&b->job, BILI_JOB_ACTION_TOVIEW);
                    }
                } else if (ev.key == HAL_KEY_4) {
                    b->scr = BILI_SCR_FEED;
                    atomic_store(&b->ui_dirty, 1);
                }
            } else if (b->scr == BILI_SCR_DOWNLOAD) {
                if (ev.key == HAL_KEY_4) {
                    atomic_store(&b->dl_cancel, 1);
                    atomic_store(&b->dl_ready, 0);
                    net_tcp_close();
                    b->scr = BILI_SCR_DETAIL;
                    atomic_store(&b->ui_dirty, 1);
                }
            } else if (b->scr == BILI_SCR_PLAY) {
                if (!b->play_toolbar) {
                    if (ev.key == HAL_KEY_1 && b->mp_active) {
                        uint32_t pos = vp_mp_get_position_ms(&b->mp);
                        uint32_t target = (pos > 10000U) ? (pos - 10000U) : 0U;
                        (void)vp_mp_seek_ms(&b->mp, target);
                        bili_dm_clear(b);
                        bili_dm_resync_idx(b, target);
                        b->hud_hide_at_us = now + 3500000ULL;
                        bili_refresh_play_hud(b, now);
                    } else if (ev.key == HAL_KEY_2 && b->mp_active) {
                        uint32_t pos = vp_mp_get_position_ms(&b->mp);
                        uint32_t dur = vp_mp_get_duration_ms(&b->mp);
                        uint32_t target = pos + 10000U;
                        if (dur > 2000U && target > dur - 1000U) target = dur - 1000U;
                        (void)vp_mp_seek_ms(&b->mp, target);
                        bili_dm_clear(b);
                        bili_dm_resync_idx(b, target);
                        b->hud_hide_at_us = now + 3500000ULL;
                        bili_refresh_play_hud(b, now);
                    } else if (ev.key == HAL_KEY_3 && b->mp_active) {
                        vp_mp_set_paused(&b->mp, true);
                        b->play_toolbar = true;
                        b->play_btn_sel = 0;
                        bili_refresh_play_hud(b, now);
                    } else if (ev.key == HAL_KEY_4) {
                        bili_exit_play_to_detail(b);
                    }
                } else {
                    if (ev.key == HAL_KEY_1) {
                        b->play_btn_sel = (b->play_btn_sel + BILI_PLAY_BTN_COUNT - 1) % BILI_PLAY_BTN_COUNT;
                        bili_refresh_play_hud(b, now);
                    } else if (ev.key == HAL_KEY_2) {
                        b->play_btn_sel = (b->play_btn_sel + 1) % BILI_PLAY_BTN_COUNT;
                        bili_refresh_play_hud(b, now);
                    } else if (ev.key == HAL_KEY_3) {
                        if (b->play_btn_sel == 0) {
                            vp_mp_set_paused(&b->mp, false);
                            b->play_toolbar = false;
                            b->hud_hide_at_us = now + 2200000ULL;
                            bili_refresh_play_hud(b, now);
                        } else if (b->play_btn_sel == 1) {
                            b->play_landscape = !b->play_landscape;
                            vp_mp_set_rotation(&b->mp, b->play_landscape ? 90 : 0);
                            bili_dm_clear(b);
                            ui_host_set_landscape(b->play_landscape);
                            bili_refresh_play_hud(b, now);
                        } else if (b->play_btn_sel == 2) {
                            b->dm_enabled = !b->dm_enabled;
                            if (!b->dm_enabled) bili_dm_clear(b);
                            else bili_dm_resync_idx(b, vp_mp_get_position_ms(&b->mp));
                            bili_refresh_play_hud(b, now);
                        } else if (b->play_btn_sel == 3 && !atomic_load(&b->job_busy)) {
                            atomic_store(&b->job, BILI_JOB_ACTION_LIKE);
                        } else if (b->play_btn_sel == 4 && !atomic_load(&b->job_busy)) {
                            atomic_store(&b->job, BILI_JOB_ACTION_COIN);
                        } else if (b->play_btn_sel == 5) {
                            bili_exit_play_to_detail(b);
                        }
                    } else if (ev.key == HAL_KEY_4) {
                        vp_mp_set_paused(&b->mp, false);
                        b->play_toolbar = false;
                        b->hud_hide_at_us = now + 2000000ULL;
                        bili_refresh_play_hud(b, now);
                    }
                }
            }
        }

        if (atomic_exchange(&b->ui_dirty, 0)) {
            bili_refresh_ui(b);
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    if (b->mp_active) {
        vp_mp_stop(&b->mp);
        vp_mp_destroy(&b->mp);
        b->mp_active = false;
    }
    ui_host_set_landscape(false);
    atomic_store(&b->dl_cancel, 1);
    atomic_store(&b->stop_req, 1);
    net_tcp_close();
    for (int i = 0; i < 60 && b->net_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    (void)f_unlink(BILI_CACHE_SD_FF);
    (void)f_unlink(BILI_CACHE_FLASH_FF);
    bsp_disp_video_enable(false);
    hal_input_destroy(&in);
    usb_service_restore_temp_mode(saved_usb);
    for (int i = 0; i < BILI_FEED_VISIBLE; i++) {
        if (b->thumb_bufs[i]) free(b->thumb_bufs[i]);
    }
    if (b->banner_buf) free(b->banner_buf);
    free(b);
    return 0;
}
