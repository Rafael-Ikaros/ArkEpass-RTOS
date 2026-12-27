/*
 * ArkEPass Hardware Security Key — FIDO2 / Passkey / U2F / Offline TOTP 2FA
 *
 * Air-gapped hardware security module UI (LVGL 9.6, 360x640 / 720x1280 auto-scale):
 *  - On entry: enables Air-Gap Lock (blocks remote key injection & screenshot) and
 *    switches USB to pure single-interface CTAPHID (0x1D6B:0x0204, zero EPM/CDC/MTP/RNDIS).
 *  - Background fido_ctap_task (12 KiB stack) services 64-byte HID packets via fido_ctap_on_hid_packet.
 *  - 5 full pages:
 *      A. First-boot setup wizard (16-tap keystroke entropy -> shuffled PIN pad -> 4-line paper recovery)
 *         + paper recovery code restore (Base32 A-Z/2-7 + CRC16)
 *      B. Shuffled PIN unlock page (remaining retries X/8, PBKDF2 progress hint, auto-wipe notice at 0)
 *      C. Unlocked security dashboard (3-min idle auto-lock, status bar, summary card, 4 modules)
 *      D. Full-screen top-most physical key confirmation modal (25s countdown, 100ms UPNEEDED keepalive,
 *         WINK flash banner)
 *      E. Offline TOTP 2FA (large 6/8-digit code + 30s bar + secure totp_import.txt import & zero-shred),
 *         Discoverable Passkey manager (list/delete), Security settings (change PIN / recovery / wipe)
 */

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "lvgl.h"
#include "mbedtls/platform_util.h"

#include "bsp_disp.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "ff.h"
#include "fido_ctap.h"
#include "fido_vault.h"
#include "hal_input.h"
#include "soft_clock.h"
#include "ui/font_registry.h"
#include "usb_service.h"

extern bool hal_freertos_stop_requested(void);

/* ---- High-contrast dark palette ---- */
#define FK_BG_MAIN      0x090E16U
#define FK_BG_HDR       0x0E1623U
#define FK_BG_CARD      0x131D2DU
#define FK_BG_CARD_ALT  0x19263AU
#define FK_BG_SEL       0x163954U
#define FK_BORDER       0x2A3D56U
#define FK_ACCENT       0x38BDF8U
#define FK_GREEN        0x4ADE80U
#define FK_GREEN_BG     0x123322U
#define FK_AMBER        0xFBBF24U
#define FK_AMBER_BG     0x38280EU
#define FK_RED          0xF87171U
#define FK_RED_BG       0x3B1519U
#define FK_TEXT_PRI     0xF8FAFCU
#define FK_TEXT_SEC     0x94A3B8U
#define FK_TEXT_MUTED   0x64748BU

#define FK_PIN_MIN_LEN         6U
#define FK_PIN_MAX_LEN         12U
#define FK_ENTROPY_TARGET_TAPS 16
#define FK_IDLE_LOCK_US        (180ULL * 1000000ULL) /* 3 minutes auto-lock */
#define FK_CONFIRM_TIMEOUT_MS  25000U
#define FK_RECOVERY_LEN        55U

typedef enum {
    FK_VIEW_ONBOARD = 0,
    FK_VIEW_ENTROPY,
    FK_VIEW_PIN,
    FK_VIEW_RECOVERY_SHOW,
    FK_VIEW_RECOVERY_INPUT,
    FK_VIEW_DASHBOARD,
    FK_VIEW_STANDBY,
    FK_VIEW_TOTP,
    FK_VIEW_PASSKEYS,
    FK_VIEW_SETTINGS,
    FK_VIEW_CONFIRM_LOCAL,
    FK_VIEW_MESSAGE,
} fk_view_t;

typedef enum {
    FK_PIN_UNLOCK = 0,
    FK_PIN_CREATE_1,
    FK_PIN_CREATE_2,
    FK_PIN_RESTORE_1,
    FK_PIN_RESTORE_2,
    FK_PIN_CHANGE_OLD,
    FK_PIN_CHANGE_NEW_1,
    FK_PIN_CHANGE_NEW_2,
} fk_pin_mode_t;

typedef enum {
    FK_LOCAL_ACT_NONE = 0,
    FK_LOCAL_ACT_DEL_TOTP,
    FK_LOCAL_ACT_DEL_RK,
    FK_LOCAL_ACT_VIEW_RECOVERY,
    FK_LOCAL_ACT_WIPE_VAULT,
} fk_local_act_t;

typedef struct {
    bool                 running;
    fk_view_t            view;
    uint32_t             scr_w;
    uint32_t             scr_h;
    int                  sc;

    uint8_t              uid16[16];
    fido_vault_t         vault;
    fido_ctap_t          ctap;
    SemaphoreHandle_t    vault_mtx;
    SemaphoreHandle_t    confirm_mtx;
    TaskHandle_t         ctap_task;
    volatile bool        stop_req;
    usb_svc_mode_t       saved_usb;

    /* Idle auto-lock & WINK banner */
    uint64_t             last_activity_us;
    uint64_t             wink_until_us;
    uint64_t             last_tick_us;
    char                 last_rp_id[64];

    /* Physical confirmation modal (shared between CTAP worker and LVGL UI) */
    volatile bool        confirm_active;
    volatile int         confirm_result; /* -1 pending, 0 accept, 1 deny */
    bool                 confirm_ui_shown;
    fido_confirm_op_t    confirm_op;
    char                 confirm_rp[64];
    char                 confirm_user[64];
    char                 confirm_disp[64];
    bool                 confirm_rk;
    bool                 confirm_uv;
    uint64_t             confirm_start_us;

    /* Onboarding & entropy collection */
    int                  menu_idx;
    int                  entropy_taps;
    uint64_t             entropy_last_us;

    /* Shuffled 0-9 PIN pad state (slots 0..9 digits, 10=DEL, 11=OK) */
    fk_pin_mode_t        pin_mode;
    uint8_t              pin_map[10];
    int                  pin_cursor;
    char                 pin_buf[FK_PIN_MAX_LEN + 1];
    size_t               pin_len;
    char                 pin_first[FK_PIN_MAX_LEN + 1];
    size_t               pin_first_len;
    char                 pin_old[FK_PIN_MAX_LEN + 1];
    size_t               pin_old_len;
    int                  unlock_retries;
    char                 pin_err[96];

    /* Paper recovery show & input */
    char                 rec_text[96];
    uint8_t              rec_seed[32];
    bool                 rec_has_seed;
    fk_view_t            rec_ret_view;
    char                 rec_in[FK_RECOVERY_LEN + 1];
    size_t               rec_in_len;
    int                  rec_char_idx; /* 0..31 -> A-Z2-7, 32=DEL, 33=OK */
    char                 rec_err[80];

    /* TOTP & Passkey list indices */
    int                  totp_idx;
    int                  rk_idx;

    /* Local confirm & message pages */
    fk_local_act_t       local_act;
    int                  local_target_idx;
    int                  local_confirm_focus; /* 0=Cancel (default), 1=Confirm */
    fk_view_t            local_ret_view;
    char                 msg_title[64];
    char                 msg_body[256];
    uint32_t             msg_accent;
    uint32_t             msg_bg;
    fk_view_t            msg_ret_view;

    /* LVGL 9.6 widget handles */
    lv_obj_t            *root;
    lv_obj_t            *hdr;
    lv_obj_t            *hdr_left;
    lv_obj_t            *hdr_right;
    lv_obj_t            *body;
    lv_obj_t            *ftr_lbl;

    /* Dynamic labels updated on 1 Hz / 100 ms ticks */
    lv_obj_t            *totp_code_lbl;
    lv_obj_t            *totp_rem_lbl;
    lv_obj_t            *totp_bar_fill;
    int                  totp_bar_max_w;
    lv_obj_t            *standby_usb_lbl;
    lv_obj_t            *standby_rp_lbl;
    lv_obj_t            *pin_status_lbl;

    /* Top-most physical confirmation modal overlay */
    lv_obj_t            *confirm_overlay;
    lv_obj_t            *confirm_op_lbl;
    lv_obj_t            *confirm_rp_lbl;
    lv_obj_t            *confirm_user_lbl;
    lv_obj_t            *confirm_cd_lbl;
    lv_obj_t            *confirm_cd_fill;
    int                  confirm_cd_max_w;
} fido_ui_ctx_t;

static int s_fk_scale = 1;

