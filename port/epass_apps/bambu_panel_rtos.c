/*
 * ArkEPass FreeRTOS Next — "拓竹副屏" (Universal Bambu Lab Printer Monitor)
 *
 * Cross-hardware optional .epapp (works seamlessly on BOTH 360x640 Pass AND
 * 800x1280 ArkEPass B0.1 10-inch electronic price tag):
 *   - 100% compatible with buildroot-epass-b01 `bambulab.txt` config
 *   - Built-in MQTT 3.1.1 over mbedTLS (:8883) with LAN -> Cloud auto-fallback
 *   - A1 / A1 mini / P1P / P1S TLS (:6000) live JPEG camera stream (ch 1)
 *   - Works over zero-firewall USB RNDIS Reverse Tunnel (:9002) OR direct LwIP
 *   - Responsive Portrait Dashboard + Landscape Full-Screen Camera + Floating HUD
 *   - Instant animated Mock demo mode when unconfigured
 *
 * Controls:
 *   Portrait:  KEY1 = 暂停/继续打印   KEY2 = 切换照明/速度   KEY3 = 横屏全屏相机   KEY4 = 退出
 *   Landscape: KEY1 = 暂停/继续打印   KEY2 = 移动浮窗四角     KEY3 = 返回竖屏面板   KEY4 = 退出
 */

#include <ctype.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "FreeRTOS.h"
#include "semphr.h"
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

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ssl.h"

#include "bambu_proto.h"

extern bool hal_freertos_stop_requested(void);
extern unsigned char *stbi_load_from_memory(
    const unsigned char *buffer, int len, int *x, int *y, int *channels_in_file, int desired_channels);
extern void stbi_image_free(void *retval_from_stbi_load);

/* Hardware entropy source for mbedTLS CTR-DRBG on bare-metal ARM926 */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    uint32_t s = (uint32_t)bsp_timer_get_us64() ^ ((uint32_t)bsp_lradc_read_raw() << 16) ^ 0x5BA1B001U;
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

/* Sable Ops + Bambu Lab Mint palette */
#define BM_BG_MAIN    0x090E14U
#define BM_BG_HDR     0x0E1620U
#define BM_BG_CARD    0x121C27U
#define BM_BG_CARD2   0x182534U
#define BM_BORDER     0x233447U
#define BM_MINT       0x22C55EU
#define BM_MINT_HI    0x4ADE80U
#define BM_MINT_DARK  0x0E3A24U
#define BM_CYAN       0x38BDF8U
#define BM_ORANGE     0xFB923CU
#define BM_AMBER      0xFBBF24U
#define BM_RED        0xF87171U
#define BM_TEXT_PRI   0xF1F5F9U
#define BM_TEXT_SEC   0x94A3B8U
#define BM_TEXT_MUTED 0x64748BU

#define BM_CMD_NONE        0
#define BM_CMD_TOGGLE_RUN  1
#define BM_CMD_TOGGLE_LIT  2
#define BM_CMD_NEXT_SPD    3

typedef struct {
    int        ch;
    atomic_int *stop_req;
    uint32_t   recv_timeout_ms;
} bm_bio_ctx_t;

typedef struct {
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context  entropy;
    bm_bio_ctx_t             bio;
    bool                     open;
} bm_tls_t;

typedef struct {
    atomic_int        stop_req;
    atomic_int        pending_cmd;
    atomic_int        state_dirty;
    atomic_int        cam_dirty;
    atomic_uint       cam_frames;
    atomic_int        mqtt_handshaking;

    SemaphoreHandle_t lock;
    TaskHandle_t      mqtt_task;
    TaskHandle_t      cam_task;

    uint32_t          phys_w;
    uint32_t          phys_h;
    bool              big_screen;  /* true on B0.1 800x1280 */
    bool              landscape;
    int               hud_corner;  /* 0=TR, 1=TL, 2=BR, 3=BL */

    bambu_cfg_t       cfg;
    bambu_state_t     st;
    char              conn_note[64];
    char              cam_note[64];
    char              toast_msg[64];
    uint64_t          toast_until_us;

    /* Camera RGB565 frame buffer (protected by lock) */
    uint16_t         *cam_fb;
    uint32_t          cam_w;
    uint32_t          cam_h;
    int               cam_lv_scale; /* 256 = 1x, 512 = 2x */
    lv_image_dsc_t    cam_dsc;

    /* Mock animation state */
    uint32_t          mock_tick;

    /* Active LVGL UI widgets (rebuilt cleanly on Portrait <-> Landscape) */
    lv_obj_t         *root;
    lv_obj_t         *cam_img;
    lv_obj_t         *cam_badge_lbl;
    lv_obj_t         *hdr_name_lbl;
    lv_obj_t         *hdr_conn_pill;
    lv_obj_t         *hdr_conn_lbl;
    lv_obj_t         *pct_lbl;
    lv_obj_t         *state_pill;
    lv_obj_t         *state_lbl;
    lv_obj_t         *subtask_lbl;
    lv_obj_t         *meta_lbl;
    lv_obj_t         *prog_bar;
    lv_obj_t         *noz_val_lbl;
    lv_obj_t         *noz_bar;
    lv_obj_t         *bed_val_lbl;
    lv_obj_t         *bed_bar;
    lv_obj_t         *chm_val_lbl;
    lv_obj_t         *spd_val_lbl;
    lv_obj_t         *ams_dots[BAMBU_MAX_AMS_TRAYS];
    lv_obj_t         *ams_lbls[BAMBU_MAX_AMS_TRAYS];
    lv_obj_t         *hud_card;
    lv_obj_t         *toast_pill;
    lv_obj_t         *toast_lbl;
} bambu_ctx_t;

static const lv_font_t *bm_ftitle(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *bm_fbody(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz);
    return f ? f : lv_font_get_default();
}

static inline uint16_t rgb888_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/* ---------- Config Loader (1:/assets/bambulab.txt -> 0:/assets/bambulab.txt -> 1:/bambulab.txt) ---------- */

static void bambu_load_config(bambu_cfg_t *cfg)
{
    bambu_cfg_defaults(cfg);
    static const char *const k_paths[] = {
        "1:/assets/bambulab.txt",
        "0:/assets/bambulab.txt",
        "1:/bambulab.txt",
        "0:/bambulab.txt",
    };
    FIL f;
    for (size_t i = 0; i < sizeof(k_paths) / sizeof(k_paths[0]); i++) {
        if (f_open(&f, k_paths[i], FA_READ) == FR_OK) {
            FSIZE_t sz = f_size(&f);
            if (sz > 0 && sz < 8192U) {
                char *buf = (char *)calloc(1, (size_t)sz + 1U);
                if (buf) {
                    UINT br = 0;
                    if (f_read(&f, buf, (UINT)sz, &br) == FR_OK && br > 0U) {
                        buf[br] = '\0';
                        bambu_cfg_parse_text(cfg, buf);
                        printf("[bambu] loaded %s (mode=%d ip=%s model=%s)\n",
                               k_paths[i], (int)cfg->mode, cfg->printer_ip, cfg->printer_model);
                    }
                    free(buf);
                }
            }
            f_close(&f);
            return;
        }
    }

    /* First run: create editable template on Flash so user can edit via MTP or Toolbox */
    (void)f_mkdir("1:/assets");
    if (f_open(&f, "1:/assets/bambulab.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        const char *tpl = bambu_cfg_default_template();
        UINT bw = 0;
        (void)f_write(&f, tpl, (UINT)strlen(tpl), &bw);
        f_close(&f);
        printf("[bambu] created default template 1:/assets/bambulab.txt\n");
    }
}

/* ---------- Dual-Channel Reverse Tunnel + mbedTLS Helper ---------- */

static int bm_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    bm_bio_ctx_t *bc = (bm_bio_ctx_t *)ctx;
    if (bc->stop_req && atomic_load(bc->stop_req)) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    int r = net_tcp_send_ch(bc->ch, buf, len, 5000U);
    if (r <= 0) {
        printf("[bambu] ch%d bio_send(len=%u) failed rc=%d\n", bc->ch, (unsigned)len, r);
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return r;
}

static int bm_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    bm_bio_ctx_t *bc = (bm_bio_ctx_t *)ctx;
    if (bc->stop_req && atomic_load(bc->stop_req)) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    int r = net_tcp_recv_ch(bc->ch, buf, len, bc->recv_timeout_ms);
    if (r == -2) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (r < 0) {
        printf("[bambu] ch%d bio_recv(len=%u,tmo=%lu) failed rc=%d\n",
               bc->ch, (unsigned)len, (unsigned long)bc->recv_timeout_ms, r);
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return r;
}

static int bm_tcp_dial(int ch, const char *host, uint16_t port)
{
    uint64_t t0 = bsp_timer_get_us64();
    char wip[20];
    bool wifi_up = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0);
    bool has_tun = net_tunnel_has_peer();

    if (has_tun || !wifi_up) {
        if (net_tunnel_acquire_ch(ch, 2500U) == 0) {
            char req[256];
            int n = snprintf(req, sizeof(req),
                             "CONNECT %s:%u HTTP/1.1\r\nHost: %s:%u\r\n\r\n",
                             host, (unsigned)port, host, (unsigned)port);
            if (net_tcp_send_ch(ch, (const uint8_t *)req, (size_t)n, 3000U) == n) {
                char resp[128];
                size_t rlen = 0;
                bool ok = false;
                while (rlen + 1U < sizeof(resp)) {
                    int r = net_tcp_recv_ch(ch, (uint8_t *)resp + rlen, 1U, 4000U);
                    if (r <= 0) break;
                    rlen++;
                    resp[rlen] = '\0';
                    if (rlen >= 4U && strcmp(resp + rlen - 4U, "\r\n\r\n") == 0) {
                        ok = (strstr(resp, " 200 ") != NULL);
                        break;
                    }
                }
                if (ok) {
                    printf("[bambu] ch%d dial %s:%u via tunnel ok (%lums)\n",
                           ch, host, (unsigned)port,
                           (unsigned long)((bsp_timer_get_us64() - t0) / 1000ULL));
                    return 0;
                }
            }
            net_tcp_close_ch(ch);
        }
    }

    int rc = net_tcp_connect_ch(ch, host, port, 5000U);
    printf("[bambu] ch%d dial %s:%u direct(%s) rc=%d (%lums)\n",
           ch, host, (unsigned)port, wifi_up ? wip : "rndis", rc,
           (unsigned long)((bsp_timer_get_us64() - t0) / 1000ULL));
    return rc;
}

