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
#include "bsp_cedrus.h"
#include "bsp_disp.h"
#include "bsp_dma_pool.h"
#include "bsp_lradc.h"
#include "bsp_timer.h"
#include "ff.h"
#include "hal_input.h"
#include "net_service.h"
#include "syscfg.h"
#include "ui/font_registry.h"
#include "ui_host.h"
#include "usb_service.h"
#include "vdec/h264_dpb.h"
#include "vdec/h264_parser.h"
#include "vdec/nalu.h"
#include "vfs_storage.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_ciphersuites.h"

#include "bambu_proto.h"

#define BM_UI_LAYER        2
#define BM_RTSP_AU_CAP     (384U * 1024U)
#define BM_RTSP_RTP_CAP    (16U * 1024U)
#define BM_RTSP_DMA_MIN    (16U * 1024U * 1024U)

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
    uint8_t                 *rx_buf;
    size_t                   rx_cap;
    size_t                   rx_pos;
    size_t                   rx_len;
    int                      last_rc;
    bool                     open;
} bm_tls_t;

typedef struct {
    atomic_int        stop_req;
    atomic_int        pending_cmd;
    atomic_int        state_dirty;
    atomic_int        cam_dirty;
    atomic_uint       cam_frames;
    atomic_int        mqtt_handshaking;
    atomic_int        mqtt_ready;
    atomic_int        hw_video_active;
    atomic_int        want_landscape;
    atomic_int        geom_dirty;

    SemaphoreHandle_t lock;
    TaskHandle_t      mqtt_task;
    TaskHandle_t      cam_task;

    uint32_t          phys_w;
    uint32_t          phys_h;
    bool              big_screen;  /* true on B0.1 800x1280 */
    bool              landscape;
    int               hud_corner;  /* 0=TR, 1=TL, 2=BR, 3=BL */
    bool              b01_hide_ui_for_video;

    /* Portrait preview cutout coordinates in logical/physical safe space (protected by lock) */
    uint32_t          cam_box_x;
    uint32_t          cam_box_y;
    uint32_t          cam_box_w;
    uint32_t          cam_box_h;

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

    /* Active LVGL UI widgets (rebuilt cleanly on Landscape <-> Portrait) */
    lv_obj_t         *root;
    lv_obj_t         *cam_vpane;
    lv_obj_t         *cam_img;
    lv_obj_t         *cam_wait_lbl;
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
    lv_obj_t         *fan_val_lbl;
    lv_obj_t         *spd_val_lbl;
    lv_obj_t         *lit_val_lbl;
    lv_obj_t         *toast_pill;
    lv_obj_t         *toast_lbl;
} bambu_ctx_t;

static inline uint32_t bm_landscape_top_bar_h(const bambu_ctx_t *b)
{
    /* B0.1 (800x1280 -> 1280x800): 80px top HUD + exact 1280x720 (16:9) video below.
     * Pass (360x640  -> 640x360):  48px translucent top HUD over full 640x360 video. */
    return b->big_screen ? 80U : 48U;
}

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
                        printf("[bambu] loaded %s (mode=%d ip=%s cam=%s:%u model=%s)\n",
                               k_paths[i], (int)cfg->mode, cfg->printer_ip,
                               bambu_cfg_effective_cam_host(cfg),
                               (unsigned)bambu_cfg_effective_cam_port(cfg),
                               cfg->printer_model);
                    }
                    free(buf);
                }
            }
            f_close(&f);
            return;
        }
    }

    /* First run: create editable template on active data drive (1: if mounted, else 0:) */
    const char *drv = vfs_storage_active_data_drive();
    char dir_path[24];
    char tpl_path[40];
    snprintf(dir_path, sizeof(dir_path), "%s/assets", drv);
    snprintf(tpl_path, sizeof(tpl_path), "%s/assets/bambulab.txt", drv);
    (void)f_mkdir(dir_path);
    if (f_open(&f, tpl_path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        const char *tpl = bambu_cfg_default_template();
        UINT bw = 0;
        (void)f_write(&f, tpl, (UINT)strlen(tpl), &bw);
        f_close(&f);
        printf("[bambu] created default template %s\n", tpl_path);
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
    uint32_t left_ms = bc->recv_timeout_ms ? bc->recv_timeout_ms : 500U;
    while (true) {
        if (bc->stop_req && atomic_load(bc->stop_req)) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
        uint32_t slice = (left_ms > 500U) ? 500U : left_ms;
        int r = net_tcp_recv_ch(bc->ch, buf, len, slice);
        if (r == -2) {
            if (left_ms <= slice) return MBEDTLS_ERR_SSL_TIMEOUT;
            left_ms -= slice;
            continue;
        }
        if (r < 0) {
            printf("[bambu] ch%d bio_recv(len=%u,tmo=%lu) failed rc=%d\n",
                   bc->ch, (unsigned)len, (unsigned long)bc->recv_timeout_ms, r);
            return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        }
        return r;
    }
}

static int bm_tcp_dial(int ch, const char *host, uint16_t port)
{
    uint64_t t0 = bsp_timer_get_us64();
    char wip[20];
    bool wifi_up = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0);
    bool has_tun = net_tunnel_has_peer();

    /* Prefer direct onboard Wi-Fi (wl0) whenever connected; only use PC reverse tunnel
     * when Wi-Fi is not up and a tunnel peer is available (e.g. USB RNDIS on 32M Pass). */
    if (!wifi_up && has_tun) {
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
                       const char *host, uint16_t port, uint32_t recv_tmo_ms,
                       bool prefer_chacha, size_t rx_buf_cap)
{
    static const int k_chacha_suites[] = {
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
        MBEDTLS_TLS_RSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_RSA_WITH_AES_128_CBC_SHA256,
        0
    };

    memset(t, 0, sizeof(*t));
    t->bio.ch = ch;
    t->bio.stop_req = stop_req;
    /* Use generous recv timeout during TLS handshake (soft crypto on ARM926 + Wi-Fi RTT),
     * then restore caller's recv_tmo_ms once handshake succeeds. */
    t->bio.recv_timeout_ms = (recv_tmo_ms > 8000U) ? recv_tmo_ms : 8000U;

    int dial_rc = bm_tcp_dial(ch, host, port);
    if (dial_rc != 0) {
        t->last_rc = dial_rc;
        return -1;
    }

    uint64_t t_hs = bsp_timer_get_us64();
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_ctr_drbg_init(&t->drbg);
    mbedtls_entropy_init(&t->entropy);

    const char *pers = "arkepass_bambu";
    int ret = mbedtls_ctr_drbg_seed(&t->drbg, mbedtls_entropy_func, &t->entropy,
                                    (const unsigned char *)pers, strlen(pers));
    if (ret != 0) {
        t->last_rc = ret;
        goto fail;
    }
    ret = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        t->last_rc = ret;
        goto fail;
    }
    if (prefer_chacha) {
        mbedtls_ssl_conf_ciphersuites(&t->conf, k_chacha_suites);
    }
    mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &t->drbg);
    ret = mbedtls_ssl_setup(&t->ssl, &t->conf);
    if (ret != 0) {
        t->last_rc = ret;
        goto fail;
    }
    /* Set SNI only for hostnames (skip numeric IPs if needed, harmless either way) */
    if (!isdigit((unsigned char)host[0])) {
        (void)mbedtls_ssl_set_hostname(&t->ssl, host);
    }
    mbedtls_ssl_set_bio(&t->ssl, &t->bio, bm_bio_send, bm_bio_recv, NULL);

    while ((ret = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            t->last_rc = ret;
            printf("[bambu] ch%d TLS handshake(%s:%u) failed: -0x%04X state=%d (%lums)\n",
                   ch, host, (unsigned)port, (unsigned)(-ret), (int)t->ssl.state,
                   (unsigned long)((bsp_timer_get_us64() - t_hs) / 1000ULL));
            goto fail;
        }
        if (stop_req && atomic_load(stop_req)) {
            t->last_rc = MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
            goto fail;
        }
    }
    if (rx_buf_cap > 0U) {
        t->rx_buf = (uint8_t *)malloc(rx_buf_cap);
        if (t->rx_buf) {
            t->rx_cap = rx_buf_cap;
        }
    }
    t->bio.recv_timeout_ms = recv_tmo_ms;
    t->open = true;
    printf("[bambu] ch%d TLS handshake(%s:%u) ok (%lums, cipher=%s)\n",
           ch, host, (unsigned)port,
           (unsigned long)((bsp_timer_get_us64() - t_hs) / 1000ULL),
           mbedtls_ssl_get_ciphersuite(&t->ssl));
    return 0;

fail:
    if (t->rx_buf) {
        free(t->rx_buf);
        t->rx_buf = NULL;
    }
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
    if (t->rx_buf) {
        free(t->rx_buf);
        t->rx_buf = NULL;
    }
    t->rx_cap = 0U;
    t->rx_pos = 0U;
    t->rx_len = 0U;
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
        if (r <= 0) {
            t->last_rc = r;
            return -1;
        }
        sent += (size_t)r;
    }
    return 0;
}

/* Returns >0 bytes read, 0 on timeout, <0 on EOF/error */
static int bm_tls_read_exact(bm_tls_t *t, uint8_t *buf, size_t need, bool allow_idle_timeout)
{
    if (!t->rx_buf) {
        size_t got = 0;
        while (got < need) {
            if (t->bio.stop_req && atomic_load(t->bio.stop_req)) return -1;
            int r = mbedtls_ssl_read(&t->ssl, buf + got, need - got);
            if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
            if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
                if (got == 0U && allow_idle_timeout) return 0;
                t->last_rc = r;
                return -2;
            }
            if (r <= 0) {
                t->last_rc = r;
                return -1;
            }
            got += (size_t)r;
        }
        return (int)got;
    }

    size_t got = 0U;
    while (got < need) {
        if (t->rx_pos < t->rx_len) {
            size_t avail = t->rx_len - t->rx_pos;
            size_t take = (need - got < avail) ? (need - got) : avail;
            memcpy(buf + got, t->rx_buf + t->rx_pos, take);
            t->rx_pos += take;
            got += take;
            continue;
        }
        if (t->bio.stop_req && atomic_load(t->bio.stop_req)) return -1;
        int r = mbedtls_ssl_read(&t->ssl, t->rx_buf, t->rx_cap);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
            if (got == 0U && allow_idle_timeout) return 0;
            t->last_rc = r;
            return -2;
        }
        if (r <= 0) {
            t->last_rc = r;
            return -1;
        }
        t->rx_pos = 0U;
        t->rx_len = (size_t)r;
    }
    return (int)got;
}

/* Streaming exact read that tolerates transient Wi-Fi/TLS timeouts up to max_stall_us */
static int bm_tls_read_exact_stream(bm_tls_t *t, uint8_t *buf, size_t need,
                                    uint64_t *last_rx_us, uint64_t max_stall_us)
{
    size_t got = 0U;
    while (got < need) {
        if (t->rx_buf && t->rx_pos < t->rx_len) {
            size_t avail = t->rx_len - t->rx_pos;
            size_t take = (need - got < avail) ? (need - got) : avail;
            memcpy(buf + got, t->rx_buf + t->rx_pos, take);
            t->rx_pos += take;
            got += take;
            continue;
        }
        if (t->bio.stop_req && atomic_load(t->bio.stop_req)) return -1;
        int r = t->rx_buf
            ? mbedtls_ssl_read(&t->ssl, t->rx_buf, t->rx_cap)
            : mbedtls_ssl_read(&t->ssl, buf + got, need - got);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
            if (last_rx_us && (bsp_timer_get_us64() - *last_rx_us) < max_stall_us) {
                continue;
            }
            t->last_rc = r;
            return -2;
        }
        if (r <= 0) {
            t->last_rc = r;
            return -1;
        }
        if (last_rx_us) *last_rx_us = bsp_timer_get_us64();
        if (t->rx_buf) {
            t->rx_pos = 0U;
            t->rx_len = (size_t)r;
        } else {
            got += (size_t)r;
        }
    }
    return (int)got;
}

static int bm_tls_skip_exact_stream(bm_tls_t *t, size_t need,
                                    uint64_t *last_rx_us, uint64_t max_stall_us)
{
    uint8_t scratch[256];
    while (need > 0U) {
        if (t->rx_buf && t->rx_pos < t->rx_len) {
            size_t avail = t->rx_len - t->rx_pos;
            size_t take = (need < avail) ? need : avail;
            t->rx_pos += take;
            need -= take;
            continue;
        }
        size_t chunk = (need > sizeof(scratch)) ? sizeof(scratch) : need;
        if (bm_tls_read_exact_stream(t, scratch, chunk, last_rx_us, max_stall_us) != (int)chunk) {
            return -1;
        }
        need -= chunk;
    }
    return 0;
}

/* Peek next byte from buffered TLS stream: returns 1 if ok, 0 on idle timeout, <0 on EOF/err */
static int bm_tls_peek_byte(bm_tls_t *t, uint8_t *out, bool allow_idle_timeout)
{
    if (t->rx_pos < t->rx_len) {
        *out = t->rx_buf[t->rx_pos];
        return 1;
    }
    while (true) {
        if (t->bio.stop_req && atomic_load(t->bio.stop_req)) return -1;
        int r = mbedtls_ssl_read(&t->ssl, t->rx_buf, t->rx_cap);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r == MBEDTLS_ERR_SSL_TIMEOUT) {
            if (allow_idle_timeout) return 0;
            t->last_rc = r;
            return -2;
        }
        if (r <= 0) {
            t->last_rc = r;
            return -1;
        }
        t->rx_pos = 0U;
        t->rx_len = (size_t)r;
        *out = t->rx_buf[0];
        return 1;
    }
}

static int bm_tls_skip_exact(bm_tls_t *t, size_t need)
{
    uint8_t scratch[256];
    while (need > 0U) {
        if (t->rx_buf && t->rx_pos < t->rx_len) {
            size_t avail = t->rx_len - t->rx_pos;
            size_t take = (need < avail) ? need : avail;
            t->rx_pos += take;
            need -= take;
            continue;
        }
        size_t chunk = (need > sizeof(scratch)) ? sizeof(scratch) : need;
        if (bm_tls_read_exact(t, scratch, chunk, false) != (int)chunk) return -1;
        need -= chunk;
    }
    return 0;
}

static int bm_tls_read_line(bm_tls_t *t, char *line, size_t cap)
{
    if (!line || cap < 2U) return -1;
    size_t pos = 0U;
    while (true) {
        uint8_t c = 0;
        if (bm_tls_read_exact(t, &c, 1U, false) != 1) return -1;
        if (pos + 1U < cap) {
            line[pos++] = (char)c;
        }
        if (c == '\n') break;
    }
    line[pos] = '\0';
    return (int)pos;
}

/* ---------- Camera RGB565 Buffer Management & Procedural Mock Renderer ---------- */