static const lv_font_t *fk_ftitle(int sz)
{
    const lv_font_t *f = font_get(FONT_TITLE, sz * s_fk_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *fk_fbody(int sz)
{
    const lv_font_t *f = font_get(FONT_BODY, sz * s_fk_scale);
    return f ? f : lv_font_get_default();
}

static lv_obj_t *fk_lbl(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                        uint32_t color, int32_t max_w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (max_w > 0) {
        lv_obj_set_width(l, max_w);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    }
    lv_label_set_text(l, txt ? txt : "");
    return l;
}

static lv_obj_t *fk_card(lv_obj_t *parent, int32_t w, uint32_t bg, uint32_t border, int sc)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, w, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(box, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(box, sc, 0);
    lv_obj_set_style_radius(box, 10 * sc, 0);
    lv_obj_set_style_pad_hor(box, 12 * sc, 0);
    lv_obj_set_style_pad_ver(box, 9 * sc, 0);
    lv_obj_set_style_pad_row(box, 4 * sc, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(box, false);
    return box;
}

static void fk_read_device_uid16(uint8_t out_uid[16])
{
    memset(out_uid, 0, 16);
    if (bsp_spinand_get_unique_id(out_uid)) {
        return;
    }
    const mmc_card_info_t *mmc = bsp_mmc_get_info();
    if (mmc && mmc->present && (mmc->cid[0] | mmc->cid[1] | mmc->cid[2] | mmc->cid[3]) != 0U) {
        memcpy(out_uid, mmc->cid, 16);
        return;
    }
    memcpy(out_uid, "ARKEPASS-UID-DEV", 16);
}

static void fk_shuffle_pin_pad(fido_ui_ctx_t *c)
{
    for (int i = 0; i < 10; i++) {
        c->pin_map[i] = (uint8_t)i;
    }
    uint8_t rnd[16];
    fido_entropy_read(rnd, sizeof(rnd));
    for (int i = 9; i > 0; i--) {
        int j = (int)(rnd[i] % (uint8_t)(i + 1));
        uint8_t tmp = c->pin_map[i];
        c->pin_map[i] = c->pin_map[j];
        c->pin_map[j] = tmp;
    }
    mbedtls_platform_zeroize(rnd, sizeof(rnd));
    c->pin_cursor = 0;
}

static void fk_clear_pin_input(fido_ui_ctx_t *c)
{
    mbedtls_platform_zeroize(c->pin_buf, sizeof(c->pin_buf));
    c->pin_len = 0;
}

static void fk_clear_all_pin_drafts(fido_ui_ctx_t *c)
{
    mbedtls_platform_zeroize(c->pin_buf, sizeof(c->pin_buf));
    mbedtls_platform_zeroize(c->pin_first, sizeof(c->pin_first));
    mbedtls_platform_zeroize(c->pin_old, sizeof(c->pin_old));
    c->pin_len = 0;
    c->pin_first_len = 0;
    c->pin_old_len = 0;
    c->pin_err[0] = '\0';
}

static void fk_show_msg(fido_ui_ctx_t *c, const char *title, const char *body,
                        uint32_t accent, uint32_t bg, fk_view_t ret_view)
{
    snprintf(c->msg_title, sizeof(c->msg_title), "%s", title ? title : "");
    snprintf(c->msg_body, sizeof(c->msg_body), "%s", body ? body : "");
    c->msg_accent = accent;
    c->msg_bg = bg;
    c->msg_ret_view = ret_view;
    c->view = FK_VIEW_MESSAGE;
}

static void fk_enter_pin_view(fido_ui_ctx_t *c, fk_pin_mode_t mode)
{
    c->pin_mode = mode;
    fk_clear_pin_input(c);
    c->pin_err[0] = '\0';
    fk_shuffle_pin_pad(c);
    if (mode == FK_PIN_UNLOCK) {
        int r = FIDO_VAULT_MAX_RETRIES;
        if (fido_vault_get_retries(FIDO_VAULT_DEFAULT_PATH, c->uid16, &r) == FIDO_OK) {
            c->unlock_retries = r;
        } else {
            c->unlock_retries = FIDO_VAULT_MAX_RETRIES;
        }
    }
    c->view = FK_VIEW_PIN;
}

/* ---- Secure Base32 + URL decode + totp_import.txt parser & shredder ---- */

static int fk_b32_val(char ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a';
    if (ch >= '2' && ch <= '7') return 26 + (ch - '2');
    return -1;
}

static size_t fk_b32_decode(const char *in, uint8_t *out, size_t out_cap)
{
    if (!in || !out || out_cap == 0U) return 0;
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (const char *p = in; *p; p++) {
        if (*p == '=' || *p == ' ' || *p == '-' || *p == '\t' || *p == '\r' || *p == '\n') {
            continue;
        }
        int v = fk_b32_val(*p);
        if (v < 0) return 0;
        acc = (acc << 5) | (uint32_t)v;
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            if (n >= out_cap) return 0;
            out[n++] = (uint8_t)((acc >> bits) & 0xFFU);
        }
    }
    return n;
}

static int fk_hex_nibble(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static void fk_url_decode(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0U) return;
    size_t o = 0;
    for (size_t i = 0; i < src_len && o + 1U < dst_cap; i++) {
        if (src[i] == '%' && i + 2U < src_len) {
            int hi = fk_hex_nibble(src[i + 1U]);
            int lo = fk_hex_nibble(src[i + 2U]);
            if (hi >= 0 && lo >= 0) {
                dst[o++] = (char)((hi << 4) | lo);
                i += 2U;
                continue;
            }
        }
        dst[o++] = (src[i] == '+') ? ' ' : src[i];
    }
    dst[o] = '\0';
}

static void fk_str_copy(char *dst, size_t dst_cap, const char *src)
{
    if (!dst || dst_cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) n = dst_cap - 1U;
    if (n > 0U) memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool fk_parse_totp_line(const char *line, fido_totp_entry_t *out)
{
    if (!line || !out) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '\0' || *line == '#') return false;

    memset(out, 0, sizeof(*out));
    out->digits = 6U;
    out->period = 30U;
    out->algo = FIDO_TOTP_ALGO_SHA1;

    if (strncmp(line, "otpauth://totp/", 15) == 0) {
        const char *p = line + 15;
        const char *q = strchr(p, '?');
        if (!q) return false;

        char label[96];
        fk_url_decode(p, (size_t)(q - p), label, sizeof(label));
        char *colon = strchr(label, ':');
        if (colon) {
            *colon = '\0';
            fk_str_copy(out->issuer, sizeof(out->issuer), label);
            const char *acc = colon + 1;
            while (*acc == ' ') acc++;
            fk_str_copy(out->account, sizeof(out->account), acc);
        } else {
            fk_str_copy(out->account, sizeof(out->account), label);
        }

        char secret_b32[128] = {0};
        const char *kv = q + 1;
        while (*kv) {
            const char *amp = strchr(kv, '&');
            size_t kv_len = amp ? (size_t)(amp - kv) : strlen(kv);
            const char *eq = (const char *)memchr(kv, '=', kv_len);
            if (eq) {
                size_t klen = (size_t)(eq - kv);
                const char *val = eq + 1;
                size_t vlen = kv_len - klen - 1U;
                char vbuf[128];
                fk_url_decode(val, vlen, vbuf, sizeof(vbuf));
                if (klen == 6U && strncmp(kv, "secret", 6) == 0) {
                    fk_str_copy(secret_b32, sizeof(secret_b32), vbuf);
                } else if (klen == 6U && strncmp(kv, "issuer", 6) == 0 && vbuf[0]) {
                    fk_str_copy(out->issuer, sizeof(out->issuer), vbuf);
                } else if (klen == 6U && strncmp(kv, "digits", 6) == 0) {
                    int dg = atoi(vbuf);
                    if (dg == 6 || dg == 8) out->digits = (uint8_t)dg;
                } else if (klen == 6U && strncmp(kv, "period", 6) == 0) {
                    int pr = atoi(vbuf);
                    if (pr >= 10 && pr <= 300) out->period = (uint32_t)pr;
                } else if (klen == 9U && strncmp(kv, "algorithm", 9) == 0) {
                    if (strcasecmp(vbuf, "SHA256") == 0) out->algo = FIDO_TOTP_ALGO_SHA256;
                }
            }
            if (!amp) break;
            kv = amp + 1;
        }
        size_t slen = fk_b32_decode(secret_b32, out->secret, sizeof(out->secret));
        mbedtls_platform_zeroize(secret_b32, sizeof(secret_b32));
        if (slen == 0U) return false;
        out->secret_len = (uint8_t)slen;
        if (!out->issuer[0]) snprintf(out->issuer, sizeof(out->issuer), "TOTP");
        if (!out->account[0]) snprintf(out->account, sizeof(out->account), "account");
        return true;
    }

    /* Pipe-delimited format: Issuer|Account|BASE32[|digits|period|algo] */
    const char *s1 = strchr(line, '|');
    if (!s1) return false;
    const char *s2 = strchr(s1 + 1, '|');
    if (!s2) return false;

    size_t l1 = (size_t)(s1 - line);
    if (l1 >= sizeof(out->issuer)) l1 = sizeof(out->issuer) - 1U;
    memcpy(out->issuer, line, l1);
    out->issuer[l1] = '\0';

    size_t l2 = (size_t)(s2 - (s1 + 1));
    if (l2 >= sizeof(out->account)) l2 = sizeof(out->account) - 1U;
    memcpy(out->account, s1 + 1, l2);
    out->account[l2] = '\0';

    const char *rest = s2 + 1;
    const char *s3 = strchr(rest, '|');
    char b32[128];
    size_t l3 = s3 ? (size_t)(s3 - rest) : strlen(rest);
    if (l3 >= sizeof(b32)) l3 = sizeof(b32) - 1U;
    memcpy(b32, rest, l3);
    b32[l3] = '\0';

    size_t slen = fk_b32_decode(b32, out->secret, sizeof(out->secret));
    mbedtls_platform_zeroize(b32, sizeof(b32));
    if (slen == 0U) return false;
    out->secret_len = (uint8_t)slen;
    if (!out->issuer[0]) snprintf(out->issuer, sizeof(out->issuer), "TOTP");
    if (!out->account[0]) snprintf(out->account, sizeof(out->account), "account");
    return true;
}

static void fk_shred_and_unlink_file(const char *path)
{
    FIL fil;
    uint8_t zeros[256];
    memset(zeros, 0, sizeof(zeros));
    if (f_open(&fil, path, FA_READ | FA_WRITE) == FR_OK) {
        FSIZE_t sz = f_size(&fil);
        (void)f_lseek(&fil, 0);
        FSIZE_t rem = sz;
        while (rem > 0) {
            UINT chunk = (rem > sizeof(zeros)) ? (UINT)sizeof(zeros) : (UINT)rem;
            UINT bw = 0;
            if (f_write(&fil, zeros, chunk, &bw) != FR_OK || bw == 0) break;
            rem -= bw;
        }
        (void)f_sync(&fil);
        f_close(&fil);
    }
    (void)f_unlink(path);
}

static int fk_import_totp_files(fido_ui_ctx_t *c, int *out_added, bool *out_found_file)
{
    static const char *const k_paths[2] = {
        "1:/fido/totp_import.txt",
        "0:/fido/totp_import.txt",
    };
    int added = 0;
    bool found = false;

    for (int pi = 0; pi < 2; pi++) {
        FIL fil;
        if (f_open(&fil, k_paths[pi], FA_READ) != FR_OK) continue;
        found = true;
        FSIZE_t sz = f_size(&fil);
        if (sz > 0 && sz <= 16384U) {
            char *buf = (char *)malloc((size_t)sz + 1U);
            if (buf) {
                UINT br = 0;
                if (f_read(&fil, buf, (UINT)sz, &br) == FR_OK) {
                    buf[br] = '\0';
                    char *cur = buf;
                    while (*cur) {
                        char *nl = cur;
                        while (*nl && *nl != '\n' && *nl != '\r') nl++;
                        char saved = *nl;
                        *nl = '\0';
                        fido_totp_entry_t entry;
                        if (fk_parse_totp_line(cur, &entry)) {
                            xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                            int rc = fido_vault_add_totp(&c->vault, &entry);
                            xSemaphoreGive(c->vault_mtx);
                            mbedtls_platform_zeroize(&entry, sizeof(entry));
                            if (rc == FIDO_OK) {
                                added++;
                            } else if (rc == FIDO_ERR_FULL) {
                                break;
                            }
                        }
                        if (!saved) break;
                        cur = nl + 1;
                        while (*cur == '\r' || *cur == '\n') cur++;
                    }
                }
                mbedtls_platform_zeroize(buf, (size_t)sz + 1U);
                free(buf);
            }
        }
        f_close(&fil);
        /* Zero-overwrite and unlink plaintext import file immediately */
        fk_shred_and_unlink_file(k_paths[pi]);
    }
    if (out_added) *out_added = added;
    if (out_found_file) *out_found_file = found;
    return FIDO_OK;
}

/* ---- CTAPHID Background Task & Callbacks ---- */

static int fk_ctap_tx_cb(const uint8_t pkt[FIDO_HID_PACKET_LEN], void *user)
{
    (void)user;
    return usb_fido_tx_packet(pkt, 1000U);
}

static void fk_ctap_wink_cb(void *user)
{
    fido_ui_ctx_t *c = (fido_ui_ctx_t *)user;
    if (!c) return;
    c->wink_until_us = bsp_timer_get_us64() + 1500000ULL;
}

static uint64_t fk_ctap_now_ms_cb(void *user)
{
    (void)user;
    return bsp_timer_get_us64() / 1000ULL;
}

static fido_confirm_res_t fk_ctap_confirm_cb(const fido_confirm_req_t *req, void *user)
{
    fido_ui_ctx_t *c = (fido_ui_ctx_t *)user;
    if (!c || !req || c->stop_req) return FIDO_CONFIRM_DENY;

    /* Release vault_mtx while waiting for user button so UI thread stays 100% responsive */
    xSemaphoreGive(c->vault_mtx);

    xSemaphoreTake(c->confirm_mtx, portMAX_DELAY);
    c->confirm_op = req->op;
    snprintf(c->confirm_rp, sizeof(c->confirm_rp), "%s", (req->rp_id && req->rp_id[0]) ? req->rp_id : "未知站点");
    snprintf(c->confirm_user, sizeof(c->confirm_user), "%s", req->user_name ? req->user_name : "");
    snprintf(c->confirm_disp, sizeof(c->confirm_disp), "%s", req->user_display ? req->user_display : "");
    c->confirm_rk = req->resident_key;
    c->confirm_uv = req->uv_verified;
    c->confirm_start_us = bsp_timer_get_us64();
    c->confirm_result = -1;
    c->confirm_active = true;
    if (req->rp_id && req->rp_id[0]) {
        snprintf(c->last_rp_id, sizeof(c->last_rp_id), "%s", req->rp_id);
    }
    xSemaphoreGive(c->confirm_mtx);

    fido_confirm_res_t final_res = FIDO_CONFIRM_TIMEOUT;
    uint32_t waited_ms = 0;
    while (waited_ms < FK_CONFIRM_TIMEOUT_MS) {
        if (c->stop_req) {
            final_res = FIDO_CONFIRM_DENY;
            break;
        }
        int res = c->confirm_result;
        if (res >= 0) {
            final_res = (res == 0) ? FIDO_CONFIRM_ACCEPT : FIDO_CONFIRM_DENY;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        waited_ms += 100U;
        if (c->confirm_result < 0 && !c->stop_req) {
            fido_ctap_send_keepalive(req->ctap, FIDO_KEEPALIVE_UPNEEDED);
        }
    }

    xSemaphoreTake(c->confirm_mtx, portMAX_DELAY);
    c->confirm_active = false;
    c->confirm_result = -1;
    xSemaphoreGive(c->confirm_mtx);

    c->last_activity_us = bsp_timer_get_us64();
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    return final_res;
}

static void fido_ctap_task_entry(void *arg)
{
    fido_ui_ctx_t *c = (fido_ui_ctx_t *)arg;
    uint8_t pkt[FIDO_HID_PACKET_LEN];
    while (!c->stop_req) {
        if (usb_fido_rx_pop(pkt, 50U)) {
            c->last_activity_us = bsp_timer_get_us64();
            xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
            fido_ctap_on_hid_packet(&c->ctap, pkt);
            xSemaphoreGive(c->vault_mtx);
        }
    }
    mbedtls_platform_zeroize(pkt, sizeof(pkt));
    c->ctap_task = NULL;
    vTaskDelete(NULL);
}

/* ---- Header & Confirmation Modal Refresh ---- */

static void fk_update_header(fido_ui_ctx_t *c)
{
    uint64_t now = bsp_timer_get_us64();
    bool wink = (c->wink_until_us != 0ULL && now < c->wink_until_us);

    if (wink) {
        lv_obj_set_style_bg_color(c->hdr, lv_color_hex(FK_AMBER_BG), 0);
        lv_label_set_text(c->hdr_left, "⚡ 正在定位密钥 (WINK)");
        lv_obj_set_style_text_color(c->hdr_left, lv_color_hex(FK_AMBER), 0);
    } else {
        lv_obj_set_style_bg_color(c->hdr, lv_color_hex(FK_BG_HDR), 0);
        lv_label_set_text(c->hdr_left, "🔒 FIDO2 隔离态");
        lv_obj_set_style_text_color(c->hdr_left, lv_color_hex(FK_ACCENT), 0);
    }

    char hm[16] = "--:--";
    if (soft_clock_is_set()) {
        soft_clock_format_hm(hm, sizeof(hm));
    }
    bool usb_ok = usb_service_is_configured();
    char rbuf[64];
    if (c->vault.unlocked) {
        uint64_t elapsed = (now > c->last_activity_us) ? (now - c->last_activity_us) : 0ULL;
        uint32_t rem_s = (elapsed < FK_IDLE_LOCK_US)
                         ? (uint32_t)((FK_IDLE_LOCK_US - elapsed) / 1000000ULL)
                         : 0U;
        snprintf(rbuf, sizeof(rbuf), "%s · %s · %lus", usb_ok ? "USB就绪" : "待插USB", hm, (unsigned long)rem_s);
    } else {
        snprintf(rbuf, sizeof(rbuf), "%s · %s", usb_ok ? "USB就绪" : "待插USB", hm);
    }
    lv_label_set_text(c->hdr_right, rbuf);
}

static const char *fk_confirm_op_title(fido_confirm_op_t op)
{
    switch (op) {
    case FIDO_CONFIRM_MAKE_CRED:    return "注册新通行密钥 (Passkey)";
    case FIDO_CONFIRM_GET_ASSERT:   return "网站登录身份验证";
    case FIDO_CONFIRM_RESET:        return "危险：重置并销毁密钥库";
    case FIDO_CONFIRM_SELECTION:    return "浏览器密钥选择确认";
    case FIDO_CONFIRM_U2F_REGISTER: return "U2F 安全密钥注册";
    case FIDO_CONFIRM_U2F_AUTH:     return "U2F 安全密钥登录";
    default:                        return "物理密钥操作确认";
    }
}

static void fk_sync_confirm_modal(fido_ui_ctx_t *c)
{
    bool active = c->confirm_active;
    if (active && !c->confirm_ui_shown) {
        xSemaphoreTake(c->confirm_mtx, portMAX_DELAY);
        lv_label_set_text(c->confirm_op_lbl, fk_confirm_op_title(c->confirm_op));
        lv_label_set_text(c->confirm_rp_lbl, c->confirm_rp);
        char uinfo[224];
        if (c->confirm_user[0] || c->confirm_disp[0]) {
            snprintf(uinfo, sizeof(uinfo), "账号：%s%s%s\n%s%s",
                     c->confirm_user[0] ? c->confirm_user : c->confirm_disp,
                     (c->confirm_user[0] && c->confirm_disp[0]) ? " / " : "",
                     (c->confirm_user[0] && c->confirm_disp[0]) ? c->confirm_disp : "",
                     c->confirm_rk ? "常驻 Passkey · " : "标准凭证 · ",
                     c->confirm_uv ? "已通过 PIN 验证" : "物理触碰确认");
        } else {
            snprintf(uinfo, sizeof(uinfo), "%s%s",
                     c->confirm_rk ? "常驻 Passkey · " : "安全凭证 · ",
                     c->confirm_uv ? "已通过 PIN 验证" : "请核对上方域名后按键");
        }
        lv_label_set_text(c->confirm_user_lbl, uinfo);
        xSemaphoreGive(c->confirm_mtx);

        lv_obj_set_hidden(c->confirm_overlay, false);
        lv_obj_move_foreground(c->confirm_overlay);
        c->confirm_ui_shown = true;
    } else if (!active && c->confirm_ui_shown) {
        lv_obj_set_hidden(c->confirm_overlay, true);
        c->confirm_ui_shown = false;
    }

    if (c->confirm_ui_shown) {
        uint64_t now = bsp_timer_get_us64();
        uint64_t el_ms = (now > c->confirm_start_us) ? ((now - c->confirm_start_us) / 1000ULL) : 0ULL;
        uint32_t rem_ms = (el_ms < FK_CONFIRM_TIMEOUT_MS) ? (FK_CONFIRM_TIMEOUT_MS - (uint32_t)el_ms) : 0U;
        char cdbuf[48];
        snprintf(cdbuf, sizeof(cdbuf), "等待实体按键确认：%lu 秒", (unsigned long)((rem_ms + 999U) / 1000U));
        lv_label_set_text(c->confirm_cd_lbl, cdbuf);
        int w = (int)(((uint64_t)c->confirm_cd_max_w * rem_ms) / FK_CONFIRM_TIMEOUT_MS);
        if (w < 0) w = 0;
        lv_obj_set_width(c->confirm_cd_fill, w);
    }
}

/* ---- View Rendering (All 5 Modules) ---- */

static void fk_render_view(fido_ui_ctx_t *c);

static void fk_update_totp_live(fido_ui_ctx_t *c)
{
    if (c->view != FK_VIEW_TOTP || !c->totp_code_lbl) return;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    uint8_t cnt = c->vault.plain.totp_count;
    fido_totp_entry_t entry;
    bool valid = (c->vault.unlocked && cnt > 0U && c->totp_idx >= 0 && c->totp_idx < (int)cnt);
    if (valid) entry = c->vault.plain.totp[c->totp_idx];
    xSemaphoreGive(c->vault_mtx);

    if (!valid) return;

    if (!soft_clock_is_set()) {
        lv_label_set_text(c->totp_code_lbl, "--- ---");
        lv_obj_set_style_text_color(c->totp_code_lbl, lv_color_hex(FK_AMBER), 0);
        lv_label_set_text(c->totp_rem_lbl, "设备未校时 (--:--) 请先连工具箱/Wi-Fi 校时");
        lv_obj_set_width(c->totp_bar_fill, 0);
        mbedtls_platform_zeroize(&entry, sizeof(entry));
        return;
    }

    uint64_t epoch = soft_clock_now_epoch();
    uint32_t code = 0, rem = 0;
    uint32_t period = entry.period ? entry.period : 30U;
    if (fido_totp_compute(entry.secret, entry.secret_len, epoch, period,
                          entry.digits, entry.algo, &code, &rem) == FIDO_OK) {
        char cbuf[24];
        if (entry.digits == 8U) {
            snprintf(cbuf, sizeof(cbuf), "%04lu %04lu",
                     (unsigned long)(code / 10000U), (unsigned long)(code % 10000U));
        } else {
            snprintf(cbuf, sizeof(cbuf), "%03lu %03lu",
                     (unsigned long)(code / 1000U), (unsigned long)(code % 1000U));
        }
        uint32_t col = (rem <= 5U) ? FK_RED : ((rem <= 10U) ? FK_AMBER : FK_GREEN);
        lv_label_set_text(c->totp_code_lbl, cbuf);
        lv_obj_set_style_text_color(c->totp_code_lbl, lv_color_hex(col), 0);

        char rbuf[48];
        snprintf(rbuf, sizeof(rbuf), "剩余 %lu / %lu 秒 (%s)",
                 (unsigned long)rem, (unsigned long)period,
                 entry.algo == FIDO_TOTP_ALGO_SHA256 ? "SHA256" : "SHA1");
        lv_label_set_text(c->totp_rem_lbl, rbuf);
        int bw = (int)(((uint64_t)c->totp_bar_max_w * rem) / period);
        if (bw < 0) bw = 0;
        lv_obj_set_width(c->totp_bar_fill, bw);
        lv_obj_set_style_bg_color(c->totp_bar_fill, lv_color_hex(col), 0);
    }
    mbedtls_platform_zeroize(&entry, sizeof(entry));
}

static void fk_render_pin_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    const char *title = "输入 PIN 解锁密钥库";
    char sub[96];
    sub[0] = '\0';
    switch (c->pin_mode) {
    case FK_PIN_UNLOCK:
        title = "输入 PIN 解锁密钥库";
        snprintf(sub, sizeof(sub), "剩余 %d/8 次 · 归零自动销毁", c->unlock_retries);
        break;
    case FK_PIN_CREATE_1:
        title = "设置新 PIN (第 1/2 次)";
        snprintf(sub, sizeof(sub), "请输入 %u~%u 位数字 PIN", FK_PIN_MIN_LEN, FK_PIN_MAX_LEN);
        break;
    case FK_PIN_CREATE_2:
        title = "确认新 PIN (第 2/2 次)";
        snprintf(sub, sizeof(sub), "请再次输入相同的 PIN 确认");
        break;
    case FK_PIN_RESTORE_1:
        title = "恢复库：设新 PIN (1/2)";
        snprintf(sub, sizeof(sub), "恢复码已验通，请设置 %u~%u 位新 PIN", FK_PIN_MIN_LEN, FK_PIN_MAX_LEN);
        break;
    case FK_PIN_RESTORE_2:
        title = "恢复库：确认新 PIN (2/2)";
        snprintf(sub, sizeof(sub), "请再次输入新 PIN 完成建库");
        break;
    case FK_PIN_CHANGE_OLD:
        title = "修改 PIN：验证当前 PIN";
        snprintf(sub, sizeof(sub), "请先输入当前使用的解锁 PIN");
        break;
    case FK_PIN_CHANGE_NEW_1:
        title = "修改 PIN：输入新 PIN (1/2)";
        snprintf(sub, sizeof(sub), "请输入 %u~%u 位新数字 PIN", FK_PIN_MIN_LEN, FK_PIN_MAX_LEN);
        break;
    case FK_PIN_CHANGE_NEW_2:
        title = "修改 PIN：确认新 PIN (2/2)";
        snprintf(sub, sizeof(sub), "请再次输入新 PIN 确认修改");
        break;
    }

    lv_obj_t *top = fk_card(c->body, inner_w, FK_BG_CARD, FK_BORDER, sc);
    fk_lbl(top, title, fk_ftitle(15), FK_ACCENT, inner_w - 24 * sc);
    uint32_t sub_col = (c->pin_mode == FK_PIN_UNLOCK && c->unlock_retries <= 3) ? FK_RED : FK_AMBER;
    c->pin_status_lbl = fk_lbl(top, c->pin_err[0] ? c->pin_err : sub,
                               fk_fbody(12), c->pin_err[0] ? FK_RED : sub_col,
                               inner_w - 24 * sc);

    /* Masked PIN display */
    char dots[48];
    size_t dp = 0;
    for (size_t i = 0; i < c->pin_len && dp + 2U < sizeof(dots); i++) {
        dots[dp++] = '*';
        dots[dp++] = ' ';
    }
    if (dp == 0U) snprintf(dots, sizeof(dots), "( %u ~ %u 位 )", FK_PIN_MIN_LEN, FK_PIN_MAX_LEN);
    else          dots[dp] = '\0';

    lv_obj_t *pbox = fk_card(c->body, inner_w, FK_BG_CARD_ALT, FK_ACCENT, sc);
    lv_obj_set_flex_align(pbox, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    fk_lbl(pbox, dots, fk_ftitle(20), FK_TEXT_PRI, 0);

    /* 4x3 Shuffled Keypad Grid (0..9 shuffled + DEL + OK) */
    lv_obj_t *grid = lv_obj_create(c->body);
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, inner_w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(grid, 7 * sc, 0);
    lv_obj_set_style_pad_column(grid, 7 * sc, 0);
    lv_obj_set_scrollable(grid, false);

    int cell_w = (inner_w - 14 * sc) / 3;
    int cell_h = 54 * sc;
    for (int i = 0; i < 12; i++) {
        bool sel = (i == c->pin_cursor);
        uint32_t bg = sel ? FK_BG_SEL : FK_BG_CARD;
        uint32_t bd = sel ? FK_ACCENT : FK_BORDER;
        uint32_t tc = FK_TEXT_PRI;
        char ktxt[16];
        if (i < 10) {
            snprintf(ktxt, sizeof(ktxt), "%u", (unsigned)c->pin_map[i]);
        } else if (i == 10) {
            snprintf(ktxt, sizeof(ktxt), "退格");
            if (!sel) bg = FK_AMBER_BG;
            tc = FK_AMBER;
        } else {
            snprintf(ktxt, sizeof(ktxt), "确认");
            if (!sel) bg = FK_GREEN_BG;
            tc = FK_GREEN;
        }
        lv_obj_t *btn = lv_obj_create(grid);
        lv_obj_remove_style_all(btn);
        lv_obj_set_size(btn, cell_w, cell_h);
        lv_obj_set_style_bg_color(btn, lv_color_hex(bg), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(bd), 0);
        lv_obj_set_style_border_width(btn, sel ? (2 * sc) : sc, 0);
        lv_obj_set_style_radius(btn, 8 * sc, 0);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(btn, false);
        fk_lbl(btn, ktxt, (i < 10) ? fk_ftitle(20) : fk_ftitle(14), tc, 0);
    }

    fk_lbl(c->body, "防窥乱序键盘：每次进入随机洗牌", fk_fbody(11), FK_TEXT_MUTED, inner_w);
    lv_label_set_text(c->ftr_lbl, "1/2 移光标 · 3 输入 · 4 退格/返回");
}

static void fk_render_view(fido_ui_ctx_t *c)
{
    const int sc = c->sc;
    const int pad_x = (sc > 1) ? 32 : 14;
    const int inner_w = (int)c->scr_w - pad_x * 2;

    c->totp_code_lbl = NULL;
    c->totp_rem_lbl = NULL;
    c->totp_bar_fill = NULL;
    c->standby_usb_lbl = NULL;
    c->standby_rp_lbl = NULL;
    c->pin_status_lbl = NULL;

    lv_obj_clean(c->body);
    fk_update_header(c);

    if (c->view == FK_VIEW_ONBOARD) {
        lv_obj_t *hero = fk_card(c->body, inner_w, FK_BG_CARD, FK_ACCENT, sc);
        fk_lbl(hero, "ArkEPass 硬件安全密钥", fk_ftitle(17), FK_ACCENT, inner_w - 24 * sc);
        fk_lbl(hero,
               "尚未初始化本地加密保险库。\n"
               "支持 FIDO2 / Passkey / U2F 与离线 TOTP，\n"
               "纯 CTAPHID 隔离运行，私钥永不出设备。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);

        static const char *const k_items[3] = {
            "1. 新建硬件密钥库 (推荐)",
            "2. 用离线纸质恢复码恢复",
            "3. 退出返回桌面",
        };
        for (int i = 0; i < 3; i++) {
            bool sel = (i == c->menu_idx);
            lv_obj_t *row = fk_card(c->body, inner_w,
                                    sel ? FK_BG_SEL : FK_BG_CARD,
                                    sel ? FK_ACCENT : FK_BORDER, sc);
            fk_lbl(row, k_items[i], fk_ftitle(14), sel ? FK_TEXT_PRI : FK_TEXT_SEC, inner_w - 24 * sc);
        }
        lv_label_set_text(c->ftr_lbl, "1/2 选择 · 3 确认 · 4 退出");

    } else if (c->view == FK_VIEW_ENTROPY) {
        lv_obj_t *card = fk_card(c->body, inner_w, FK_BG_CARD, FK_ACCENT, sc);
        fk_lbl(card, "步骤 1/3：物理按键熵采集", fk_ftitle(16), FK_ACCENT, inner_w - 24 * sc);
        fk_lbl(card,
               "请以自然、不规则的节奏随机按压\n"
               "KEY1 / KEY2 / KEY3 共 16 次，\n"
               "采集微秒级敲击抖动注入硬件熵池。",
               fk_fbody(13), FK_TEXT_SEC, inner_w - 24 * sc);

        char ptxt[48];
        snprintf(ptxt, sizeof(ptxt), "已采集：%d / %d 次", c->entropy_taps, FK_ENTROPY_TARGET_TAPS);
        fk_lbl(card, ptxt, fk_ftitle(18), FK_GREEN, inner_w - 24 * sc);

        int bar_w = inner_w - 24 * sc;
        lv_obj_t *track = lv_obj_create(card);
        lv_obj_remove_style_all(track);
        lv_obj_set_size(track, bar_w, 16 * sc);
        lv_obj_set_style_bg_color(track, lv_color_hex(FK_BG_MAIN), 0);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(track, 8 * sc, 0);

        lv_obj_t *fill = lv_obj_create(track);
        lv_obj_remove_style_all(fill);
        lv_obj_set_size(fill, (bar_w * c->entropy_taps) / FK_ENTROPY_TARGET_TAPS, 16 * sc);
        lv_obj_set_style_bg_color(fill, lv_color_hex(FK_GREEN), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(fill, 8 * sc, 0);

        lv_label_set_text(c->ftr_lbl, "任意按 KEY1/2/3 采集 · 4 取消");

    } else if (c->view == FK_VIEW_PIN) {
        fk_render_pin_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_RECOVERY_SHOW) {
        lv_obj_t *warn = fk_card(c->body, inner_w, FK_AMBER_BG, FK_AMBER, sc);
        fk_lbl(warn, "离线纸质恢复码 (含 CRC16 校验)", fk_ftitle(15), FK_AMBER, inner_w - 24 * sc);
        fk_lbl(warn, "请用纸笔抄写并妥善离线保管！遗忘 PIN 或更换设备时可凭此码恢复全部密钥。",
               fk_fbody(12), FK_TEXT_PRI, inner_w - 24 * sc);

        /* Format 55-char grouped recovery string into 4 large readable lines */
        char lines[4][32];
        memset(lines, 0, sizeof(lines));
        const char *src = c->rec_text;
        size_t slen = strlen(src);
        /* Groups are 4 chars + '-' = 5 chars each: 4 groups/line for first 3 lines, 2 groups on line 4 */
        size_t pos = 0;
        for (int li = 0; li < 4 && pos < slen; li++) {
            int target_groups = (li < 3) ? 4 : 3;
            int g = 0;
            size_t o = 0;
            while (pos < slen && o + 1U < sizeof(lines[li])) {
                char ch = src[pos++];
                if (ch == '-') {
                    g++;
                    if (g >= target_groups) break;
                }
                lines[li][o++] = ch;
            }
            lines[li][o] = '\0';
        }
        lv_obj_t *code_card = fk_card(c->body, inner_w, FK_BG_CARD, FK_ACCENT, sc);
        lv_obj_set_style_pad_row(code_card, 8 * sc, 0);
        for (int li = 0; li < 4; li++) {
            if (lines[li][0]) {
                fk_lbl(code_card, lines[li], fk_ftitle(16), FK_TEXT_PRI, inner_w - 24 * sc);
            }
        }
        lv_label_set_text(c->ftr_lbl, "抄写完成后按 KEY3 确认继续");

    } else if (c->view == FK_VIEW_RECOVERY_INPUT) {
        static const char k_b32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
        lv_obj_t *top = fk_card(c->body, inner_w, FK_BG_CARD, FK_ACCENT, sc);
        char tbuf[64];
        snprintf(tbuf, sizeof(tbuf), "输入纸质恢复码 (%u / %u)",
                 (unsigned)c->rec_in_len, (unsigned)FK_RECOVERY_LEN);
        fk_lbl(top, tbuf, fk_ftitle(15), FK_ACCENT, inner_w - 24 * sc);
        if (c->rec_err[0]) {
            fk_lbl(top, c->rec_err, fk_fbody(12), FK_RED, inner_w - 24 * sc);
        }

        /* Show last 24 typed characters grouped in 4s */
        char preview[40];
        size_t start = (c->rec_in_len > 20U) ? (c->rec_in_len - 20U) : 0U;
        size_t po = 0;
        for (size_t i = start; i < c->rec_in_len && po + 2U < sizeof(preview); i++) {
            if (i > start && (i % 4U) == 0U) preview[po++] = '-';
            preview[po++] = c->rec_in[i];
        }
        preview[po] = '\0';
        fk_lbl(top, po ? preview : "(按下方字母与数字 2-7 逐位输入)", fk_ftitle(15), FK_GREEN, inner_w - 24 * sc);

        /* Compact 6-column picker: 32 Base32 chars + DEL + OK = 34 items */
        lv_obj_t *grid = lv_obj_create(c->body);
        lv_obj_remove_style_all(grid);
        lv_obj_set_size(grid, inner_w, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(grid, 4 * sc, 0);
        lv_obj_set_style_pad_column(grid, 4 * sc, 0);
        lv_obj_set_scrollable(grid, false);

        int cw = (inner_w - 20 * sc) / 6;
        int ch = 40 * sc;
        for (int i = 0; i < 34; i++) {
            bool sel = (i == c->rec_char_idx);
            char sym[8];
            uint32_t bg = sel ? FK_BG_SEL : FK_BG_CARD;
            uint32_t bd = sel ? FK_ACCENT : FK_BORDER;
            uint32_t tc = FK_TEXT_PRI;
            if (i < 32) {
                sym[0] = k_b32[i]; sym[1] = '\0';
            } else if (i == 32) {
                snprintf(sym, sizeof(sym), "删");
                tc = FK_AMBER;
            } else {
                snprintf(sym, sizeof(sym), "OK");
                tc = FK_GREEN;
            }
            lv_obj_t *cell = lv_obj_create(grid);
            lv_obj_remove_style_all(cell);
            lv_obj_set_size(cell, cw, ch);
            lv_obj_set_style_bg_color(cell, lv_color_hex(bg), 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(cell, lv_color_hex(bd), 0);
            lv_obj_set_style_border_width(cell, sel ? (2 * sc) : sc, 0);
            lv_obj_set_style_radius(cell, 6 * sc, 0);
            lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_scrollable(cell, false);
            fk_lbl(cell, sym, fk_ftitle(14), tc, 0);
        }
        lv_label_set_text(c->ftr_lbl, "1/2 选字符 · 3 输入 · 4 退格/返回");

    } else if (c->view == FK_VIEW_DASHBOARD) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        uint8_t rk_n = c->vault.plain.rk_count;
        uint8_t totp_n = c->vault.plain.totp_count;
        uint32_t signs = c->vault.plain.global_sign_count;
        xSemaphoreGive(c->vault_mtx);

        lv_obj_t *sum = fk_card(c->body, inner_w, FK_BG_CARD_ALT, FK_ACCENT, sc);
        fk_lbl(sum, "硬件密钥已解锁 · CTAPHID 待命中", fk_ftitle(14), FK_GREEN, inner_w - 24 * sc);
        char sbuf[160];
        snprintf(sbuf, sizeof(sbuf),
                 "常驻 Passkey：%u/%u · 离线 TOTP：%u/%u\n"
                 "累计签名：%lu 次 · 上次认证：%s",
                 (unsigned)rk_n, (unsigned)FIDO_VAULT_MAX_RK,
                 (unsigned)totp_n, (unsigned)FIDO_VAULT_MAX_TOTP,
                 (unsigned long)signs,
                 c->last_rp_id[0] ? c->last_rp_id : "暂无");
        fk_lbl(sum, sbuf, fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);

        static const char *const k_dash[4] = {
            "1. FIDO2 / Passkey 待命",
            "2. 离线动态验证码 (TOTP 2FA)",
            "3. 常驻通行密钥管理",
            "4. 安全设置 (改PIN/恢复码/销毁)",
        };
        for (int i = 0; i < 4; i++) {
            bool sel = (i == c->menu_idx);
            lv_obj_t *row = fk_card(c->body, inner_w,
                                    sel ? FK_BG_SEL : FK_BG_CARD,
                                    sel ? FK_ACCENT : FK_BORDER, sc);
            fk_lbl(row, k_dash[i], fk_ftitle(14), sel ? FK_TEXT_PRI : FK_TEXT_SEC, inner_w - 24 * sc);
        }
        lv_label_set_text(c->ftr_lbl, "1/2 选择 · 3 进入 · 4 锁屏并退出");

    } else if (c->view == FK_VIEW_STANDBY) {
        lv_obj_t *card = fk_card(c->body, inner_w, FK_BG_CARD_ALT, FK_GREEN, sc);
        fk_lbl(card, "FIDO2 / Passkey / U2F 待命中", fk_ftitle(16), FK_GREEN, inner_w - 24 * sc);
        c->standby_usb_lbl = fk_lbl(card,
                                    usb_service_is_configured()
                                    ? "USB 状态：纯 CTAPHID 已连接主机"
                                    : "USB 状态：请将通行证插入电脑/手机 USB",
                                    fk_fbody(13), FK_TEXT_PRI, inner_w - 24 * sc);
        char lrp[96];
        snprintf(lrp, sizeof(lrp), "上次认证域名：%s", c->last_rp_id[0] ? c->last_rp_id : "等待网站发起认证...");
        c->standby_rp_lbl = fk_lbl(card, lrp, fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);

        lv_obj_t *note = fk_card(c->body, inner_w, FK_BG_CARD, FK_BORDER, sc);
        fk_lbl(note,
               "当浏览器 (Chrome / Edge / Windows Hello / GitHub / Google) 请求安全密钥时，\n"
               "本屏将立即弹出全屏确认窗，按 KEY3 实体键授权即可完成无密码登录。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);
        lv_label_set_text(c->ftr_lbl, "保持此页等待认证 · 4 返回主控制台");

    } else if (c->view == FK_VIEW_TOTP) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        uint8_t cnt = c->vault.plain.totp_count;
        fido_totp_entry_t cur_e;
        memset(&cur_e, 0, sizeof(cur_e));
        if (cnt > 0U) {
            if (c->totp_idx >= (int)cnt) c->totp_idx = (int)cnt - 1;
            if (c->totp_idx < 0) c->totp_idx = 0;
            cur_e = c->vault.plain.totp[c->totp_idx];
        }
        xSemaphoreGive(c->vault_mtx);

        if (cnt == 0U) {
            lv_obj_t *empty = fk_card(c->body, inner_w, FK_BG_CARD, FK_BORDER, sc);
            fk_lbl(empty, "暂无离线 TOTP 账户", fk_ftitle(16), FK_AMBER, inner_w - 24 * sc);
            fk_lbl(empty,
                   "可在 1:/fido/totp_import.txt 或 0:/fido/totp_import.txt\n"
                   "放入 otpauth://totp/... 或 Issuer|Account|BASE32 行，\n"
                   "按 KEY3 立即导入加密库并安全覆写销毁明文文件。",
                   fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);
            lv_label_set_text(c->ftr_lbl, "3 导入 totp_import.txt · 4 返回");
        } else {
            lv_obj_t *hero = fk_card(c->body, inner_w, FK_BG_CARD_ALT, FK_ACCENT, sc);
            char hdr_t[128];
            snprintf(hdr_t, sizeof(hdr_t), "[%d/%u] %s · %s",
                     c->totp_idx + 1, (unsigned)cnt, cur_e.issuer, cur_e.account);
            fk_lbl(hero, hdr_t, fk_ftitle(14), FK_ACCENT, inner_w - 24 * sc);
            c->totp_code_lbl = fk_lbl(hero, "000 000", fk_ftitle(28), FK_GREEN, inner_w - 24 * sc);
            c->totp_rem_lbl = fk_lbl(hero, "正在计算...", fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);

            c->totp_bar_max_w = inner_w - 24 * sc;
            lv_obj_t *tr = lv_obj_create(hero);
            lv_obj_remove_style_all(tr);
            lv_obj_set_size(tr, c->totp_bar_max_w, 10 * sc);
            lv_obj_set_style_bg_color(tr, lv_color_hex(FK_BG_MAIN), 0);
            lv_obj_set_style_bg_opa(tr, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(tr, 5 * sc, 0);

            c->totp_bar_fill = lv_obj_create(tr);
            lv_obj_remove_style_all(c->totp_bar_fill);
            lv_obj_set_size(c->totp_bar_fill, c->totp_bar_max_w, 10 * sc);
            lv_obj_set_style_bg_color(c->totp_bar_fill, lv_color_hex(FK_GREEN), 0);
            lv_obj_set_style_bg_opa(c->totp_bar_fill, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(c->totp_bar_fill, 5 * sc, 0);

            /* Action rows below */
            static const char *const k_acts[2] = {
                "从 totp_import.txt 导入并销毁明文",
                "删除当前选中的 TOTP 账户",
            };
            for (int i = 0; i < 2; i++) {
                bool sel = (c->menu_idx == i);
                lv_obj_t *row = fk_card(c->body, inner_w,
                                        sel ? FK_BG_SEL : FK_BG_CARD,
                                        sel ? (i == 1 ? FK_RED : FK_ACCENT) : FK_BORDER, sc);
                fk_lbl(row, k_acts[i], fk_fbody(13),
                       (i == 1 && sel) ? FK_RED : (sel ? FK_TEXT_PRI : FK_TEXT_SEC),
                       inner_w - 24 * sc);
            }
            fk_update_totp_live(c);
            lv_label_set_text(c->ftr_lbl, "1/2 切换条目 · 3 执行底部操作 · 4 返回");
        }
        mbedtls_platform_zeroize(&cur_e, sizeof(cur_e));

    } else if (c->view == FK_VIEW_PASSKEYS) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        uint8_t cnt = c->vault.plain.rk_count;
        fido_rk_entry_t list[FIDO_VAULT_MAX_RK];
        if (cnt > FIDO_VAULT_MAX_RK) cnt = FIDO_VAULT_MAX_RK;
        if (cnt > 0U) memcpy(list, c->vault.plain.rk, cnt * sizeof(fido_rk_entry_t));
        xSemaphoreGive(c->vault_mtx);

        if (cnt == 0U) {
            lv_obj_t *empty = fk_card(c->body, inner_w, FK_BG_CARD, FK_BORDER, sc);
            fk_lbl(empty, "暂无常驻 Passkey", fk_ftitle(16), FK_AMBER, inner_w - 24 * sc);
            fk_lbl(empty, "当网站请求注册 Discoverable Credential (rk=true) 时会自动保存在此（最多 16 条）；普通非发现式凭证支持无限个网站。",
                   fk_fbody(12), FK_TEXT_SEC, inner_w - 24 * sc);
            lv_label_set_text(c->ftr_lbl, "4 返回主控制台");
        } else {
            if (c->rk_idx >= (int)cnt) c->rk_idx = (int)cnt - 1;
            if (c->rk_idx < 0) c->rk_idx = 0;

            int win_start = (c->rk_idx >= 4) ? (c->rk_idx - 3) : 0;
            int win_end = win_start + 5;
            if (win_end > (int)cnt) win_end = (int)cnt;
            for (int i = win_start; i < win_end; i++) {
                bool sel = (i == c->rk_idx);
                lv_obj_t *row = fk_card(c->body, inner_w,
                                        sel ? FK_BG_SEL : FK_BG_CARD,
                                        sel ? FK_ACCENT : FK_BORDER, sc);
                fk_lbl(row, list[i].rp_id[0] ? list[i].rp_id : "(unknown rp)",
                       fk_ftitle(13), sel ? FK_TEXT_PRI : FK_TEXT_SEC, inner_w - 24 * sc);
                char sub[112];
                snprintf(sub, sizeof(sub), "账号：%s · 签名 %lu 次",
                         list[i].user_name[0] ? list[i].user_name : "(无用户名)",
                         (unsigned long)list[i].sign_count);
                fk_lbl(row, sub, fk_fbody(11), FK_TEXT_MUTED, inner_w - 24 * sc);
            }
            lv_label_set_text(c->ftr_lbl, "1/2 选择 · 3 删除此 Passkey · 4 返回");
        }
        mbedtls_platform_zeroize(list, sizeof(list));

    } else if (c->view == FK_VIEW_SETTINGS) {
        static const char *const k_set[3] = {
            "1. 修改解锁 PIN",
            "2. 查看离线纸质恢复码",
            "3. 彻底销毁并重置密钥库",
        };
        for (int i = 0; i < 3; i++) {
            bool sel = (i == c->menu_idx);
            uint32_t bg = sel ? (i == 2 ? FK_RED_BG : FK_BG_SEL) : FK_BG_CARD;
            uint32_t bd = sel ? (i == 2 ? FK_RED : FK_ACCENT) : FK_BORDER;
            uint32_t tc = (i == 2) ? FK_RED : (sel ? FK_TEXT_PRI : FK_TEXT_SEC);
            lv_obj_t *row = fk_card(c->body, inner_w, bg, bd, sc);
            fk_lbl(row, k_set[i], fk_ftitle(14), tc, inner_w - 24 * sc);
        }
        lv_label_set_text(c->ftr_lbl, "1/2 选择 · 3 确认 · 4 返回主控制台");

    } else if (c->view == FK_VIEW_CONFIRM_LOCAL) {
        const char *title = "二次安全确认";
        const char *desc = "确认执行此操作吗？";
        uint32_t accent = FK_AMBER;
        uint32_t bg = FK_AMBER_BG;
        if (c->local_act == FK_LOCAL_ACT_DEL_TOTP) {
            title = "确认删除 TOTP 账户";
            desc = "删除后该动态验证码无法恢复，确定继续？";
            accent = FK_RED; bg = FK_RED_BG;
        } else if (c->local_act == FK_LOCAL_ACT_DEL_RK) {
            title = "确认删除常驻 Passkey";
            desc = "删除后该网站将无法用此常驻通行密钥登录，确定继续？";
            accent = FK_RED; bg = FK_RED_BG;
        } else if (c->local_act == FK_LOCAL_ACT_VIEW_RECOVERY) {
            title = "确认查看纸质恢复码";
            desc = "请确保周围无人窥屏！屏幕上将明文显示主种子恢复码。";
        } else if (c->local_act == FK_LOCAL_ACT_WIPE_VAULT) {
            title = "高危：彻底销毁密钥库";
            desc = "将全零覆写并删除 vault.bin，清空全部 Passkey 与 TOTP！仅凭纸质恢复码可找回。";
            accent = FK_RED; bg = FK_RED_BG;
        }
        lv_obj_t *card = fk_card(c->body, inner_w, bg, accent, sc);
        fk_lbl(card, title, fk_ftitle(16), accent, inner_w - 24 * sc);
        fk_lbl(card, desc, fk_fbody(13), FK_TEXT_PRI, inner_w - 24 * sc);

        const char *btns[2] = { "取消 (安全返回)", "确认执行" };
        for (int i = 0; i < 2; i++) {
            bool sel = (i == c->local_confirm_focus);
            lv_obj_t *row = fk_card(c->body, inner_w,
                                    sel ? (i == 1 ? FK_RED_BG : FK_BG_SEL) : FK_BG_CARD,
                                    sel ? (i == 1 ? FK_RED : FK_ACCENT) : FK_BORDER, sc);
            fk_lbl(row, btns[i], fk_ftitle(14),
                   (i == 1 && sel) ? FK_RED : FK_TEXT_PRI, inner_w - 24 * sc);
        }
        lv_label_set_text(c->ftr_lbl, "1/2 切换 · 3 确认 · 4 取消");

    } else if (c->view == FK_VIEW_MESSAGE) {
        lv_obj_t *card = fk_card(c->body, inner_w, c->msg_bg, c->msg_accent, sc);
        fk_lbl(card, c->msg_title, fk_ftitle(16), c->msg_accent, inner_w - 24 * sc);
        fk_lbl(card, c->msg_body, fk_fbody(13), FK_TEXT_PRI, inner_w - 24 * sc);
        lv_label_set_text(c->ftr_lbl, "按 KEY3 或 KEY4 继续");
    }
}

/* ---- PIN Submission Handler ---- */

static void fk_submit_pin(fido_ui_ctx_t *c)
{
    if (c->pin_mode == FK_PIN_UNLOCK) {
        if (c->pin_len < 4U) {
            snprintf(c->pin_err, sizeof(c->pin_err), "PIN 长度至少 4 位");
            fk_render_view(c);
            return;
        }
        if (c->pin_status_lbl) {
            lv_label_set_text(c->pin_status_lbl, "正在验证 PIN (PBKDF2)...");
            lv_obj_set_style_text_color(c->pin_status_lbl, lv_color_hex(FK_ACCENT), 0);
            lv_timer_handler();
        }
        int rem = 0;
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_unlock(&c->vault, FIDO_VAULT_DEFAULT_PATH, c->uid16,
                                   c->pin_buf, c->pin_len, &rem);
        xSemaphoreGive(c->vault_mtx);
        fk_clear_pin_input(c);

        if (rc == FIDO_OK) {
            c->unlock_retries = rem;
            c->menu_idx = 0;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        } else if (rc == FIDO_ERR_WIPED) {
            c->menu_idx = 0;
            fk_show_msg(c, "密钥库已安全自毁",
                        "连续 8 次输入错误 PIN，设备已自动全零覆写并彻底删除 vault.bin。\n"
                        "您可以使用离线纸质恢复码重建密钥库。",
                        FK_RED, FK_RED_BG, FK_VIEW_ONBOARD);
            fk_render_view(c);
        } else {
            c->unlock_retries = rem;
            fk_shuffle_pin_pad(c);
            snprintf(c->pin_err, sizeof(c->pin_err), "PIN 错误！剩余 %d/8 次 · 归零自动销毁", rem);
            fk_render_view(c);
        }
        return;
    }

    if (c->pin_mode == FK_PIN_CREATE_1 || c->pin_mode == FK_PIN_RESTORE_1 || c->pin_mode == FK_PIN_CHANGE_NEW_1) {
        if (c->pin_len < FK_PIN_MIN_LEN || c->pin_len > FK_PIN_MAX_LEN) {
            snprintf(c->pin_err, sizeof(c->pin_err), "PIN 需为 %u~%u 位数字", FK_PIN_MIN_LEN, FK_PIN_MAX_LEN);
            fk_render_view(c);
            return;
        }
        memcpy(c->pin_first, c->pin_buf, c->pin_len + 1U);
        c->pin_first_len = c->pin_len;
        fk_pin_mode_t nxt = (c->pin_mode == FK_PIN_CREATE_1) ? FK_PIN_CREATE_2
                          : (c->pin_mode == FK_PIN_RESTORE_1) ? FK_PIN_RESTORE_2
                          : FK_PIN_CHANGE_NEW_2;
        fk_enter_pin_view(c, nxt);
        fk_render_view(c);
        return;
    }

    if (c->pin_mode == FK_PIN_CHANGE_OLD) {
        if (c->pin_len < 4U) {
            snprintf(c->pin_err, sizeof(c->pin_err), "请输入当前有效 PIN");
            fk_render_view(c);
            return;
        }
        memcpy(c->pin_old, c->pin_buf, c->pin_len + 1U);
        c->pin_old_len = c->pin_len;
        fk_enter_pin_view(c, FK_PIN_CHANGE_NEW_1);
        fk_render_view(c);
        return;
    }

    /* Confirmation step: CREATE_2 / RESTORE_2 / CHANGE_NEW_2 */
    if (c->pin_len != c->pin_first_len || memcmp(c->pin_buf, c->pin_first, c->pin_len) != 0) {
        fk_clear_pin_input(c);
        fk_shuffle_pin_pad(c);
        snprintf(c->pin_err, sizeof(c->pin_err), "两次输入的 PIN 不一致，请重新输入");
        fk_render_view(c);
        return;
    }

    if (c->pin_status_lbl) {
        lv_label_set_text(c->pin_status_lbl, "正在加密生成密钥库 (PBKDF2)...");
        lv_obj_set_style_text_color(c->pin_status_lbl, lv_color_hex(FK_ACCENT), 0);
        lv_timer_handler();
    }

    if (c->pin_mode == FK_PIN_CHANGE_NEW_2) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_change_pin_len(&c->vault,
                                           c->pin_old, c->pin_old_len,
                                           c->pin_buf, c->pin_len);
        xSemaphoreGive(c->vault_mtx);
        fk_clear_all_pin_drafts(c);
        if (rc == FIDO_OK) {
            fk_show_msg(c, "PIN 修改成功", "已使用新盐值与 PBKDF2-60000 重新加密保存保险库。",
                        FK_GREEN, FK_GREEN_BG, FK_VIEW_SETTINGS);
        } else {
            fk_show_msg(c, "PIN 修改失败",
                        (rc == FIDO_ERR_BAD_PIN) ? "原 PIN 验证失败，请重试。" : "写入加密保险库失败。",
                        FK_RED, FK_RED_BG, FK_VIEW_SETTINGS);
        }
        fk_render_view(c);
        return;
    }

    /* CREATE_2 or RESTORE_2 */
    const uint8_t *seed_ptr = (c->pin_mode == FK_PIN_RESTORE_2 && c->rec_has_seed) ? c->rec_seed : NULL;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int rc = fido_vault_create(&c->vault, FIDO_VAULT_DEFAULT_PATH, c->uid16,
                               c->pin_buf, c->pin_len, FIDO_VAULT_DEFAULT_ITERS, seed_ptr);
    if (rc == FIDO_OK) {
        (void)fido_vault_export_recovery(c->vault.plain.master_seed, c->rec_text, sizeof(c->rec_text));
    }
    xSemaphoreGive(c->vault_mtx);
    fk_clear_all_pin_drafts(c);
    mbedtls_platform_zeroize(c->rec_seed, sizeof(c->rec_seed));
    c->rec_has_seed = false;

    if (rc != FIDO_OK) {
        fk_show_msg(c, "创建密钥库失败", "无法写入 1:/fido/vault.bin，请检查板载存储空间。",
                    FK_RED, FK_RED_BG, FK_VIEW_ONBOARD);
    } else if (seed_ptr != NULL) {
        mbedtls_platform_zeroize(c->rec_text, sizeof(c->rec_text));
        c->menu_idx = 0;
        fk_show_msg(c, "恢复成功", "已从纸质恢复码还原全部确定性 FIDO2 密钥并设定新 PIN！",
                    FK_GREEN, FK_GREEN_BG, FK_VIEW_DASHBOARD);
    } else {
        c->rec_ret_view = FK_VIEW_DASHBOARD;
        c->view = FK_VIEW_RECOVERY_SHOW;
    }
    fk_render_view(c);
}

/* ---- Local Confirmed Action Executor ---- */

static void fk_exec_local_action(fido_ui_ctx_t *c)
{
    if (c->local_act == FK_LOCAL_ACT_DEL_TOTP) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_del_totp(&c->vault, (size_t)c->local_target_idx);
        xSemaphoreGive(c->vault_mtx);
        if (rc == FIDO_OK) {
            if (c->totp_idx > 0) c->totp_idx--;
            fk_show_msg(c, "已删除 TOTP", "该动态验证码已从加密保险库中安全清除。",
                        FK_GREEN, FK_GREEN_BG, FK_VIEW_TOTP);
        } else {
            fk_show_msg(c, "删除失败", "无法更新保险库文件。", FK_RED, FK_RED_BG, FK_VIEW_TOTP);
        }
    } else if (c->local_act == FK_LOCAL_ACT_DEL_RK) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_del_rk(&c->vault, (size_t)c->local_target_idx);
        xSemaphoreGive(c->vault_mtx);
        if (rc == FIDO_OK) {
            if (c->rk_idx > 0) c->rk_idx--;
            fk_show_msg(c, "已删除 Passkey", "常驻通行密钥已安全清除。",
                        FK_GREEN, FK_GREEN_BG, FK_VIEW_PASSKEYS);
        } else {
            fk_show_msg(c, "删除失败", "无法更新保险库文件。", FK_RED, FK_RED_BG, FK_VIEW_PASSKEYS);
        }
    } else if (c->local_act == FK_LOCAL_ACT_VIEW_RECOVERY) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_export_recovery(c->vault.plain.master_seed, c->rec_text, sizeof(c->rec_text));
        xSemaphoreGive(c->vault_mtx);
        if (rc == FIDO_OK) {
            c->rec_ret_view = FK_VIEW_SETTINGS;
            c->view = FK_VIEW_RECOVERY_SHOW;
        } else {
            fk_show_msg(c, "导出失败", "当前保险库未解锁。", FK_RED, FK_RED_BG, FK_VIEW_SETTINGS);
        }
    } else if (c->local_act == FK_LOCAL_ACT_WIPE_VAULT) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        (void)fido_vault_wipe(&c->vault, FIDO_VAULT_DEFAULT_PATH);
        xSemaphoreGive(c->vault_mtx);
        c->last_rp_id[0] = '\0';
        c->menu_idx = 0;
        fk_show_msg(c, "密钥库已彻底销毁", "vault.bin 已全零覆写删除，RAM 敏感数据已清零。",
                    FK_AMBER, FK_AMBER_BG, FK_VIEW_ONBOARD);
    }
    c->local_act = FK_LOCAL_ACT_NONE;
    fk_render_view(c);
}

/* ---- Physical 4-Key Input Dispatcher ---- */

static void fk_handle_key(fido_ui_ctx_t *c, hal_key_t k)
{
    c->last_activity_us = bsp_timer_get_us64();

    /* Top-most physical confirmation modal intercepts all keys */
    if (c->confirm_active) {
        if (k == HAL_KEY_3) {
            c->confirm_result = 0; /* ACCEPT */
        } else if (k == HAL_KEY_4) {
            c->confirm_result = 1; /* DENY */
        }
        return;
    }

    switch (c->view) {
    case FK_VIEW_ONBOARD:
        if (k == HAL_KEY_1) { c->menu_idx = (c->menu_idx + 2) % 3; fk_render_view(c); }
        else if (k == HAL_KEY_2) { c->menu_idx = (c->menu_idx + 1) % 3; fk_render_view(c); }
        else if (k == HAL_KEY_3) {
            if (c->menu_idx == 0) {
                c->entropy_taps = 0;
                c->entropy_last_us = bsp_timer_get_us64();
                c->view = FK_VIEW_ENTROPY;
                fk_render_view(c);
            } else if (c->menu_idx == 1) {
                mbedtls_platform_zeroize(c->rec_in, sizeof(c->rec_in));
                c->rec_in_len = 0;
                c->rec_char_idx = 0;
                c->rec_err[0] = '\0';
                c->view = FK_VIEW_RECOVERY_INPUT;
                fk_render_view(c);
            } else {
                c->running = false;
            }
        } else if (k == HAL_KEY_4) {
            c->running = false;
        }
        break;

    case FK_VIEW_ENTROPY:
        if (k == HAL_KEY_4) {
            c->menu_idx = 0;
            c->view = FK_VIEW_ONBOARD;
            fk_render_view(c);
        } else {
            uint64_t now = bsp_timer_get_us64();
            uint64_t dt = now - c->entropy_last_us;
            c->entropy_last_us = now;
            uint8_t sample[12];
            memcpy(sample, &dt, 8);
            uint32_t kv = (uint32_t)k;
            memcpy(sample + 8, &kv, 4);
            fido_entropy_mix(sample, sizeof(sample));
            c->entropy_taps++;
            if (c->entropy_taps >= FK_ENTROPY_TARGET_TAPS) {
                fk_clear_all_pin_drafts(c);
                fk_enter_pin_view(c, FK_PIN_CREATE_1);
            }
            fk_render_view(c);
        }
        break;

    case FK_VIEW_PIN:
        if (k == HAL_KEY_1) {
            c->pin_cursor = (c->pin_cursor + 11) % 12;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->pin_cursor = (c->pin_cursor + 1) % 12;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->pin_cursor < 10) {
                if (c->pin_len < FK_PIN_MAX_LEN) {
                    c->pin_buf[c->pin_len++] = (char)('0' + c->pin_map[c->pin_cursor]);
                    c->pin_buf[c->pin_len] = '\0';
                    c->pin_err[0] = '\0';
                }
                fk_render_view(c);
            } else if (c->pin_cursor == 10) {
                if (c->pin_len > 0U) {
                    c->pin_buf[--c->pin_len] = '\0';
                }
                fk_render_view(c);
            } else {
                fk_submit_pin(c);
            }
        } else if (k == HAL_KEY_4) {
            if (c->pin_len > 0U) {
                c->pin_buf[--c->pin_len] = '\0';
                fk_render_view(c);
            } else {
                fk_clear_all_pin_drafts(c);
                if (c->pin_mode == FK_PIN_UNLOCK) {
                    c->running = false;
                } else if (c->pin_mode == FK_PIN_CHANGE_OLD ||
                           c->pin_mode == FK_PIN_CHANGE_NEW_1 ||
                           c->pin_mode == FK_PIN_CHANGE_NEW_2) {
                    c->view = FK_VIEW_SETTINGS;
                    fk_render_view(c);
                } else {
                    c->menu_idx = 0;
                    c->view = FK_VIEW_ONBOARD;
                    fk_render_view(c);
                }
            }
        }
        break;

    case FK_VIEW_RECOVERY_SHOW:
        if (k == HAL_KEY_3) {
            mbedtls_platform_zeroize(c->rec_text, sizeof(c->rec_text));
            c->menu_idx = 0;
            c->view = c->rec_ret_view;
            fk_render_view(c);
        }
        break;

    case FK_VIEW_RECOVERY_INPUT: {
        static const char k_b32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
        if (k == HAL_KEY_1) {
            c->rec_char_idx = (c->rec_char_idx + 33) % 34;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->rec_char_idx = (c->rec_char_idx + 1) % 34;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->rec_char_idx < 32) {
                if (c->rec_in_len < FK_RECOVERY_LEN) {
                    c->rec_in[c->rec_in_len++] = k_b32[c->rec_char_idx];
                    c->rec_in[c->rec_in_len] = '\0';
                    c->rec_err[0] = '\0';
                }
                if (c->rec_in_len == FK_RECOVERY_LEN) {
                    int rc = fido_vault_parse_recovery(c->rec_in, c->rec_seed);
                    if (rc == FIDO_OK) {
                        mbedtls_platform_zeroize(c->rec_in, sizeof(c->rec_in));
                        c->rec_in_len = 0;
                        c->rec_has_seed = true;
                        fk_clear_all_pin_drafts(c);
                        fk_enter_pin_view(c, FK_PIN_RESTORE_1);
                    } else {
                        snprintf(c->rec_err, sizeof(c->rec_err), "CRC16 校验失败，请检查字符并按退格修正");
                    }
                }
                fk_render_view(c);
            } else if (c->rec_char_idx == 32) {
                if (c->rec_in_len > 0U) c->rec_in[--c->rec_in_len] = '\0';
                fk_render_view(c);
            } else {
                int rc = fido_vault_parse_recovery(c->rec_in, c->rec_seed);
                if (rc == FIDO_OK) {
                    mbedtls_platform_zeroize(c->rec_in, sizeof(c->rec_in));
                    c->rec_in_len = 0;
                    c->rec_has_seed = true;
                    fk_clear_all_pin_drafts(c);
                    fk_enter_pin_view(c, FK_PIN_RESTORE_1);
                } else {
                    snprintf(c->rec_err, sizeof(c->rec_err), "恢复码需满 55 位且 CRC16 校验通过");
                }
                fk_render_view(c);
            }
        } else if (k == HAL_KEY_4) {
            if (c->rec_in_len > 0U) {
                c->rec_in[--c->rec_in_len] = '\0';
                fk_render_view(c);
            } else {
                mbedtls_platform_zeroize(c->rec_in, sizeof(c->rec_in));
                c->menu_idx = 0;
                c->view = FK_VIEW_ONBOARD;
                fk_render_view(c);
            }
        }
        break;
    }

    case FK_VIEW_DASHBOARD:
        if (k == HAL_KEY_1) { c->menu_idx = (c->menu_idx + 3) % 4; fk_render_view(c); }
        else if (k == HAL_KEY_2) { c->menu_idx = (c->menu_idx + 1) % 4; fk_render_view(c); }
        else if (k == HAL_KEY_3) {
            if (c->menu_idx == 0) {
                c->view = FK_VIEW_STANDBY;
            } else if (c->menu_idx == 1) {
                c->totp_idx = 0;
                c->menu_idx = 0;
                c->view = FK_VIEW_TOTP;
            } else if (c->menu_idx == 2) {
                c->rk_idx = 0;
                c->view = FK_VIEW_PASSKEYS;
            } else {
                c->menu_idx = 0;
                c->view = FK_VIEW_SETTINGS;
            }
            fk_render_view(c);
        } else if (k == HAL_KEY_4) {
            c->running = false; /* Lock & zeroize on exit */
        }
        break;

    case FK_VIEW_STANDBY:
        if (k == HAL_KEY_4) {
            c->menu_idx = 0;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        }
        break;

    case FK_VIEW_TOTP: {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int cnt = (int)c->vault.plain.totp_count;
        xSemaphoreGive(c->vault_mtx);

        if (k == HAL_KEY_4) {
            c->menu_idx = 1;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        } else if (cnt == 0) {
            if (k == HAL_KEY_3) {
                int added = 0;
                bool found = false;
                (void)fk_import_totp_files(c, &added, &found);
                if (!found) {
                    fk_show_msg(c, "未找到导入文件",
                                "未检测到 1:/fido/totp_import.txt 或 0:/fido/totp_import.txt。",
                                FK_AMBER, FK_AMBER_BG, FK_VIEW_TOTP);
                } else {
                    char mbuf[128];
                    snprintf(mbuf, sizeof(mbuf), "成功导入 %d 条 TOTP 至加密库，原明文文件已全零覆写销毁。", added);
                    fk_show_msg(c, "导入完成", mbuf, FK_GREEN, FK_GREEN_BG, FK_VIEW_TOTP);
                }
                fk_render_view(c);
            }
        } else {
            /* KEY1 switches TOTP account; KEY2 cycles bottom action (Import / Delete) or next TOTP */
            if (k == HAL_KEY_1) {
                c->totp_idx = (c->totp_idx + 1) % cnt;
                fk_render_view(c);
            } else if (k == HAL_KEY_2) {
                c->menu_idx = (c->menu_idx + 1) % 2;
                fk_render_view(c);
            } else if (k == HAL_KEY_3) {
                if (c->menu_idx == 0) {
                    int added = 0;
                    bool found = false;
                    (void)fk_import_totp_files(c, &added, &found);
                    if (!found) {
                        fk_show_msg(c, "未找到导入文件",
                                    "请先将 totp_import.txt 放入 1:/fido/ 或 0:/fido/ 目录。",
                                    FK_AMBER, FK_AMBER_BG, FK_VIEW_TOTP);
                    } else {
                        char mbuf[128];
                        snprintf(mbuf, sizeof(mbuf), "成功导入 %d 条 TOTP，原明文文件已全零覆写销毁。", added);
                        fk_show_msg(c, "导入完成", mbuf, FK_GREEN, FK_GREEN_BG, FK_VIEW_TOTP);
                    }
                    fk_render_view(c);
                } else {
                    c->local_act = FK_LOCAL_ACT_DEL_TOTP;
                    c->local_target_idx = c->totp_idx;
                    c->local_confirm_focus = 0;
                    c->local_ret_view = FK_VIEW_TOTP;
                    c->view = FK_VIEW_CONFIRM_LOCAL;
                    fk_render_view(c);
                }
            }
        }
        break;
    }

    case FK_VIEW_PASSKEYS: {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int cnt = (int)c->vault.plain.rk_count;
        xSemaphoreGive(c->vault_mtx);

        if (k == HAL_KEY_4) {
            c->menu_idx = 2;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        } else if (cnt > 0) {
            if (k == HAL_KEY_1) { c->rk_idx = (c->rk_idx + cnt - 1) % cnt; fk_render_view(c); }
            else if (k == HAL_KEY_2) { c->rk_idx = (c->rk_idx + 1) % cnt; fk_render_view(c); }
            else if (k == HAL_KEY_3) {
                c->local_act = FK_LOCAL_ACT_DEL_RK;
                c->local_target_idx = c->rk_idx;
                c->local_confirm_focus = 0;
                c->local_ret_view = FK_VIEW_PASSKEYS;
                c->view = FK_VIEW_CONFIRM_LOCAL;
                fk_render_view(c);
            }
        }
        break;
    }

    case FK_VIEW_SETTINGS:
        if (k == HAL_KEY_1) { c->menu_idx = (c->menu_idx + 2) % 3; fk_render_view(c); }
        else if (k == HAL_KEY_2) { c->menu_idx = (c->menu_idx + 1) % 3; fk_render_view(c); }
        else if (k == HAL_KEY_3) {
            if (c->menu_idx == 0) {
                fk_clear_all_pin_drafts(c);
                fk_enter_pin_view(c, FK_PIN_CHANGE_OLD);
                fk_render_view(c);
            } else if (c->menu_idx == 1) {
                c->local_act = FK_LOCAL_ACT_VIEW_RECOVERY;
                c->local_confirm_focus = 0;
                c->local_ret_view = FK_VIEW_SETTINGS;
                c->view = FK_VIEW_CONFIRM_LOCAL;
                fk_render_view(c);
            } else {
                c->local_act = FK_LOCAL_ACT_WIPE_VAULT;
                c->local_confirm_focus = 0;
                c->local_ret_view = FK_VIEW_SETTINGS;
                c->view = FK_VIEW_CONFIRM_LOCAL;
                fk_render_view(c);
            }
        } else if (k == HAL_KEY_4) {
            c->menu_idx = 3;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        }
        break;

    case FK_VIEW_CONFIRM_LOCAL:
        if (k == HAL_KEY_1 || k == HAL_KEY_2) {
            c->local_confirm_focus ^= 1;
            fk_render_view(c);
        } else if (k == HAL_KEY_4) {
            c->local_act = FK_LOCAL_ACT_NONE;
            c->view = c->local_ret_view;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->local_confirm_focus == 0) {
                c->local_act = FK_LOCAL_ACT_NONE;
                c->view = c->local_ret_view;
                fk_render_view(c);
            } else {
                fk_exec_local_action(c);
            }
        }
        break;

    case FK_VIEW_MESSAGE:
    default:
        if (k == HAL_KEY_3 || k == HAL_KEY_4) {
            c->view = c->msg_ret_view;
            fk_render_view(c);
        }
        break;
    }
}