static int bm_tls_open(bm_tls_t *t, int ch, atomic_int *stop_req,
                       const char *host, uint16_t port, uint32_t recv_tmo_ms)
{
    memset(t, 0, sizeof(*t));
    t->bio.ch = ch;
    t->bio.stop_req = stop_req;
    /* Use generous recv timeout during TLS handshake (soft crypto on ARM926 + Wi-Fi RTT),
     * then restore caller's recv_tmo_ms once handshake succeeds. */
    t->bio.recv_timeout_ms = (recv_tmo_ms > 8000U) ? recv_tmo_ms : 8000U;

    if (bm_tcp_dial(ch, host, port) != 0) return -1;

    uint64_t t_hs = bsp_timer_get_us64();
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_ctr_drbg_init(&t->drbg);
    mbedtls_entropy_init(&t->entropy);

    const char *pers = "arkepass_bambu";
    if (mbedtls_ctr_drbg_seed(&t->drbg, mbedtls_entropy_func, &t->entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0) {
        goto fail;
    }
    if (mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        goto fail;
    }
    mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &t->drbg);
    if (mbedtls_ssl_setup(&t->ssl, &t->conf) != 0) goto fail;
    /* Set SNI only for hostnames (skip numeric IPs if needed, harmless either way) */
    if (!isdigit((unsigned char)host[0])) {
        (void)mbedtls_ssl_set_hostname(&t->ssl, host);
    }
    mbedtls_ssl_set_bio(&t->ssl, &t->bio, bm_bio_send, bm_bio_recv, NULL);

    int ret;
    while ((ret = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            printf("[bambu] ch%d TLS handshake(%s:%u) failed: -0x%04X state=%d (%lums)\n",
                   ch, host, (unsigned)port, (unsigned)(-ret), (int)t->ssl.state,
                   (unsigned long)((bsp_timer_get_us64() - t_hs) / 1000ULL));
            goto fail;
        }
        if (stop_req && atomic_load(stop_req)) goto fail;
    }
    t->bio.recv_timeout_ms = recv_tmo_ms;
    t->open = true;
    printf("[bambu] ch%d TLS handshake(%s:%u) ok (%lums, cipher=%s)\n",
           ch, host, (unsigned)port,
           (unsigned long)((bsp_timer_get_us64() - t_hs) / 1000ULL),
           mbedtls_ssl_get_ciphersuite(&t->ssl));
    return 0;

fail:
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_ctr_drbg_free(&t->drbg);
    mbedtls_entropy_free(&t->entropy);
    net_tcp_close_ch(ch);
    return -2;
}

static void bm_tls_close(bm_tls_t *t)
{
    if (!t->open) return;
    (void)mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_ctr_drbg_free(&t->drbg);
    mbedtls_entropy_free(&t->entropy);
    net_tcp_close_ch(t->bio.ch);
    t->open = false;
}

static int bm_tls_write_all(bm_tls_t *t, const uint8_t *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int r = mbedtls_ssl_write(&t->ssl, buf + sent, len - sent);
        if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) continue;
        if (r <= 0) return -1;
        sent += (size_t)r;
    }
    return 0;
}

/* Returns >0 bytes read, 0 on timeout, <0 on EOF/error */
static int bm_tls_read_exact(bm_tls_t *t, uint8_t *buf, size_t need, bool allow_idle_timeout)
{
    size_t got = 0;
    while (got < need) {
        if (t->bio.stop_req && atomic_load(t->bio.stop_req)) return -1;
        int r = mbedtls_ssl_read(&t->ssl, buf + got, need - got);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
            if (got == 0U && allow_idle_timeout) return 0;
            return -2;
        }
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return (int)got;
}

/* ---------- Camera RGB565 Buffer Management & Procedural Mock Renderer ---------- */

static void bambu_alloc_cam_fb(bambu_ctx_t *b, bool landscape)
{
    uint32_t w, h;
    int scale = 256;
    if (!landscape) {
        if (b->big_screen) {
            w = 744; h = 418;
        } else {
            w = 332; h = 186;
        }
    } else {
        if (b->big_screen) {
            /* Native 1280x800 RGB565 (2.0 MiB from 40 MiB free heap) avoids LVGL RGB565 sw_transform */
            w = 1280; h = 800; scale = 256;
        } else {
            w = 640; h = 360;
        }
    }

    xSemaphoreTake(b->lock, portMAX_DELAY);
    if (b->cam_fb && b->cam_w == w && b->cam_h == h) {
        b->cam_lv_scale = scale;
        xSemaphoreGive(b->lock);
        return;
    }
    if (b->cam_fb) {
        free(b->cam_fb);
        b->cam_fb = NULL;
    }
    size_t bytes = (size_t)w * (size_t)h * sizeof(uint16_t);
    b->cam_fb = (uint16_t *)calloc(1, bytes);
    b->cam_w = w;
    b->cam_h = h;
    b->cam_lv_scale = scale;
    memset(&b->cam_dsc, 0, sizeof(b->cam_dsc));
    if (b->cam_fb) {
        b->cam_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        b->cam_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        b->cam_dsc.header.w = w;
        b->cam_dsc.header.h = h;
        b->cam_dsc.header.stride = w * 2U;
        b->cam_dsc.data_size = (uint32_t)bytes;
        b->cam_dsc.data = (const uint8_t *)b->cam_fb;
    }
    xSemaphoreGive(b->lock);
}