static void bambu_alloc_cam_fb(bambu_ctx_t *b, bool landscape)
{
    uint32_t w, h;
    int scale = 256;
    if (!landscape) {
        if (b->big_screen) {
            /* Fixed 704x396 (exact 16:9, 32px-aligned width) centered inside 800px portrait band */
            w = (b->phys_w >= 704U) ? 704U : (b->phys_w & ~31U);
            h = (w * 9U) / 16U;
        } else {
            w = 332; h = 186;
        }
    } else {
        /* Full-width landscape video pane (below top HUD on B0.1, full-screen on Pass) */
        w = b->phys_h;
        h = b->big_screen ? (b->phys_w - bm_landscape_top_bar_h(b)) : b->phys_w;
        scale = 256;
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
    const size_t k_rx_cap = 32U * 1024U;
    uint8_t *rx_body = (uint8_t *)malloc(k_rx_cap);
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

        /* Wait for onboard Wi-Fi (wl0) or reverse tunnel before dialing so boot-time
         * Wi-Fi auto-connect (~5-10s) never triggers false LAN failures or CLOUD fallback. */
        char wip[20];
        bool wifi_up = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0);
        bool has_tun = net_tunnel_has_peer();
        bool net_ready = wifi_up || has_tun;
        if (!net_ready) {
            syscfg_data_t *scfg = vfs_get_syscfg();
            bool wifi_auto = (scfg && scfg->wifi_auto_connect && syscfg_has_wifi(scfg));
            net_status_t ns;
            net_service_get_status(&ns);
            if (wifi_auto || !(ns.active && ns.link_up)) {
                bm_set_conn_note(b, "等待网络连接...");
                for (int w = 0; w < 5 && !atomic_load(&b->stop_req); w++) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                continue;
            }
        }

        const char *host   = use_cloud ? b->cfg.cloud_host : b->cfg.printer_ip;
        const char *user   = use_cloud ? b->cfg.cloud_account : "bblp";
        const char *pass   = use_cloud ? b->cfg.cloud_token : b->cfg.access_code;
        const char *serial = bambu_cfg_effective_serial(&b->cfg, use_cloud);

        bm_set_conn_note(b, use_cloud ? "正在连接拓竹云..." : "正在连接局域网打印机...");

        bm_tls_t tls;
        atomic_store(&b->mqtt_ready, 0);
        atomic_store(&b->mqtt_handshaking, 1);
        /* Use 4 KiB TLS read buffer + 1000ms read slice (internally 500ms-sliced for fast
         * stop/cmd responsiveness) so large pushall reports never split-timeout mid-packet. */
        int tls_rc = bm_tls_open(&tls, 0, &b->stop_req, host, BAMBU_MQTT_PORT, 1000U, false, 4096U);
        atomic_store(&b->mqtt_handshaking, 0);
        if (tls_rc != 0) {
            bool net_now = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0) || net_tunnel_has_peer();
            if (!use_cloud) {
                if (net_ready && net_now) {
                    lan_fails++;
                    if (lan_fails >= 3 && bambu_cfg_has_cloud(&b->cfg)) {
                        printf("[bambu] LAN failed 3x while network up -> auto fallback to Bambu Cloud\n");
                        use_cloud = true;
                    }
                }
            } else if (b->cfg.mode != BAMBU_MODE_CLOUD && bambu_cfg_has_lan(&b->cfg)) {
                printf("[bambu] CLOUD reconnect failed -> retrying preferred LAN\n");
                use_cloud = false;
                lan_fails = 0;
            }
            bm_set_conn_note(b, !net_now ? "等待网络连接..."
                                         : (use_cloud ? "云端重连中..." : "局域网连接失败，重连中..."));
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

        /* Expect CONNACK (0x20 0x02 flags rc), tolerate up to 8s Wi-Fi / broker latency */
        uint8_t ack[4] = {0};
        uint64_t ack_rx_us = bsp_timer_get_us64();
        int ack_rc = bm_tls_read_exact_stream(&tls, ack, 4U, &ack_rx_us, 8000000ULL);
        if (ack_rc != 4 || ack[0] != 0x20U || ack[3] != 0x00U) {
            printf("[bambu] MQTT CONNACK failed (read=%d hdr=0x%02x rc=%u)\n",
                   ack_rc, (unsigned)ack[0], (unsigned)ack[3]);
            bm_tls_close(&tls);
            bool net_now = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0) || net_tunnel_has_peer();
            if (!use_cloud && net_ready && net_now) {
                lan_fails++;
                if (lan_fails >= 3 && bambu_cfg_has_cloud(&b->cfg)) {
                    printf("[bambu] LAN MQTT auth/handshake failed 3x -> auto fallback to Bambu Cloud\n");
                    use_cloud = true;
                }
            } else if (use_cloud && b->cfg.mode != BAMBU_MODE_CLOUD && bambu_cfg_has_lan(&b->cfg)) {
                use_cloud = false;
                lan_fails = 0;
            }
            bm_set_conn_note(b, (ack_rc == 4) ? "MQTT 认证被拒绝" : "MQTT 握手超时，重连中...");
            for (int w = 0; w < 30 && !atomic_load(&b->stop_req); w++) {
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

        uint64_t conn_t0_us = bsp_timer_get_us64();
        uint64_t last_ping_us = conn_t0_us;
        const char *exit_reason = "stop_req";
        while (!atomic_load(&b->stop_req)) {
            /* Release camera task once first report arrives or 1.5s after CONNACK */
            if (!atomic_load(&b->mqtt_ready) &&
                (bsp_timer_get_us64() - conn_t0_us) >= 1500000ULL) {
                atomic_store(&b->mqtt_ready, 1);
            }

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
                if (bm_tls_write_all(&tls, ping, pn) != 0) {
                    exit_reason = "ping_write_err";
                    break;
                }
            }

            /* Read fixed header byte 0 (idle timeout returns 0 cleanly) */
            uint8_t b0 = 0;
            int r = bm_tls_read_exact(&tls, &b0, 1U, true);
            if (r == 0) continue;
            if (r < 0) {
                exit_reason = "hdr_read_err";
                break;
            }

            /* Read variable remaining length (1..4 bytes) with 8s stall tolerance
             * so camera TLS handshake / vdec bursts never abort mid-packet. */
            uint64_t pkt_rx_us = bsp_timer_get_us64();
            uint8_t vbuf[4];
            size_t vlen = 0U;
            uint32_t rem = 0U;
            size_t hbytes = 0U;
            int dec = 0;
            while (vlen < 4U) {
                if (bm_tls_read_exact_stream(&tls, &vbuf[vlen], 1U, &pkt_rx_us, 8000000ULL) != 1) {
                    dec = -1;
                    break;
                }
                vlen++;
                dec = bambu_mqtt_decode_varint(vbuf, vlen, &rem, &hbytes);
                if (dec != 0) break;
            }
            if (dec != 1) {
                exit_reason = "varint_err";
                break;
            }

            uint8_t pkt_type = (uint8_t)(b0 >> 4);
            uint8_t pkt_flags = (uint8_t)(b0 & 0x0FU);

            if (rem > k_rx_cap) {
                /* Drain oversized payload in chunks with stall tolerance instead of disconnecting */
                if (bm_tls_skip_exact_stream(&tls, rem, &pkt_rx_us, 8000000ULL) != 0) {
                    exit_reason = "oversize_drain_err";
                    break;
                }
                continue;
            }

            if (rem > 0U &&
                bm_tls_read_exact_stream(&tls, rx_body, rem, &pkt_rx_us, 8000000ULL) != (int)rem) {
                exit_reason = "body_read_err";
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
                    atomic_store(&b->mqtt_ready, 1);
                    if (changed) {
                        atomic_store(&b->state_dirty, 1);
                    }
                }
            }
        }

        printf("[bambu] ch0 MQTT disconnected (%s)\n", exit_reason);
        atomic_store(&b->mqtt_ready, 0);
        bm_tls_close(&tls);
        if (use_cloud && b->cfg.mode != BAMBU_MODE_CLOUD && bambu_cfg_has_lan(&b->cfg)) {
            printf("[bambu] CLOUD session ended -> resetting to prefer LAN on reconnect\n");
            use_cloud = false;
            lan_fails = 0;
        }
        if (!atomic_load(&b->stop_req)) {
            xSemaphoreTake(b->lock, portMAX_DELAY);
            b->st.online = false;
            snprintf(b->conn_note, sizeof(b->conn_note), "连接断开，重连中...");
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

/* ---------- Channel 1: Cedrus 3-Slot H.264 Hardware Decoder & DEFE Scanout ---------- */

typedef struct {
    bsp_cedrus_session_t cedrus;
    struct h264_parser   parser;
    struct h264_dpb      dpb;
    void                *rot_bufs[3];
    uint32_t             rot_buf_size;
    int                  rot_buf_count;
    int                  rot_toggle;
    uint32_t             rot_flip_vsync;
    bool                 rot_flip_valid;
    void                *sd_tmp_buf;
    uint32_t             sd_tmp_size;
    bool                 sd_prepared_land;
    bool                 sd_is_half_src;
    int                  sd_prepared_slot;
    uint32_t             sd_out_w;
    uint32_t             sd_out_h;
    uint32_t             sd_stride;
    uint32_t             sd_uv;
    int                  last_shown_slot;
    bool                 cedrus_open;
    bool                 dpb_configured;
    bool                 wait_idr;
    int                  dpb_max_ref;
    int                  dpb_max_fnum;
    uint32_t             cedrus_w;
    uint32_t             cedrus_h;
    uint32_t             err_cnt;
    uint32_t             frames_ok;
    uint64_t             fps_t0_us;
    uint32_t             fps_cnt;
    uint32_t             fps_x10;
    uint64_t             stat_dec_us;
    uint64_t             stat_sdrot_us;
    uint64_t             stat_tls_us;
    uint32_t             stat_dec_cnt;
    uint32_t             stat_disp_cnt;
    uint32_t             stat_rot_cnt;
    uint32_t             stat_skip_rot;
    uint32_t             stat_max_backlog;
    uint64_t             stat_lag_us;
    uint32_t             stat_lag_max_ms;
    uint32_t             stat_lag_cnt;
    uint32_t             consec_skip_rot;
    uint64_t             last_present_us;
    uint8_t              sps_cache[240];
    size_t               sps_len;
    uint8_t              pps_cache[240];
    size_t               pps_len;
    uint8_t              sps_pps_cache[BAMBU_SDP_PARAM_CAP];
    size_t               sps_pps_len;
    bool                 have_param_sets;
    bool                 logged_first;
} bm_h264_dec_t;

#define BM_AU_RING_SLOTS            36U
#define BM_AU_ARENA_BYTES           (512U * 1024U)
#define BM_CATCHUP_JUMP_IDR_AUS      2U
#define BM_CATCHUP_SKIP_ROT_AUS      3U
#define BM_CATCHUP_SKIP_ROT_AUS_HALF 6U
#define BM_CATCHUP_MAX_CONSEC_SKIP   1U

typedef struct {
    uint32_t off;
    uint32_t len;
    uint32_t rtp_ts;
    uint64_t rx_us;
    bool     has_idr;
} bm_au_desc_t;

typedef struct {
    SemaphoreHandle_t mtx;
    uint8_t          *arena;
    uint32_t          arena_cap;
    uint32_t          wr_off;
    bm_au_desc_t      slots[BM_AU_RING_SLOTS];
    uint32_t          head;
    uint32_t          tail;
    uint32_t          count;
    atomic_uint       avail_cnt;
    atomic_int        stop;
    atomic_int        done;
    bool              drop_until_idr;

    uint8_t           sps_buf[240];
    size_t            sps_len;
    uint8_t           pps_buf[240];
    size_t            pps_len;
    uint32_t          param_gen;

    uint32_t          stat_evicted_aus;
    uint32_t          stat_idr_snaps;
    uint32_t          stat_max_q_aus;
    uint32_t          stat_max_backlog;
} bm_au_ring_t;

typedef struct {
    bambu_ctx_t   *b;
    bm_h264_dec_t *dec;
    bm_tls_t      *tls;
    bm_au_ring_t  *ring;
} bm_h264_cb_ctx_t;

static size_t bm_tls_rx_backlog(bm_tls_t *t)
{
    if (!t || !t->open) return 0U;
    size_t avail = 0U;
    if (t->rx_buf && t->rx_pos < t->rx_len) {
        avail += (t->rx_len - t->rx_pos);
    }
    avail += mbedtls_ssl_get_bytes_avail(&t->ssl);
    avail += net_tcp_rx_avail_ch(t->bio.ch);
    return avail;
}

static void bm_set_cam_note(bambu_ctx_t *b, const char *note)
{
    xSemaphoreTake(b->lock, portMAX_DELAY);
    snprintf(b->cam_note, sizeof(b->cam_note), "%s", note ? note : "");
    xSemaphoreGive(b->lock);
    atomic_store(&b->state_dirty, 1);
}

static void bm_fit_rect(uint32_t src_w, uint32_t src_h,
                        uint32_t box_x, uint32_t box_y,
                        uint32_t box_w, uint32_t box_h,
                        uint32_t *dx, uint32_t *dy,
                        uint32_t *dw, uint32_t *dh)
{
    if (src_w == 0U || src_h == 0U || box_w == 0U || box_h == 0U) {
        *dx = box_x; *dy = box_y; *dw = box_w; *dh = box_h;
        return;
    }
    uint32_t ow, oh;
    if ((uint64_t)src_w * box_h >= (uint64_t)box_w * src_h) {
        ow = box_w;
        oh = (uint32_t)(((uint64_t)src_h * box_w) / src_w);
    } else {
        oh = box_h;
        ow = (uint32_t)(((uint64_t)src_w * box_h) / src_h);
    }
    if (ow < 16U) ow = 16U;
    if (oh < 16U) oh = 16U;
    if (ow > box_w) ow = box_w;
    if (oh > box_h) oh = box_h;
    ow &= ~1U;
    oh &= ~1U;
    *dw = ow;
    *dh = oh;
    *dx = box_x + (box_w - ow) / 2U;
    *dy = box_y + (box_h - oh) / 2U;
}

static void bm_sps_dimensions(const struct h264_sps *sps, uint32_t *out_w, uint32_t *out_h)
{
    uint32_t w = (uint32_t)(sps->pic_width_in_mbs_minus1 + 1U) * 16U;
    uint32_t h = (uint32_t)(sps->pic_height_in_map_units_minus1 + 1U) * 16U *
                 (sps->frame_mbs_only_flag ? 1U : 2U);
    if (sps->frame_cropping_flag) {
        uint32_t crop_ux = (sps->chroma_format_idc == 0U || sps->chroma_format_idc == 3U) ? 1U : 2U;
        uint32_t crop_uy = ((sps->chroma_format_idc == 1U) ? 2U : 1U) *
                           (sps->frame_mbs_only_flag ? 1U : 2U);
        uint32_t cx = (sps->frame_crop_left_offset + sps->frame_crop_right_offset) * crop_ux;
        uint32_t cy = (sps->frame_crop_top_offset + sps->frame_crop_bottom_offset) * crop_uy;
        if (cx < w) w -= cx;
        if (cy < h) h -= cy;
    }
    *out_w = w;
    *out_h = h;
}

static void bm_h264_free_sd_tmp(bm_h264_dec_t *d)
{
    if (d->sd_tmp_buf) {
        bsp_dma_pool_free(d->sd_tmp_buf);
        d->sd_tmp_buf = NULL;
    }
    d->sd_tmp_size = 0U;
    d->sd_is_half_src = false;
    d->sd_prepared_slot = -1;
}

static bool bm_h264_ensure_sd_tmp(bm_h264_dec_t *d, uint32_t sz)
{
    if (d->sd_tmp_buf && d->sd_tmp_size == sz) {
        return true;
    }
    bm_h264_free_sd_tmp(d);
    d->sd_tmp_buf = bsp_dma_pool_alloc(sz, 4096U);
    if (!d->sd_tmp_buf) {
        printf("[bambu] sd_tmp alloc(%lu KiB) failed (DMA %u/%u KiB)\n",
               (unsigned long)(sz / 1024U),
               (unsigned)(bsp_dma_pool_used() / 1024U),
               (unsigned)(bsp_dma_pool_total() / 1024U));
        return false;
    }
    d->sd_tmp_size = sz;
    return true;
}

static void bm_h264_free_rot(bm_h264_dec_t *d)
{
    if (d->rot_flip_valid) {
        (void)bsp_disp_wait_vsync(25U);
    }
    for (int i = 0; i < 3; i++) {
        if (d->rot_bufs[i]) {
            bsp_dma_pool_free(d->rot_bufs[i]);
            d->rot_bufs[i] = NULL;
        }
    }
    bm_h264_free_sd_tmp(d);
    d->rot_buf_size = 0U;
    d->rot_buf_count = 0;
    d->rot_toggle = 0;
    d->rot_flip_vsync = 0U;
    d->rot_flip_valid = false;
    d->sd_out_w = 0U;
    d->sd_out_h = 0U;
    d->sd_stride = 0U;
    d->sd_uv = 0U;
}

static bool bm_h264_ensure_rot_bufs(bm_h264_dec_t *d, uint32_t sz, int want_count, const char *tag)
{
    if (d->rot_buf_size == sz && d->rot_buf_count >= 2) {
        return true;
    }
    bm_h264_free_rot(d);
    if (want_count < 2) want_count = 2;
    if (want_count > 3) want_count = 3;
    int got = 0;
    for (int i = 0; i < want_count; i++) {
        d->rot_bufs[i] = bsp_dma_pool_alloc(sz, 4096U);
        if (!d->rot_bufs[i]) break;
        got++;
    }
    if (got >= 2) {
        d->rot_buf_size = sz;
        d->rot_buf_count = got;
        return true;
    }
    printf("[bambu] %s alloc(%lu KiB x%d) failed (DMA %u/%u KiB)\n",
           tag, (unsigned long)(sz / 1024U), want_count,
           (unsigned)(bsp_dma_pool_used() / 1024U),
           (unsigned)(bsp_dma_pool_total() / 1024U));
    bm_h264_free_rot(d);
    return false;
}

static void *bm_h264_next_rot_buf(bm_h264_dec_t *d)
{
    int idx = d->rot_toggle % d->rot_buf_count;
    d->rot_toggle = (idx + 1) % d->rot_buf_count;
    /* Triple buffering guarantees DEFE has moved past this buffer (>=2 frames ago);
     * only wait for VSync when falling back to 2 buffers. */
    if (d->rot_buf_count < 3 && d->rot_flip_valid &&
        (uint32_t)(bsp_disp_get_vsync_count() - d->rot_flip_vsync) < 2U) {
        (void)bsp_disp_wait_vsync(20U);
    }
    return d->rot_bufs[idx];
}

static void bm_h264_close(bambu_ctx_t *b, bm_h264_dec_t *d)
{
    atomic_store(&b->hw_video_active, 0);
    atomic_store(&b->state_dirty, 1);
    bsp_disp_video_enable(false);
    if (d->cedrus_open) {
        bsp_cedrus_session_close(&d->cedrus);
        d->cedrus_open = false;
    }
    bm_h264_free_rot(d);
    d->dpb_configured = false;
    d->dpb_max_ref = 0;
    d->dpb_max_fnum = 0;
    d->cedrus_w = 0U;
    d->cedrus_h = 0U;
    d->last_shown_slot = -1;
}

static const struct h264_sps *bm_h264_find_active_sps(const struct h264_parser *p)
{
    const struct h264_sps *sps = h264_parser_get_sps(p, 0);
    if (sps && sps->valid) return sps;
    for (int id = 1; id < 32; id++) {
        sps = h264_parser_get_sps(p, id);
        if (sps && sps->valid) return sps;
    }
    return NULL;
}

static bool bm_h264_ensure_open(bambu_ctx_t *b, bm_h264_dec_t *d, const struct h264_sps *sps)
{
    if (!sps || !sps->valid) return false;
    uint32_t w = 0U, h = 0U;
    bm_sps_dimensions(sps, &w, &h);
    if (w < 64U || h < 64U || w > 1920U || h > 1088U) {
        printf("[bambu] H.264 resolution %lux%lu out of Cedrus range\n",
               (unsigned long)w, (unsigned long)h);
        return false;
    }

    uint32_t cap_cnt = (w * h > 1280U * 720U) ? 3U : 4U;
    int max_ref = sps->max_num_ref_frames ? (int)sps->max_num_ref_frames : 1;
    if (max_ref > (int)cap_cnt - 2) max_ref = (int)cap_cnt - 2;
    if (max_ref < 1) max_ref = 1;
    int max_fnum = 1 << (sps->log2_max_frame_num_minus4 + 4);

    if (d->cedrus_open && d->cedrus_w == w && d->cedrus_h == h) {
        if (!d->dpb_configured || d->dpb_max_ref != max_ref || d->dpb_max_fnum != max_fnum) {
            h264_dpb_init(&d->dpb, (int)d->cedrus.cap_count, max_ref, max_fnum, 0);
            d->last_shown_slot = -1;
            d->dpb_configured = true;
            d->dpb_max_ref = max_ref;
            d->dpb_max_fnum = max_fnum;
        }
        return true;
    }

    bm_h264_close(b, d);
    bool opened = false;
    uint32_t try_cap = cap_cnt;
    while (try_cap >= 2U) {
        if (bsp_cedrus_session_open(&d->cedrus, w, h, try_cap, BM_RTSP_AU_CAP) == 0) {
            cap_cnt = try_cap;
            opened = true;
            break;
        }
        printf("[bambu] bsp_cedrus_session_open(%lux%lu, slots=%lu) retry fallback (DMA %u/%u KiB)\n",
               (unsigned long)w, (unsigned long)h, (unsigned long)try_cap,
               (unsigned)(bsp_dma_pool_used() / 1024U),
               (unsigned)(bsp_dma_pool_total() / 1024U));
        try_cap--;
    }
    if (!opened) {
        printf("[bambu] bsp_cedrus_session_open(%lux%lu, slots=%lu) failed (DMA %u/%u KiB)\n",
               (unsigned long)w, (unsigned long)h, (unsigned long)cap_cnt,
               (unsigned)(bsp_dma_pool_used() / 1024U),
               (unsigned)(bsp_dma_pool_total() / 1024U));
        return false;
    }
    h264_dpb_init(&d->dpb, (int)cap_cnt, max_ref, max_fnum, 0);
    d->dpb_configured = true;
    d->dpb_max_ref = max_ref;
    d->dpb_max_fnum = max_fnum;
    d->last_shown_slot = -1;
    d->cedrus_w = w;
    d->cedrus_h = h;
    d->cedrus_open = true;
    printf("[bambu] Cedrus RTSPS H.264 ready: %lux%lu (slots=%lu ref=%d DMA=%u/%u KiB)\n",
           (unsigned long)w, (unsigned long)h, (unsigned long)cap_cnt, max_ref,
           (unsigned)(bsp_dma_pool_used() / 1024U),
           (unsigned)(bsp_dma_pool_total() / 1024U));
    return true;
}

static void bm_h264_feed_param_sets(bm_h264_dec_t *d, const uint8_t *annexb, size_t len)
{
    if (!annexb || len < 5U) return;
    unsigned int cursor = 0;
    struct nalu n;
    while (nalu_next_annexb(annexb, len, &cursor, &n)) {
        unsigned int t = nalu_h264_type(&n);
        if (t == H264_NAL_SPS && n.size <= sizeof(d->sps_cache)) {
            memcpy(d->sps_cache, n.data, n.size);
            d->sps_len = n.size;
            if (h264_parser_parse_param_nal(&d->parser, &n) == 0) {
                d->have_param_sets = true;
            }
        } else if (t == H264_NAL_PPS && n.size <= sizeof(d->pps_cache)) {
            memcpy(d->pps_cache, n.data, n.size);
            d->pps_len = n.size;
            if (h264_parser_parse_param_nal(&d->parser, &n) == 0) {
                d->have_param_sets = true;
            }
        }
    }
}

static void bm_h264_reapply_cached_params(bm_h264_dec_t *d)
{
    if (d->sps_len > 0U) {
        struct nalu n = { .data = d->sps_cache, .size = (unsigned int)d->sps_len };
        if (h264_parser_parse_param_nal(&d->parser, &n) == 0) d->have_param_sets = true;
    }
    if (d->pps_len > 0U) {
        struct nalu n = { .data = d->pps_cache, .size = (unsigned int)d->pps_len };
        if (h264_parser_parse_param_nal(&d->parser, &n) == 0) d->have_param_sets = true;
    }
}

static void bm_au_ring_destroy(bm_au_ring_t *r)
{
    if (!r) return;
    if (r->mtx) {
        vQueueDelete(r->mtx);
        r->mtx = NULL;
    }
    if (r->arena) {
        free(r->arena);
        r->arena = NULL;
    }
}

static bool bm_au_ring_init(bm_au_ring_t *r, const uint8_t *init_params, size_t init_len)
{
    memset(r, 0, sizeof(*r));
    r->arena = (uint8_t *)malloc(BM_AU_ARENA_BYTES);
    r->mtx = xSemaphoreCreateMutex();
    if (!r->arena || !r->mtx) {
        bm_au_ring_destroy(r);
        return false;
    }
    r->arena_cap = BM_AU_ARENA_BYTES;
    atomic_init(&r->avail_cnt, 0U);
    atomic_init(&r->stop, 0);
    atomic_init(&r->done, 0);

    if (init_params && init_len >= 5U) {
        unsigned int cursor = 0U;
        struct nalu n;
        while (nalu_next_annexb(init_params, (unsigned int)init_len, &cursor, &n)) {
            unsigned int t = nalu_h264_type(&n);
            if (t == H264_NAL_SPS && n.size <= sizeof(r->sps_buf)) {
                memcpy(r->sps_buf, n.data, n.size);
                r->sps_len = n.size;
                r->param_gen++;
            } else if (t == H264_NAL_PPS && n.size <= sizeof(r->pps_buf)) {
                memcpy(r->pps_buf, n.data, n.size);
                r->pps_len = n.size;
                r->param_gen++;
            }
        }
    }
    return true;
}

static void bm_au_ring_capture_params(bm_au_ring_t *r, const uint8_t *annexb, size_t len)
{
    unsigned int cursor = 0U;
    struct nalu n;
    while (nalu_next_annexb(annexb, (unsigned int)len, &cursor, &n)) {
        unsigned int t = nalu_h264_type(&n);
        if (t == H264_NAL_SPS && n.size <= sizeof(r->sps_buf)) {
            memcpy(r->sps_buf, n.data, n.size);
            r->sps_len = n.size;
            r->param_gen++;
        } else if (t == H264_NAL_PPS && n.size <= sizeof(r->pps_buf)) {
            memcpy(r->pps_buf, n.data, n.size);
            r->pps_len = n.size;
            r->param_gen++;
        }
    }
}

static bool bm_au_ring_can_fit(const bm_au_ring_t *r, uint32_t len, uint32_t *write_off_out)
{
    if (len > r->arena_cap || r->count >= BM_AU_RING_SLOTS) return false;
    if (r->count == 0U) {
        *write_off_out = 0U;
        return true;
    }
    uint32_t oldest_off = r->slots[r->head].off;
    uint32_t wr = r->wr_off;
    if (wr >= oldest_off) {
        if (r->arena_cap - wr >= len) {
            *write_off_out = wr;
            return true;
        }
        if (oldest_off >= len) {
            *write_off_out = 0U;
            return true;
        }
        return false;
    }
    if (oldest_off - wr >= len) {
        *write_off_out = wr;
        return true;
    }
    return false;
}

static void bm_rtsp_on_au_enqueue(const uint8_t *annexb, size_t len,
                                  uint32_t rtp_ts, bool has_idr, void *user)
{
    bm_h264_cb_ctx_t *cb = (bm_h264_cb_ctx_t *)user;
    bm_au_ring_t *r = cb ? cb->ring : NULL;
    if (!r || !annexb || len == 0U || len > r->arena_cap) return;

    xSemaphoreTake(r->mtx, portMAX_DELAY);
    bm_au_ring_capture_params(r, annexb, len);

    if (r->drop_until_idr) {
        if (!has_idr) {
            r->stat_evicted_aus++;
            xSemaphoreGive(r->mtx);
            return;
        }
        r->drop_until_idr = false;
    }

    if (has_idr && r->count >= BM_CATCHUP_JUMP_IDR_AUS) {
        r->stat_evicted_aus += r->count;
        r->stat_idr_snaps++;
        r->head = 0U;
        r->tail = 0U;
        r->count = 0U;
        r->wr_off = 0U;
    }

    uint32_t dst_off = 0U;
    if (!bm_au_ring_can_fit(r, (uint32_t)len, &dst_off)) {
        r->stat_evicted_aus += r->count;
        r->head = 0U;
        r->tail = 0U;
        r->count = 0U;
        r->wr_off = 0U;
        if (!has_idr) {
            r->drop_until_idr = true;
            r->stat_evicted_aus++;
            xSemaphoreGive(r->mtx);
            return;
        }
        dst_off = 0U;
    }

    memcpy(r->arena + dst_off, annexb, len);
    bm_au_desc_t *s = &r->slots[r->tail];
    s->off     = dst_off;
    s->len     = (uint32_t)len;
    s->rtp_ts  = rtp_ts;
    s->rx_us   = bsp_timer_get_us64();
    s->has_idr = has_idr;

    r->wr_off = dst_off + (uint32_t)len;
    r->tail   = (r->tail + 1U) % BM_AU_RING_SLOTS;
    r->count++;
    if (r->count > r->stat_max_q_aus) r->stat_max_q_aus = r->count;
    atomic_store(&r->avail_cnt, r->count);
    xSemaphoreGive(r->mtx);
}

static bool bm_au_ring_pop(bm_au_ring_t *r, uint8_t *dst_buf, size_t dst_cap,
                            size_t *out_len, uint32_t *out_rtp_ts,
                            uint64_t *out_rx_us, bool *out_has_idr,
                            uint32_t *out_remaining,
                            uint8_t *sps_out, size_t *sps_len,
                            uint8_t *pps_out, size_t *pps_len,
                            uint32_t *param_gen_io)
{
    if (!r || atomic_load(&r->avail_cnt) == 0U) return false;
    xSemaphoreTake(r->mtx, portMAX_DELAY);
    if (r->count == 0U) {
        atomic_store(&r->avail_cnt, 0U);
        xSemaphoreGive(r->mtx);
        return false;
    }
    bm_au_desc_t *s = &r->slots[r->head];
    bool ok = (s->len <= dst_cap);
    if (ok) {
        memcpy(dst_buf, r->arena + s->off, s->len);
        *out_len = s->len;
        if (out_rtp_ts) *out_rtp_ts = s->rtp_ts;
        if (out_rx_us) *out_rx_us = s->rx_us;
        if (out_has_idr) *out_has_idr = s->has_idr;
    }
    r->head = (r->head + 1U) % BM_AU_RING_SLOTS;
    r->count--;
    if (r->count == 0U) r->wr_off = 0U;
    atomic_store(&r->avail_cnt, r->count);
    if (out_remaining) *out_remaining = r->count;

    if (param_gen_io && r->param_gen != *param_gen_io) {
        if (sps_out && sps_len && r->sps_len > 0U && r->sps_len <= 240U) {
            memcpy(sps_out, r->sps_buf, r->sps_len);
            *sps_len = r->sps_len;
        }
        if (pps_out && pps_len && r->pps_len > 0U && r->pps_len <= 240U) {
            memcpy(pps_out, r->pps_buf, r->pps_len);
            *pps_len = r->pps_len;
        }
        *param_gen_io = r->param_gen;
    }
    xSemaphoreGive(r->mtx);
    return ok;
}

/* Live CLI diagnostics & VE secondary output selector:
 *   mode 0 = portrait CPU bm_st12_downsample_2x, landscape full-res 1080p VE SDROT 90 deg
 *   mode 1 = portrait VE MPEG SDROT 0x1D4 with ctrl_raw
 *   mode 2 = VE H.264 secondary 1/2 scale 0x240 (default 0x501):
 *            portrait -> direct 960x540 display;
 *            landscape -> 960x540 in-flight + triple-buffered VE SDROT 90 deg (540x960)
 *   mode 3 = landscape VE H.264 secondary output 0x240 direct probe with ctrl_raw */
static _Atomic uint32_t s_bm_vscale_mode = 2U;
static _Atomic uint32_t s_bm_vscale_ctrl = 0x00000501U;
static char     s_bm_live_stats[320]  = "no live RTSPS stats yet";
static uint32_t s_bm_diag_reconn      = 0U;
static char     s_bm_diag_target[64]  = "none";
static char     s_bm_diag_exit[32]    = "none";
static int      s_bm_diag_rc          = 0;
static uint32_t s_bm_diag_dur_s       = 0U;
static uint32_t s_bm_diag_frames      = 0U;

int bambu_panel_get_live_stats(char *buf, size_t cap)
{
    if (!buf || cap == 0U) return -1;
    snprintf(buf, cap,
             "%s | target=%s reconn=%lu last_exit=%s last_rc=%d last_dur_s=%lu last_frames=%lu",
             s_bm_live_stats,
             s_bm_diag_target,
             (unsigned long)s_bm_diag_reconn,
             s_bm_diag_exit,
             s_bm_diag_rc,
             (unsigned long)s_bm_diag_dur_s,
             (unsigned long)s_bm_diag_frames);
    return 0;
}

void bambu_panel_set_vscale_ctrl(uint32_t mode, uint32_t ctrl_raw)
{
    atomic_store(&s_bm_vscale_ctrl, ctrl_raw);
    atomic_store(&s_bm_vscale_mode, mode);
}

/* Fast 32-bit word-aligned 2x2 decimation of Allwinner 32x32 tiled NV12 (ST12).
 * Each 32x32 output tile maps to a 2x2 quad of 32x32 input tiles:
 *   Y  plane: keep even bytes (b0,b2,b4,b6) from even rows (0,2,...,30)
 *   UV plane: keep even 16-bit UV pairs from even rows (0,2,...,30)
 * Keeps DEFE horizontal input <= 960 px (within suniv DEFE line buffer) and
 * avoids >2x downscale distortion on 1920x1080 portrait streams. */
static void bm_st12_downsample_2x(const uint8_t *src_y, const uint8_t *src_uv,
                                  uint32_t src_h, uint32_t src_stride,
                                  uint8_t *dst_y, uint8_t *dst_uv,
                                  uint32_t dst_h, uint32_t dst_stride)
{
    uint32_t src_tx = src_stride >> 5;
    uint32_t dst_tx = dst_stride >> 5;
    uint32_t src_y_ty = (src_h + 31U) >> 5;
    uint32_t dst_y_ty = (dst_h + 31U) >> 5;
    uint32_t src_uv_ty = (((src_h + 1U) >> 1) + 31U) >> 5;
    uint32_t dst_uv_ty = (((dst_h + 1U) >> 1) + 31U) >> 5;

    for (uint32_t dty = 0U; dty < dst_y_ty; dty++) {
        for (uint32_t dtx = 0U; dtx < dst_tx; dtx++) {
            uint32_t *dtile = (uint32_t *)(dst_y + ((dty * dst_tx + dtx) << 10));
            for (uint32_t qy = 0U; qy < 2U; qy++) {
                uint32_t sty = (dty << 1) + qy;
                if (sty >= src_y_ty) {
                    memset(dtile + (qy << 7), 0x10, 512U);
                    continue;
                }
                for (uint32_t qx = 0U; qx < 2U; qx++) {
                    uint32_t stx = (dtx << 1) + qx;
                    if (stx >= src_tx) {
                        uint32_t *dp = dtile + (qy << 7) + (qx << 2);
                        for (uint32_t r = 0U; r < 16U; r++) {
                            dp[0] = 0x10101010UL; dp[1] = 0x10101010UL;
                            dp[2] = 0x10101010UL; dp[3] = 0x10101010UL;
                            dp += 8U;
                        }
                        continue;
                    }
                    const uint32_t *sp = (const uint32_t *)(src_y + ((sty * src_tx + stx) << 10));
                    uint32_t *dp = dtile + (qy << 7) + (qx << 2);
                    for (uint32_t r = 0U; r < 16U; r++) {
                        uint32_t w0 = sp[0], w1 = sp[1], w2 = sp[2], w3 = sp[3];
                        uint32_t w4 = sp[4], w5 = sp[5], w6 = sp[6], w7 = sp[7];
                        dp[0] = (w0 & 0xFFU) | ((w0 >> 8) & 0xFF00U) |
                                ((w1 & 0xFFU) << 16) | ((w1 & 0xFF0000U) << 8);
                        dp[1] = (w2 & 0xFFU) | ((w2 >> 8) & 0xFF00U) |
                                ((w3 & 0xFFU) << 16) | ((w3 & 0xFF0000U) << 8);
                        dp[2] = (w4 & 0xFFU) | ((w4 >> 8) & 0xFF00U) |
                                ((w5 & 0xFFU) << 16) | ((w5 & 0xFF0000U) << 8);
                        dp[3] = (w6 & 0xFFU) | ((w6 >> 8) & 0xFF00U) |
                                ((w7 & 0xFFU) << 16) | ((w7 & 0xFF0000U) << 8);
                        sp += 16U;
                        dp += 8U;
                    }
                }
            }
        }
    }

    for (uint32_t dty = 0U; dty < dst_uv_ty; dty++) {
        for (uint32_t dtx = 0U; dtx < dst_tx; dtx++) {
            uint32_t *dtile = (uint32_t *)(dst_uv + ((dty * dst_tx + dtx) << 10));
            for (uint32_t qy = 0U; qy < 2U; qy++) {
                uint32_t sty = (dty << 1) + qy;
                if (sty >= src_uv_ty) {
                    memset(dtile + (qy << 7), 0x80, 512U);
                    continue;
                }
                for (uint32_t qx = 0U; qx < 2U; qx++) {
                    uint32_t stx = (dtx << 1) + qx;
                    if (stx >= src_tx) {
                        uint32_t *dp = dtile + (qy << 7) + (qx << 2);
                        for (uint32_t r = 0U; r < 16U; r++) {
                            dp[0] = 0x80808080UL; dp[1] = 0x80808080UL;
                            dp[2] = 0x80808080UL; dp[3] = 0x80808080UL;
                            dp += 8U;
                        }
                        continue;
                    }
                    const uint32_t *sp = (const uint32_t *)(src_uv + ((sty * src_tx + stx) << 10));
                    uint32_t *dp = dtile + (qy << 7) + (qx << 2);
                    for (uint32_t r = 0U; r < 16U; r++) {
                        uint32_t w0 = sp[0], w1 = sp[1], w2 = sp[2], w3 = sp[3];
                        uint32_t w4 = sp[4], w5 = sp[5], w6 = sp[6], w7 = sp[7];
                        dp[0] = (w0 & 0xFFFFU) | (w1 << 16);
                        dp[1] = (w2 & 0xFFFFU) | (w3 << 16);
                        dp[2] = (w4 & 0xFFFFU) | (w5 << 16);
                        dp[3] = (w6 & 0xFFFFU) | (w7 << 16);
                        sp += 16U;
                        dp += 8U;
                    }
                }
            }
        }
    }
}

static void bm_h264_present_slot(bambu_ctx_t *b, bm_h264_dec_t *d, int slot)
{
    if (!d->cedrus_open || slot < 0 || (uint32_t)slot >= d->cedrus.cap_count) return;

    bool land = (atomic_load(&b->want_landscape) != 0);

    const uint8_t *src_buf = (const uint8_t *)d->cedrus.cap_bufs[slot];
    const uint8_t *disp_buf = src_buf;
    uint32_t disp_w = d->cedrus.width;
    uint32_t disp_h = d->cedrus.height;
    uint32_t disp_stride = d->cedrus.cap_stride;
    uint32_t disp_uv_off = d->cedrus.cap_uv_offset;

    if (d->cedrus.sd_dst_buf != NULL && d->sd_out_w > 0U &&
        d->sd_prepared_land == land && !d->sd_is_half_src) {
        /* Already scaled/rotated in-flight during H.264 decode via VE_H264_SDROT_CTRL.
         * Buffer selection & VSync pacing already happened before decode — do NOT
         * advance rot_toggle or wait for VSync a second time here. */
        d->stat_rot_cnt++;
        disp_buf = (const uint8_t *)d->cedrus.sd_dst_buf;
        disp_w = d->sd_out_w;
        disp_h = d->sd_out_h;
        disp_stride = d->sd_stride;
        disp_uv_off = d->sd_uv;
    } else if (land) {
        /* Match ui_host_set_landscape(true) 90 deg CW mapping via VE SDROT.
         * When mode=2 in-flight 1/2 scale produced a 960x540 ST12 frame for this slot,
         * rotate that 1/4-pixel buffer into triple-buffered 540x960 (~5ms, zero VSync stall);
         * otherwise fall back to full-res 1920x1080 -> 1080x1920 SDROT (mode=0 quality tier). */
        bool use_half = (d->sd_is_half_src && d->cedrus.sd_dst_buf != NULL &&
                         d->sd_out_w > 0U && slot == d->sd_prepared_slot);
        const void *rot_src = use_half ? d->cedrus.sd_dst_buf : (const void *)src_buf;
        uint32_t rot_in_w = use_half ? d->sd_out_w : d->cedrus.width;
        uint32_t rot_in_h = use_half ? d->sd_out_h : d->cedrus.height;
        uint32_t out_w = rot_in_h;
        uint32_t out_h = rot_in_w;
        int want_bufs = use_half ? 3 : 2;
        uint32_t r_stride = 0U, r_uv = 0U, r_sz = 0U;
        bsp_cedrus_st12_layout(out_w, out_h, &r_stride, &r_uv, &r_sz);
        if (bm_h264_ensure_rot_bufs(d, r_sz, want_bufs, use_half ? "SDROT-half" : "SDROT")) {
            void *dst = bm_h264_next_rot_buf(d);
            uint64_t t_rot0 = bsp_timer_get_us64();
            int rot_rc = bsp_cedrus_sdrot(rot_src, dst, rot_in_w, rot_in_h,
                                          90U, false, false);
            uint64_t t_rot1 = bsp_timer_get_us64();
            if (rot_rc == 0) {
                d->stat_sdrot_us += (t_rot1 - t_rot0);
                d->stat_rot_cnt++;
                disp_buf = (const uint8_t *)dst;
                disp_w = out_w;
                disp_h = out_h;
                disp_stride = r_stride;
                disp_uv_off = r_uv;
            }
        }
    } else if (d->cedrus.width > 1024U) {
        /* Suniv DEFE line buffer & >2x downscale guard: 2x2 ST12 decimation (e.g. 1920x1080 -> 960x540). */
        uint32_t out_w = (d->cedrus.width >> 1) & ~1U;
        uint32_t out_h = (d->cedrus.height >> 1) & ~1U;
        uint32_t ds_stride = 0U, ds_uv = 0U, ds_sz = 0U;
        bsp_cedrus_st12_layout(out_w, out_h, &ds_stride, &ds_uv, &ds_sz);
        if (bm_h264_ensure_rot_bufs(d, ds_sz, 3, "portrait DS2x")) {
            uint8_t *dst = (uint8_t *)bm_h264_next_rot_buf(d);
            uint64_t t_ds0 = bsp_timer_get_us64();
            uint32_t vmode = atomic_load(&s_bm_vscale_mode);
            uint32_t vctrl = atomic_load(&s_bm_vscale_ctrl);
            if (vmode == 1U && vctrl != 0U) {
                if (bsp_cedrus_sdrot_ex(src_buf, dst, d->cedrus.width, d->cedrus.height,
                                        out_w, out_h, vctrl) != 0) {
                    bm_st12_downsample_2x(src_buf, src_buf + d->cedrus.cap_uv_offset,
                                          d->cedrus.height, d->cedrus.cap_stride,
                                          dst, dst + ds_uv,
                                          out_h, ds_stride);
                }
            } else {
                bm_st12_downsample_2x(src_buf, src_buf + d->cedrus.cap_uv_offset,
                                      d->cedrus.height, d->cedrus.cap_stride,
                                      dst, dst + ds_uv,
                                      out_h, ds_stride);
            }
            uint64_t t_ds1 = bsp_timer_get_us64();
            d->stat_sdrot_us += (t_ds1 - t_ds0);
            d->stat_rot_cnt++;
            disp_buf = dst;
            disp_w = out_w;
            disp_h = out_h;
            disp_stride = ds_stride;
            disp_uv_off = ds_uv;
        }
    } else if (d->rot_buf_size > 0U) {
        /* Reclaim SDROT/DS2x buffers when portrait stream fits directly in DEFE */
        bm_h264_free_rot(d);
    }

    uint32_t safe_off_x = bsp_disp_get_safe_offset_x();
    uint32_t box_x = 0U, box_y = 0U, box_w = b->phys_w, box_h = b->phys_h;
    if (land) {
        /* Landscape 90 deg CW mapping:
         *   logical x [0..phys_h-1] -> physical y [0..phys_h-1]
         *   logical y [0..phys_w-1] -> physical x [phys_w-1..0]
         * On B0.1 (1280x800), reserve top bar_h=80px (px=[720..799]) so 16:9 video fills
         * exact 1280x720 below (px=[0..719]) with zero DEBE/DEFE pixel overlap.
         * On 360x640 Pass (640x360, ARGB8888), video fills full 640x360 beneath the
         * translucent top HUD bar. */
        uint32_t bar_h = bm_landscape_top_bar_h(b);
        box_x = 0U;
        box_y = 0U;
        box_w = b->big_screen ? (b->phys_w - bar_h) : b->phys_w;
        box_h = b->phys_h;
    } else {
        xSemaphoreTake(b->lock, portMAX_DELAY);
        if (b->cam_box_w >= 32U && b->cam_box_h >= 32U) {
            box_x = b->cam_box_x;
            box_y = b->cam_box_y;
            box_w = b->cam_box_w;
            box_h = b->cam_box_h;
        }
        xSemaphoreGive(b->lock);
    }

    uint32_t dx = 0U, dy = 0U, dw = box_w, dh = box_h;
    bm_fit_rect(disp_w, disp_h, box_x, box_y, box_w, box_h, &dx, &dy, &dw, &dh);
    bsp_disp_video_set_fb(disp_w, disp_h, dx + safe_off_x, dy, dw, dh,
                          disp_stride, disp_buf, disp_buf + disp_uv_off);
    if (disp_buf != src_buf) {
        d->rot_flip_vsync = bsp_disp_get_vsync_count();
        d->rot_flip_valid = true;
    }

    if (d->last_shown_slot >= 0 && d->last_shown_slot != slot) {
        h264_dpb_set_on_screen(&d->dpb, d->last_shown_slot, false);
    }
    h264_dpb_set_on_screen(&d->dpb, slot, true);
    h264_dpb_mark_displayed(&d->dpb, slot);
    d->last_shown_slot = slot;
}

static void bm_h264_on_au_ex(const uint8_t *annexb, size_t len,
                             uint32_t rtp_ts, uint64_t rx_us,
                             bool has_idr, uint32_t queued_remaining,
                             void *user)
{
    (void)rtp_ts;
    bm_h264_cb_ctx_t *ctx = (bm_h264_cb_ctx_t *)user;
    bambu_ctx_t *b = ctx->b;
    bm_h264_dec_t *d = ctx->dec;

    if (atomic_load(&b->stop_req)) return;

    /* Always parse SPS/PPS first even while waiting for an IDR */
    bm_h264_feed_param_sets(d, annexb, len);

    if (d->wait_idr) {
        if (!has_idr) return;
        if (!d->have_param_sets && d->sps_pps_len > 0U) {
            bm_h264_feed_param_sets(d, d->sps_pps_cache, d->sps_pps_len);
        }
        d->wait_idr = false;
    }

    const struct h264_sps *sps = bm_h264_find_active_sps(&d->parser);
    if (!sps) {
        if (d->sps_pps_len > 0U) {
            bm_h264_feed_param_sets(d, d->sps_pps_cache, d->sps_pps_len);
            sps = bm_h264_find_active_sps(&d->parser);
        }
        if (!sps) {
            d->wait_idr = true;
            return;
        }
    }

    if (!bm_h264_ensure_open(b, d, sps)) {
        d->wait_idr = true;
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
    uint64_t ts = 0ULL;
    int slice_idx = 0;

    /* Optional H.264 secondary output (0x240) during decode:
     *   portrait  mode=2 -> 1/2 scale (e.g. 0x501, 960x540) direct display
     *   landscape mode=2 -> 1/2 scale (0x501, 960x540) into sd_tmp_buf for fast SDROT 90 deg
     *   landscape mode=3 -> direct 0x240 probe with ctrl_raw */
    {
        bool land_pre = (atomic_load(&b->want_landscape) != 0);
        uint32_t vmode = atomic_load(&s_bm_vscale_mode);
        uint32_t vctrl = atomic_load(&s_bm_vscale_ctrl);
        bool use_portrait_sd   = (!land_pre && d->cedrus.width > 1024U && vmode == 2U && vctrl != 0U);
        bool use_land_half_sd  = (land_pre && d->cedrus.width > 1024U && vmode == 2U && vctrl != 0U);
        bool use_land_probe_sd = (land_pre && vmode == 3U && vctrl != 0U);
        d->sd_out_w = 0U;
        d->sd_is_half_src = false;
        d->sd_prepared_slot = -1;
        if (!use_land_half_sd && d->sd_tmp_buf != NULL) {
            bm_h264_free_sd_tmp(d);
        }
        if (use_land_half_sd) {
            uint32_t out_w = (d->cedrus.width >> 1) & ~1U;
            uint32_t out_h = (d->cedrus.height >> 1) & ~1U;
            uint32_t ds_stride = 0U, ds_uv = 0U, ds_sz = 0U;
            bsp_cedrus_st12_layout(out_w, out_h, &ds_stride, &ds_uv, &ds_sz);
            if (bm_h264_ensure_sd_tmp(d, ds_sz)) {
                d->sd_prepared_land = true;
                d->sd_is_half_src = true;
                d->sd_out_w = out_w;
                d->sd_out_h = out_h;
                d->sd_stride = ds_stride;
                d->sd_uv = ds_uv;
                bsp_cedrus_h264_set_secondary_out(&d->cedrus, d->sd_tmp_buf, ds_uv, vctrl);
            } else {
                bsp_cedrus_h264_set_secondary_out(&d->cedrus, NULL, 0U, 0U);
            }
        } else if (use_portrait_sd || use_land_probe_sd) {
            uint32_t out_w, out_h;
            if (use_land_probe_sd) {
                if ((vctrl & 0x0F00U) != 0U) {
                    out_w = (d->cedrus.height >> 1) & ~1U;
                    out_h = (d->cedrus.width >> 1) & ~1U;
                } else {
                    out_w = d->cedrus.height;
                    out_h = d->cedrus.width;
                }
            } else {
                out_w = (d->cedrus.width >> 1) & ~1U;
                out_h = (d->cedrus.height >> 1) & ~1U;
            }
            uint32_t ds_stride = 0U, ds_uv = 0U, ds_sz = 0U;
            bsp_cedrus_st12_layout(out_w, out_h, &ds_stride, &ds_uv, &ds_sz);
            uint32_t alloc_sz = ds_sz;
            int want_bufs = 3;
            if (use_land_probe_sd) {
                /* Probe safety guard: if a candidate 0x240 ctrl word does not rotate or
                 * does not downscale, VE DMA may write 960x540 or full 1920x1080/1080x1920
                 * ST12 into sd_dst. Size each buffer to the worst-case full-frame ST12 so
                 * DMA never overruns adjacent dma_block_t headers in the DMA pool. */
                uint32_t full_s1 = 0U, full_uv1 = 0U, full_sz1 = 0U;
                uint32_t full_s2 = 0U, full_uv2 = 0U, full_sz2 = 0U;
                bsp_cedrus_st12_layout(d->cedrus.width, d->cedrus.height, &full_s1, &full_uv1, &full_sz1);
                bsp_cedrus_st12_layout(d->cedrus.height, d->cedrus.width, &full_s2, &full_uv2, &full_sz2);
                if (full_sz1 > alloc_sz) alloc_sz = full_sz1;
                if (full_sz2 > alloc_sz) alloc_sz = full_sz2;
                want_bufs = 2;
            }
            if (bm_h264_ensure_rot_bufs(d, alloc_sz, want_bufs, use_land_probe_sd ? "land-0x240" : "port-0x240")) {
                void *sd_dst = bm_h264_next_rot_buf(d);
                d->sd_prepared_land = land_pre;
                d->sd_out_w = out_w;
                d->sd_out_h = out_h;
                d->sd_stride = ds_stride;
                d->sd_uv = ds_uv;
                bsp_cedrus_h264_set_secondary_out(&d->cedrus, sd_dst, ds_uv, vctrl);
            } else {
                bsp_cedrus_h264_set_secondary_out(&d->cedrus, NULL, 0U, 0U);
            }
        } else {
            bsp_cedrus_h264_set_secondary_out(&d->cedrus, NULL, 0U, 0U);
        }
    }

    uint64_t t_dec0 = bsp_timer_get_us64();
    while (nalu_next_annexb(annexb, len, &cursor, &n)) {
        unsigned int t = nalu_h264_type(&n);
        if (t != H264_NAL_SLICE && t != H264_NAL_IDR) continue;
        if (decode_failed) continue;

        struct h264_slice_hdr shdr;
        struct vdec_h264_ctrls ctrls;
        if (h264_parser_parse_slice(&d->parser, &n, &shdr) != 0) {
            if (d->err_cnt++ < 5U) {
                printf("[bambu] h264 slice parse failed (nal=%u sz=%u)\n", t, n.size);
            }
            decode_failed = true;
            continue;
        }

        if (!frame_started) {
            h264_parser_compute_poc(&d->parser, &shdr, &frame_poc);
            first_shdr = shdr;
            if (h264_parser_fill_controls(&d->parser, &shdr, &frame_poc, &ctrls) != 0) {
                if (d->err_cnt++ < 5U) {
                    printf("[bambu] h264 fill_controls failed\n");
                }
                decode_failed = true;
                continue;
            }
            slot = h264_dpb_begin_frame(&d->dpb, &shdr, &frame_poc, &ts, &ctrls);
            if (slot < 0) {
                if (d->last_shown_slot >= 0) {
                    h264_dpb_set_on_screen(&d->dpb, d->last_shown_slot, false);
                    d->last_shown_slot = -1;
                }
                slot = h264_dpb_begin_frame(&d->dpb, &shdr, &frame_poc, &ts, &ctrls);
                if (slot < 0) {
                    if (d->err_cnt++ < 5U) {
                        printf("[bambu] h264 dpb_begin_frame failed (%d)\n", slot);
                    }
                    decode_failed = true;
                    continue;
                }
            }
            first_ctrls = ctrls;
            frame_started = true;
            if (d->sd_is_half_src) {
                d->sd_prepared_slot = slot;
            }
        } else {
            if (h264_parser_fill_controls(&d->parser, &shdr, &frame_poc, &ctrls) != 0) {
                decode_failed = true;
                continue;
            }
            ctrls.decode_params = first_ctrls.decode_params;
            memcpy(ctrls.slice_params.ref_pic_list0, first_ctrls.slice_params.ref_pic_list0,
                   sizeof(ctrls.slice_params.ref_pic_list0));
            memcpy(ctrls.slice_params.ref_pic_list1, first_ctrls.slice_params.ref_pic_list1,
                   sizeof(ctrls.slice_params.ref_pic_list1));
        }

        if (bsp_cedrus_h264_decode_slice(&d->cedrus, slot, ts,
                                         n.data, (uint32_t)n.size, &ctrls,
                                         (slice_idx == 0)) != 0) {
            if (d->err_cnt++ < 5U) {
                printf("[bambu] cedrus decode_slice failed (slice=%d sz=%u)\n",
                       slice_idx, n.size);
            }
            decode_failed = true;
            continue;
        }
        slice_idx++;
    }

    uint64_t t_dec1 = bsp_timer_get_us64();
    if (!frame_started) return;
    if (decode_failed) {
        h264_dpb_abort_frame(&d->dpb);
        d->wait_idr = true;
        return;
    }

    d->stat_dec_us += (t_dec1 - t_dec0);
    d->stat_dec_cnt++;
    h264_dpb_end_frame(&d->dpb, &first_shdr);
    int out = h264_dpb_next_output(&d->dpb, true);
    if (out >= 0) {
        if (!d->logged_first) {
            d->logged_first = true;
            printf("[bambu] RTSPS H.264 live active: %lux%lu slices=%d slot=%d\n",
                   (unsigned long)d->cedrus.width, (unsigned long)d->cedrus.height,
                   slice_idx, out);
        }

        bool land = (atomic_load(&b->want_landscape) != 0);
        bool used_sd = (d->cedrus.sd_dst_buf != NULL && d->sd_out_w > 0U &&
                        d->sd_prepared_land == land && !d->sd_is_half_src);
        bool needs_post = !used_sd && (land || d->cedrus.width > 1024U);
        uint32_t skip_rot_thresh = d->sd_is_half_src
                                       ? BM_CATCHUP_SKIP_ROT_AUS_HALF
                                       : BM_CATCHUP_SKIP_ROT_AUS;
        bool can_skip_rot = needs_post &&
                            !has_idr &&
                            d->rot_flip_valid &&
                            (queued_remaining >= skip_rot_thresh) &&
                            (d->consec_skip_rot < BM_CATCHUP_MAX_CONSEC_SKIP);

        d->frames_ok++;
        if (can_skip_rot) {
            h264_dpb_mark_displayed(&d->dpb, out);
            d->consec_skip_rot++;
            d->stat_skip_rot++;
        } else {
            atomic_store(&b->geom_dirty, 0);
            bm_h264_present_slot(b, d, out);
            d->consec_skip_rot = 0U;
            uint64_t pres_us = bsp_timer_get_us64();
            d->last_present_us = pres_us;
            if (rx_us > 0ULL && pres_us >= rx_us) {
                uint64_t lag_us = pres_us - rx_us;
                uint32_t lag_ms = (uint32_t)(lag_us / 1000ULL);
                d->stat_lag_us += lag_us;
                d->stat_lag_cnt++;
                if (lag_ms > d->stat_lag_max_ms) d->stat_lag_max_ms = lag_ms;
            }
            d->stat_disp_cnt++;
            d->fps_cnt++;
            atomic_fetch_add(&b->cam_frames, 1U);
        }
        bool first_active = (atomic_exchange(&b->hw_video_active, 1) == 0);

        uint64_t now = bsp_timer_get_us64();
        if (d->fps_t0_us == 0ULL) {
            d->fps_t0_us = now;
        } else if (now - d->fps_t0_us >= 2000000ULL) {
            uint64_t dt_ms = (now - d->fps_t0_us) / 1000ULL;
            d->fps_x10 = (dt_ms > 0ULL) ? (uint32_t)(((uint64_t)d->fps_cnt * 10000ULL) / dt_ms) : 0U;
            d->fps_t0_us = now;
            d->fps_cnt = 0U;
            char note[64];
            snprintf(note, sizeof(note), "RTSPS %lup %lu.%lufps",
                     (unsigned long)d->cedrus.height,
                     (unsigned long)(d->fps_x10 / 10U),
                     (unsigned long)(d->fps_x10 % 10U));
            bm_set_cam_note(b, note);
        } else if (first_active) {
            char note[64];
            snprintf(note, sizeof(note), "RTSPS %lux%lu",
                     (unsigned long)d->cedrus.width, (unsigned long)d->cedrus.height);
            bm_set_cam_note(b, note);
        }
    }
}

static void bm_h264_on_au(const uint8_t *annexb, size_t len,
                          uint32_t rtp_ts, bool has_idr, void *user)
{
    bm_h264_on_au_ex(annexb, len, rtp_ts, bsp_timer_get_us64(), has_idr, 0U, user);
}

static void bm_h264_vdec_task_entry(void *arg)
{
    bm_h264_cb_ctx_t *ctx = (bm_h264_cb_ctx_t *)arg;
    bm_au_ring_t *r = ctx->ring;
    uint8_t *au_tmp = (uint8_t *)malloc(BM_RTSP_AU_CAP);
    if (!au_tmp) {
        atomic_store(&r->done, 1);
        vTaskDelete(NULL);
        return;
    }

    uint32_t last_param_gen = 0U;
    while (!atomic_load(&ctx->b->stop_req) && !atomic_load(&r->stop)) {
        size_t au_len = 0U;
        uint32_t rtp_ts = 0U;
        uint64_t rx_us = 0ULL;
        bool has_idr = false;
        uint32_t rem = 0U;
        uint8_t sps_tmp[240], pps_tmp[240];
        size_t sps_l = 0U, pps_l = 0U;

        if (!bm_au_ring_pop(r, au_tmp, BM_RTSP_AU_CAP, &au_len, &rtp_ts,
                            &rx_us, &has_idr, &rem,
                            sps_tmp, &sps_l, pps_tmp, &pps_l, &last_param_gen)) {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        if (sps_l > 0U) {
            struct nalu n = { .data = sps_tmp, .size = (unsigned int)sps_l };
            if (h264_parser_parse_param_nal(&ctx->dec->parser, &n) == 0) {
                memcpy(ctx->dec->sps_cache, sps_tmp, sps_l);
                ctx->dec->sps_len = sps_l;
                ctx->dec->have_param_sets = true;
            }
        }
        if (pps_l > 0U) {
            struct nalu n = { .data = pps_tmp, .size = (unsigned int)pps_l };
            if (h264_parser_parse_param_nal(&ctx->dec->parser, &n) == 0) {
                memcpy(ctx->dec->pps_cache, pps_tmp, pps_l);
                ctx->dec->pps_len = pps_l;
                ctx->dec->have_param_sets = true;
            }
        }
        bm_h264_on_au_ex(au_tmp, au_len, rtp_ts, rx_us, has_idr, rem, ctx);
    }

    free(au_tmp);
    atomic_store(&r->done, 1);
    vTaskDelete(NULL);
}

/* ---------- Channel 1: X2D / H2D / X1C RTSPS (:322) Client ---------- */

typedef struct {
    bm_tls_t          *tls;
    bambu_rtsp_auth_t  auth;
    uint32_t           cseq;
    char               session_id[96];
    uint32_t           session_timeout_s;
} bm_rtsp_client_t;

static int bm_rtsp_roundtrip_once(bm_rtsp_client_t *rc, const char *method,
                                  const char *uri, const char *extra_hdrs,
                                  int *status_out,
                                  char *hdr_buf, size_t hdr_cap,
                                  char *body_buf, size_t body_cap)
{
    char auth_hdr[448];
    (void)bambu_rtsp_auth_build_header(&rc->auth, method, uri, auth_hdr, sizeof(auth_hdr));

    char sess_hdr[128] = {0};
    if (rc->session_id[0] && (!extra_hdrs || !strstr(extra_hdrs, "Session:"))) {
        snprintf(sess_hdr, sizeof(sess_hdr), "Session: %s\r\n", rc->session_id);
    }

    char req[1024];
    int rn = snprintf(req, sizeof(req),
                      "%s %s RTSP/1.0\r\n"
                      "CSeq: %lu\r\n"
                      "User-Agent: ArkEPass/1.1\r\n"
                      "%s%s%s\r\n",
                      method, uri, (unsigned long)(++rc->cseq),
                      auth_hdr, sess_hdr, extra_hdrs ? extra_hdrs : "");
    if (rn <= 0 || (size_t)rn >= sizeof(req)) return -1;
    if (bm_tls_write_all(rc->tls, (const uint8_t *)req, (size_t)rn) != 0) return -1;

    /* Skip any interleaved '$' frames or stray CR/LF before the RTSP status line */
    for (int skip = 0; skip < 64; skip++) {
        uint8_t b0 = 0;
        if (bm_tls_peek_byte(rc->tls, &b0, false) != 1) return -1;
        if (b0 == 0x24U) {
            uint8_t ihdr[4];
            if (bm_tls_read_exact(rc->tls, ihdr, 4U, false) != 4) return -1;
            uint16_t ilen = (uint16_t)(((uint16_t)ihdr[2] << 8) | (uint16_t)ihdr[3]);
            if (ilen > 0U && bm_tls_skip_exact(rc->tls, ilen) != 0) return -1;
            continue;
        }
        if (b0 == '\r' || b0 == '\n') {
            uint8_t junk = 0;
            if (bm_tls_read_exact(rc->tls, &junk, 1U, false) != 1) return -1;
            continue;
        }
        break;
    }

    int status = 0;
    size_t clen = 0U;
    size_t hpos = 0U;
    if (hdr_buf && hdr_cap > 0U) hdr_buf[0] = '\0';
    if (body_buf && body_cap > 0U) body_buf[0] = '\0';

    char line[384];
    int line_cnt = 0;
    while (true) {
        int l = bm_tls_read_line(rc->tls, line, sizeof(line));
        if (l <= 0) return -1;
        line_cnt++;
        if (hdr_buf && hpos + (size_t)l < hdr_cap) {
            memcpy(hdr_buf + hpos, line, (size_t)l);
            hpos += (size_t)l;
            hdr_buf[hpos] = '\0';
        }
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            if (status == 0 && line_cnt <= 2) continue;
            break;
        }
        if (status == 0 && strncmp(line, "RTSP/", 5) == 0) {
            const char *sp = strchr(line, ' ');
            if (sp) status = atoi(sp + 1);
        } else if (strncasecmp(line, "Content-Length:", 15) == 0) {
            int cl = atoi(line + 15);
            if (cl > 0) clen = (size_t)cl;
        }
    }

    if (clen > 0U) {
        if (body_buf && body_cap > 1U) {
            size_t want = (clen < body_cap - 1U) ? clen : (body_cap - 1U);
            if (bm_tls_read_exact(rc->tls, (uint8_t *)body_buf, want, false) != (int)want) return -1;
            body_buf[want] = '\0';
            if (clen > want && bm_tls_skip_exact(rc->tls, clen - want) != 0) return -1;
        } else {
            if (bm_tls_skip_exact(rc->tls, clen) != 0) return -1;
        }
    }
    if (status_out) *status_out = status;
    return 0;
}

static int bm_rtsp_request(bm_rtsp_client_t *rc, const char *method,
                           const char *uri, const char *extra_hdrs,
                           int *status_out,
                           char *hdr_buf, size_t hdr_cap,
                           char *body_buf, size_t body_cap)
{
    int st = 0;
    if (bm_rtsp_roundtrip_once(rc, method, uri, extra_hdrs, &st,
                               hdr_buf, hdr_cap, body_buf, body_cap) != 0) {
        return -1;
    }
    if (st == 401 && bambu_rtsp_auth_parse_challenge(&rc->auth, hdr_buf)) {
        if (bm_rtsp_roundtrip_once(rc, method, uri, extra_hdrs, &st,
                                   hdr_buf, hdr_cap, body_buf, body_cap) != 0) {
            return -1;
        }
    }
    if (status_out) *status_out = st;
    return 0;
}

static int bm_cam_run_rtsps_session(bambu_ctx_t *b, const char *host,
                                    uint16_t port, const char *path)
{
    uint64_t sess_t0_us = bsp_timer_get_us64();
    s_bm_diag_reconn++;
    snprintf(s_bm_diag_target, sizeof(s_bm_diag_target), "%s:%u",
             (host && host[0]) ? host : "none", (unsigned)port);

    bm_h264_dec_t *dec = (bm_h264_dec_t *)calloc(1, sizeof(*dec));
    uint8_t *au_buf    = (uint8_t *)malloc(BM_RTSP_AU_CAP);
    uint8_t *rtp_buf   = (uint8_t *)malloc(BM_RTSP_RTP_CAP);
    char    *hdr_buf   = (char *)malloc(2048U);
    char    *sdp_buf   = (char *)malloc(4096U);
    bm_tls_t *tls      = (bm_tls_t *)calloc(1, sizeof(*tls));
    if (!dec || !au_buf || !rtp_buf || !hdr_buf || !sdp_buf || !tls) {
        free(dec); free(au_buf); free(rtp_buf); free(hdr_buf); free(sdp_buf); free(tls);
        snprintf(s_bm_diag_exit, sizeof(s_bm_diag_exit), "oom");
        s_bm_diag_rc = -1;
        s_bm_diag_dur_s = 0U;
        s_bm_diag_frames = 0U;
        bm_set_cam_note(b, "内存不足");
        return -1;
    }

    dec->last_shown_slot = -1;
    dec->wait_idr = true;
    h264_parser_init(&dec->parser);

    bm_set_cam_note(b, "连接 RTSPS...");
    /* Use a full 16 KiB TLS read buffer matching max TLS record size to absorb
     * keyframe bursts smoothly over Wi-Fi without mid-record stalls. */
    int open_rc = bm_tls_open(tls, 1, &b->stop_req, host, port, 8000U, true, 16384U);
    if (open_rc != 0) {
        snprintf(s_bm_diag_exit, sizeof(s_bm_diag_exit), "tls_open_fail");
        s_bm_diag_rc = tls->last_rc ? tls->last_rc : open_rc;
        s_bm_diag_dur_s = (uint32_t)((bsp_timer_get_us64() - sess_t0_us) / 1000000ULL);
        s_bm_diag_frames = 0U;
        bm_set_cam_note(b, "RTSPS 等待连接");
        free(dec); free(au_buf); free(rtp_buf); free(hdr_buf); free(sdp_buf); free(tls);
        return -1;
    }

    char base_url[192];
    snprintf(base_url, sizeof(base_url), "rtsps://%s:%u%s", host, (unsigned)port, path);

    bm_rtsp_client_t rc;
    memset(&rc, 0, sizeof(rc));
    rc.tls = tls;
    rc.session_timeout_s = 60U;
    bambu_rtsp_auth_init(&rc.auth, "bblp", b->cfg.access_code);

    int st = 0;
    bool ok = false;
    bambu_sdp_info_t sdp;
    memset(&sdp, 0, sizeof(sdp));
    sdp.video_pt = -1;
    uint8_t rtp_ch = 0U, rtcp_ch = 1U;

    if (bm_rtsp_request(&rc, "OPTIONS", base_url, NULL, &st, hdr_buf, 2048U, NULL, 0U) == 0 &&
        (st == 200 || st == 405)) {
        if (bm_rtsp_request(&rc, "DESCRIBE", base_url, "Accept: application/sdp\r\n",
                            &st, hdr_buf, 2048U, sdp_buf, 4096U) == 0 && st == 200) {
            if (bambu_rtsp_parse_sdp(sdp_buf, base_url, &sdp)) {
                if (sdp.sps_pps_len > 0U) {
                    memcpy(dec->sps_pps_cache, sdp.sps_pps_annexb, sdp.sps_pps_len);
                    dec->sps_pps_len = sdp.sps_pps_len;
                    bm_h264_feed_param_sets(dec, dec->sps_pps_cache, dec->sps_pps_len);
                }
                if (bm_rtsp_request(&rc, "SETUP", sdp.track_url,
                                    "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n",
                                    &st, hdr_buf, 2048U, NULL, 0U) == 0 && st == 200) {
                    (void)bambu_rtsp_parse_session(hdr_buf, rc.session_id,
                                                   sizeof(rc.session_id), &rc.session_timeout_s);
                    (void)bambu_rtsp_parse_interleaved(hdr_buf, &rtp_ch, &rtcp_ch);
                    if (bm_rtsp_request(&rc, "PLAY", base_url, "Range: npt=0.000-\r\n",
                                        &st, hdr_buf, 2048U, NULL, 0U) == 0 && st == 200) {
                        ok = true;
                    }
                }
            }
        }
    }

    if (!ok) {
        snprintf(s_bm_diag_exit, sizeof(s_bm_diag_exit), "rtsp_hs_fail");
        s_bm_diag_rc = (st != 0) ? st : (tls->last_rc ? tls->last_rc : -2);
        s_bm_diag_dur_s = (uint32_t)((bsp_timer_get_us64() - sess_t0_us) / 1000000ULL);
        s_bm_diag_frames = 0U;
        printf("[bambu] RTSPS handshake failed (last status=%d, rc=%d, url=%s)\n", st, s_bm_diag_rc, base_url);
        bm_set_cam_note(b, (st == 401) ? "RTSPS 密码错误" : "RTSPS 握手失败");
        bm_tls_close(tls);
        free(dec); free(au_buf); free(rtp_buf); free(hdr_buf); free(sdp_buf); free(tls);
        return -2;
    }

    printf("[bambu] RTSPS PLAY ok (%s, pt=%d, ch=%u-%u, sid=%s, tmo=%lus)\n",
           base_url, sdp.video_pt, (unsigned)rtp_ch, (unsigned)rtcp_ch,
           rc.session_id, (unsigned long)rc.session_timeout_s);
    bm_set_cam_note(b, "等待首帧(H264)...");

    /* 5s recv timeout (internally 500ms-sliced for fast KEY4 exit) plus 12s stall
     * retry window prevents transient Wi-Fi jitter from dropping live RTSPS. */
    tls->bio.recv_timeout_ms = 5000U;

    bm_au_ring_t ring;
    if (!bm_au_ring_init(&ring, dec->sps_pps_cache, dec->sps_pps_len)) {
        snprintf(s_bm_diag_exit, sizeof(s_bm_diag_exit), "ring_oom");
        s_bm_diag_rc = -1;
        s_bm_diag_dur_s = (uint32_t)((bsp_timer_get_us64() - sess_t0_us) / 1000000ULL);
        s_bm_diag_frames = 0U;
        bm_set_cam_note(b, "内存不足");
        bm_tls_close(tls);
        free(dec); free(au_buf); free(rtp_buf); free(hdr_buf); free(sdp_buf); free(tls);
        return -1;
    }

    bambu_rtp_h264_t depack;
    bambu_rtp_h264_init(&depack, au_buf, BM_RTSP_AU_CAP, sdp.video_pt);
    bm_h264_cb_ctx_t cb_ctx = { .b = b, .dec = dec, .tls = tls, .ring = &ring };

    TaskHandle_t vdec_task = NULL;
    if (xTaskCreate(bm_h264_vdec_task_entry, "bm_vdec", 12288, &cb_ctx, 4, &vdec_task) != pdPASS) {
        printf("[bambu] WARN: bm_vdec task create failed, falling back to inline decode\n");
        vdec_task = NULL;
    }

    uint32_t ka_sec = rc.session_timeout_s / 2U;
    if (ka_sec < 10U) ka_sec = 10U;
    if (ka_sec > 25U) ka_sec = 25U;
    uint64_t ka_interval_us = (uint64_t)ka_sec * 1000000ULL;
    uint64_t last_ka_us = bsp_timer_get_us64();
    uint64_t last_rtp_us = last_ka_us;
    uint64_t last_stat_us = last_ka_us;
    bool rtp_paused_noted = false;
    const char *exit_reason = "stop_req";

    while (!atomic_load(&b->stop_req)) {
        if (!vdec_task && atomic_exchange(&b->geom_dirty, 0) &&
            dec->cedrus_open && dec->last_shown_slot >= 0) {
            bm_h264_present_slot(b, dec, dec->last_shown_slot);
        }

        uint64_t now = bsp_timer_get_us64();
        if (now - last_rtp_us >= 15000000ULL) {
            printf("[bambu] RTSPS video RTP idle timeout (%llums >= 15s), reconnecting\n",
                   (unsigned long long)((now - last_rtp_us) / 1000ULL));
            bm_set_cam_note(b, "视频流超时，重连中...");
            exit_reason = "rtp_idle_tmo";
            break;
        }
        if (now - last_rtp_us >= 5000000ULL) {
            if (!rtp_paused_noted) {
                rtp_paused_noted = true;
                dec->fps_x10 = 0U;
                dec->fps_cnt = 0U;
                dec->fps_t0_us = 0ULL;
                bm_set_cam_note(b, "暂停/等待推流");
                printf("[bambu] RTSPS stream paused (no RTP for %llums)\n",
                       (unsigned long long)((now - last_rtp_us) / 1000ULL));
            }
        }
        if (now - last_stat_us >= 5000000ULL) {
            uint64_t dt_ms = (now - last_stat_us) / 1000ULL;
            uint32_t dec_fps_x10 = (dt_ms > 0ULL) ? (uint32_t)(((uint64_t)dec->stat_dec_cnt * 10000ULL) / dt_ms) : 0U;
            uint32_t disp_fps_x10 = (dt_ms > 0ULL) ? (uint32_t)(((uint64_t)dec->stat_disp_cnt * 10000ULL) / dt_ms) : 0U;
            uint32_t dec_avg_x10 = (dec->stat_dec_cnt > 0U) ? (uint32_t)((dec->stat_dec_us / dec->stat_dec_cnt) / 100ULL) : 0U;
            uint32_t rot_avg_x10 = (dec->stat_rot_cnt > 0U) ? (uint32_t)((dec->stat_sdrot_us / dec->stat_rot_cnt) / 100ULL) : 0U;
            uint32_t tls_avg_x10 = (dec->stat_dec_cnt > 0U) ? (uint32_t)((dec->stat_tls_us / dec->stat_dec_cnt) / 100ULL) : 0U;
            uint32_t lag_avg_ms  = (dec->stat_lag_cnt > 0U) ? (uint32_t)((dec->stat_lag_us / dec->stat_lag_cnt) / 1000ULL) : 0U;
            xSemaphoreTake(ring.mtx, portMAX_DELAY);
            uint32_t r_cur = ring.count;
            uint32_t r_max = ring.stat_max_q_aus;
            uint32_t r_ev  = ring.stat_evicted_aus;
            uint32_t r_sn  = ring.stat_idr_snaps;
            uint32_t r_bg  = ring.stat_max_backlog;
            ring.stat_max_q_aus = 0U;
            ring.stat_evicted_aus = 0U;
            ring.stat_idr_snaps = 0U;
            ring.stat_max_backlog = 0U;
            xSemaphoreGive(ring.mtx);
            last_stat_us = now;
            bool log_stats = !rtp_paused_noted || (dec->stat_dec_cnt > 0U) || (dec->stat_disp_cnt > 0U);
            if (log_stats) {
                snprintf(s_bm_live_stats, sizeof(s_bm_live_stats),
                         "land=%d %lux%lu vscale=%lu:0x%lx frames=%lu dec=%lu.%lufps disp=%lu.%lufps skip_rot=%lu "
                         "ms(dec=%lu.%lu rot=%lu.%lu tls=%lu.%lu) lag=%lums(max=%lums) "
                         "max_q=%luB au_q=%lu/%lu evict=%lu snaps=%lu rtp=%lu au=%lu drop=%lu gaps=%lu err=%lu DMA=%u/%u KiB",
                         atomic_load(&b->want_landscape) ? 1 : 0,
                         (unsigned long)dec->cedrus.width, (unsigned long)dec->cedrus.height,
                         (unsigned long)atomic_load(&s_bm_vscale_mode),
                         (unsigned long)atomic_load(&s_bm_vscale_ctrl),
                         (unsigned long)dec->frames_ok,
                         (unsigned long)(dec_fps_x10 / 10U), (unsigned long)(dec_fps_x10 % 10U),
                         (unsigned long)(disp_fps_x10 / 10U), (unsigned long)(disp_fps_x10 % 10U),
                         (unsigned long)dec->stat_skip_rot,
                         (unsigned long)(dec_avg_x10 / 10U), (unsigned long)(dec_avg_x10 % 10U),
                         (unsigned long)(rot_avg_x10 / 10U), (unsigned long)(rot_avg_x10 % 10U),
                         (unsigned long)(tls_avg_x10 / 10U), (unsigned long)(tls_avg_x10 % 10U),
                         (unsigned long)lag_avg_ms, (unsigned long)dec->stat_lag_max_ms,
                         (unsigned long)r_bg, (unsigned long)r_cur, (unsigned long)r_max,
                         (unsigned long)r_ev, (unsigned long)r_sn,
                         (unsigned long)depack.rtp_packets,
                         (unsigned long)depack.au_emitted,
                         (unsigned long)depack.au_dropped,
                         (unsigned long)depack.seq_gaps,
                         (unsigned long)dec->err_cnt,
                         (unsigned)(bsp_dma_pool_used() / 1024U),
                         (unsigned)(bsp_dma_pool_total() / 1024U));
                printf("[bambu] RTSPS live stats: %s\n", s_bm_live_stats);
            }
            dec->stat_dec_us = 0ULL;
            dec->stat_sdrot_us = 0ULL;
            dec->stat_tls_us = 0ULL;
            dec->stat_lag_us = 0ULL;
            dec->stat_lag_max_ms = 0U;
            dec->stat_lag_cnt = 0U;
            dec->stat_dec_cnt = 0U;
            dec->stat_disp_cnt = 0U;
            dec->stat_rot_cnt = 0U;
            dec->stat_skip_rot = 0U;
        }
        if (now - last_ka_us >= ka_interval_us) {
            last_ka_us = now;
            char auth_hdr[448];
            (void)bambu_rtsp_auth_build_header(&rc.auth, "OPTIONS", base_url,
                                               auth_hdr, sizeof(auth_hdr));
            char ka_req[768];
            int kn = snprintf(ka_req, sizeof(ka_req),
                              "OPTIONS %s RTSP/1.0\r\n"
                              "CSeq: %lu\r\n"
                              "User-Agent: ArkEPass/1.1\r\n"
                              "%s"
                              "%s%s%s\r\n",
                              base_url, (unsigned long)(++rc.cseq), auth_hdr,
                              rc.session_id[0] ? "Session: " : "",
                              rc.session_id[0] ? rc.session_id : "",
                              rc.session_id[0] ? "\r\n" : "");
            if (kn > 0 && (size_t)kn < sizeof(ka_req)) {
                if (bm_tls_write_all(tls, (const uint8_t *)ka_req, (size_t)kn) != 0) {
                    exit_reason = "ka_write_fail";
                    break;
                }
            }
        }

        uint8_t b0 = 0;
        uint64_t t_tls0 = bsp_timer_get_us64();
        int pr = bm_tls_peek_byte(tls, &b0, true);
        dec->stat_tls_us += (bsp_timer_get_us64() - t_tls0);
        if (pr == 0) {
            continue;
        }
        if (pr < 0) {
            exit_reason = "tls_peek_err";
            break;
        }

        if (b0 == 0x24U) { /* '$' Interleaved RTP/RTCP frame */
            uint8_t ihdr[4];
            uint64_t io_rx_us = bsp_timer_get_us64();
            t_tls0 = io_rx_us;
            int hr = bm_tls_read_exact_stream(tls, ihdr, 4U, &io_rx_us, 12000000ULL);
            dec->stat_tls_us += (bsp_timer_get_us64() - t_tls0);
            if (hr != 4) {
                exit_reason = "ihdr_read_err";
                break;
            }
            uint8_t ich = ihdr[1];
            uint16_t ilen = (uint16_t)(((uint16_t)ihdr[2] << 8) | (uint16_t)ihdr[3]);
            if (ich == rtp_ch && ilen > 0U && ilen <= BM_RTSP_RTP_CAP) {
                io_rx_us = bsp_timer_get_us64();
                t_tls0 = io_rx_us;
                int rr = bm_tls_read_exact_stream(tls, rtp_buf, ilen, &io_rx_us, 12000000ULL);
                dec->stat_tls_us += (bsp_timer_get_us64() - t_tls0);
                if (rr != (int)ilen) {
                    exit_reason = "rtp_read_err";
                    break;
                }
                last_rtp_us = bsp_timer_get_us64();
                if (rtp_paused_noted) {
                    rtp_paused_noted = false;
                    dec->fps_t0_us = last_rtp_us;
                    dec->fps_cnt = 0U;
                    char note[64];
                    snprintf(note, sizeof(note), "RTSPS %lux%lu 恢复",
                             (unsigned long)dec->cedrus.width, (unsigned long)dec->cedrus.height);
                    bm_set_cam_note(b, note);
                }
                uint32_t prev_gaps = depack.seq_gaps;
                size_t bg = bm_tls_rx_backlog(tls);
                xSemaphoreTake(ring.mtx, portMAX_DELAY);
                if ((uint32_t)bg > ring.stat_max_backlog) ring.stat_max_backlog = (uint32_t)bg;
                xSemaphoreGive(ring.mtx);
                if (vdec_task) {
                    bambu_rtp_h264_push(&depack, rtp_buf, ilen, bm_rtsp_on_au_enqueue, &cb_ctx);
                } else {
                    bambu_rtp_h264_push(&depack, rtp_buf, ilen, bm_h264_on_au, &cb_ctx);
                }
                if (depack.seq_gaps != prev_gaps) {
                    dec->wait_idr = true;
                }
            } else if (ilen > 0U) {
                /* Drain RTCP/other channel without refreshing last_rtp_us! */
                io_rx_us = bsp_timer_get_us64();
                t_tls0 = io_rx_us;
                int sr = bm_tls_skip_exact_stream(tls, ilen, &io_rx_us, 12000000ULL);
                dec->stat_tls_us += (bsp_timer_get_us64() - t_tls0);
                if (sr != 0) {
                    exit_reason = "rtcp_skip_err";
                    break;
                }
            }
        } else if (b0 == '\r' || b0 == '\n') {
            uint8_t junk = 0;
            if (bm_tls_read_exact(tls, &junk, 1U, false) != 1) {
                exit_reason = "crlf_read_err";
                break;
            }
        } else {
            /* Async RTSP response (e.g. keepalive OPTIONS 200 OK): drain headers + body */
            char line[256];
            size_t clen = 0U;
            while (true) {
                if (bm_tls_read_line(tls, line, sizeof(line)) <= 0) {
                    clen = (size_t)-1;
                    break;
                }
                if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
                if (strncasecmp(line, "Content-Length:", 15) == 0) {
                    int cl = atoi(line + 15);
                    if (cl > 0) clen = (size_t)cl;
                }
            }
            if (clen == (size_t)-1) {
                exit_reason = "resp_hdr_err";
                break;
            }
            if (clen > 0U && bm_tls_skip_exact(tls, clen) != 0) {
                exit_reason = "resp_body_err";
                break;
            }
        }
    }

    atomic_store(&ring.stop, 1);
    if (vdec_task) {
        for (int w = 0; w < 100 && !atomic_load(&ring.done); w++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!atomic_load(&ring.done)) {
            vTaskDelete(vdec_task);
        }
    }

    uint32_t decoded = dec->frames_ok;
    uint32_t dur_s = (uint32_t)((bsp_timer_get_us64() - sess_t0_us) / 1000000ULL);
    snprintf(s_bm_diag_exit, sizeof(s_bm_diag_exit), "%s", exit_reason);
    s_bm_diag_rc = (strcmp(exit_reason, "rtp_idle_tmo") == 0 || strcmp(exit_reason, "stop_req") == 0)
        ? 0 : tls->last_rc;
    s_bm_diag_dur_s = dur_s;
    s_bm_diag_frames = decoded;
    printf("[bambu] RTSPS session ended (%s, rc=%d, dur=%lus): target=%s reconn=%lu frames=%lu rtp=%lu au=%lu drop=%lu gaps=%lu err=%lu\n",
           exit_reason, s_bm_diag_rc, (unsigned long)dur_s,
           s_bm_diag_target, (unsigned long)s_bm_diag_reconn,
           (unsigned long)decoded, (unsigned long)depack.rtp_packets,
           (unsigned long)depack.au_emitted, (unsigned long)depack.au_dropped,
           (unsigned long)depack.seq_gaps, (unsigned long)dec->err_cnt);
    bm_h264_close(b, dec);
    bm_au_ring_destroy(&ring);
    bm_tls_close(tls);
    free(dec);
    free(au_buf);
    free(rtp_buf);
    free(hdr_buf);
    free(sdp_buf);
    free(tls);
    return (decoded > 0U) ? 0 : -3;
}

/* ---------- Channel 1: A1 / A1 mini / P1P / P1S TLS:6000 JPEG Session ---------- */

static int bm_cam_run_jpeg_session(bambu_ctx_t *b, const char *cam_host,
                                   uint16_t cam_port, uint32_t *out_frames)
{
    *out_frames = 0U;
    uint8_t *jpg_buf = (uint8_t *)malloc(256U * 1024U);
    if (!jpg_buf) return -1;

    uint8_t auth[BAMBU_CAM_AUTH_LEN];
    bambu_cam_build_auth(auth, b->cfg.access_code);

    bm_set_cam_note(b, "连接相机...");
    bm_tls_t tls;
    if (bm_tls_open(&tls, 1, &b->stop_req, cam_host, cam_port, 3000U, false, 8192U) != 0) {
        bm_set_cam_note(b, b->cfg.camera_host[0] ? "等待相机桥..." : "相机等待连接");
        free(jpg_buf);
        return -1;
    }

    if (bm_tls_write_all(&tls, auth, sizeof(auth)) != 0) {
        bm_tls_close(&tls);
        free(jpg_buf);
        return -1;
    }

    bm_set_cam_note(b, "等待首帧...");
    uint8_t hdr[BAMBU_CAM_HDR_LEN];
    uint64_t last_rx_us = bsp_timer_get_us64();
    while (!atomic_load(&b->stop_req)) {
        if (bm_tls_read_exact_stream(&tls, hdr, sizeof(hdr), &last_rx_us, 12000000ULL) != (int)sizeof(hdr)) break;
        uint32_t flen = 0;
        if (!bambu_cam_parse_hdr(hdr, &flen) || flen > 256U * 1024U) break;
        if (bm_tls_read_exact_stream(&tls, jpg_buf, flen, &last_rx_us, 12000000ULL) != (int)flen) break;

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
        (*out_frames)++;
        atomic_fetch_add(&b->cam_frames, 1U);
        atomic_store(&b->cam_dirty, 1);
        atomic_store(&b->state_dirty, 1);
    }

    bm_tls_close(&tls);
    free(jpg_buf);
    return 0;
}

/* ---------- Channel 1: Unified Camera Worker (JPEG :6000 + RTSPS :322 H.264) ---------- */

static void bambu_cam_task_entry(void *arg)
{
    bambu_ctx_t *b = (bambu_ctx_t *)arg;

    /* Stagger camera TLS handshake so MQTT (ch0) finishes handshake + first pushall first */
    for (int w = 0; w < 60 && !atomic_load(&b->mqtt_ready) && !atomic_load(&b->stop_req); w++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    uint32_t empty_retries = 0U;
    bool auto_switched_rtsps = false;
    bool fallback_direct_printer = false;
    bool direct_override_logged = false;

    while (!atomic_load(&b->stop_req)) {
        /* On B0.1 (EPASS_BIGSCREEN_LITE or big_screen with >=64M DMA pool), force direct
         * printer RTSPS :322 in AUTO mode, ignoring any residual PC camera_host/camera_port=6000
         * left in bambulab.txt. Only explicit camera_proto=jpeg uses the :6000 bridge. */
        bool force_direct_rtsps = false;
        if (b->cfg.camera_proto == BAMBU_CAM_PROTO_AUTO &&
            b->cfg.printer_ip[0] != '\0' &&
            bsp_dma_pool_total() >= BM_RTSP_DMA_MIN) {
#ifdef EPASS_BIGSCREEN_LITE
            force_direct_rtsps = true;
#else
            force_direct_rtsps = b->big_screen;
#endif
        }

        const char *cam_host = (force_direct_rtsps || fallback_direct_printer)
            ? b->cfg.printer_ip
            : bambu_cfg_effective_cam_host(&b->cfg);
        if (!b->cfg.camera || !cam_host[0] || !b->cfg.access_code[0]) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        if (force_direct_rtsps && b->cfg.camera_host[0] != '\0' && !direct_override_logged) {
            direct_override_logged = true;
            printf("[bambu] B0.1 direct RTSPS override: ignoring residual camera_host=%s:%u -> rtsps://%s:%u%s\n",
                   b->cfg.camera_host, (unsigned)bambu_cfg_effective_cam_port(&b->cfg),
                   b->cfg.printer_ip, (unsigned)BAMBU_RTSPS_PORT,
                   bambu_cfg_effective_rtsp_path(&b->cfg));
        }

        /* Wait for Wi-Fi / tunnel readiness before dialing camera so boot-time
         * Wi-Fi auto-connect never burns through empty_retries prematurely. */
        {
            char wip[20];
            bool net_ready = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0) || net_tunnel_has_peer();
            if (!net_ready) {
                syscfg_data_t *scfg = vfs_get_syscfg();
                bool wifi_auto = (scfg && scfg->wifi_auto_connect && syscfg_has_wifi(scfg));
                net_status_t ns;
                net_service_get_status(&ns);
                if (wifi_auto || !(ns.active && ns.link_up)) {
                    bm_set_cam_note(b, "等待网络连接...");
                    for (int w = 0; w < 5 && !atomic_load(&b->stop_req); w++) {
                        vTaskDelay(pdMS_TO_TICKS(100));
                    }
                    continue;
                }
            }
        }

        for (int w = 0; w < 100 && atomic_load(&b->mqtt_handshaking) && !atomic_load(&b->stop_req); w++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (atomic_load(&b->stop_req)) break;

        bool want_rtsps = force_direct_rtsps || bambu_cfg_prefers_rtsps(&b->cfg) || auto_switched_rtsps;
        if (want_rtsps) {
            if (bsp_dma_pool_total() < BM_RTSP_DMA_MIN) {
                bm_set_cam_note(b, "需 64M 或相机桥");
                for (int w = 0; w < 80 && !atomic_load(&b->stop_req); w++) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                continue;
            }
            uint16_t rtsp_port = (force_direct_rtsps || fallback_direct_printer)
                ? BAMBU_RTSPS_PORT
                : bambu_cfg_effective_rtsp_port(&b->cfg);
            const char *rtsp_path = bambu_cfg_effective_rtsp_path(&b->cfg);
            int rrc = bm_cam_run_rtsps_session(b, cam_host, rtsp_port, rtsp_path);
            int wait_ticks = (rrc == 0) ? 20 : 40;
            for (int w = 0; w < wait_ticks && !atomic_load(&b->stop_req); w++) {
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }

        uint16_t cam_port = bambu_cfg_effective_cam_port(&b->cfg);
        uint32_t session_frames = 0U;
        (void)bm_cam_run_jpeg_session(b, cam_host, cam_port, &session_frames);

        int wait_ticks = 30;
        if (session_frames == 0U) {
            empty_retries++;
            if (empty_retries >= 2U &&
                b->cfg.camera_proto == BAMBU_CAM_PROTO_AUTO &&
                bsp_dma_pool_total() >= BM_RTSP_DMA_MIN &&
                b->cfg.printer_ip[0] != '\0') {
                if (b->cfg.camera_host[0] != '\0' && !fallback_direct_printer) {
                    printf("[bambu] camera bridge %s:%u unreachable -> falling back to direct RTSPS %s:%u\n",
                           cam_host, (unsigned)cam_port,
                           b->cfg.printer_ip, (unsigned)BAMBU_RTSPS_PORT);
                    fallback_direct_printer = true;
                } else {
                    printf("[bambu] :%u closed with 0 JPEG frames -> auto-switching to direct RTSPS :%u\n",
                           (unsigned)cam_port, (unsigned)BAMBU_RTSPS_PORT);
                }
                auto_switched_rtsps = true;
                empty_retries = 0U;
                wait_ticks = 5;
            } else if (empty_retries >= 3U) {
                wait_ticks = 100;
                bm_set_cam_note(b, b->cfg.camera_host[0] ? "相机桥无画面" : "需 RTSPS 相机桥");
            }
        } else {
            empty_retries = 0U;
        }
        for (int w = 0; w < wait_ticks && !atomic_load(&b->stop_req); w++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }

    atomic_store(&b->hw_video_active, 0);
    bsp_disp_video_enable(false);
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
    lv_obj_set_scrollable(c, false);
    return c;
}

static lv_obj_t *bm_bg_strip(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(BM_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(o, false);
    return o;
}

static void bm_apply_hw_video_ui(bambu_ctx_t *b)
{
    bool hw = (atomic_load(&b->hw_video_active) != 0);
    bool rgb565_ui = ui_host_is_rgb565();

    if (!b->landscape) {
        if (rgb565_ui) {
            if (hw) {
                uint32_t cy = 0U, ch = 0U;
                xSemaphoreTake(b->lock, portMAX_DELAY);
                cy = b->cam_box_y;
                ch = b->cam_box_h;
                xSemaphoreGive(b->lock);
                ui_host_set_portrait_video_cutout(cy, ch);
            } else {
                ui_host_set_portrait_video_cutout(0U, 0U);
            }
        } else {
            ui_host_set_landscape_top_overlay(0U, 255U);
            if (b->cam_img) {
                lv_obj_set_hidden(b->cam_img, hw);
            }
        }
    } else {
        if (hw) {
            /* Hardware top overlay bar: DEFE Layer 0 renders full-width video,
             * DEBE Layer 2 scans ONLY top bar_h rows (px=[phys_w-bar_h..phys_w-1]),
             * reducing UI scanout DDR1 bandwidth by ~90%. */
            uint32_t bar_h = bm_landscape_top_bar_h(b);
            if (!rgb565_ui) {
                lv_obj_set_style_bg_opa(b->root, LV_OPA_TRANSP, 0);
                if (b->cam_vpane) lv_obj_set_hidden(b->cam_vpane, true);
            }
            ui_host_set_landscape_top_overlay(bar_h, 255U);
        } else {
            if (!rgb565_ui) {
                lv_obj_set_style_bg_opa(b->root, LV_OPA_COVER, 0);
                if (b->cam_vpane) lv_obj_set_hidden(b->cam_vpane, false);
            }
            ui_host_set_landscape_top_overlay(0U, 255U);
        }
    }
    if (b->root) {
        lv_obj_invalidate(b->root);
    }
}

static void bambu_build_ui(bambu_ctx_t *b)
{
    b->root = lv_screen_active();
    lv_obj_clean(b->root);
    lv_obj_set_style_bg_color(b->root, lv_color_hex(BM_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(b->root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(b->root, false);

    b->cam_vpane = NULL;
    b->cam_img = NULL;
    b->cam_wait_lbl = NULL;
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
    b->fan_val_lbl = NULL;
    b->spd_val_lbl = NULL;
    b->lit_val_lbl = NULL;

    bool big = b->big_screen;
    bool rgb565_ui = ui_host_is_rgb565();

    if (!b->landscape) {
        /* ==================== PORTRAIT PURE MONITOR (360x640 or 800x1280) ==================== */
        int W = (int)b->phys_w;
        int H = (int)b->phys_h;
        int pad = big ? 28 : 14;
        int cw = W - pad * 2;
        int hdr_h = big ? 76 : 44;
        bool split_band = (big && rgb565_ui);
        int cam_w = split_band ? (int)b->cam_w : cw;
        int cam_x = split_band ? ((W - cam_w) / 2) : pad;
        int cam_y = split_band ? hdr_h : (hdr_h + (big ? 18 : 10));
        int cam_h = (int)b->cam_h;

        xSemaphoreTake(b->lock, portMAX_DELAY);
        b->cam_box_x = (uint32_t)cam_x;
        b->cam_box_y = (uint32_t)cam_y;
        b->cam_box_w = (uint32_t)cam_w;
        b->cam_box_h = (uint32_t)cam_h;
        xSemaphoreGive(b->lock);

        if (!rgb565_ui) {
            lv_obj_set_style_bg_opa(b->root, LV_OPA_TRANSP, 0);
            bm_bg_strip(b->root, 0, 0, W, cam_y);
            bm_bg_strip(b->root, 0, cam_y, pad, cam_h);
            bm_bg_strip(b->root, pad + cw, cam_y, W - (pad + cw), cam_h);
            bm_bg_strip(b->root, 0, cam_y + cam_h, W, H - (cam_y + cam_h));
        }

        lv_obj_t *hdr = bm_card(b->root, 0, 0, W, hdr_h, BM_BG_HDR, BM_BORDER);
        lv_obj_set_style_radius(hdr, 0, 0);
        lv_obj_set_style_border_width(hdr, 0, 0);

        if (split_band) {
            lv_obj_t *hdr_line = lv_obj_create(hdr);
            lv_obj_remove_style_all(hdr_line);
            lv_obj_set_pos(hdr_line, 0, hdr_h - 2);
            lv_obj_set_size(hdr_line, W, 2);
            lv_obj_set_style_bg_color(hdr_line, lv_color_hex(BM_BORDER), 0);
            lv_obj_set_style_bg_opa(hdr_line, LV_OPA_COVER, 0);
        }

        lv_obj_t *accent = lv_obj_create(hdr);
        lv_obj_remove_style_all(accent);
        lv_obj_set_pos(accent, pad, big ? 20 : 11);
        lv_obj_set_size(accent, big ? 8 : 4, big ? 36 : 22);
        lv_obj_set_style_bg_color(accent, lv_color_hex(BM_MINT), 0);
        lv_obj_set_style_bg_opa(accent, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(accent, 3, 0);

        b->hdr_name_lbl = lv_label_create(hdr);
        lv_label_set_text(b->hdr_name_lbl, b->cfg.printer_name);
        if (split_band) {
            lv_label_set_long_mode(b->hdr_name_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->hdr_name_lbl, 290);
        }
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
        lv_label_set_text(b->hdr_conn_lbl, "LAN");
        lv_obj_set_style_text_font(b->hdr_conn_lbl, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(b->hdr_conn_lbl, lv_color_hex(BM_MINT_HI), 0);

        int y = cam_y;
        if (split_band) {
            /* Match DEBE black pillarbox bars left/right of centered 704x396 video */
            lv_obj_t *cam_band = lv_obj_create(b->root);
            lv_obj_remove_style_all(cam_band);
            lv_obj_set_pos(cam_band, 0, y);
            lv_obj_set_size(cam_band, W, cam_h);
            lv_obj_set_style_bg_color(cam_band, lv_color_hex(0x000000U), 0);
            lv_obj_set_style_bg_opa(cam_band, LV_OPA_COVER, 0);
            lv_obj_set_scrollable(cam_band, false);
        }
        lv_obj_t *cam_box = bm_card(b->root, cam_x, y, cam_w, cam_h, 0x05080DU, BM_BORDER);
        if (!rgb565_ui) {
            lv_obj_set_style_bg_opa(cam_box, LV_OPA_TRANSP, 0);
            lv_obj_set_style_radius(cam_box, 0, 0);
        } else if (split_band) {
            lv_obj_set_style_radius(cam_box, 0, 0);
            lv_obj_set_style_border_width(cam_box, 0, 0);
        } else {
            lv_obj_set_style_clip_corner(cam_box, true, 0);
        }

        b->cam_img = lv_image_create(cam_box);
        lv_obj_set_pos(b->cam_img, 0, 0);
        lv_obj_set_size(b->cam_img, (int)b->cam_w, (int)b->cam_h);
        lv_image_set_src(b->cam_img, &b->cam_dsc);

        if (split_band) {
            /* Stream badge lives inside top header pill so DEFE Layer 0 owns y=[cam_y..cam_y+cam_h-1] cleanly */
            b->cam_wait_lbl = lv_label_create(cam_box);
            lv_label_set_text(b->cam_wait_lbl, "正在连接实时画面...");
            lv_label_set_long_mode(b->cam_wait_lbl, LV_LABEL_LONG_CLIP);
            lv_obj_set_size(b->cam_wait_lbl, (int)b->cam_w - 32, 36);
            lv_obj_set_style_text_font(b->cam_wait_lbl, bm_ftitle(24), 0);
            lv_obj_set_style_text_color(b->cam_wait_lbl, lv_color_hex(BM_TEXT_SEC), 0);
            lv_obj_set_style_text_align(b->cam_wait_lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_bg_color(b->cam_wait_lbl, lv_color_hex(0x05080DU), 0);
            lv_obj_set_style_bg_opa(b->cam_wait_lbl, LV_OPA_COVER, 0);
            lv_obj_align(b->cam_wait_lbl, LV_ALIGN_CENTER, 0, 0);

            lv_obj_t *cam_bot_line = lv_obj_create(b->root);
            lv_obj_remove_style_all(cam_bot_line);
            lv_obj_set_pos(cam_bot_line, 0, cam_y + cam_h);
            lv_obj_set_size(cam_bot_line, W, 2);
            lv_obj_set_style_bg_color(cam_bot_line, lv_color_hex(BM_BORDER), 0);
            lv_obj_set_style_bg_opa(cam_bot_line, LV_OPA_COVER, 0);
        } else {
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
        }

        y += cam_h + (split_band ? 24 : (big ? 22 : 12));
        int hero_h = big ? 250 : 136;
        lv_obj_t *hero = bm_card(b->root, pad, y, cw, hero_h, BM_BG_CARD, BM_BORDER);
        int hp = big ? 22 : 12;

        b->pct_lbl = lv_label_create(hero);
        lv_label_set_text(b->pct_lbl, "0%");
        lv_obj_set_style_text_font(b->pct_lbl, bm_ftitle(big ? 66 : 36), 0);
        lv_obj_set_style_text_color(b->pct_lbl, lv_color_hex(BM_MINT_HI), 0);
        lv_obj_set_pos(b->pct_lbl, hp, big ? 16 : 8);

        b->state_pill = lv_obj_create(hero);
        lv_obj_remove_style_all(b->state_pill);
        lv_obj_set_size(b->state_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(b->state_pill, lv_color_hex(BM_MINT_DARK), 0);
        lv_obj_set_style_bg_opa(b->state_pill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b->state_pill, 8, 0);
        lv_obj_set_style_pad_hor(b->state_pill, big ? 18 : 10, 0);
        lv_obj_set_style_pad_ver(b->state_pill, big ? 8 : 4, 0);
        lv_obj_align(b->state_pill, LV_ALIGN_TOP_RIGHT, -hp, big ? 24 : 12);

        b->state_lbl = lv_label_create(b->state_pill);
        lv_label_set_text(b->state_lbl, "空闲");
        lv_obj_set_style_text_font(b->state_lbl, bm_ftitle(big ? 22 : 13), 0);
        lv_obj_set_style_text_color(b->state_lbl, lv_color_hex(BM_MINT_HI), 0);

        b->subtask_lbl = lv_label_create(hero);
        lv_label_set_text(b->subtask_lbl, "当前无打印任务");
        lv_label_set_long_mode(b->subtask_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_size(b->subtask_lbl, cw - hp * 2, big ? 32 : 18);
        lv_obj_set_style_text_font(b->subtask_lbl, bm_fbody(big ? 22 : 13), 0);
        lv_obj_set_style_text_color(b->subtask_lbl, lv_color_hex(BM_TEXT_PRI), 0);
        lv_obj_set_pos(b->subtask_lbl, hp, big ? 102 : 58);

        b->meta_lbl = lv_label_create(hero);
        lv_label_set_text(b->meta_lbl, "剩余 --  ·  层数 --/--");
        lv_obj_set_style_text_font(b->meta_lbl, bm_fbody(big ? 19 : 12), 0);
        lv_obj_set_style_text_color(b->meta_lbl, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(b->meta_lbl, hp, big ? 146 : 82);

        b->prog_bar = lv_bar_create(hero);
        lv_obj_set_pos(b->prog_bar, hp, big ? 198 : 110);
        lv_obj_set_size(b->prog_bar, cw - hp * 2, big ? 20 : 11);
        lv_bar_set_range(b->prog_bar, 0, 100);
        lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(BM_MINT), LV_PART_INDICATOR);
        lv_obj_set_style_radius(b->prog_bar, 6, LV_PART_MAIN);
        lv_obj_set_style_radius(b->prog_bar, 6, LV_PART_INDICATOR);

        y += hero_h + (big ? 22 : 12);
        int gap = big ? 18 : 10;
        int gw = (cw - gap) / 2;
        int gh = big ? 160 : 88;
        int gp = big ? 18 : 10;

        lv_obj_t *t0 = bm_card(b->root, pad, y, gw, gh, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t0k = lv_label_create(t0);
        lv_label_set_text(t0k, "喷嘴温度");
        lv_obj_set_style_text_font(t0k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t0k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t0k, gp, big ? 16 : 8);

        b->noz_val_lbl = lv_label_create(t0);
        lv_label_set_text(b->noz_val_lbl, "-- / --°C");
        lv_obj_set_style_text_font(b->noz_val_lbl, bm_ftitle(big ? 30 : 16), 0);
        lv_obj_set_style_text_color(b->noz_val_lbl, lv_color_hex(BM_ORANGE), 0);
        lv_obj_set_pos(b->noz_val_lbl, gp, big ? 58 : 30);

        b->noz_bar = lv_bar_create(t0);
        lv_obj_set_pos(b->noz_bar, gp, gh - (big ? 28 : 16));
        lv_obj_set_size(b->noz_bar, gw - gp * 2, big ? 12 : 6);
        lv_bar_set_range(b->noz_bar, 0, 300);
        lv_obj_set_style_bg_color(b->noz_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->noz_bar, lv_color_hex(BM_ORANGE), LV_PART_INDICATOR);

        lv_obj_t *t1 = bm_card(b->root, pad + gw + gap, y, gw, gh, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t1k = lv_label_create(t1);
        lv_label_set_text(t1k, "热床温度");
        lv_obj_set_style_text_font(t1k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t1k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t1k, gp, big ? 16 : 8);

        b->bed_val_lbl = lv_label_create(t1);
        lv_label_set_text(b->bed_val_lbl, "-- / --°C");
        lv_obj_set_style_text_font(b->bed_val_lbl, bm_ftitle(big ? 30 : 16), 0);
        lv_obj_set_style_text_color(b->bed_val_lbl, lv_color_hex(BM_CYAN), 0);
        lv_obj_set_pos(b->bed_val_lbl, gp, big ? 58 : 30);

        b->bed_bar = lv_bar_create(t1);
        lv_obj_set_pos(b->bed_bar, gp, gh - (big ? 28 : 16));
        lv_obj_set_size(b->bed_bar, gw - gp * 2, big ? 12 : 6);
        lv_bar_set_range(b->bed_bar, 0, 120);
        lv_obj_set_style_bg_color(b->bed_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b->bed_bar, lv_color_hex(BM_CYAN), LV_PART_INDICATOR);

        y += gh + gap;
        int gh2 = big ? 140 : 76;

        lv_obj_t *t2 = bm_card(b->root, pad, y, gw, gh2, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t2k = lv_label_create(t2);
        lv_label_set_text(t2k, "腔温 · 零件风扇");
        lv_obj_set_style_text_font(t2k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t2k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t2k, gp, big ? 18 : 8);

        b->chm_val_lbl = lv_label_create(t2);
        lv_label_set_text(b->chm_val_lbl, "--°C · --%");
        lv_obj_set_style_text_font(b->chm_val_lbl, bm_ftitle(big ? 26 : 15), 0);
        lv_obj_set_style_text_color(b->chm_val_lbl, lv_color_hex(BM_TEXT_PRI), 0);
        lv_obj_set_pos(b->chm_val_lbl, gp, big ? 66 : 34);

        lv_obj_t *t3 = bm_card(b->root, pad + gw + gap, y, gw, gh2, BM_BG_CARD, BM_BORDER);
        lv_obj_t *t3k = lv_label_create(t3);
        lv_label_set_text(t3k, "打印速度 · 照明");
        lv_obj_set_style_text_font(t3k, bm_fbody(big ? 18 : 11), 0);
        lv_obj_set_style_text_color(t3k, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_pos(t3k, gp, big ? 18 : 8);

        b->spd_val_lbl = lv_label_create(t3);
        lv_label_set_text(b->spd_val_lbl, "标准 · 灯关");
        lv_obj_set_style_text_font(b->spd_val_lbl, bm_ftitle(big ? 26 : 14), 0);
        lv_obj_set_style_text_color(b->spd_val_lbl, lv_color_hex(BM_AMBER), 0);
        lv_obj_set_pos(b->spd_val_lbl, gp, big ? 66 : 34);
    } else {
        /* ==================== LANDSCAPE FULL-WIDTH VIDEO + TOP HUD OVERLAY ==================== */
        int W = (int)b->phys_h;
        int H = (int)b->phys_w;
        int bar_h = (int)bm_landscape_top_bar_h(b);
        int vy = big ? bar_h : 0;
        int vh = H - vy;

        /* Video fallback canvas (connecting / JPEG / Mock; bypassed by DEFE Layer 0 when RTSPS live) */
        lv_obj_t *vpane = lv_obj_create(b->root);
        lv_obj_remove_style_all(vpane);
        lv_obj_set_pos(vpane, 0, vy);
        lv_obj_set_size(vpane, W, vh);
        lv_obj_set_style_bg_color(vpane, lv_color_hex(0x05080DU), 0);
        lv_obj_set_style_bg_opa(vpane, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(vpane, false);
        b->cam_vpane = vpane;

        b->cam_img = lv_image_create(vpane);
        lv_obj_set_pos(b->cam_img, 0, 0);
        lv_obj_set_size(b->cam_img, W, vh);
        lv_image_set_src(b->cam_img, &b->cam_dsc);

        b->cam_wait_lbl = lv_label_create(vpane);
        lv_label_set_text(b->cam_wait_lbl, "正在连接实时画面...");
        lv_label_set_long_mode(b->cam_wait_lbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_size(b->cam_wait_lbl, W - 80, big ? 40 : 24);
        lv_obj_set_style_text_font(b->cam_wait_lbl, bm_ftitle(big ? 26 : 14), 0);
        lv_obj_set_style_text_color(b->cam_wait_lbl, lv_color_hex(BM_TEXT_SEC), 0);
        lv_obj_set_style_text_align(b->cam_wait_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(b->cam_wait_lbl, lv_color_hex(0x05080DU), 0);
        lv_obj_set_style_bg_opa(b->cam_wait_lbl, LV_OPA_COVER, 0);
        lv_obj_align(b->cam_wait_lbl, LV_ALIGN_CENTER, 0, big ? 0 : (bar_h / 2));

        /* Top HUD Overlay Bar (full width x bar_h; translucent on ARGB8888, opaque crisp bar on B0.1 RGB565) */
        lv_obj_t *bar = lv_obj_create(b->root);
        lv_obj_remove_style_all(bar);
        lv_obj_set_pos(bar, 0, 0);
        lv_obj_set_size(bar, W, bar_h);
        lv_obj_set_style_bg_color(bar, lv_color_hex(BM_BG_HDR), 0);
        lv_obj_set_style_bg_opa(bar, rgb565_ui ? LV_OPA_COVER : LV_OPA_80, 0);
        lv_obj_set_scrollable(bar, false);

        lv_obj_t *bot_line = lv_obj_create(bar);
        lv_obj_remove_style_all(bot_line);
        lv_obj_set_pos(bot_line, 0, bar_h - (big ? 2 : 1));
        lv_obj_set_size(bot_line, W, big ? 2 : 1);
        lv_obj_set_style_bg_color(bot_line, lv_color_hex(BM_BORDER), 0);
        lv_obj_set_style_bg_opa(bot_line, LV_OPA_COVER, 0);

        if (big) {
            /* B0.1 1280x80 4-Zone Top HUD Bar */
            int vdiv_x[3] = { 292, 742, 1076 };
            for (int i = 0; i < 3; i++) {
                lv_obj_t *vd = lv_obj_create(bar);
                lv_obj_remove_style_all(vd);
                lv_obj_set_pos(vd, vdiv_x[i], 14);
                lv_obj_set_size(vd, 1, bar_h - 28);
                lv_obj_set_style_bg_color(vd, lv_color_hex(BM_BORDER), 0);
                lv_obj_set_style_bg_opa(vd, LV_OPA_COVER, 0);
            }

            /* Zone 1 (0..291): Printer Identity + Stream Status */
            lv_obj_t *accent = lv_obj_create(bar);
            lv_obj_remove_style_all(accent);
            lv_obj_set_pos(accent, 14, 14);
            lv_obj_set_size(accent, 5, 50);
            lv_obj_set_style_bg_color(accent, lv_color_hex(BM_MINT), 0);
            lv_obj_set_style_bg_opa(accent, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(accent, 3, 0);

            b->hdr_name_lbl = lv_label_create(bar);
            lv_label_set_text(b->hdr_name_lbl, b->cfg.printer_name);
            lv_label_set_long_mode(b->hdr_name_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_size(b->hdr_name_lbl, 254, 28);
            lv_obj_set_style_text_font(b->hdr_name_lbl, bm_ftitle(22), 0);
            lv_obj_set_style_text_color(b->hdr_name_lbl, lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->hdr_name_lbl, 28, 11);

            b->hdr_conn_lbl = lv_label_create(bar);
            lv_label_set_text(b->hdr_conn_lbl, "LAN · 连接中...");
            lv_label_set_long_mode(b->hdr_conn_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_size(b->hdr_conn_lbl, 254, 22);
            lv_obj_set_style_text_font(b->hdr_conn_lbl, bm_fbody(15), 0);
            lv_obj_set_style_text_color(b->hdr_conn_lbl, lv_color_hex(BM_MINT_HI), 0);
            lv_obj_set_pos(b->hdr_conn_lbl, 28, 44);

            /* Zone 2 (293..741): Progress %, State Pill, Subtask, Meta & Rail */
            b->pct_lbl = lv_label_create(bar);
            lv_label_set_text(b->pct_lbl, "0%");
            lv_obj_set_style_text_font(b->pct_lbl, bm_ftitle(36), 0);
            lv_obj_set_style_text_color(b->pct_lbl, lv_color_hex(BM_MINT_HI), 0);
            lv_obj_set_pos(b->pct_lbl, 306, 12);

            b->state_pill = lv_obj_create(bar);
            lv_obj_remove_style_all(b->state_pill);
            lv_obj_set_size(b->state_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_color(b->state_pill, lv_color_hex(BM_MINT_DARK), 0);
            lv_obj_set_style_bg_opa(b->state_pill, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(b->state_pill, lv_color_hex(BM_MINT), 0);
            lv_obj_set_style_border_width(b->state_pill, 1, 0);
            lv_obj_set_style_radius(b->state_pill, 6, 0);
            lv_obj_set_style_pad_hor(b->state_pill, 10, 0);
            lv_obj_set_style_pad_ver(b->state_pill, 3, 0);
            lv_obj_set_pos(b->state_pill, 412, 11);

            b->state_lbl = lv_label_create(b->state_pill);
            lv_label_set_text(b->state_lbl, "空闲");
            lv_obj_set_style_text_font(b->state_lbl, bm_ftitle(15), 0);
            lv_obj_set_style_text_color(b->state_lbl, lv_color_hex(BM_MINT_HI), 0);

            b->subtask_lbl = lv_label_create(bar);
            lv_label_set_text(b->subtask_lbl, "当前无打印任务");
            lv_label_set_long_mode(b->subtask_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_size(b->subtask_lbl, 232, 24);
            lv_obj_set_style_text_font(b->subtask_lbl, bm_fbody(17), 0);
            lv_obj_set_style_text_color(b->subtask_lbl, lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->subtask_lbl, 496, 13);

            b->meta_lbl = lv_label_create(bar);
            lv_label_set_text(b->meta_lbl, "剩余 --  ·  层 --/--");
            lv_label_set_long_mode(b->meta_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_size(b->meta_lbl, 316, 22);
            lv_obj_set_style_text_font(b->meta_lbl, bm_fbody(15), 0);
            lv_obj_set_style_text_color(b->meta_lbl, lv_color_hex(BM_TEXT_SEC), 0);
            lv_obj_set_pos(b->meta_lbl, 412, 41);

            b->prog_bar = lv_bar_create(bar);
            lv_obj_set_pos(b->prog_bar, 306, 65);
            lv_obj_set_size(b->prog_bar, 422, 7);
            lv_bar_set_range(b->prog_bar, 0, 100);
            lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
            lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(BM_MINT), LV_PART_INDICATOR);
            lv_obj_set_style_radius(b->prog_bar, 4, LV_PART_MAIN);
            lv_obj_set_style_radius(b->prog_bar, 4, LV_PART_INDICATOR);

            /* Zone 3 (743..1075): Nozzle & Heatbed Temperatures */
            lv_obj_t *nk = lv_label_create(bar);
            lv_label_set_text(nk, "喷嘴温度");
            lv_obj_set_style_text_font(nk, bm_fbody(14), 0);
            lv_obj_set_style_text_color(nk, lv_color_hex(BM_TEXT_SEC), 0);
            lv_obj_set_pos(nk, 758, 10);

            b->noz_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->noz_val_lbl, "-- / --°C");
            lv_label_set_long_mode(b->noz_val_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->noz_val_lbl, 150);
            lv_obj_set_style_text_font(b->noz_val_lbl, bm_ftitle(22), 0);
            lv_obj_set_style_text_color(b->noz_val_lbl, lv_color_hex(BM_ORANGE), 0);
            lv_obj_set_pos(b->noz_val_lbl, 758, 30);

            b->noz_bar = lv_bar_create(bar);
            lv_obj_set_pos(b->noz_bar, 758, 65);
            lv_obj_set_size(b->noz_bar, 142, 6);
            lv_bar_set_range(b->noz_bar, 0, 300);
            lv_obj_set_style_bg_color(b->noz_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
            lv_obj_set_style_bg_color(b->noz_bar, lv_color_hex(BM_ORANGE), LV_PART_INDICATOR);

            lv_obj_t *bk = lv_label_create(bar);
            lv_label_set_text(bk, "热床温度");
            lv_obj_set_style_text_font(bk, bm_fbody(14), 0);
            lv_obj_set_style_text_color(bk, lv_color_hex(BM_TEXT_SEC), 0);
            lv_obj_set_pos(bk, 920, 10);

            b->bed_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->bed_val_lbl, "-- / --°C");
            lv_label_set_long_mode(b->bed_val_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->bed_val_lbl, 146);
            lv_obj_set_style_text_font(b->bed_val_lbl, bm_ftitle(22), 0);
            lv_obj_set_style_text_color(b->bed_val_lbl, lv_color_hex(BM_CYAN), 0);
            lv_obj_set_pos(b->bed_val_lbl, 920, 30);

            b->bed_bar = lv_bar_create(bar);
            lv_obj_set_pos(b->bed_bar, 920, 65);
            lv_obj_set_size(b->bed_bar, 140, 6);
            lv_bar_set_range(b->bed_bar, 0, 120);
            lv_obj_set_style_bg_color(b->bed_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
            lv_obj_set_style_bg_color(b->bed_bar, lv_color_hex(BM_CYAN), LV_PART_INDICATOR);

            /* Zone 4 (1077..1279): Chamber/Fan + Speed/Light */
            b->chm_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->chm_val_lbl, "腔 --°C · 风 --%");
            lv_label_set_long_mode(b->chm_val_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->chm_val_lbl, 178);
            lv_obj_set_style_text_font(b->chm_val_lbl, bm_fbody(16), 0);
            lv_obj_set_style_text_color(b->chm_val_lbl, lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->chm_val_lbl, 1090, 13);

            b->spd_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->spd_val_lbl, "标准");
            lv_obj_set_style_text_font(b->spd_val_lbl, bm_ftitle(18), 0);
            lv_obj_set_style_text_color(b->spd_val_lbl, lv_color_hex(BM_AMBER), 0);
            lv_obj_set_pos(b->spd_val_lbl, 1090, 44);

            b->lit_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->lit_val_lbl, "照明关");
            lv_obj_set_style_text_font(b->lit_val_lbl, bm_fbody(16), 0);
            lv_obj_set_style_text_color(b->lit_val_lbl, lv_color_hex(BM_TEXT_SEC), 0);
            lv_obj_set_pos(b->lit_val_lbl, 1178, 45);
        } else {
            /* 360x640 Pass 640x48 Translucent Top HUD Overlay */
            lv_obj_t *accent = lv_obj_create(bar);
            lv_obj_remove_style_all(accent);
            lv_obj_set_pos(accent, 6, 8);
            lv_obj_set_size(accent, 3, bar_h - 16);
            lv_obj_set_style_bg_color(accent, lv_color_hex(BM_MINT), 0);
            lv_obj_set_style_bg_opa(accent, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(accent, 2, 0);

            b->hdr_name_lbl = lv_label_create(bar);
            lv_label_set_text(b->hdr_name_lbl, b->cfg.printer_name);
            lv_label_set_long_mode(b->hdr_name_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->hdr_name_lbl, 154);
            lv_obj_set_style_text_font(b->hdr_name_lbl, bm_ftitle(12), 0);
            lv_obj_set_style_text_color(b->hdr_name_lbl, lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->hdr_name_lbl, 14, 5);

            b->hdr_conn_lbl = lv_label_create(bar);
            lv_label_set_text(b->hdr_conn_lbl, "LAN · 连接中…");
            lv_label_set_long_mode(b->hdr_conn_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->hdr_conn_lbl, 154);
            lv_obj_set_style_text_font(b->hdr_conn_lbl, bm_fbody(10), 0);
            lv_obj_set_style_text_color(b->hdr_conn_lbl, lv_color_hex(BM_MINT_HI), 0);
            lv_obj_set_pos(b->hdr_conn_lbl, 14, 24);

            b->pct_lbl = lv_label_create(bar);
            lv_label_set_text(b->pct_lbl, "0%");
            lv_obj_set_style_text_font(b->pct_lbl, bm_ftitle(20), 0);
            lv_obj_set_style_text_color(b->pct_lbl, lv_color_hex(BM_MINT_HI), 0);
            lv_obj_set_pos(b->pct_lbl, 174, 8);

            b->state_pill = lv_obj_create(bar);
            lv_obj_remove_style_all(b->state_pill);
            lv_obj_set_size(b->state_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_color(b->state_pill, lv_color_hex(BM_MINT_DARK), 0);
            lv_obj_set_style_bg_opa(b->state_pill, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(b->state_pill, lv_color_hex(BM_MINT), 0);
            lv_obj_set_style_border_width(b->state_pill, 1, 0);
            lv_obj_set_style_radius(b->state_pill, 5, 0);
            lv_obj_set_style_pad_hor(b->state_pill, 5, 0);
            lv_obj_set_style_pad_ver(b->state_pill, 1, 0);
            lv_obj_set_pos(b->state_pill, 232, 6);

            b->state_lbl = lv_label_create(b->state_pill);
            lv_label_set_text(b->state_lbl, "空闲");
            lv_obj_set_style_text_font(b->state_lbl, bm_ftitle(10), 0);
            lv_obj_set_style_text_color(b->state_lbl, lv_color_hex(BM_MINT_HI), 0);

            b->subtask_lbl = lv_label_create(bar);
            lv_label_set_text(b->subtask_lbl, "无打印任务");
            lv_label_set_long_mode(b->subtask_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_size(b->subtask_lbl, 128, 15);
            lv_obj_set_style_text_font(b->subtask_lbl, bm_fbody(10), 0);
            lv_obj_set_style_text_color(b->subtask_lbl, lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->subtask_lbl, 282, 7);

            b->meta_lbl = lv_label_create(bar);
            lv_label_set_text(b->meta_lbl, "剩余 -- · 层 --/--");
            lv_label_set_long_mode(b->meta_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_size(b->meta_lbl, 178, 15);
            lv_obj_set_style_text_font(b->meta_lbl, bm_fbody(10), 0);
            lv_obj_set_style_text_color(b->meta_lbl, lv_color_hex(BM_TEXT_SEC), 0);
            lv_obj_set_pos(b->meta_lbl, 232, 23);

            b->prog_bar = lv_bar_create(bar);
            lv_obj_set_pos(b->prog_bar, 174, 38);
            lv_obj_set_size(b->prog_bar, 236, 4);
            lv_bar_set_range(b->prog_bar, 0, 100);
            lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(0x1E293BU), LV_PART_MAIN);
            lv_obj_set_style_bg_color(b->prog_bar, lv_color_hex(BM_MINT), LV_PART_INDICATOR);

            b->noz_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->noz_val_lbl, "喷 --/--°C");
            lv_obj_set_style_text_font(b->noz_val_lbl, bm_ftitle(11), 0);
            lv_obj_set_style_text_color(b->noz_val_lbl, lv_color_hex(BM_ORANGE), 0);
            lv_obj_set_pos(b->noz_val_lbl, 418, 6);

            b->bed_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->bed_val_lbl, "床 --/--°C");
            lv_obj_set_style_text_font(b->bed_val_lbl, bm_ftitle(11), 0);
            lv_obj_set_style_text_color(b->bed_val_lbl, lv_color_hex(BM_CYAN), 0);
            lv_obj_set_pos(b->bed_val_lbl, 418, 24);

            b->chm_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->chm_val_lbl, "腔--° 风--%");
            lv_label_set_long_mode(b->chm_val_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->chm_val_lbl, 110);
            lv_obj_set_style_text_font(b->chm_val_lbl, bm_fbody(10), 0);
            lv_obj_set_style_text_color(b->chm_val_lbl, lv_color_hex(BM_TEXT_PRI), 0);
            lv_obj_set_pos(b->chm_val_lbl, 524, 6);

            b->spd_val_lbl = lv_label_create(bar);
            lv_label_set_text(b->spd_val_lbl, "标准 · 灯关");
            lv_label_set_long_mode(b->spd_val_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(b->spd_val_lbl, 110);
            lv_obj_set_style_text_font(b->spd_val_lbl, bm_fbody(10), 0);
            lv_obj_set_style_text_color(b->spd_val_lbl, lv_color_hex(BM_AMBER), 0);
            lv_obj_set_pos(b->spd_val_lbl, 524, 24);
        }
    }

    b->toast_pill = NULL;
    b->toast_lbl = NULL;

    bm_apply_hw_video_ui(b);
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

    char buf[144];
    const char *cn = conn_note[0] ? conn_note : (st.is_mock ? "演示模式" : "离线");
    const char *cm = cam_note[0] ? cam_note : (st.is_mock ? "MOCK 预览" : "等待画面");

    if (b->hdr_conn_lbl) {
        if (b->landscape || (b->big_screen && ui_host_is_rgb565())) {
            snprintf(buf, sizeof(buf), "%s · %s", cn, cm);
            lv_label_set_text(b->hdr_conn_lbl, buf);
        } else {
            lv_label_set_text(b->hdr_conn_lbl, cn);
        }
    }
    if (b->cam_badge_lbl) {
        lv_label_set_text(b->cam_badge_lbl, cm);
    }
    if (b->cam_wait_lbl) {
        bool has_frame = (atomic_load(&b->cam_frames) > 0U) || (atomic_load(&b->hw_video_active) != 0);
        if (has_frame) {
            lv_obj_set_hidden(b->cam_wait_lbl, true);
        } else {
            const char *prev_txt = lv_label_get_text(b->cam_wait_lbl);
            if (!prev_txt || strcmp(prev_txt, cm) != 0) {
                lv_label_set_text(b->cam_wait_lbl, cm);
                lv_obj_invalidate(b->cam_wait_lbl);
            }
            lv_obj_set_hidden(b->cam_wait_lbl, false);
        }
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
        if (rh > 0) {
            snprintf(buf, sizeof(buf), "剩余 %dh%02dm · 层 %d/%d",
                     rh, rm, st.layer_num, st.total_layer_num);
        } else {
            snprintf(buf, sizeof(buf), "剩余 %d 分钟 · 层 %d/%d",
                     rm, st.layer_num, st.total_layer_num);
        }
        lv_label_set_text(b->meta_lbl, buf);
    }
    if (b->noz_val_lbl) {
        if (b->landscape && !b->big_screen) {
            snprintf(buf, sizeof(buf), "喷 %d°/%d°C", st.nozzle_temp_x10 / 10, st.nozzle_target_x10 / 10);
        } else {
            snprintf(buf, sizeof(buf), "%d° / %d°C", st.nozzle_temp_x10 / 10, st.nozzle_target_x10 / 10);
        }
        lv_label_set_text(b->noz_val_lbl, buf);
    }
    if (b->noz_bar) {
        lv_bar_set_value(b->noz_bar, st.nozzle_temp_x10 / 10, LV_ANIM_OFF);
    }
    if (b->bed_val_lbl) {
        if (b->landscape && !b->big_screen) {
            snprintf(buf, sizeof(buf), "床 %d°/%d°C", st.bed_temp_x10 / 10, st.bed_target_x10 / 10);
        } else {
            snprintf(buf, sizeof(buf), "%d° / %d°C", st.bed_temp_x10 / 10, st.bed_target_x10 / 10);
        }
        lv_label_set_text(b->bed_val_lbl, buf);
    }
    if (b->bed_bar) {
        lv_bar_set_value(b->bed_bar, st.bed_temp_x10 / 10, LV_ANIM_OFF);
    }
    if (b->landscape) {
        if (b->chm_val_lbl) {
            snprintf(buf, sizeof(buf), b->big_screen ? "腔 %d°C · 风 %d%%" : "腔%d° 风%d%%",
                     st.chamber_temp_x10 / 10, st.fan_cooling_pct);
            lv_label_set_text(b->chm_val_lbl, buf);
        }
        if (b->big_screen) {
            if (b->spd_val_lbl) {
                lv_label_set_text(b->spd_val_lbl, bambu_speed_label_zh(st.spd_lvl));
            }
            if (b->lit_val_lbl) {
                lv_label_set_text(b->lit_val_lbl, st.chamber_light ? "照明开" : "照明关");
                lv_obj_set_style_text_color(b->lit_val_lbl,
                                            lv_color_hex(st.chamber_light ? BM_AMBER : BM_TEXT_SEC), 0);
            }
        } else if (b->spd_val_lbl) {
            snprintf(buf, sizeof(buf), "%s · %s",
                     bambu_speed_label_zh(st.spd_lvl),
                     st.chamber_light ? "灯开" : "灯关");
            lv_label_set_text(b->spd_val_lbl, buf);
        }
    } else {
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
    atomic_store(&b->hw_video_active, 0);
    atomic_store(&b->geom_dirty, 0);

    bsp_disp_get_safe_size(&b->phys_w, &b->phys_h);
    b->big_screen = (b->phys_w >= 600U);
    b->b01_hide_ui_for_video = true;

    bambu_state_init(&b->st);
    bambu_load_config(&b->cfg);
    /* Pure monitor opens in landscape 2/3 video + 1/3 status sidebar by default */
    b->landscape = true;
    atomic_store(&b->want_landscape, 1);
    b->hud_corner = b->cfg.hud_corner;

    bool use_mock = (b->cfg.mode == BAMBU_MODE_MOCK) ||
                    (!bambu_cfg_has_lan(&b->cfg) && !bambu_cfg_has_cloud(&b->cfg));
    if (use_mock) {
        bambu_init_mock_state(b);
    }

    usb_svc_mode_t saved_usb = USB_SVC_MODE_EPASS;
    bool entered_temp_rndis = false;
    if (!use_mock) {
        char wip[20];
        syscfg_data_t *scfg = vfs_get_syscfg();
        bool wifi_ready = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0);
        bool wifi_saved = syscfg_has_wifi(scfg);
#ifdef EPASS_BIGSCREEN_LITE
        bool is_b01 = true;
#else
        bool is_b01 = (scfg && scfg->board_rev == EPASS_BOARD_REV_B0_1);
#endif
        if (wifi_ready) {
            printf("[bambu] wl0 ready (%s), keeping current USB mode (%s)\n",
                   wip, usb_service_mode_name(usb_service_get_mode()));
        } else if (is_b01) {
            printf("[bambu] B0.1 uses onboard Wi-Fi directly, keeping USB mode (%s)\n",
                   usb_service_mode_name(usb_service_get_mode()));
        } else if (wifi_saved) {
            printf("[bambu] wl0 auto-connect pending (ssid=%s), keeping current USB mode (%s)\n",
                   scfg->wifi_ssid, usb_service_mode_name(usb_service_get_mode()));
        } else if (usb_service_get_mode() != USB_SVC_MODE_RNDIS && usb_service_is_configured()) {
            printf("[bambu] no Wi-Fi configured & USB attached -> entering temp RNDIS for reverse tunnel\n");
            if (usb_service_enter_temp_rndis(&saved_usb) == 0) {
                entered_temp_rndis = true;
            }
        } else {
            printf("[bambu] wl0 pending, keeping current USB mode (%s)\n",
                   usb_service_mode_name(usb_service_get_mode()));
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
            (void)xTaskCreate(bambu_cam_task_entry, "bambu_cam", 12288, b, 3, &b->cam_task);
        }
    }

    bool running = true;
    int last_hw_video = 0;
    uint64_t last_mock_us = bsp_timer_get_us64();

    while (running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed || ev.repeat) continue;
            if (ev.key == HAL_KEY_3) {
                /* Quiet DEFE Layer 0 and update cam_box/UI BEFORE publishing want_landscape
                 * so the decoder thread always sees matching portrait/landscape coordinates. */
                bsp_disp_video_enable(false);
                b->landscape = !b->landscape;
                ui_host_set_landscape(b->landscape);
                bambu_alloc_cam_fb(b, b->landscape);
                bambu_build_ui(b);
                atomic_store(&b->want_landscape, b->landscape ? 1 : 0);
                if (use_mock) bambu_render_mock_camera(b);
                atomic_store(&b->geom_dirty, 1);
                bambu_refresh_widgets(b);
                lv_obj_invalidate(lv_screen_active());
            } else if (ev.key == HAL_KEY_4) {
                running = false;
                break;
            }
        }

        int cur_hw_video = atomic_load(&b->hw_video_active);
        if (cur_hw_video != last_hw_video) {
            last_hw_video = cur_hw_video;
            bm_apply_hw_video_ui(b);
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
            lv_obj_set_hidden(b->toast_pill, true);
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
    bsp_disp_video_enable(false);
    ui_host_set_portrait_video_cutout(0U, 0U);
    ui_host_set_landscape_top_overlay(0U, 255U);
    ui_host_set_landscape(false);
    hal_input_destroy(&in);
    if (entered_temp_rndis) {
        usb_service_restore_temp_mode(saved_usb);
    }
    if (b->cam_fb) free(b->cam_fb);
    vSemaphoreDelete(b->lock);
    free(b);
    return 0;
}