/* ---- Entry Point ---- */

int app_fido_key_main(void)
{
    fido_ui_ctx_t *c = (fido_ui_ctx_t *)calloc(1, sizeof(*c));
    if (!c) return -1;

    /* 1. Enter Air-Gap hardware security lock & pure CTAPHID USB mode immediately */
    fido_security_lock_set(true);
    c->saved_usb = usb_service_get_mode();
    (void)usb_service_enter_temp_fido(&c->saved_usb);

    c->running = true;
    c->confirm_result = -1;
    c->vault_mtx = xSemaphoreCreateMutex();
    c->confirm_mtx = xSemaphoreCreateMutex();
    if (!c->vault_mtx || !c->confirm_mtx) {
        if (c->vault_mtx) vSemaphoreDelete(c->vault_mtx);
        if (c->confirm_mtx) vSemaphoreDelete(c->confirm_mtx);
        usb_service_restore_temp_mode(c->saved_usb);
        fido_security_lock_set(false);
        free(c);
        return -1;
    }

    fk_read_device_uid16(c->uid16);

    fido_ctap_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.tx_packet = fk_ctap_tx_cb;
    cbs.request_user_confirm = fk_ctap_confirm_cb;
    cbs.on_wink = fk_ctap_wink_cb;
    cbs.now_ms = fk_ctap_now_ms_cb;
    cbs.user = c;
    fido_ctap_init(&c->ctap, &c->vault, FIDO_VAULT_DEFAULT_PATH, c->uid16,
                   FIDO_VAULT_DEFAULT_ITERS, &cbs);

    (void)xTaskCreate(fido_ctap_task_entry, "fido_ctap", 3072, c, 4, &c->ctap_task);

    hal_input_t input;
    (void)hal_input_init(&input);

    bsp_disp_layer_enable(2, true);
    bsp_disp_commit();

    c->scr_w = DISP_SAFE_WIDTH;
    c->scr_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&c->scr_w, &c->scr_h);
    c->sc = (c->scr_w >= 640U) ? 2 : 1;
    s_fk_scale = c->sc;

    const int sc = c->sc;
    const int W = (int)c->scr_w;
    const int H = (int)c->scr_h;
    const int pad_x = (sc > 1) ? 32 : 14;
    const int hdr_h = 54 * sc;
    const int ftr_h = 46 * sc;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(FK_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    c->root = lv_obj_create(scr);
    lv_obj_remove_style_all(c->root);
    lv_obj_set_size(c->root, W, H);
    lv_obj_set_style_bg_color(c->root, lv_color_hex(FK_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(c->root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(c->root, false);

    /* Top Header */
    c->hdr = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->hdr);
    lv_obj_set_pos(c->hdr, 0, 0);
    lv_obj_set_size(c->hdr, W, hdr_h);
    lv_obj_set_style_bg_color(c->hdr, lv_color_hex(FK_BG_HDR), 0);
    lv_obj_set_style_bg_opa(c->hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c->hdr, lv_color_hex(FK_BORDER), 0);
    lv_obj_set_style_border_width(c->hdr, sc, 0);
    lv_obj_set_style_border_side(c->hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_scrollable(c->hdr, false);

    c->hdr_left = fk_lbl(c->hdr, "🔒 FIDO2 隔离态", fk_ftitle(13), FK_ACCENT, 0);
    lv_obj_align(c->hdr_left, LV_ALIGN_LEFT_MID, pad_x, 0);

    c->hdr_right = fk_lbl(c->hdr, "", fk_fbody(11), FK_TEXT_SEC, 0);
    lv_obj_align(c->hdr_right, LV_ALIGN_RIGHT_MID, -pad_x, 0);

    /* Body Container */
    c->body = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->body);
    lv_obj_set_pos(c->body, 0, hdr_h + 2 * sc);
    lv_obj_set_size(c->body, W, H - hdr_h - ftr_h - 4 * sc);
    lv_obj_set_style_pad_hor(c->body, pad_x, 0);
    lv_obj_set_style_pad_ver(c->body, 10 * sc, 0);
    lv_obj_set_style_pad_row(c->body, 8 * sc, 0);
    lv_obj_set_flex_flow(c->body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(c->body, false);

    /* Footer */
    lv_obj_t *ftr = lv_obj_create(c->root);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_size(ftr, W, ftr_h);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(FK_BG_HDR), 0);
    lv_obj_set_style_bg_opa(ftr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ftr, lv_color_hex(FK_BORDER), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(ftr, false);
    c->ftr_lbl = fk_lbl(ftr, "", fk_fbody(12), FK_TEXT_SEC, 0);

    /* Top-most Full-Screen Physical Key Confirmation Modal */
    c->confirm_overlay = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->confirm_overlay);
    lv_obj_set_pos(c->confirm_overlay, 0, 0);
    lv_obj_set_size(c->confirm_overlay, W, H);
    lv_obj_set_style_bg_color(c->confirm_overlay, lv_color_hex(0x050911U), 0);
    lv_obj_set_style_bg_opa(c->confirm_overlay, 240, 0);
    lv_obj_set_style_pad_hor(c->confirm_overlay, pad_x, 0);
    lv_obj_set_style_pad_ver(c->confirm_overlay, 48 * sc, 0);
    lv_obj_set_style_pad_row(c->confirm_overlay, 12 * sc, 0);
    lv_obj_set_flex_flow(c->confirm_overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->confirm_overlay, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(c->confirm_overlay, false);
    lv_obj_set_hidden(c->confirm_overlay, true);

    int cw = W - pad_x * 2;
    lv_obj_t *mcard = fk_card(c->confirm_overlay, cw, FK_BG_CARD_ALT, FK_AMBER, sc);
    lv_obj_set_style_border_width(mcard, 2 * sc, 0);
    lv_obj_set_style_pad_ver(mcard, 16 * sc, 0);
    lv_obj_set_style_pad_row(mcard, 10 * sc, 0);

    c->confirm_op_lbl = fk_lbl(mcard, "物理密钥操作确认", fk_ftitle(16), FK_AMBER, cw - 24 * sc);
    c->confirm_rp_lbl = fk_lbl(mcard, "example.com", fk_ftitle(20), FK_TEXT_PRI, cw - 24 * sc);
    c->confirm_user_lbl = fk_lbl(mcard, "", fk_fbody(13), FK_TEXT_SEC, cw - 24 * sc);
    c->confirm_cd_lbl = fk_lbl(mcard, "等待实体按键确认：25 秒", fk_fbody(12), FK_ACCENT, cw - 24 * sc);

    c->confirm_cd_max_w = cw - 24 * sc;
    lv_obj_t *cd_tr = lv_obj_create(mcard);
    lv_obj_remove_style_all(cd_tr);
    lv_obj_set_size(cd_tr, c->confirm_cd_max_w, 10 * sc);
    lv_obj_set_style_bg_color(cd_tr, lv_color_hex(FK_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(cd_tr, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cd_tr, 5 * sc, 0);

    c->confirm_cd_fill = lv_obj_create(cd_tr);
    lv_obj_remove_style_all(c->confirm_cd_fill);
    lv_obj_set_size(c->confirm_cd_fill, c->confirm_cd_max_w, 10 * sc);
    lv_obj_set_style_bg_color(c->confirm_cd_fill, lv_color_hex(FK_AMBER), 0);
    lv_obj_set_style_bg_opa(c->confirm_cd_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->confirm_cd_fill, 5 * sc, 0);

    lv_obj_t *ok_box = fk_card(c->confirm_overlay, cw, FK_GREEN_BG, FK_GREEN, sc);
    fk_lbl(ok_box, "按 KEY3 实体键：确认同意授权", fk_ftitle(15), FK_GREEN, cw - 24 * sc);
    lv_obj_t *no_box = fk_card(c->confirm_overlay, cw, FK_RED_BG, FK_RED, sc);
    fk_lbl(no_box, "按 KEY4 实体键：拒绝取消", fk_ftitle(14), FK_RED, cw - 24 * sc);

    /* Choose initial screen: Unlock if vault exists, else First-Boot Wizard */
    c->last_activity_us = bsp_timer_get_us64();
    if (fido_vault_exists(FIDO_VAULT_DEFAULT_PATH)) {
        fk_enter_pin_view(c, FK_PIN_UNLOCK);
    } else {
        c->menu_idx = 0;
        c->view = FK_VIEW_ONBOARD;
    }
    fk_render_view(c);
    lv_timer_handler();

    /* Main LVGL & input loop */
    while (c->running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&input, &ev)) {
            if (ev.pressed && !ev.repeat) {
                fk_handle_key(c, ev.key);
                if (!c->running) break;
            }
        }
        if (!c->running) break;

        fk_sync_confirm_modal(c);

        uint64_t now = bsp_timer_get_us64();
        if (now - c->last_tick_us >= 250000ULL) {
            c->last_tick_us = now;
            fk_update_header(c);

            /* 3-minute idle auto-lock when unlocked and not in confirmation modal */
            if (c->vault.unlocked && !c->confirm_active &&
                (now - c->last_activity_us) >= FK_IDLE_LOCK_US) {
                xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                fido_vault_lock(&c->vault);
                xSemaphoreGive(c->vault_mtx);
                mbedtls_platform_zeroize(c->rec_text, sizeof(c->rec_text));
                fk_clear_all_pin_drafts(c);
                fk_enter_pin_view(c, FK_PIN_UNLOCK);
                snprintf(c->pin_err, sizeof(c->pin_err), "3 分钟无操作，已自动锁定并清零内存");
                fk_render_view(c);
            }

            if (c->view == FK_VIEW_TOTP) {
                fk_update_totp_live(c);
            } else if (c->view == FK_VIEW_STANDBY && c->standby_usb_lbl) {
                lv_label_set_text(c->standby_usb_lbl,
                                  usb_service_is_configured()
                                  ? "USB 状态：纯 CTAPHID 已连接主机"
                                  : "USB 状态：请将通行证插入电脑/手机 USB");
                if (c->standby_rp_lbl && c->last_rp_id[0]) {
                    char lrp[96];
                    snprintf(lrp, sizeof(lrp), "上次认证域名：%s", c->last_rp_id);
                    lv_label_set_text(c->standby_rp_lbl, lrp);
                }
            }
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    /* Unified secure teardown: stop worker -> zeroize vault & RAM -> restore USB -> unlock Air-Gap */
    c->stop_req = true;
    if (c->confirm_active) {
        c->confirm_result = 1; /* DENY */
    }
    for (int i = 0; i < 100 && c->ctap_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    usb_svc_mode_t restore_mode = c->saved_usb;

    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    fido_ctap_deinit(&c->ctap);
    fido_vault_lock(&c->vault);
    xSemaphoreGive(c->vault_mtx);

    hal_input_destroy(&input);
    vSemaphoreDelete(c->vault_mtx);
    vSemaphoreDelete(c->confirm_mtx);

    mbedtls_platform_zeroize(c, sizeof(*c));
    free(c);

    usb_service_restore_temp_mode(restore_mode);
    fido_security_lock_set(false);
    return 0;
}