static void bambu_render_mock_camera(bambu_ctx_t *b)
{
    xSemaphoreTake(b->lock, portMAX_DELAY);
    uint16_t *fb = b->cam_fb;
    uint32_t W = b->cam_w;
    uint32_t H = b->cam_h;
    int pct = b->st.progress;
    bool paused = (strcasecmp(b->st.gcode_state, "PAUSE") == 0);
    bool light = b->st.chamber_light;
    uint32_t tick = b->mock_tick;
    if (!fb || W < 64U || H < 64U) {
        xSemaphoreGive(b->lock);
        return;
    }

    /* Chamber gradient background (brighter when chamber_light is ON) */
    int luma = light ? 20 : 6;
    for (uint32_t y = 0; y < H; y++) {
        uint8_t br = (uint8_t)(8 + luma / 2 + (y * 14U) / H);
        uint8_t bg = (uint8_t)(14 + luma + (y * 18U) / H);
        uint8_t bb = (uint8_t)(20 + luma + (y * 20U) / H);
        uint16_t c = rgb888_to_565(br, bg, bb);
        uint16_t *row = fb + y * W;
        for (uint32_t x = 0; x < W; x++) row[x] = c;
    }

    /* Perspective PEI heated build plate */
    uint32_t bed_top = (H * 58U) / 100U;
    uint32_t bed_bot = (H * 92U) / 100U;
    uint16_t c_bed = rgb888_to_565(32 + luma / 2, 42 + luma / 2, 54 + luma / 2);
    uint16_t c_grid = rgb888_to_565(56 + luma / 2, 74 + luma / 2, 92 + luma / 2);
    uint16_t c_edge = rgb888_to_565(34, 197, 94);
    for (uint32_t y = bed_top; y < bed_bot; y++) {
        uint32_t t = (y - bed_top) * 256U / (bed_bot - bed_top);
        uint32_t half_w = (W * (32U + (t * 14U) / 256U)) / 100U;
        uint32_t x0 = (W / 2U > half_w) ? (W / 2U - half_w) : 0U;
        uint32_t x1 = (W / 2U + half_w < W) ? (W / 2U + half_w) : (W - 1U);
        bool hline = ((y - bed_top) % ((bed_bot - bed_top) / 5U + 1U)) == 0U;
        for (uint32_t x = x0; x <= x1; x++) {
            uint16_t col = c_bed;
            if (y == bed_top || y + 1U == bed_bot || x == x0 || x == x1) col = c_edge;
            else if (hline || (((x - x0) * 8U) / (x1 - x0 + 1U) != (((x - x0 + 1U) * 8U) / (x1 - x0 + 1U)))) col = c_grid;
            fb[y * W + x] = col;
        }
    }

    /* Printed model silhouette growing with progress% */
    uint32_t obj_w = (W * 26U) / 100U;
    uint32_t obj_max_h = (H * 36U) / 100U;
    uint32_t obj_h = (obj_max_h * (uint32_t)(pct > 8 ? pct : 8)) / 100U;
    uint32_t ox0 = (W - obj_w) / 2U;
    uint32_t oy1 = (H * 76U) / 100U;
    uint32_t oy0 = (oy1 > obj_h) ? (oy1 - obj_h) : 4U;
    for (uint32_t y = oy0; y < oy1; y++) {
        bool stripe = ((y & 3U) == 0U);
        uint16_t c_mint = stripe ? rgb888_to_565(74, 222, 128) : rgb888_to_565(22, 163, 74);
        uint16_t c_side = stripe ? rgb888_to_565(21, 128, 61) : rgb888_to_565(14, 96, 48);
        for (uint32_t x = ox0; x < ox0 + obj_w; x++) {
            fb[y * W + x] = (x > ox0 + (obj_w * 72U) / 100U) ? c_side : c_mint;
        }
    }

    /* Animated X-gantry rail & glowing toolhead nozzle */
    uint32_t rail_y = (oy0 > 18U) ? (oy0 - 16U) : 4U;
    uint16_t c_rail = rgb888_to_565(100, 116, 139);
    for (uint32_t y = rail_y; y < rail_y + 4U && y < H; y++) {
        for (uint32_t x = 0; x < W; x++) fb[y * W + x] = c_rail;
    }

    uint32_t phase = paused ? 50U : ((tick * 7U) % 200U);
    uint32_t frac = (phase < 100U) ? phase : (200U - phase);
    uint32_t head_x = ox0 + (obj_w * frac) / 100U;
    uint32_t hw = (W >= 600U) ? 26U : 16U;
    uint32_t hh = (W >= 600U) ? 22U : 14U;
    uint32_t hx0 = (head_x > hw / 2U) ? (head_x - hw / 2U) : 0U;
    uint32_t hy0 = (oy0 > hh + 3U) ? (oy0 - hh - 3U) : 0U;
    uint16_t c_head = rgb888_to_565(226, 232, 240);
    uint16_t c_noz  = paused ? rgb888_to_565(251, 191, 36) : rgb888_to_565(251, 146, 60);
    for (uint32_t y = hy0; y < hy0 + hh && y < H; y++) {
        for (uint32_t x = hx0; x < hx0 + hw && x < W; x++) fb[y * W + x] = c_head;
    }
    for (uint32_t y = hy0 + hh; y < hy0 + hh + 5U && y < H; y++) {
        for (uint32_t x = (head_x > 2U ? head_x - 2U : 0U); x <= head_x + 2U && x < W; x++) {
            fb[y * W + x] = c_noz;
        }
    }

    xSemaphoreGive(b->lock);
    atomic_fetch_add(&b->cam_frames, 1U);
    atomic_store(&b->cam_dirty, 1);
}

/* ---------- Channel 0: MQTT 3.1.1 Worker Task ---------- */

static void bm_set_conn_note(bambu_ctx_t *b, const char *note)
{
    xSemaphoreTake(b->lock, portMAX_DELAY);
    snprintf(b->conn_note, sizeof(b->conn_note), "%s", note ? note : "");
    xSemaphoreGive(b->lock);
    atomic_store(&b->state_dirty, 1);
}

static void bm_send_mqtt_publish(bm_tls_t *tls, const char *topic, const char *json, size_t jlen)
{
    uint8_t pkt[512];
    size_t n = bambu_mqtt_build_publish(pkt, sizeof(pkt), topic, (const uint8_t *)json, jlen);
    if (n > 0U) {
        (void)bm_tls_write_all(tls, pkt, n);
    }
}

static void bambu_mqtt_task_entry(void *arg)
{
    bambu_ctx_t *b = (bambu_ctx_t *)arg;
    uint8_t *rx_body = (uint8_t *)malloc(24U * 1024U);
    if (!rx_body) {
        b->mqtt_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    bool use_cloud = (b->cfg.mode == BAMBU_MODE_CLOUD);
    int lan_fails = 0;
    uint32_t cmd_seq = 10U;

    while (!atomic_load(&b->stop_req)) {
        if (!use_cloud && !bambu_cfg_has_lan(&b->cfg)) {
            if (bambu_cfg_has_cloud(&b->cfg)) {
                use_cloud = true;
            } else {
                bm_set_conn_note(b, "未配置打印机 IP/密钥");
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
        }

        const char *host   = use_cloud ? b->cfg.cloud_host : b->cfg.printer_ip;
        const char *user   = use_cloud ? b->cfg.cloud_account : "bblp";
        const char *pass   = use_cloud ? b->cfg.cloud_token : b->cfg.access_code;
        const char *serial = bambu_cfg_effective_serial(&b->cfg, use_cloud);

        bm_set_conn_note(b, use_cloud ? "正在连接拓竹云…" : "正在连接局域网打印机…");

        bm_tls_t tls;
        atomic_store(&b->mqtt_handshaking, 1);
        int tls_rc = bm_tls_open(&tls, 0, &b->stop_req, host, BAMBU_MQTT_PORT, 600U);
        atomic_store(&b->mqtt_handshaking, 0);
        if (tls_rc != 0) {
            if (!use_cloud) {
                lan_fails++;
                if (lan_fails >= 3 && bambu_cfg_has_cloud(&b->cfg)) {
                    printf("[bambu] LAN failed 3x -> auto fallback to Bambu Cloud\n");
                    use_cloud = true;
                }
            }
            bm_set_conn_note(b, use_cloud ? "云端重连中…" : "局域网连接失败，重连中…");
            for (int w = 0; w < 30 && !atomic_load(&b->stop_req); w++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }

        /* MQTT CONNECT */
        uint8_t tx[512];
        char cid[40];
        snprintf(cid, sizeof(cid), "arkepass_%06lx", (unsigned long)(bsp_timer_get_us64() & 0xFFFFFFULL));
        size_t n = bambu_mqtt_build_connect(tx, sizeof(tx), cid, user, pass, 60U);
        if (n == 0U || bm_tls_write_all(&tls, tx, n) != 0) {
            bm_tls_close(&tls);
            vTaskDelay(pdMS_TO_TICKS(1500));
            continue;
        }

        /* Expect CONNACK (0x20 0x02 flags rc) */
        uint8_t ack[4];
        if (bm_tls_read_exact(&tls, ack, 4U, false) != 4 || ack[0] != 0x20U || ack[3] != 0x00U) {
            printf("[bambu] MQTT CONNACK failed (rc=%u)\n", (unsigned)ack[3]);
            bm_tls_close(&tls);
            bm_set_conn_note(b, "MQTT 认证被拒绝");
            for (int w = 0; w < 40 && !atomic_load(&b->stop_req); w++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }

        lan_fails = 0;
        printf("[bambu] ch0 MQTT CONNACK ok (%s, serial=%s)\n", use_cloud ? "CLOUD" : "LAN", serial);
        char topic_rep[96], topic_req[96];
        snprintf(topic_rep, sizeof(topic_rep), "device/%s/report", serial);
        snprintf(topic_req, sizeof(topic_req), "device/%s/request", serial);

        /* SUBSCRIBE device/<serial>/report */
        n = bambu_mqtt_build_subscribe(tx, sizeof(tx), 1U, topic_rep);
        if (n > 0U) (void)bm_tls_write_all(&tls, tx, n);

        /* Request full status snapshot (pushall) */
        char jbuf[256];
        size_t jn = bambu_build_pushall_json(jbuf, sizeof(jbuf), ++cmd_seq);
        if (jn > 0U) bm_send_mqtt_publish(&tls, topic_req, jbuf, jn);

        xSemaphoreTake(b->lock, portMAX_DELAY);
        b->st.online = true;
        b->st.is_cloud = use_cloud;
        b->st.is_mock = false;
        snprintf(b->conn_note, sizeof(b->conn_note), "%s", use_cloud ? "CLOUD" : "LAN");
        xSemaphoreGive(b->lock);
        atomic_store(&b->state_dirty, 1);

        uint64_t last_ping_us = bsp_timer_get_us64();
        while (!atomic_load(&b->stop_req)) {
            /* Flush any pending UI control command */
            int cmd = atomic_exchange(&b->pending_cmd, BM_CMD_NONE);
            if (cmd != BM_CMD_NONE) {
                xSemaphoreTake(b->lock, portMAX_DELAY);
                bool is_paused = (strcasecmp(b->st.gcode_state, "PAUSE") == 0);
                bool cur_light = b->st.chamber_light;
                int  cur_spd   = b->st.spd_lvl;
                xSemaphoreGive(b->lock);

                size_t cj = 0U;
                if (cmd == BM_CMD_TOGGLE_RUN) {
                    cj = bambu_build_print_cmd_json(jbuf, sizeof(jbuf), ++cmd_seq,
                                                    is_paused ? "resume" : "pause");
                } else if (cmd == BM_CMD_TOGGLE_LIT) {
                    cj = bambu_build_light_cmd_json(jbuf, sizeof(jbuf), ++cmd_seq, !cur_light);
                } else if (cmd == BM_CMD_NEXT_SPD) {
                    int nspd = (cur_spd >= 4 || cur_spd < 1) ? 1 : (cur_spd + 1);
                    cj = bambu_build_speed_cmd_json(jbuf, sizeof(jbuf), ++cmd_seq, nspd);
                }
                if (cj > 0U) {
                    bm_send_mqtt_publish(&tls, topic_req, jbuf, cj);
                }
            }

            /* Periodic MQTT keepalive PINGREQ every 25s */
            uint64_t now = bsp_timer_get_us64();
            if (now - last_ping_us >= 25000000ULL) {
                last_ping_us = now;
                uint8_t ping[2];
                size_t pn = bambu_mqtt_build_pingreq(ping, sizeof(ping));
                if (bm_tls_write_all(&tls, ping, pn) != 0) break;
            }

            /* Read fixed header byte 0 (idle timeout returns 0 cleanly) */
            uint8_t b0 = 0;
            int r = bm_tls_read_exact(&tls, &b0, 1U, true);
            if (r == 0) continue;
            if (r < 0) break;

            /* Read variable remaining length (1..4 bytes) */
            uint8_t vbuf[4];
            size_t vlen = 0U;
            uint32_t rem = 0U;
            size_t hbytes = 0U;
            int dec = 0;
            while (vlen < 4U) {
                if (bm_tls_read_exact(&tls, &vbuf[vlen], 1U, false) != 1) {
                    dec = -1;
                    break;
                }
                vlen++;
                dec = bambu_mqtt_decode_varint(vbuf, vlen, &rem, &hbytes);
                if (dec != 0) break;
            }
            if (dec != 1) break;

            uint8_t pkt_type = (uint8_t)(b0 >> 4);
            uint8_t pkt_flags = (uint8_t)(b0 & 0x0FU);

            if (rem > 24U * 1024U) {
                /* Drain oversized payload in chunks instead of disconnecting */
                uint32_t left = rem;
                while (left > 0U && !atomic_load(&b->stop_req)) {
                    uint32_t chunk = (left > 1024U) ? 1024U : left;
                    if (bm_tls_read_exact(&tls, rx_body, chunk, false) != (int)chunk) {
                        left = 1U;
                        break;
                    }
                    left -= chunk;
                }
                if (left > 0U) break;
                continue;
            }

            if (rem > 0U && bm_tls_read_exact(&tls, rx_body, rem, false) != (int)rem) {
                break;
            }

            if (pkt_type == 3U) { /* PUBLISH */
                const uint8_t *pl = NULL;
                size_t pl_len = 0U;
                char topic[96];
                if (bambu_mqtt_parse_publish(rx_body, rem, pkt_flags,
                                             topic, sizeof(topic), &pl, &pl_len) &&
                    pl && pl_len > 2U) {
                    xSemaphoreTake(b->lock, portMAX_DELAY);
                    bool changed = bambu_parse_report_json((const char *)pl, pl_len, &b->st);
                    b->st.is_cloud = use_cloud;
                    b->st.is_mock = false;
                    xSemaphoreGive(b->lock);
                    if (changed) {
                        atomic_store(&b->state_dirty, 1);
                    }
                }
            }
        }

        bm_tls_close(&tls);
        if (!atomic_load(&b->stop_req)) {
            xSemaphoreTake(b->lock, portMAX_DELAY);
            b->st.online = false;
            snprintf(b->conn_note, sizeof(b->conn_note), "连接断开，重连中…");
            xSemaphoreGive(b->lock);
            atomic_store(&b->state_dirty, 1);
            for (int w = 0; w < 25 && !atomic_load(&b->stop_req); w++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }
    }

    free(rx_body);
    b->mqtt_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- Channel 1: A1 / A1 mini / P1P / P1S TLS:6000 Camera Task ---------- */

static void bambu_cam_task_entry(void *arg)
{
    bambu_ctx_t *b = (bambu_ctx_t *)arg;
    uint8_t *jpg_buf = (uint8_t *)malloc(256U * 1024U);
    if (!jpg_buf) {
        b->cam_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    uint8_t auth[BAMBU_CAM_AUTH_LEN];
    bambu_cam_build_auth(auth, b->cfg.access_code);

    /* Stagger camera TLS handshake so MQTT (ch0) finishes soft-crypto handshake first */
    for (int w = 0; w < 25 && !atomic_load(&b->stop_req); w++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    while (!atomic_load(&b->stop_req)) {
        if (!b->cfg.camera || !b->cfg.printer_ip[0] || !b->cfg.access_code[0]) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        for (int w = 0; w < 100 && atomic_load(&b->mqtt_handshaking) && !atomic_load(&b->stop_req); w++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (atomic_load(&b->stop_req)) break;

        xSemaphoreTake(b->lock, portMAX_DELAY);
        snprintf(b->cam_note, sizeof(b->cam_note), "连接相机…");
        xSemaphoreGive(b->lock);
        atomic_store(&b->state_dirty, 1);

        bm_tls_t tls;
        if (bm_tls_open(&tls, 1, &b->stop_req, b->cfg.printer_ip, BAMBU_CAM_PORT, 9000U) != 0) {
            xSemaphoreTake(b->lock, portMAX_DELAY);
            snprintf(b->cam_note, sizeof(b->cam_note), "相机等待连接");
            xSemaphoreGive(b->lock);
            atomic_store(&b->state_dirty, 1);
            for (int w = 0; w < 40 && !atomic_load(&b->stop_req); w++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }

        if (bm_tls_write_all(&tls, auth, sizeof(auth)) != 0) {
            bm_tls_close(&tls);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        xSemaphoreTake(b->lock, portMAX_DELAY);
        snprintf(b->cam_note, sizeof(b->cam_note), "等待首帧…");
        xSemaphoreGive(b->lock);
        atomic_store(&b->state_dirty, 1);

        uint8_t hdr[BAMBU_CAM_HDR_LEN];
        while (!atomic_load(&b->stop_req)) {
            if (bm_tls_read_exact(&tls, hdr, sizeof(hdr), false) != (int)sizeof(hdr)) break;
            uint32_t flen = 0;
            if (!bambu_cam_parse_hdr(hdr, &flen) || flen > 256U * 1024U) break;
            if (bm_tls_read_exact(&tls, jpg_buf, flen, false) != (int)flen) break;

            if (jpg_buf[0] != 0xFFU || jpg_buf[1] != 0xD8U) continue;

            int iw = 0, ih = 0, comp = 0;
            unsigned char *rgb = stbi_load_from_memory(jpg_buf, (int)flen, &iw, &ih, &comp, 3);
            if (!rgb || iw <= 0 || ih <= 0) {
                if (rgb) stbi_image_free(rgb);
                continue;
            }

            xSemaphoreTake(b->lock, portMAX_DELAY);
            if (b->cam_fb && b->cam_w > 0U && b->cam_h > 0U) {
                uint32_t dw = b->cam_w, dh = b->cam_h;
                uint32_t ow = dw, oh = dh;
                if ((uint64_t)iw * dh >= (uint64_t)dw * ih) {
                    ow = dw;
                    oh = (uint32_t)(((uint64_t)ih * dw) / (uint32_t)iw);
                } else {
                    oh = dh;
                    ow = (uint32_t)(((uint64_t)iw * dh) / (uint32_t)ih);
                }
                if (ow == 0U) ow = 1U;
                if (oh == 0U) oh = 1U;
                uint32_t ox = (dw - ow) / 2U;
                uint32_t oy = (dh - oh) / 2U;
                memset(b->cam_fb, 0, (size_t)dw * (size_t)dh * sizeof(uint16_t));
                for (uint32_t y = 0; y < oh; y++) {
                    uint32_t sy = (y * (uint32_t)ih) / oh;
                    const unsigned char *srow = rgb + (size_t)sy * (size_t)iw * 3U;
                    uint16_t *drow = b->cam_fb + (size_t)(oy + y) * dw + ox;
                    for (uint32_t x = 0; x < ow; x++) {
                        uint32_t sx = (x * (uint32_t)iw) / ow;
                        const unsigned char *p = srow + (size_t)sx * 3U;
                        drow[x] = rgb888_to_565(p[0], p[1], p[2]);
                    }
                }
                snprintf(b->cam_note, sizeof(b->cam_note), "LIVE %dx%d", iw, ih);
            }
            xSemaphoreGive(b->lock);

            stbi_image_free(rgb);
            atomic_fetch_add(&b->cam_frames, 1U);
            atomic_store(&b->cam_dirty, 1);
            atomic_store(&b->state_dirty, 1);
        }

        bm_tls_close(&tls);
        for (int w = 0; w < 30 && !atomic_load(&b->stop_req); w++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }

    free(jpg_buf);
    b->cam_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- Responsive Portrait & Landscape LVGL UI Builders ---------- */

static lv_obj_t *bm_card(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, uint32_t bd)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_set_style_bg_color(c, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(bd), 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_radius(c, 10, 0);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

static void bm_position_hud_card(bambu_ctx_t *b)
{
    if (!b->hud_card) return;
    int m = b->big_screen ? 20 : 10;
    switch (b->hud_corner & 3) {
    case 1:  lv_obj_align(b->hud_card, LV_ALIGN_TOP_LEFT,     m,  m); break;
    case 2:  lv_obj_align(b->hud_card, LV_ALIGN_BOTTOM_RIGHT, -m, -m - (b->big_screen ? 38 : 26)); break;
    case 3:  lv_obj_align(b->hud_card, LV_ALIGN_BOTTOM_LEFT,  m, -m - (b->big_screen ? 38 : 26)); break;
    default: lv_obj_align(b->hud_card, LV_ALIGN_TOP_RIGHT,   -m,  m); break;
    }
}

static void bambu_build_ui(bambu_ctx_t *b)
{
    b->root = lv_screen_active();
    lv_obj_clean(b->root);
    lv_obj_set_style_bg_color(b->root, lv_color_hex(BM_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(b->root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(b->root, LV_OBJ_FLAG_SCROLLABLE);

    b->cam_img = NULL;
    b->cam_badge_lbl = NULL;
    b->hdr_name_lbl = NULL;
    b->hdr_conn_pill = NULL;
    b->hdr_conn_lbl = NULL;
    b->pct_lbl = NULL;
    b->state_pill = NULL;
    b->state_lbl = NULL;
    b->subtask_lbl = NULL;
    b->meta_lbl = NULL;
    b->prog_bar = NULL;
    b->noz_val_lbl = NULL;
    b->noz_bar = NULL;
    b->bed_val_lbl = NULL;
    b->bed_bar = NULL;
    b->chm_val_lbl = NULL;
    b->spd_val_lbl = NULL;
    b->hud_card = NULL;
    for (int i = 0; i < BAMBU_MAX_AMS_TRAYS; i++) {
        b->ams_dots[i] = NULL;
        b->ams_lbls[i] = NULL;
    }

    bool big = b->big_screen;

    if (!b->landscape) {
        /* ==================== PORTRAIT DASHBOARD (360x640 or 800x1280) ==================== */
        int W = (int)b->phys_w;
        int H = (int)b->phys_h;
        int pad = big ? 28 : 14;
        int cw = W - pad * 2;
        int hdr_h = big ? 76 : 44;

        /* Top Header Bar */
        lv_obj_t *hdr = bm_card(b->root, 0, 0, W, hdr_h, BM_BG_HDR, BM_BORDER);
        lv_obj_set_style_radius(hdr, 0, 0);
        lv_obj_set_style_border_width(hdr, 0, 0);

        lv_obj_t *accent = lv_obj_create(hdr);
        lv_obj_remove_style_all(accent);
        lv_obj_set_pos(accent, pad, big ? 20 : 11);
        lv_obj_set_size(accent, big ? 8 : 4, big ? 36 : 22);
        lv_obj_set_style_bg_color(accent, lv_color_hex(BM_MINT), 0);
        lv_obj_set_style_bg_opa(accent, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(accent, 3, 0);

        b->hdr_name_lbl = lv_label_create(hdr);
        lv_label_set_text(b->hdr_name_lbl, b->cfg.printer_name);
        lv_obj_set_style_text_font(b->hdr_name_lbl, bm_ftitle(big ? 28 : 16), 0);
        lv_obj_set_style_text_color(b->hdr_name_lbl, lv_color_hex(BM_TEXT_PRI), 0);
        lv_obj_set_pos(b->hdr_name_lbl, pad + (big ? 18 : 10), big ? 20 : 12);

        b->hdr_conn_pill = lv_obj_create(hdr);
        lv_obj_remove_style_all(b->hdr_conn_pill);
        lv_obj_set_size(b->hdr_conn_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(b->hdr_conn_pill, lv_color_hex(BM_MINT_DARK), 0);
        lv_obj_set_style_bg_opa(b->hdr_conn_pill, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(b->hdr_conn_pill, lv_color_hex(BM_MINT), 0);
        lv_obj_set_style_border_width(b->hdr_conn_pill, 1, 0);
        lv_obj_set_style_radius(b->hdr_conn_pill, 12, 0);
        lv_obj_set_style_pad_hor(b->hdr_conn_pill, big ? 16 : 8, 0);
        lv_obj_set_style_pad_ver(b->hdr_conn_pill, big ? 6 : 3, 0);
        lv_obj_align(b->hdr_conn_pill, LV_ALIGN_RIGHT_MID, -pad, 0);

        b->hdr_conn_lbl = lv_label_create(b->hdr_conn_pill);
        lv_label_set_text(b->hdr_conn_lbl, "MOCK");
        lv_obj_set_style_text_font(b->hdr_conn_lbl, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(b->hdr_conn_lbl, lv_color_hex(BM_MINT_HI), 0);

        /* Camera Preview Card */
        int y = hdr_h + (big ? 18 : 10);
        int cam_h = (int)b->cam_h;
        lv_obj_t *cam_box = bm_card(b->root, pad, y, cw, cam_h, 0x060A0FU, BM_BORDER);
        lv_obj_set_style_clip_corner(cam_box, true, 0);

        b->cam_img = lv_image_create(cam_box);
        lv_obj_set_pos(b->cam_img, 0, 0);
        lv_obj_set_size(b->cam_img, (int)b->cam_w, (int)b->cam_h);
        lv_image_set_src(b->cam_img, &b->cam_dsc);

        lv_obj_t *cbadge = lv_obj_create(cam_box);
        lv_obj_remove_style_all(cbadge);
        lv_obj_set_pos(cbadge, big ? 14 : 8, big ? 12 : 6);
        lv_obj_set_size(cbadge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(cbadge, lv_color_hex(0x090E14U), 0);
        lv_obj_set_style_bg_opa(cbadge, LV_OPA_70, 0);
        lv_obj_set_style_radius(cbadge, 6, 0);
        lv_obj_set_style_pad_hor(cbadge, big ? 12 : 7, 0);
        lv_obj_set_style_pad_ver(cbadge, big ? 5 : 2, 0);

        b->cam_badge_lbl = lv_label_create(cbadge);
        lv_label_set_text(b->cam_badge_lbl, "LIVE CAM");
        lv_obj_set_style_text_font(b->cam_badge_lbl, bm_fbody(big ? 16 : 11), 0);
        lv_obj_set_style_text_color(b->cam_badge_lbl, lv_color_hex(BM_MINT_HI), 0);

        /* Progress Hero Card */
        y += cam_h + (big ? 18 : 10);
        int hero_h = big ? 236 : 126;
        lv_obj_t *hero = bm_card(b->root, pad, y, cw, hero_h, BM_BG_CARD, BM_BORDER);
        int hp = big ? 22 : 12;

        b->pct_lbl = lv_label_create(hero);
        lv_label_set_text(b->pct_lbl, "0%");
        lv_obj_set_style_text_font(b->pct_lbl, bm_ftitle(big ? 64 : 36), 0);
        lv_obj_set_style_text_color(b->pct_lbl, lv_color_hex(BM_MINT_HI), 0);
        lv_obj_set_pos(b->pct_lbl, hp, big ? 14 : 8);

        b->state_pill = lv_obj_create(hero);
        lv_obj_remove_style_all(b->state_pill);
        lv_obj_set_size(b->state_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(b->state_pill, lv_color_hex(BM_MINT_DARK), 0);
        lv_obj_set_style_bg_opa(b->state_pill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b->state_pill, 8, 0);
        lv_obj_set_style_pad_hor(b->state_pill, big ? 18 : 10, 0);
        lv_obj_set_style_pad_ver(b->state_pill, big ? 8 : 4, 0);
        lv_obj_align(b->state_pill, LV_ALIGN_TOP_RIGHT, -hp, big ? 22 : 12);

        b->state_lbl = lv_label_create(b->state_pill);
        lv_label_set_text(b->state_lbl, "打印中");
        lv_obj_set_style_text_font(b->state_lbl, bm_ftitle(big ? 22 : 13), 0);
        lv_obj_set_style_text_color(b->state_lbl, lv_color_hex(BM_MINT_HI), 0);

        b->subtask_lbl = lv_label_create(hero);
        lv_label_set_text(b->subtask_lbl, "等待任务…");
        lv_label_set_long_mode(b->subtask_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_size(b->subtask_lbl, cw - hp * 2, big ? 30 : 18);
        lv_obj_set_style_text_font(b->subtask_lbl, bm_fbody(big ? 22 : 13), 0);
        lv_obj_set_style_text_color(b->subtask_lbl, lv_color_hex(BM_TEXT_PRI), 0);
        lv_obj_set_pos(b->subtask_lbl, hp, big ? 96 : 54);

        b->meta_lbl = lv_label_create(hero);
        lv_label_set_text(b->meta_lbl, "剩余 --  ·  层数 --/--");
        lv_obj_set_style_text_font(b->meta_lbl, bm_fbody(big ? 19 : 12), 0);
        lv_obj_set_style_text_color(b->meta_lbl, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(b->meta_lbl, hp, big ? 136 : 76);

        b->prog_bar = lv_bar_create(hero);
        lv_obj_set_pos(b->prog_bar, hp, big ? 186 : 102);
        lv_obj_set_size(b->prog_bar, cw - hp * 2, big ? 20 : 11);
        lv_bar_set_range(b->prog_bar, 0, 100);
        lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(BM_MINT), LV_PART_INDICATOR);
        lv_obj_set_style_radius(b->prog_bar, 6, LV_PART_MAIN);
        lv_obj_set_style_radius(b->prog_bar, 6, LV_PART_INDICATOR);

        /* 2x2 Telemetry Grid */
        y += hero_h + (big ? 18 : 10);
        int gap = big ? 16 : 8;
        int gw = (cw - gap) / 2;
        int gh = big ? 136 : 74;
        int gp = big ? 16 : 10;

        /* Tile 0: Nozzle */
        lv_obj_t *t0 = bm_card(b->root, pad, y, gw, gh, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t0k = lv_label_create(t0);
        lv_label_set_text(t0k, "喷嘴温度");
        lv_obj_set_style_text_font(t0k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t0k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t0k, gp, big ? 14 : 7);

        b->noz_val_lbl = lv_label_create(t0);
        lv_label_set_text(b->noz_val_lbl, "-- / --°C");
        lv_obj_set_style_text_font(b->noz_val_lbl, bm_ftitle(big ? 28 : 16), 0);
        lv_obj_set_style_text_color(b->noz_val_lbl, lv_color_hex(BM_ORANGE), 0);
        lv_obj_set_pos(b->noz_val_lbl, gp, big ? 48 : 26);

        b->noz_bar = lv_bar_create(t0);
        lv_obj_set_pos(b->noz_bar, gp, gh - (big ? 26 : 14));
        lv_obj_set_size(b->noz_bar, gw - gp * 2, big ? 10 : 6);
        lv_bar_set_range(b->noz_bar, 0, 300);
        lv_obj_set_style_bg_color(b->noz_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->noz_bar, lv_color_hex(BM_ORANGE), LV_PART_INDICATOR);

        /* Tile 1: Heatbed */
        lv_obj_t *t1 = bm_card(b->root, pad + gw + gap, y, gw, gh, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t1k = lv_label_create(t1);
        lv_label_set_text(t1k, "热床温度");
        lv_obj_set_style_text_font(t1k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t1k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t1k, gp, big ? 14 : 7);

        b->bed_val_lbl = lv_label_create(t1);
        lv_label_set_text(b->bed_val_lbl, "-- / --°C");
        lv_obj_set_style_text_font(b->bed_val_lbl, bm_ftitle(big ? 28 : 16), 0);
        lv_obj_set_style_text_color(b->bed_val_lbl, lv_color_hex(BM_CYAN), 0);
        lv_obj_set_pos(b->bed_val_lbl, gp, big ? 48 : 26);

        b->bed_bar = lv_bar_create(t1);
        lv_obj_set_pos(b->bed_bar, gp, gh - (big ? 26 : 14));
        lv_obj_set_size(b->bed_bar, gw - gp * 2, big ? 10 : 6);
        lv_bar_set_range(b->bed_bar, 0, 120);
        lv_obj_set_style_bg_color(b->bed_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->bed_bar, lv_color_hex(BM_CYAN), LV_PART_INDICATOR);

        /* Row 2 of Telemetry Grid */
        y += gh + gap;
        int gh2 = big ? 114 : 62;

        /* Tile 2: Chamber & Fan */
        lv_obj_t *t2 = bm_card(b->root, pad, y, gw, gh2, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t2k = lv_label_create(t2);
        lv_label_set_text(t2k, "腔温 · 零件风扇");
        lv_obj_set_style_text_font(t2k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t2k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t2k, gp, big ? 14 : 7);

        b->chm_val_lbl = lv_label_create(t2);
        lv_label_set_text(b->chm_val_lbl, "32°C · 80%");
        lv_obj_set_style_text_font(b->chm_val_lbl, bm_ftitle(big ? 24 : 15), 0);
        lv_obj_set_style_text_color(b->chm_val_lbl, lv_color_hex(BM_TEXT_PRI), 0);
        lv_obj_set_pos(b->chm_val_lbl, gp, big ? 52 : 28);

        /* Tile 3: Speed & Light */
        lv_obj_t *t3 = bm_card(b->root, pad + gw + gap, y, gw, gh2, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t3k = lv_label_create(t3);
        lv_label_set_text(t3k, "打印速度 · 照明");
        lv_obj_set_style_text_font(t3k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t3k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t3k, gp, big ? 14 : 7);

        b->spd_val_lbl = lv_label_create(t3);
        lv_label_set_text(b->spd_val_lbl, "标准 · 灯开");
        lv_obj_set_style_text_font(b->spd_val_lbl, bm_ftitle(big ? 24 : 14), 0);
        lv_obj_set_style_text_color(b->spd_val_lbl, lv_color_hex(BM_AMBER), 0);
        lv_obj_set_pos(b->spd_val_lbl, gp, big ? 52 : 28);

        /* AMS Filament Strip */
        y += gh2 + (big ? 18 : 10);
        int ams_h = big ? 84 : 46;
        lv_obj_t *ams = bm_card(b->root, pad, y, cw, ams_h, BM_BG_CARD, BM_BORDER);
        int slot_w = cw / BAMBU_MAX_AMS_TRAYS;
        for (int i = 0; i < BAMBU_MAX_AMS_TRAYS; i++) {
            int sx = i * slot_w + (big ? 16 : 8);
            b->ams_dots[i] = lv_obj_create(ams);
            lv_obj_remove_style_all(b->ams_dots[i]);
            lv_obj_set_pos(b->ams_dots[i], sx, big ? 24 : 14);
            lv_obj_set_size(b->ams_dots[i], big ? 28 : 16, big ? 28 : 16);
            lv_obj_set_style_bg_color(b->ams_dots[i], lv_color_hex(0x64748BU), 0);
            lv_obj_set_style_bg_opa(b->ams_dots[i], LV_OPA_COVER, 0);
            lv_obj_set_style_radius(b->ams_dots[i], 14, 0);
            lv_obj_set_style_border_color(b->ams_dots[i], lv_color_hex(0xE2E8F0U), 0);
            lv_obj_set_style_border_width(b->ams_dots[i], 1, 0);

            b->ams_lbls[i] = lv_label_create(ams);
            lv_label_set_text(b->ams_lbls[i], "PLA");
            lv_obj_set_style_text_font(b->ams_lbls[i], bm_fbody(big ? 18 : 11), 0);
            lv_obj_set_style_text_color(b->ams_lbls[i], lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->ams_lbls[i], sx + (big ? 36 : 20), big ? 26 : 15);
        }

        /* Bottom Key Footer */
        lv_obj_t *ft = lv_label_create(b->root);
        lv_label_set_text(ft, "K1 暂停/继续 · K2 照明/速度 · K3 横屏相机 · K4 退出");
        lv_obj_set_style_text_font(ft, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(ft, lv_color_hex(BM_TEXT_MUTED), 0);
        lv_obj_align(ft, LV_ALIGN_BOTTOM_MID, 0, big ? -18 : -8);
    } else {
        /* ==================== LANDSCAPE FULL-SCREEN CAMERA + FLOATING HUD ==================== */
        int W = (int)b->phys_h;
        int H = (int)b->phys_w;

        /* Full-screen camera canvas */
        b->cam_img = lv_image_create(b->root);
        lv_obj_set_pos(b->cam_img, 0, 0);
        lv_obj_set_size(b->cam_img, W, H);
        lv_image_set_src(b->cam_img, &b->cam_dsc);
        if (b->cam_lv_scale != 256) {
            lv_image_set_pivot(b->cam_img, 0, 0);
            lv_image_set_scale(b->cam_img, b->cam_lv_scale);
        }

        /* Translucent Floating Glass HUD Card (moveable across 4 corners via KEY2) */
        int hw = big ? 390 : 218;
        int hh = big ? 268 : 152;
        int hp = big ? 18 : 10;

        b->hud_card = lv_obj_create(b->root);
        lv_obj_remove_style_all(b->hud_card);
        lv_obj_set_size(b->hud_card, hw, hh);
        lv_obj_set_style_bg_color(b->hud_card, lv_color_hex(0x090E14U), 0);
        lv_obj_set_style_bg_opa(b->hud_card, LV_OPA_70, 0);
        lv_obj_set_style_border_color(b->hud_card, lv_color_hex(BM_MINT), 0);
        lv_obj_set_style_border_width(b->hud_card, 1, 0);
        lv_obj_set_style_radius(b->hud_card, 12, 0);
        lv_obj_clear_flag(b->hud_card, LV_OBJ_FLAG_SCROLLABLE);
        bm_position_hud_card(b);

        b->hdr_name_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->hdr_name_lbl, b->cfg.printer_name);
        lv_obj_set_style_text_font(b->hdr_name_lbl, bm_ftitle(big ? 20 : 12), 0);
        lv_obj_set_style_text_color(b->hdr_name_lbl, lv_color_hex(BM_TEXT_PRI), 0);
        lv_obj_set_pos(b->hdr_name_lbl, hp, big ? 12 : 7);

        b->state_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->state_lbl, "打印中");
        lv_obj_set_style_text_font(b->state_lbl, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(b->state_lbl, lv_color_hex(BM_MINT_HI), 0);
        lv_obj_align(b->state_lbl, LV_ALIGN_TOP_RIGHT, -hp, big ? 14 : 7);

        b->pct_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->pct_lbl, "0%");
        lv_obj_set_style_text_font(b->pct_lbl, bm_ftitle(big ? 52 : 30), 0);
        lv_obj_set_style_text_color(b->pct_lbl, lv_color_hex(BM_MINT_HI), 0);
        lv_obj_set_pos(b->pct_lbl, hp, big ? 44 : 24);

        b->meta_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->meta_lbl, "剩余 --\nL--/--");
        lv_obj_set_style_text_font(b->meta_lbl, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(b->meta_lbl, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_align(b->meta_lbl, LV_ALIGN_TOP_RIGHT, -hp, big ? 54 : 28);

        b->prog_bar = lv_bar_create(b->hud_card);
        lv_obj_set_pos(b->prog_bar, hp, big ? 116 : 64);
        lv_obj_set_size(b->prog_bar, hw - hp * 2, big ? 14 : 8);
        lv_bar_set_range(b->prog_bar, 0, 100);
        lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(BM_MINT), LV_PART_INDICATOR);

        b->noz_val_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->noz_val_lbl, "喷嘴 --°C");
        lv_obj_set_style_text_font(b->noz_val_lbl, bm_fbody(big ? 20 : 12), 0);
        lv_obj_set_style_text_color(b->noz_val_lbl, lv_color_hex(BM_ORANGE), 0);
        lv_obj_set_pos(b->noz_val_lbl, hp, big ? 146 : 80);

        b->bed_val_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->bed_val_lbl, "热床 --°C");
        lv_obj_set_style_text_font(b->bed_val_lbl, bm_fbody(big ? 20 : 12), 0);
        lv_obj_set_style_text_color(b->bed_val_lbl, lv_color_hex(BM_CYAN), 0);
        lv_obj_set_pos(b->bed_val_lbl, hp, big ? 180 : 100);

        b->subtask_lbl = lv_label_create(b->hud_card);
        lv_label_set_text(b->subtask_lbl, "");
        lv_label_set_long_mode(b->subtask_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_width(b->subtask_lbl, hw - hp * 2);
        lv_obj_set_style_text_font(b->subtask_lbl, bm_fbody(big ? 16 : 11), 0);
        lv_obj_set_style_text_color(b->subtask_lbl, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(b->subtask_lbl, hp, big ? 220 : 124);

        /* Bottom translucent key hint bar */
        lv_obj_t *kb = lv_obj_create(b->root);
        lv_obj_remove_style_all(kb);
        lv_obj_set_size(kb, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(kb, lv_color_hex(0x090E14U), 0);
        lv_obj_set_style_bg_opa(kb, LV_OPA_70, 0);
        lv_obj_set_style_radius(kb, 8, 0);
        lv_obj_set_style_pad_hor(kb, big ? 16 : 10, 0);
        lv_obj_set_style_pad_ver(kb, big ? 6 : 3, 0);
        lv_obj_align(kb, LV_ALIGN_BOTTOM_LEFT, big ? 20 : 10, big ? -14 : -8);

        lv_obj_t *kl = lv_label_create(kb);
        lv_label_set_text(kl, "K1 暂停/继续 · K2 浮窗位置 · K3 竖屏面板 · K4 退出");
        lv_obj_set_style_text_font(kl, bm_fbody(big ? 16 : 11), 0);
        lv_obj_set_style_text_color(kl, lv_color_hex(BM_TEXT_PRI), 0);
    }

    /* Toast pill (both orientations) */
    b->toast_pill = lv_obj_create(b->root);
    lv_obj_remove_style_all(b->toast_pill);
    lv_obj_set_size(b->toast_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(b->toast_pill, lv_color_hex(BM_MINT_DARK), 0);
    lv_obj_set_style_bg_opa(b->toast_pill, LV_OPA_90, 0);
    lv_obj_set_style_border_color(b->toast_pill, lv_color_hex(BM_MINT_HI), 0);
    lv_obj_set_style_border_width(b->toast_pill, 1, 0);
    lv_obj_set_style_radius(b->toast_pill, 8, 0);
    lv_obj_set_style_pad_hor(b->toast_pill, big ? 18 : 12, 0);
    lv_obj_set_style_pad_ver(b->toast_pill, big ? 8 : 5, 0);
    lv_obj_align(b->toast_pill, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(b->toast_pill, LV_OBJ_FLAG_HIDDEN);

    b->toast_lbl = lv_label_create(b->toast_pill);
    lv_label_set_text(b->toast_lbl, "");
    lv_obj_set_style_text_font(b->toast_lbl, bm_ftitle(big ? 22 : 14), 0);
    lv_obj_set_style_text_color(b->toast_lbl, lv_color_hex(BM_TEXT_PRI), 0);
}

static void bambu_show_toast(bambu_ctx_t *b, const char *msg)
{
    snprintf(b->toast_msg, sizeof(b->toast_msg), "%s", msg ? msg : "");
    b->toast_until_us = bsp_timer_get_us64() + 1800000ULL;
    if (b->toast_lbl && b->toast_pill) {
        lv_label_set_text(b->toast_lbl, b->toast_msg);
        lv_obj_clear_flag(b->toast_pill, LV_OBJ_FLAG_HIDDEN);
    }
}

static void bambu_refresh_widgets(bambu_ctx_t *b)
{
    bambu_state_t st;
    char conn_note[64], cam_note[64];
    xSemaphoreTake(b->lock, portMAX_DELAY);
    st = b->st;
    snprintf(conn_note, sizeof(conn_note), "%s", b->conn_note);
    snprintf(cam_note, sizeof(cam_note), "%s", b->cam_note);
    xSemaphoreGive(b->lock);

    char buf[128];
    if (b->hdr_conn_lbl) {
        lv_label_set_text(b->hdr_conn_lbl, conn_note[0] ? conn_note : (st.is_mock ? "演示模式" : "离线"));
    }
    if (b->cam_badge_lbl) {
        lv_label_set_text(b->cam_badge_lbl, cam_note[0] ? cam_note : (st.is_mock ? "MOCK 实时预览" : "CAM"));
    }
    if (b->pct_lbl) {
        snprintf(buf, sizeof(buf), "%d%%", st.progress);
        lv_label_set_text(b->pct_lbl, buf);
    }
    if (b->state_lbl) {
        lv_label_set_text(b->state_lbl, bambu_state_label_zh(st.gcode_state));
        uint32_t col = BM_MINT_HI;
        if (strcasecmp(st.gcode_state, "PAUSE") == 0) col = BM_AMBER;
        else if (strcasecmp(st.gcode_state, "FAILED") == 0 || !st.online) col = BM_RED;
        lv_obj_set_style_text_color(b->state_lbl, lv_color_hex(col), 0);
    }
    if (b->prog_bar) {
        lv_bar_set_value(b->prog_bar, st.progress, LV_ANIM_OFF);
    }
    if (b->subtask_lbl) {
        lv_label_set_text(b->subtask_lbl, st.subtask_name[0] ? st.subtask_name : "当前无打印任务");
    }
    if (b->meta_lbl) {
        int rh = st.remaining_min / 60;
        int rm = st.remaining_min % 60;
        if (!b->landscape) {
            if (rh > 0) {
                snprintf(buf, sizeof(buf), "剩余 %dh%02dm  ·  层数 %d / %d",
                         rh, rm, st.layer_num, st.total_layer_num);
            } else {
                snprintf(buf, sizeof(buf), "剩余 %d 分钟  ·  层数 %d / %d",
                         rm, st.layer_num, st.total_layer_num);
            }
        } else {
            snprintf(buf, sizeof(buf), "剩余 %dh%02dm\n层 %d/%d",
                     rh, rm, st.layer_num, st.total_layer_num);
        }
        lv_label_set_text(b->meta_lbl, buf);
    }
    if (b->noz_val_lbl) {
        if (!b->landscape) {
            snprintf(buf, sizeof(buf), "%d° / %d°C", st.nozzle_temp_x10 / 10, st.nozzle_target_x10 / 10);
        } else {
            snprintf(buf, sizeof(buf), "喷嘴 %d / %d°C", st.nozzle_temp_x10 / 10, st.nozzle_target_x10 / 10);
        }
        lv_label_set_text(b->noz_val_lbl, buf);
    }
    if (b->noz_bar) {
        lv_bar_set_value(b->noz_bar, st.nozzle_temp_x10 / 10, LV_ANIM_OFF);
    }
    if (b->bed_val_lbl) {
        if (!b->landscape) {
            snprintf(buf, sizeof(buf), "%d° / %d°C", st.bed_temp_x10 / 10, st.bed_target_x10 / 10);
        } else {
            snprintf(buf, sizeof(buf), "热床 %d / %d°C", st.bed_temp_x10 / 10, st.bed_target_x10 / 10);
        }
        lv_label_set_text(b->bed_val_lbl, buf);
    }
    if (b->bed_bar) {
        lv_bar_set_value(b->bed_bar, st.bed_temp_x10 / 10, LV_ANIM_OFF);
    }
    if (b->chm_val_lbl) {
        snprintf(buf, sizeof(buf), "%d°C · %d%%", st.chamber_temp_x10 / 10, st.fan_cooling_pct);
        lv_label_set_text(b->chm_val_lbl, buf);
    }
    if (b->spd_val_lbl) {
        snprintf(buf, sizeof(buf), "%s · %s",
                 bambu_speed_label_zh(st.spd_lvl),
                 st.chamber_light ? "灯开" : "灯关");
        lv_label_set_text(b->spd_val_lbl, buf);
    }
    for (int i = 0; i < BAMBU_MAX_AMS_TRAYS; i++) {
        if (!b->ams_dots[i] || !b->ams_lbls[i]) continue;
        if (i < st.ams_count) {
            lv_obj_set_style_bg_color(b->ams_dots[i], lv_color_hex(st.ams_color[i]), 0);
            lv_label_set_text(b->ams_lbls[i], st.ams_type[i]);
        } else {
            lv_obj_set_style_bg_color(b->ams_dots[i], lv_color_hex(0x334155U), 0);
            lv_label_set_text(b->ams_lbls[i], "--");
        }
    }
}

static void bambu_init_mock_state(bambu_ctx_t *b)
{
    xSemaphoreTake(b->lock, portMAX_DELAY);
    b->st.online = true;
    b->st.is_mock = true;
    b->st.is_cloud = false;
    snprintf(b->st.gcode_state, sizeof(b->st.gcode_state), "RUNNING");
    snprintf(b->st.subtask_name, sizeof(b->st.subtask_name), "ArkEPass_Shell_R10_PETG.3mf");
    b->st.progress = 68;
    b->st.remaining_min = 42;
    b->st.layer_num = 164;
    b->st.total_layer_num = 240;
    b->st.nozzle_temp_x10 = 2350;
    b->st.nozzle_target_x10 = 2350;
    b->st.bed_temp_x10 = 700;
    b->st.bed_target_x10 = 700;
    b->st.chamber_temp_x10 = 330;
    b->st.fan_cooling_pct = 75;
    b->st.spd_lvl = 2;
    b->st.chamber_light = true;
    b->st.ams_count = 4;
    snprintf(b->st.ams_type[0], sizeof(b->st.ams_type[0]), "PETG");
    b->st.ams_color[0] = 0x22C55EU;
    snprintf(b->st.ams_type[1], sizeof(b->st.ams_type[1]), "PLA");
    b->st.ams_color[1] = 0xF1F5F9U;
    snprintf(b->st.ams_type[2], sizeof(b->st.ams_type[2]), "PLA");
    b->st.ams_color[2] = 0x38BDF8U;
    snprintf(b->st.ams_type[3], sizeof(b->st.ams_type[3]), "ABS");
    b->st.ams_color[3] = 0xF97316U;
    snprintf(b->conn_note, sizeof(b->conn_note), "演示模式");
    snprintf(b->cam_note, sizeof(b->cam_note), "MOCK 实时预览");
    xSemaphoreGive(b->lock);
}

/* ---------- Entry Point ---------- */

int app_bambu_panel_main(void)
{
    bambu_ctx_t *b = (bambu_ctx_t *)calloc(1, sizeof(*b));
    if (!b) return -1;

    b->lock = xSemaphoreCreateMutex();
    if (!b->lock) {
        free(b);
        return -1;
    }

    atomic_store(&b->stop_req, 0);
    atomic_store(&b->pending_cmd, BM_CMD_NONE);
    atomic_store(&b->state_dirty, 1);
    atomic_store(&b->cam_dirty, 0);
    atomic_store(&b->cam_frames, 0U);
    atomic_store(&b->mqtt_handshaking, 0);

    bsp_disp_get_safe_size(&b->phys_w, &b->phys_h);
    b->big_screen = (b->phys_w >= 600U);

    bambu_state_init(&b->st);
    bambu_load_config(&b->cfg);
    b->landscape = (b->cfg.rotation == 90);
    b->hud_corner = b->cfg.hud_corner;

    bool use_mock = (b->cfg.mode == BAMBU_MODE_MOCK) ||
                    (!bambu_cfg_has_lan(&b->cfg) && !bambu_cfg_has_cloud(&b->cfg));
    if (use_mock) {
        bambu_init_mock_state(b);
    }

    if (!use_mock) {
        char wip[20];
        if (net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0)) {
            printf("[bambu] wl0 ready (%s), keeping current USB mode\n", wip);
        } else {
            printf("[bambu] wl0 pending, keeping current USB mode\n");
        }
    }

    hal_input_t in;
    hal_input_init(&in);

    if (b->landscape) {
        ui_host_set_landscape(true);
    }
    bambu_alloc_cam_fb(b, b->landscape);
    bambu_build_ui(b);
    if (use_mock) {
        bambu_render_mock_camera(b);
    }
    bambu_refresh_widgets(b);

    if (!use_mock) {
        (void)xTaskCreate(bambu_mqtt_task_entry, "bambu_mqtt", 12288, b, 3, &b->mqtt_task);
        if (b->cfg.camera && bambu_cfg_has_lan(&b->cfg)) {
            (void)xTaskCreate(bambu_cam_task_entry, "bambu_cam", 12288, b, 2, &b->cam_task);
        }
    }

    bool running = true;
    uint64_t last_mock_us = bsp_timer_get_us64();
    int k2_toggle = 0;

    while (running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;
            if (ev.key == HAL_KEY_1) {
                if (use_mock) {
                    xSemaphoreTake(b->lock, portMAX_DELAY);
                    bool p = (strcasecmp(b->st.gcode_state, "PAUSE") == 0);
                    snprintf(b->st.gcode_state, sizeof(b->st.gcode_state), "%s", p ? "RUNNING" : "PAUSE");
                    xSemaphoreGive(b->lock);
                    atomic_store(&b->state_dirty, 1);
                    bambu_show_toast(b, p ? "已继续打印 (演示)" : "已暂停打印 (演示)");
                } else {
                    atomic_store(&b->pending_cmd, BM_CMD_TOGGLE_RUN);
                    bambu_show_toast(b, "已发送 暂停/继续 指令");
                }
            } else if (ev.key == HAL_KEY_2) {
                if (b->landscape) {
                    b->hud_corner = (b->hud_corner + 1) & 3;
                    bm_position_hud_card(b);
                    bambu_show_toast(b, "已切换浮窗角标");
                } else {
                    k2_toggle ^= 1;
                    if (use_mock) {
                        xSemaphoreTake(b->lock, portMAX_DELAY);
                        if (k2_toggle) {
                            b->st.chamber_light = !b->st.chamber_light;
                        } else {
                            b->st.spd_lvl = (b->st.spd_lvl >= 4) ? 1 : (b->st.spd_lvl + 1);
                        }
                        xSemaphoreGive(b->lock);
                        atomic_store(&b->state_dirty, 1);
                        bambu_show_toast(b, k2_toggle ? "已切换腔室照明" : "已切换打印速度");
                    } else {
                        atomic_store(&b->pending_cmd, k2_toggle ? BM_CMD_TOGGLE_LIT : BM_CMD_NEXT_SPD);
                        bambu_show_toast(b, k2_toggle ? "已发送照明指令" : "已发送调速指令");
                    }
                }
            } else if (ev.key == HAL_KEY_3) {
                b->landscape = !b->landscape;
                ui_host_set_landscape(b->landscape);
                bambu_alloc_cam_fb(b, b->landscape);
                bambu_build_ui(b);
                if (use_mock) bambu_render_mock_camera(b);
                bambu_refresh_widgets(b);
                lv_obj_invalidate(lv_screen_active());
            } else if (ev.key == HAL_KEY_4) {
                running = false;
                break;
            }
        }

        uint64_t now = bsp_timer_get_us64();
        if (use_mock && (now - last_mock_us) >= 120000ULL) {
            last_mock_us = now;
            b->mock_tick++;
            if ((b->mock_tick % 25U) == 0U) {
                xSemaphoreTake(b->lock, portMAX_DELAY);
                if (strcasecmp(b->st.gcode_state, "RUNNING") == 0) {
                    b->st.progress = (b->st.progress >= 100) ? 12 : (b->st.progress + 1);
                    b->st.layer_num = (b->st.total_layer_num * b->st.progress) / 100;
                    b->st.remaining_min = (100 - b->st.progress) * 1;
                    b->st.nozzle_temp_x10 = 2345 + (int)(b->mock_tick % 11U);
                    b->st.bed_temp_x10 = 698 + (int)(b->mock_tick % 5U);
                }
                xSemaphoreGive(b->lock);
                atomic_store(&b->state_dirty, 1);
            }
            bambu_render_mock_camera(b);
        }

        if (atomic_exchange(&b->state_dirty, 0)) {
            bambu_refresh_widgets(b);
        }
        if (atomic_exchange(&b->cam_dirty, 0) && b->cam_img) {
            lv_obj_invalidate(b->cam_img);
        }
        if (b->toast_until_us > 0ULL && now >= b->toast_until_us && b->toast_pill) {
            b->toast_until_us = 0ULL;
            lv_obj_add_flag(b->toast_pill, LV_OBJ_FLAG_HIDDEN);
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    /* Clean shutdown: abort active network sockets first so worker tasks exit promptly */
    atomic_store(&b->stop_req, 1);
    net_tcp_close_ch(0);
    net_tcp_close_ch(1);
    for (int i = 0; i < 250 && (b->mqtt_task != NULL || b->cam_task != NULL); i++) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (b->mqtt_task != NULL) {
        vTaskDelete(b->mqtt_task);
        b->mqtt_task = NULL;
    }
    if (b->cam_task != NULL) {
        vTaskDelete(b->cam_task);
        b->cam_task = NULL;
    }
    ui_host_set_landscape(false);
    hal_input_destroy(&in);
    if (b->cam_fb) free(b->cam_fb);
    vSemaphoreDelete(b->lock);
    free(b);
    return 0;
}
