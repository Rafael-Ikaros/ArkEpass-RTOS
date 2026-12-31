/*
 * ArkEPass Hardware Security Key — YubiKey 5 Class UI (LVGL 9.6)
 *
 * Full-height 360x640 (auto-scaled sc=2 on >=640px screens) hardware-wallet layout:
 *  - Top status bar (40px): Air-Gap FIDO2+HID indicator, USB status dot, clock, auto-lock countdown.
 *  - Bottom 4-key physical capsule nav bar (46px, always pinned): dynamic [1][2][3][4] labels.
 *  - Main content area (546px, zero wasted vertical space):
 *      1. Unlocked Dashboard: 136px Hero Shield Card (live WINK glow + CTAP2.1 badges + 3 metric tiles)
 *         + 5 full-width 74px action cards.
 *      2. Full-screen 3x4 Shuffled Anti-Shoulder-Surfing PIN Pad (94px header + 70px dot slot + 4x82px grid).
 *      3. First-boot Setup Wizard (110px cards) + 16-tap Microsecond Entropy Collector + 4-card Paper Recovery.
 *      4. Dual-Mode TOTP/HOTP Authenticator (186px hero 38px code + 30s bar + 1-click USB HID Keyboard typing
 *         + otpauth://totp & otpauth://hotp & pipe import with zero-shred).
 *      5. 8-Slot Static High-Entropy Password Manager (32-char CSPRNG generation + USB HID auto-type).
 *      6. Resident Passkeys Manager (CTAP2.1 credProtect / hmac-secret badges) & Security Center.
 *      7. Full-screen Top-most Anti-Phishing Physical Confirmation Modal (0..640px, 24px rpId, 25s bar,
 *         100ms CTAPHID KEEPALIVE UPNEEDED).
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
#include "fido_passvault.h"
#include "fido_vault.h"
#include "hal_input.h"
#include "icons.h"
#include "soft_clock.h"
#include "ui/font_registry.h"
#include "ui/ui_theme.h"
#include "usb_service.h"

extern bool hal_freertos_stop_requested(void);

/* ---- Fixed PRTS Dark Tactical Palette (independent of global ui_theme) ---- */
typedef struct {
    uint32_t bg_main;
    uint32_t bg_hdr;
    uint32_t bg_card;
    uint32_t bg_card_alt;
    uint32_t bg_sel;
    uint32_t bg_sel_cyan;
    uint32_t border;
    uint32_t border_dim;
    uint32_t accent;
    uint32_t cyan;
    uint32_t cyan_bg;
    uint32_t purple;
    uint32_t purple_bg;
    uint32_t green;
    uint32_t green_bg;
    uint32_t amber;
    uint32_t amber_bg;
    uint32_t red;
    uint32_t red_bg;
    uint32_t text_pri;
    uint32_t text_sec;
    uint32_t text_muted;
} fk_theme_pal_t;

static fk_theme_pal_t s_fk_pal;

static uint32_t fk_mix_rgb(uint32_t a, uint32_t b, uint32_t pct_b)
{
    uint32_t inv = 100U - pct_b;
    uint32_t r = (((a >> 16) & 0xFFU) * inv + ((b >> 16) & 0xFFU) * pct_b) / 100U;
    uint32_t g = (((a >> 8)  & 0xFFU) * inv + ((b >> 8)  & 0xFFU) * pct_b) / 100U;
    uint32_t bl = ((a & 0xFFU) * inv + (b & 0xFFU) * pct_b) / 100U;
    return (r << 16) | (g << 8) | bl;
}

static void fk_sync_theme_palette(void)
{
    const ui_theme_preset_t *th = ui_theme_get_preset(0); /* Fixed PRTS dark tactical palette */
    uint32_t bg   = th->pal[UI_C_BG];
    uint32_t surf = th->pal[UI_C_SURFACE];
    uint32_t acc  = th->pal[UI_C_ACCENT];
    uint32_t sec  = th->accent_secondary ? th->accent_secondary : th->pal[UI_C_INFO];
    uint32_t grn  = th->pal[UI_C_SUCCESS];
    uint32_t amb  = th->pal[UI_C_WARNING];
    uint32_t red  = th->pal[UI_C_DANGER];
    uint32_t txt  = th->pal[UI_C_TEXT];
    uint32_t mut  = th->pal[UI_C_MUTED];
    uint32_t bdr  = th->pal[UI_C_NEUTRAL];

    s_fk_pal.bg_main     = bg;
    s_fk_pal.bg_hdr      = surf;
    s_fk_pal.bg_card     = surf;
    s_fk_pal.bg_card_alt = fk_mix_rgb(surf, bg, th->is_dark ? 35U : 55U);
    s_fk_pal.bg_sel      = fk_mix_rgb(surf, acc, th->is_dark ? 22U : 16U);
    s_fk_pal.bg_sel_cyan = fk_mix_rgb(surf, acc, th->is_dark ? 28U : 20U);
    s_fk_pal.border      = bdr;
    s_fk_pal.border_dim  = fk_mix_rgb(surf, bdr, 55U);
    s_fk_pal.accent      = acc;
    s_fk_pal.cyan        = acc;
    s_fk_pal.cyan_bg     = fk_mix_rgb(surf, acc, th->is_dark ? 18U : 14U);
    s_fk_pal.purple      = sec;
    s_fk_pal.purple_bg   = fk_mix_rgb(surf, sec, th->is_dark ? 18U : 14U);
    s_fk_pal.green       = grn;
    s_fk_pal.green_bg    = fk_mix_rgb(surf, grn, th->is_dark ? 18U : 14U);
    s_fk_pal.amber       = amb;
    s_fk_pal.amber_bg    = fk_mix_rgb(surf, amb, th->is_dark ? 20U : 15U);
    s_fk_pal.red         = red;
    s_fk_pal.red_bg      = fk_mix_rgb(surf, red, th->is_dark ? 20U : 15U);
    s_fk_pal.text_pri    = txt;
    s_fk_pal.text_sec    = mut;
    s_fk_pal.text_muted  = mut;
}

#define FK_BG_MAIN      (s_fk_pal.bg_main)
#define FK_BG_HDR       (s_fk_pal.bg_hdr)
#define FK_BG_CARD      (s_fk_pal.bg_card)
#define FK_BG_CARD_ALT  (s_fk_pal.bg_card_alt)
#define FK_BG_SEL       (s_fk_pal.bg_sel)
#define FK_BG_SEL_CYAN  (s_fk_pal.bg_sel_cyan)
#define FK_BORDER       (s_fk_pal.border)
#define FK_BORDER_DIM   (s_fk_pal.border_dim)
#define FK_ACCENT       (s_fk_pal.accent)
#define FK_CYAN         (s_fk_pal.cyan)
#define FK_CYAN_BG      (s_fk_pal.cyan_bg)
#define FK_PURPLE       (s_fk_pal.purple)
#define FK_PURPLE_BG    (s_fk_pal.purple_bg)
#define FK_GREEN        (s_fk_pal.green)
#define FK_GREEN_BG     (s_fk_pal.green_bg)
#define FK_AMBER        (s_fk_pal.amber)
#define FK_AMBER_BG     (s_fk_pal.amber_bg)
#define FK_RED          (s_fk_pal.red)
#define FK_RED_BG       (s_fk_pal.red_bg)
#define FK_TEXT_PRI     (s_fk_pal.text_pri)
#define FK_TEXT_SEC     (s_fk_pal.text_sec)
#define FK_TEXT_MUTED   (s_fk_pal.text_muted)

#define FK_PIN_MIN_LEN         6U
#define FK_PIN_NUM_MAX_LEN     12U
#define FK_PASSPHRASE_MAX_LEN  24U
#define FK_PIN_MAX_LEN         FK_PASSPHRASE_MAX_LEN
#define FK_ENTROPY_TARGET_TAPS 16
#define FK_IDLE_LOCK_US        (180ULL * 1000000ULL) /* 3 minutes auto-lock */
#define FK_CONFIRM_TIMEOUT_MS  25000U
#define FK_RECOVERY_LEN        55U
#define FK_STATIC_GEN_LEN      32U

typedef enum {
    FK_VIEW_ONBOARD = 0,
    FK_VIEW_ENTROPY,
    FK_VIEW_PIN,
    FK_VIEW_RECOVERY_SHOW,
    FK_VIEW_RECOVERY_INPUT,
    FK_VIEW_DASHBOARD,
    FK_VIEW_STANDBY,
    FK_VIEW_PASSVAULT,
    FK_VIEW_PW_ACTIONS,
    FK_VIEW_PW_REVEAL,
    FK_VIEW_TOTP,
    FK_VIEW_STATIC,
    FK_VIEW_STATIC_MENU,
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
    FK_LOCAL_ACT_DEL_STATIC,
    FK_LOCAL_ACT_DEL_PW,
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
    fido_passvault_t    *pv; /* Heap-allocated offline account password vault */
    fido_ctap_t          ctap;
    SemaphoreHandle_t    vault_mtx;
    SemaphoreHandle_t    confirm_mtx;
    TaskHandle_t         ctap_task;
    volatile bool        stop_req;
    usb_svc_mode_t       saved_usb;

    /* Unlocked session PIN cache (for portable passvault.enc backup; zeroized on lock/wipe/exit) */
    char                 session_pin[FK_PIN_MAX_LEN + 1];
    size_t               session_pin_len;

    /* Idle auto-lock, WINK glow & Toast */
    uint64_t             last_activity_us;
    uint64_t             wink_until_us;
    uint64_t             last_tick_us;
    uint64_t             toast_until_us;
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
    uint64_t             entropy_last_dt;
    uint32_t             entropy_mix_hash;

    /* Dual-mode PIN / Passphrase keyboard state */
    fk_pin_mode_t        pin_mode;
    bool                 pin_use_passphrase;
    int                  pin_charset_tab; /* 0:a-z, 1:A-Z, 2:0-9, 3:!@# */
    uint8_t              pin_map[10];
    int                  pin_cursor;
    char                 pin_buf[FK_PIN_MAX_LEN + 1];
    size_t               pin_len;
    char                 pin_first[FK_PIN_MAX_LEN + 1];
    size_t               pin_first_len;
    char                 pin_old[FK_PIN_MAX_LEN + 1];
    size_t               pin_old_len;
    int                  unlock_retries;
    char                 pin_err[128];

    /* Paper recovery show & input */
    char                 rec_text[96];
    uint8_t              rec_seed[32];
    bool                 rec_has_seed;
    fk_view_t            rec_ret_view;
    char                 rec_in[FK_RECOVERY_LEN + 1];
    size_t               rec_in_len;
    int                  rec_char_idx; /* 0..31 -> A-Z2-7, 32=DEL, 33=OK */
    char                 rec_err[96];

    /* Sub-page selection cursors */
    int                  totp_cursor;     /* 0..totp_count-1 accounts, totp_count=Import, totp_count+1=Delete */
    int                  totp_active_idx; /* Currently previewed TOTP/HOTP account index */
    int                  static_idx;      /* 0..7 static password slot */
    int                  static_menu_idx; /* 0..3 action modal for configured static slot */
    int                  rk_idx;          /* 0..rk_count-1 resident passkey */
    int                  pw_cursor;       /* 0..pv->count-1 accounts, +0..+3 actions */
    int                  pw_active_idx;   /* Currently selected account index */
    int                  pw_act_idx;      /* 0..5 account action menu index */
    uint64_t             reveal_until_us; /* 5-second anti-shoulder-surfing plaintext reveal deadline */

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

    /* LVGL 9.6 persistent chrome */
    lv_obj_t            *root;
    lv_obj_t            *hdr;
    lv_obj_t            *hdr_left;
    lv_obj_t            *hdr_right;
    lv_obj_t            *body;
    lv_obj_t            *nav_caps[4];
    lv_obj_t            *nav_lbls[4];

    /* Dynamic widgets updated on periodic ticks */
    lv_obj_t            *hero_card;
    lv_obj_t            *hero_title_lbl;
    lv_obj_t            *totp_code_lbl;
    lv_obj_t            *totp_rem_lbl;
    lv_obj_t            *totp_bar_fill;
    int                  totp_bar_max_w;
    lv_obj_t            *standby_usb_lbl;
    lv_obj_t            *standby_rp_lbl;
    lv_obj_t            *pin_status_lbl;
    lv_obj_t            *reveal_user_lbl;
    lv_obj_t            *reveal_pw_lbl;
    lv_obj_t            *reveal_cd_lbl;
    lv_obj_t            *reveal_cd_fill;
    int                  reveal_cd_max_w;

    /* Toast banner */
    lv_obj_t            *toast_box;
    lv_obj_t            *toast_lbl;

    /* Top-most full-screen anti-phishing confirmation modal */
    lv_obj_t            *confirm_overlay;
    lv_obj_t            *confirm_card;
    lv_obj_t            *confirm_op_lbl;
    lv_obj_t            *confirm_rp_lbl;
    lv_obj_t            *confirm_user_lbl;
    lv_obj_t            *confirm_badge_lbl;
    lv_obj_t            *confirm_cd_lbl;
    lv_obj_t            *confirm_cd_fill;
    int                  confirm_cd_max_w;
} fido_ui_ctx_t;

static int s_fk_scale = 1;

static const lv_font_t *fk_fdisplay(int sz)
{
    const lv_font_t *f = font_get(FONT_DISPLAY, sz * s_fk_scale);
    return f ? f : lv_font_get_default();
}

static const lv_font_t *fk_ficon(int sz)
{
    const lv_font_t *f = font_get(FONT_ICON, sz * s_fk_scale);
    return f ? f : lv_font_get_default();
}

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

static lv_obj_t *fk_box(lv_obj_t *parent, int32_t w, int32_t h,
                        uint32_t bg, uint32_t border, int border_w, int radius)
{
    (void)radius;
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    if (border_w > 0) {
        lv_obj_set_style_border_color(o, lv_color_hex(border), 0);
        lv_obj_set_style_border_width(o, border_w, 0);
    }
    /* Sharp 0px industrial tactical geometry (no bubble corners) */
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_scrollable(o, false);
    return o;
}

static lv_obj_t *fk_pill(lv_obj_t *parent, const char *txt, uint32_t bg, uint32_t fg, int sc)
{
    lv_obj_t *p = fk_box(parent, LV_SIZE_CONTENT, LV_SIZE_CONTENT, bg, fg, sc, 0);
    lv_obj_set_style_pad_hor(p, 6 * sc, 0);
    lv_obj_set_style_pad_ver(p, 2 * sc, 0);
    fk_lbl(p, txt, fk_fbody(10), fg, 0);
    return p;
}

/* Full-width sharp tactical row card with 3px left accent bar + title + subtitle + right tag */
static lv_obj_t *fk_menu_card(lv_obj_t *parent, int w, int h, int sc,
                              bool selected, uint32_t accent,
                              const char *title, const char *sub,
                              const char *right_txt, uint32_t right_col)
{
    uint32_t bg = selected ? FK_BG_SEL : FK_BG_CARD;
    uint32_t bd = selected ? accent : FK_BORDER;
    lv_obj_t *card = fk_box(parent, w, h, bg, bd, selected ? (2 * sc) : sc, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(card, 0, 0);
    lv_obj_set_style_pad_right(card, 10 * sc, 0);
    lv_obj_set_style_pad_column(card, 10 * sc, 0);

    /* Left 3px tactical accent stripe */
    lv_obj_t *bar = fk_box(card, 3 * sc, h - 10 * sc, selected ? accent : FK_BORDER_DIM, 0, 0, 0);
    lv_obj_set_style_margin_left(bar, 4 * sc, 0);

    /* Center text column */
    int txt_w = w - 66 * sc;
    lv_obj_t *col = lv_obj_create(card);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, txt_w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3 * sc, 0);
    lv_obj_set_scrollable(col, false);

    lv_obj_t *tl = fk_lbl(col, title, fk_ftitle(14), FK_TEXT_PRI, txt_w);
    lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
    lv_obj_set_height(tl, 19 * sc);

    if (sub && sub[0]) {
        lv_obj_t *sl = fk_lbl(col, sub, fk_fbody(11), selected ? accent : FK_TEXT_SEC, txt_w);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        lv_obj_set_height(sl, 16 * sc);
    }

    /* Right indicator */
    if (right_txt && right_txt[0]) {
        lv_obj_t *rl = fk_lbl(card, right_txt, fk_fbody(12), right_col, 0);
        lv_obj_set_style_margin_left(rl, LV_PCT(0), 0);
    }
    return card;
}

static void fk_set_nav(fido_ui_ctx_t *c,
                       const char *k1, const char *k2,
                       const char *k3, uint32_t k3_bg, uint32_t k3_fg,
                       const char *k4, uint32_t k4_bg, uint32_t k4_fg)
{
    const char *labels[4] = { k1, k2, k3, k4 };
    uint32_t bgs[4] = { FK_BG_CARD, FK_BG_CARD, k3_bg, k4_bg };
    uint32_t fgs[4] = { FK_TEXT_PRI, FK_TEXT_PRI, k3_fg, k4_fg };
    uint32_t bds[4] = { FK_BORDER, FK_BORDER, k3_fg, k4_fg };
    for (int i = 0; i < 4; i++) {
        if (!c->nav_caps[i] || !c->nav_lbls[i]) continue;
        lv_obj_set_style_bg_color(c->nav_caps[i], lv_color_hex(bgs[i]), 0);
        lv_obj_set_style_border_color(c->nav_caps[i], lv_color_hex(bds[i]), 0);
        lv_obj_set_style_text_color(c->nav_lbls[i], lv_color_hex(fgs[i]), 0);
        lv_label_set_text(c->nav_lbls[i], labels[i] ? labels[i] : "");
    }
}

static void fk_show_toast(fido_ui_ctx_t *c, const char *txt, uint32_t accent, uint32_t bg)
{
    if (!c || !c->toast_box || !c->toast_lbl) return;
    lv_obj_set_style_bg_color(c->toast_box, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(c->toast_box, lv_color_hex(accent), 0);
    lv_obj_set_style_text_color(c->toast_lbl, lv_color_hex(accent), 0);
    lv_label_set_text(c->toast_lbl, txt ? txt : "");
    lv_obj_set_hidden(c->toast_box, false);
    lv_obj_move_foreground(c->toast_box);
    c->toast_until_us = bsp_timer_get_us64() + 2200000ULL;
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

static int fk_count_used_static_slots(const fido_vault_t *v)
{
    int cnt = 0;
    for (size_t i = 0; i < FIDO_MAX_STATIC_SLOTS; i++) {
        if (v->plain.static_slots[i].used) cnt++;
    }
    return cnt;
}

static void fk_shuffle_pin_pad(fido_ui_ctx_t *c)
{
    for (int i = 0; i < 10; i++) c->pin_map[i] = (uint8_t)i;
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
    fk_str_copy(c->msg_title, sizeof(c->msg_title), title);
    fk_str_copy(c->msg_body, sizeof(c->msg_body), body);
    c->msg_accent = accent;
    c->msg_bg = bg;
    c->msg_ret_view = ret_view;
    c->view = FK_VIEW_MESSAGE;
}

static const char *const k_fk_pp_sets[4] = {
    "abcdefghijklmnopqrstuvwxyz",
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
    "0123456789",
    "!@#$%^&*_-+=?",
};

static size_t fk_pin_active_max_len(const fido_ui_ctx_t *c)
{
    return c->pin_use_passphrase ? FK_PASSPHRASE_MAX_LEN : FK_PIN_NUM_MAX_LEN;
}

static void fk_enter_pin_view(fido_ui_ctx_t *c, fk_pin_mode_t mode)
{
    c->pin_mode = mode;
    fk_clear_pin_input(c);
    c->pin_err[0] = '\0';
    fk_shuffle_pin_pad(c);
    c->pin_charset_tab = 0;
    if (mode == FK_PIN_UNLOCK) {
        const char *vpath = fido_vault_default_path();
        int r = FIDO_VAULT_MAX_RETRIES;
        if (fido_vault_get_retries(vpath, c->uid16, &r) == FIDO_OK) {
            c->unlock_retries = r;
        } else {
            c->unlock_retries = FIDO_VAULT_MAX_RETRIES;
        }
        c->pin_use_passphrase = fido_vault_peek_is_passphrase(vpath, c->uid16);
        c->pin_cursor = c->pin_use_passphrase ? 5 : 0;
    } else if (mode == FK_PIN_CHANGE_OLD) {
        c->pin_use_passphrase = ((c->vault.hdr.flags & FIDO_VAULT_FLAG_PASSPHRASE) != 0U);
        c->pin_cursor = c->pin_use_passphrase ? 5 : 0;
    } else if (mode == FK_PIN_CREATE_1 || mode == FK_PIN_RESTORE_1 || mode == FK_PIN_CHANGE_NEW_1) {
        c->pin_use_passphrase = false;
        c->pin_cursor = 0;
    } else {
        /* Confirmation step inherits current mode */
        c->pin_cursor = c->pin_use_passphrase ? 5 : 0;
    }
    c->view = FK_VIEW_PIN;
}

/* ---- Base32 + URL Decode + TOTP/HOTP Import Parser & Zero-Shredder ---- */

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

/* Supports:
 *  - otpauth://totp/<label>?secret=...&issuer=...&digits=...&period=...&algorithm=...
 *  - otpauth://hotp/<label>?secret=...&counter=...&issuer=...&digits=...&algorithm=...
 *  - HOTP|Issuer|Account|BASE32[|counter]
 *  - Issuer|Account|BASE32
 */
static bool fk_parse_otp_line(const char *line, fido_totp_entry_t *out)
{
    if (!line || !out) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '\0' || *line == '#') return false;

    memset(out, 0, sizeof(*out));
    out->digits = 6U;
    out->period = 30U;
    out->algo = FIDO_TOTP_ALGO_SHA1;
    out->is_hotp = 0U;
    out->counter = 0ULL;

    bool is_uri_totp = (strncmp(line, "otpauth://totp/", 15) == 0);
    bool is_uri_hotp = (strncmp(line, "otpauth://hotp/", 15) == 0);
    if (is_uri_totp || is_uri_hotp) {
        out->is_hotp = is_uri_hotp ? 1U : 0U;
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
                } else if (klen == 7U && strncmp(kv, "counter", 7) == 0) {
                    out->counter = strtoull(vbuf, NULL, 10);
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
        if (!out->issuer[0]) fk_str_copy(out->issuer, sizeof(out->issuer), is_uri_hotp ? "HOTP" : "TOTP");
        if (!out->account[0]) fk_str_copy(out->account, sizeof(out->account), "account");
        return true;
    }

    /* Pipe-delimited: HOTP|Issuer|Account|BASE32[|counter] or Issuer|Account|BASE32 */
    const char *cur = line;
    if (strncasecmp(cur, "HOTP|", 5) == 0) {
        out->is_hotp = 1U;
        cur += 5;
    } else if (strncasecmp(cur, "TOTP|", 5) == 0) {
        out->is_hotp = 0U;
        cur += 5;
    }

    const char *s1 = strchr(cur, '|');
    if (!s1) return false;
    const char *s2 = strchr(s1 + 1, '|');
    if (!s2) return false;

    size_t l1 = (size_t)(s1 - cur);
    if (l1 >= sizeof(out->issuer)) l1 = sizeof(out->issuer) - 1U;
    memcpy(out->issuer, cur, l1);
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

    if (s3 && out->is_hotp) {
        out->counter = strtoull(s3 + 1, NULL, 10);
    }

    size_t slen = fk_b32_decode(b32, out->secret, sizeof(out->secret));
    mbedtls_platform_zeroize(b32, sizeof(b32));
    if (slen == 0U) return false;
    out->secret_len = (uint8_t)slen;
    if (!out->issuer[0]) fk_str_copy(out->issuer, sizeof(out->issuer), out->is_hotp ? "HOTP" : "TOTP");
    if (!out->account[0]) fk_str_copy(out->account, sizeof(out->account), "account");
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
                        if (fk_parse_otp_line(cur, &entry)) {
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
        /* Immediately zero-overwrite and unlink plaintext import file */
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

    /* Release vault_mtx while waiting for physical button so UI stays responsive */
    xSemaphoreGive(c->vault_mtx);

    xSemaphoreTake(c->confirm_mtx, portMAX_DELAY);
    c->confirm_op = req->op;
    fk_str_copy(c->confirm_rp, sizeof(c->confirm_rp),
                (req->rp_id && req->rp_id[0]) ? req->rp_id : "未知域名");
    fk_str_copy(c->confirm_user, sizeof(c->confirm_user), req->user_name ? req->user_name : "");
    fk_str_copy(c->confirm_disp, sizeof(c->confirm_disp), req->user_display ? req->user_display : "");
    c->confirm_rk = req->resident_key;
    c->confirm_uv = req->uv_verified;
    c->confirm_start_us = bsp_timer_get_us64();
    c->confirm_result = -1;
    c->confirm_active = true;
    if (req->rp_id && req->rp_id[0]) {
        fk_str_copy(c->last_rp_id, sizeof(c->last_rp_id), req->rp_id);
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

/* ---- Live Chrome Refresh (Top Bar, Hero WINK Glow, Confirmation Modal, Toast) ---- */

static void fk_update_header(fido_ui_ctx_t *c)
{
    uint64_t now = bsp_timer_get_us64();
    bool wink = (c->wink_until_us != 0ULL && now < c->wink_until_us);

    if (wink) {
        lv_obj_set_style_bg_color(c->hdr, lv_color_hex(FK_CYAN_BG), 0);
        lv_label_set_text(c->hdr_left, "[WINK] 收到主机寻呼");
        lv_obj_set_style_text_color(c->hdr_left, lv_color_hex(FK_CYAN), 0);
    } else {
        lv_obj_set_style_bg_color(c->hdr, lv_color_hex(FK_BG_HDR), 0);
        lv_label_set_text(c->hdr_left, "FIDO2 // HID 隔离");
        lv_obj_set_style_text_color(c->hdr_left, lv_color_hex(FK_ACCENT), 0);
    }

    if (c->hero_card && c->hero_title_lbl) {
        if (wink) {
            lv_obj_set_style_border_color(c->hero_card, lv_color_hex(FK_CYAN), 0);
            lv_obj_set_style_bg_color(c->hero_card, lv_color_hex(FK_CYAN_BG), 0);
            lv_label_set_text(c->hero_title_lbl, "[WINK] 收到主机寻呼");
            lv_obj_set_style_text_color(c->hero_title_lbl, lv_color_hex(FK_CYAN), 0);
        } else {
            lv_obj_set_style_border_color(c->hero_card, lv_color_hex(FK_ACCENT), 0);
            lv_obj_set_style_bg_color(c->hero_card, lv_color_hex(FK_BG_CARD_ALT), 0);
            lv_label_set_text(c->hero_title_lbl, "FIDO2 / CTAP2.1 就绪");
            lv_obj_set_style_text_color(c->hero_title_lbl, lv_color_hex(FK_GREEN), 0);
        }
    }

    char hm[16] = "--:--";
    if (soft_clock_is_set()) {
        soft_clock_format_hm(hm, sizeof(hm));
    }
    bool usb_ok = usb_service_is_configured();
    char rbuf[72];
    if (c->vault.unlocked) {
        uint64_t elapsed = (now > c->last_activity_us) ? (now - c->last_activity_us) : 0ULL;
        uint32_t rem_s = (elapsed < FK_IDLE_LOCK_US)
                         ? (uint32_t)((FK_IDLE_LOCK_US - elapsed) / 1000000ULL)
                         : 0U;
        snprintf(rbuf, sizeof(rbuf), "%s %s %lus",
                 usb_ok ? "● USB就绪" : "○ 待连接", hm, (unsigned long)rem_s);
    } else {
        snprintf(rbuf, sizeof(rbuf), "%s %s",
                 usb_ok ? "● USB就绪" : "○ 待连接", hm);
    }
    lv_label_set_text(c->hdr_right, rbuf);
    lv_obj_set_style_text_color(c->hdr_right, lv_color_hex(usb_ok ? FK_GREEN : FK_AMBER), 0);

    if (c->toast_until_us != 0ULL && now >= c->toast_until_us) {
        c->toast_until_us = 0ULL;
        if (c->toast_box) lv_obj_set_hidden(c->toast_box, true);
    }
}

static const char *fk_confirm_op_title(fido_confirm_op_t op)
{
    switch (op) {
    case FIDO_CONFIRM_MAKE_CRED:    return "注册新通行密钥";
    case FIDO_CONFIRM_GET_ASSERT:   return "网站登录验证";
    case FIDO_CONFIRM_RESET:        return "重置并擦除密钥库";
    case FIDO_CONFIRM_SELECTION:    return "选择此物理密钥";
    case FIDO_CONFIRM_U2F_REGISTER: return "U2F 安全密钥注册";
    case FIDO_CONFIRM_U2F_AUTH:     return "U2F 认证请求";
    default:                        return "物理密钥操作确认";
    }
}

static void fk_sync_confirm_modal(fido_ui_ctx_t *c)
{
    bool active = c->confirm_active;
    if (active && !c->confirm_ui_shown) {
        xSemaphoreTake(c->confirm_mtx, portMAX_DELAY);
        bool danger = (c->confirm_op == FIDO_CONFIRM_RESET);
        uint32_t accent = danger ? FK_RED : FK_AMBER;
        lv_obj_set_style_border_color(c->confirm_card, lv_color_hex(accent), 0);
        lv_obj_set_style_text_color(c->confirm_op_lbl, lv_color_hex(accent), 0);
        lv_label_set_text(c->confirm_op_lbl, fk_confirm_op_title(c->confirm_op));
        lv_label_set_text(c->confirm_rp_lbl, c->confirm_rp);

        char ubuf[192];
        if (c->confirm_user[0] || c->confirm_disp[0]) {
            snprintf(ubuf, sizeof(ubuf), "账号：%s%s%s",
                     c->confirm_user[0] ? c->confirm_user : c->confirm_disp,
                     (c->confirm_user[0] && c->confirm_disp[0]) ? " / " : "",
                     (c->confirm_user[0] && c->confirm_disp[0]) ? c->confirm_disp : "");
        } else {
            snprintf(ubuf, sizeof(ubuf), "请仔细核对上方网站域名以防钓鱼");
        }
        lv_label_set_text(c->confirm_user_lbl, ubuf);

        char bbuf[128];
        snprintf(bbuf, sizeof(bbuf), "%s  ·  %s  ·  CTAP2.1 / RFC6979",
                 c->confirm_rk ? "常驻 Passkey" : "标准凭证",
                 c->confirm_uv ? "已通过 PIN 核验" : "物理触碰授权");
        lv_label_set_text(c->confirm_badge_lbl, bbuf);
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
        char cdbuf[64];
        snprintf(cdbuf, sizeof(cdbuf), "剩余确认时间：%lu 秒", (unsigned long)((rem_ms + 999U) / 1000U));
        lv_label_set_text(c->confirm_cd_lbl, cdbuf);
        int w = (int)(((uint64_t)c->confirm_cd_max_w * rem_ms) / FK_CONFIRM_TIMEOUT_MS);
        if (w < 0) w = 0;
        lv_obj_set_width(c->confirm_cd_fill, w);
    }
}

/* ---- Live TOTP/HOTP Hero Code Updater ---- */

static void fk_format_otp_code(uint32_t code, uint8_t digits, bool spaced, char *out, size_t cap)
{
    if (digits == 8U) {
        if (spaced) snprintf(out, cap, "%04lu %04lu", (unsigned long)(code / 10000U), (unsigned long)(code % 10000U));
        else        snprintf(out, cap, "%08lu", (unsigned long)code);
    } else {
        if (spaced) snprintf(out, cap, "%03lu %03lu", (unsigned long)(code / 1000U), (unsigned long)(code % 1000U));
        else        snprintf(out, cap, "%06lu", (unsigned long)code);
    }
}

static void fk_update_totp_live(fido_ui_ctx_t *c)
{
    if (c->view != FK_VIEW_TOTP || !c->totp_code_lbl) return;

    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    uint8_t cnt = c->vault.plain.totp_count;
    fido_totp_entry_t entry;
    bool valid = (c->vault.unlocked && cnt > 0U && c->totp_active_idx >= 0 && c->totp_active_idx < (int)cnt);
    if (valid) entry = c->vault.plain.totp[c->totp_active_idx];
    xSemaphoreGive(c->vault_mtx);

    if (!valid) return;

    if (entry.is_hotp) {
        uint32_t code = 0;
        if (fido_hotp_compute(entry.secret, entry.secret_len, entry.counter,
                              entry.digits, entry.algo, &code) == FIDO_OK) {
            char cbuf[24];
            fk_format_otp_code(code, entry.digits, true, cbuf, sizeof(cbuf));
            lv_label_set_text(c->totp_code_lbl, cbuf);
            lv_obj_set_style_text_color(c->totp_code_lbl, lv_color_hex(FK_PURPLE), 0);
            char rbuf[72];
            snprintf(rbuf, sizeof(rbuf), "HOTP 计数 #%llu · 无需校时 · KEY3 键入并推进计数",
                     (unsigned long long)entry.counter);
            lv_label_set_text(c->totp_rem_lbl, rbuf);
            lv_obj_set_width(c->totp_bar_fill, c->totp_bar_max_w);
            lv_obj_set_style_bg_color(c->totp_bar_fill, lv_color_hex(FK_PURPLE), 0);
        }
        mbedtls_platform_zeroize(&entry, sizeof(entry));
        return;
    }

    if (!soft_clock_is_set()) {
        lv_label_set_text(c->totp_code_lbl, "--- ---");
        lv_obj_set_style_text_color(c->totp_code_lbl, lv_color_hex(FK_AMBER), 0);
        lv_label_set_text(c->totp_rem_lbl, "未校时 (--:--) 请先连工具箱同步时间 (HOTP 无需校时)");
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
        fk_format_otp_code(code, entry.digits, true, cbuf, sizeof(cbuf));
        uint32_t col = (rem <= 5U) ? FK_RED : ((rem <= 10U) ? FK_AMBER : FK_GREEN);
        lv_label_set_text(c->totp_code_lbl, cbuf);
        lv_obj_set_style_text_color(c->totp_code_lbl, lv_color_hex(col), 0);

        char rbuf[72];
        snprintf(rbuf, sizeof(rbuf), "TOTP 剩余 %lu / %lu 秒 · %s",
                 (unsigned long)rem, (unsigned long)period,
                 entry.algo == FIDO_TOTP_ALGO_SHA256 ? "SHA-256" : "SHA-1");
        lv_label_set_text(c->totp_rem_lbl, rbuf);

        int bw = (int)(((uint64_t)c->totp_bar_max_w * rem) / period);
        if (bw < 0) bw = 0;
        lv_obj_set_width(c->totp_bar_fill, bw);
        lv_obj_set_style_bg_color(c->totp_bar_fill, lv_color_hex(col), 0);
    }
    mbedtls_platform_zeroize(&entry, sizeof(entry));
}

/* ---- Page Renderers (Full 546px Height Utilization) ---- */

static void fk_render_view(fido_ui_ctx_t *c);

static void fk_render_pin_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    const bool pp = c->pin_use_passphrase;
    const size_t max_len = fk_pin_active_max_len(c);
    const char *title = pp ? "输入增强口令解锁" : "输入主 PIN 解锁";
    char sub[128];
    sub[0] = '\0';
    bool show_retry_bar = (c->pin_mode == FK_PIN_UNLOCK);

    switch (c->pin_mode) {
    case FK_PIN_UNLOCK:
        title = pp ? "输入增强口令解锁" : "输入主 PIN 解锁";
        snprintf(sub, sizeof(sub), "剩余 %d/8 次 · 归零自动销毁密钥库", c->unlock_retries);
        break;
    case FK_PIN_CREATE_1:
        title = pp ? "设置增强口令 (1/2)" : "设置 6~12 位主 PIN (1/2)";
        snprintf(sub, sizeof(sub), "Argon2id (8 MiB × 3 轮 · 抗GPU) + 芯片 UID 加密");
        break;
    case FK_PIN_CREATE_2:
        title = pp ? "再次输入增强口令确认 (2/2)" : "再次输入主 PIN 确认 (2/2)";
        snprintf(sub, sizeof(sub), "请确认与第一次输入的口令完全一致");
        break;
    case FK_PIN_RESTORE_1:
        title = pp ? "恢复库：设增强口令 (1/2)" : "恢复密钥库：设新 PIN (1/2)";
        snprintf(sub, sizeof(sub), "纸质恢复码已校验通过 · Argon2id 8 MiB 加密");
        break;
    case FK_PIN_RESTORE_2:
        title = pp ? "恢复库：确认增强口令 (2/2)" : "恢复密钥库：确认新 PIN (2/2)";
        snprintf(sub, sizeof(sub), "请再次输入口令以重建加密保险库");
        break;
    case FK_PIN_CHANGE_OLD:
        title = pp ? "修改口令：验证原口令" : "修改主 PIN：验证原 PIN";
        snprintf(sub, sizeof(sub), "请先输入当前正在使用的解锁口令");
        break;
    case FK_PIN_CHANGE_NEW_1:
        title = pp ? "修改口令：输入新口令 (1/2)" : "修改主 PIN：输入新 PIN (1/2)";
        snprintf(sub, sizeof(sub), pp ? "支持 6~24 位字母+数字+符号增强口令" : "请输入 6~12 位数字 PIN（可切增强口令）");
        break;
    case FK_PIN_CHANGE_NEW_2:
        title = pp ? "修改口令：确认新口令 (2/2)" : "修改主 PIN：确认新 PIN (2/2)";
        snprintf(sub, sizeof(sub), "请再次输入新口令完成 Argon2id 重新加密");
        break;
    }

    /* 1. Top security info card (80px) */
    lv_obj_t *top = fk_box(c->body, inner_w, 80 * sc, FK_BG_CARD,
                           (show_retry_bar && c->unlock_retries <= 3) ? FK_RED : FK_BORDER, sc, 10 * sc);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(top, 12 * sc, 0);
    lv_obj_set_style_pad_ver(top, 8 * sc, 0);
    lv_obj_set_style_pad_row(top, 4 * sc, 0);

    fk_lbl(top, title, fk_ftitle(16), pp ? FK_PURPLE : FK_ACCENT, inner_w - 24 * sc);
    uint32_t scol = (show_retry_bar && c->unlock_retries <= 3) ? FK_RED : FK_AMBER;
    fk_lbl(top, sub, fk_fbody(11), scol, inner_w - 24 * sc);

    int bar_w = inner_w - 24 * sc;
    lv_obj_t *tr = fk_box(top, bar_w, 7 * sc, FK_BG_MAIN, 0, 0, 4 * sc);
    int fill_w = show_retry_bar ? ((bar_w * c->unlock_retries) / (int)FIDO_VAULT_MAX_RETRIES) : bar_w;
    if (fill_w < 0) fill_w = 0;
    uint32_t bar_col = show_retry_bar
                       ? (c->unlock_retries <= 2 ? FK_RED : (c->unlock_retries <= 5 ? FK_AMBER : FK_GREEN))
                       : (pp ? FK_PURPLE : FK_ACCENT);
    (void)fk_box(tr, fill_w, 7 * sc, bar_col, 0, 0, 4 * sc);

    /* 2. Large masked PIN / Passphrase display slot (58px) */
    lv_obj_t *slot = fk_box(c->body, inner_w, 58 * sc, FK_BG_HDR, pp ? FK_PURPLE : FK_ACCENT, sc, 10 * sc);
    lv_obj_set_flex_flow(slot, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(slot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(slot, 12 * sc, 0);
    lv_obj_set_style_pad_row(slot, 2 * sc, 0);

    lv_obj_t *drow = lv_obj_create(slot);
    lv_obj_remove_style_all(drow);
    lv_obj_set_size(drow, inner_w - 24 * sc, 28 * sc);
    lv_obj_set_flex_flow(drow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(drow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(drow, false);

    char dots[128];
    dots[0] = '\0';
    size_t disp_n = (c->pin_len > 6U) ? c->pin_len : 6U;
    if (disp_n > 14U) disp_n = 14U;
    size_t dp = 0;
    for (size_t i = 0; i < disp_n && dp + 5U < sizeof(dots); i++) {
        const char *sym = (i < c->pin_len) ? "●" : "○";
        if (i > 0) dots[dp++] = ' ';
        size_t sl = strlen(sym);
        memcpy(dots + dp, sym, sl);
        dp += sl;
    }
    if (c->pin_len > 14U && dp + 4U < sizeof(dots)) {
        dots[dp++] = '+';
    }
    dots[dp] = '\0';
    fk_lbl(drow, dots, fk_ftitle(c->pin_len > 10U ? 16 : 20),
           c->pin_len > 0U ? FK_TEXT_PRI : FK_TEXT_MUTED, 0);

    char cnt_txt[20];
    snprintf(cnt_txt, sizeof(cnt_txt), "%u/%u", (unsigned)c->pin_len, (unsigned)max_len);
    fk_lbl(drow, cnt_txt, fk_ftitle(13), pp ? FK_PURPLE : FK_ACCENT, 0);

    c->pin_status_lbl = fk_lbl(slot,
                               c->pin_err[0] ? c->pin_err
                                             : (pp ? "增强口令模式 · 6~24 位字母/数字/符号"
                                                   : "防肩窥乱序数字盘 · 可切字母+符号增强口令"),
                               fk_fbody(11), c->pin_err[0] ? FK_RED : FK_TEXT_SEC,
                               inner_w - 24 * sc);

    if (!pp) {
        /* 3A. Mode switch toggle bar (cursor 12, height 34px) */
        bool sw_sel = (c->pin_cursor == 12);
        lv_obj_t *sw = fk_box(c->body, inner_w, 34 * sc,
                              sw_sel ? FK_PURPLE_BG : FK_BG_CARD_ALT,
                              sw_sel ? FK_PURPLE : FK_BORDER, sw_sel ? (2 * sc) : sc, 8 * sc);
        lv_obj_set_flex_flow(sw, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(sw, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(sw, "[切换] 字母+数字+符号增强口令 (6~24位)", fk_fbody(12),
               sw_sel ? FK_PURPLE : FK_TEXT_SEC, 0);

        /* 4A. Full-screen 3x4 giant shuffled keypad (4 rows x 79px + 3x8px gaps = 340px) */
        lv_obj_t *grid = lv_obj_create(c->body);
        lv_obj_remove_style_all(grid);
        lv_obj_set_size(grid, inner_w, 344 * sc);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(grid, 8 * sc, 0);
        lv_obj_set_style_pad_column(grid, 9 * sc, 0);
        lv_obj_set_scrollable(grid, false);

        int cell_w = (inner_w - 18 * sc) / 3;
        int cell_h = 79 * sc;
        for (int i = 0; i < 12; i++) {
            bool sel = (i == c->pin_cursor);
            uint32_t bg = sel ? FK_BG_SEL_CYAN : FK_BG_CARD;
            uint32_t bd = sel ? FK_CYAN : FK_BORDER;
            uint32_t tc = FK_TEXT_PRI;
            char ktxt[16];
            if (i < 10) {
                snprintf(ktxt, sizeof(ktxt), "%u", (unsigned)c->pin_map[i]);
            } else if (i == 10) {
                snprintf(ktxt, sizeof(ktxt), "退格");
                if (!sel) bg = FK_AMBER_BG;
                tc = FK_AMBER;
                if (!sel) bd = 0x5C4018U;
            } else {
                snprintf(ktxt, sizeof(ktxt), "确认");
                if (!sel) bg = FK_GREEN_BG;
                tc = FK_GREEN;
                if (!sel) bd = 0x1D5C3AU;
            }
            lv_obj_t *btn = fk_box(grid, cell_w, cell_h, bg, bd, sel ? (2 * sc) : sc, 0);
            lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            fk_lbl(btn, ktxt, (i < 10) ? fk_fdisplay(28) : fk_ftitle(16), tc, 0);
        }
    } else {
        /* 3B. Charset tab switcher row + [数字盘] toggle (cursor 0..4, height 36px) */
        static const char *const k_tab_lbl[5] = { "a-z", "A-Z", "0-9", "!@#", "数字盘" };
        lv_obj_t *trow = lv_obj_create(c->body);
        lv_obj_remove_style_all(trow);
        lv_obj_set_size(trow, inner_w, 36 * sc);
        lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(trow, false);

        int tw = (inner_w - 20 * sc) / 5;
        for (int ti = 0; ti < 5; ti++) {
            bool cur_sel = (c->pin_cursor == ti);
            bool tab_act = (ti < 4 && ti == c->pin_charset_tab);
            uint32_t bg = cur_sel ? FK_BG_SEL_CYAN : (tab_act ? FK_PURPLE_BG : FK_BG_CARD);
            uint32_t bd = cur_sel ? FK_CYAN : (tab_act ? FK_PURPLE : FK_BORDER);
            uint32_t tc = (ti == 4) ? FK_ACCENT : (tab_act ? FK_PURPLE : FK_TEXT_PRI);
            lv_obj_t *tb = fk_box(trow, tw, 34 * sc, bg, bd, (cur_sel || tab_act) ? (2 * sc) : sc, 8 * sc);
            lv_obj_set_flex_flow(tb, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(tb, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            fk_lbl(tb, k_tab_lbl[ti], fk_ftitle(12), tc, 0);
        }

        /* 4B. High-density 6-column tactile keyboard grid (height 280px, 52x52px+ cells) */
        const char *charset = k_fk_pp_sets[c->pin_charset_tab & 3];
        int nchars = (int)strlen(charset);
        lv_obj_t *grid = lv_obj_create(c->body);
        lv_obj_remove_style_all(grid);
        lv_obj_set_size(grid, inner_w, 280 * sc);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(grid, 5 * sc, 0);
        lv_obj_set_style_pad_column(grid, 4 * sc, 0);
        lv_obj_set_scrollable(grid, false);

        int cols = (nchars <= 13) ? 5 : 6;
        int cell_w = (inner_w - (cols - 1) * 4 * sc) / cols; /* 52px for 6 cols, 64px for 5 cols */
        int rows = (nchars + cols - 1) / cols;
        int cell_h = (280 * sc - (rows - 1) * 5 * sc) / rows;
        if (cell_h < 52 * sc) cell_h = 52 * sc;
        if (cell_h > 88 * sc) cell_h = 88 * sc;

        for (int i = 0; i < nchars; i++) {
            bool sel = (c->pin_cursor == 5 + i);
            char sym[2] = { charset[i], '\0' };
            lv_obj_t *btn = fk_box(grid, cell_w, cell_h,
                                   sel ? FK_BG_SEL_CYAN : FK_BG_CARD,
                                   sel ? FK_CYAN : FK_BORDER,
                                   sel ? (2 * sc) : sc, 9 * sc);
            lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            fk_lbl(btn, sym, fk_ftitle(nchars <= 13 ? 22 : 18), sel ? FK_CYAN : FK_TEXT_PRI, 0);
        }

        /* 5B. Bottom full-width oversized [退格] & [确认] action bar (height 58px) */
        lv_obj_t *arow = lv_obj_create(c->body);
        lv_obj_remove_style_all(arow);
        lv_obj_set_size(arow, inner_w, 58 * sc);
        lv_obj_set_flex_flow(arow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(arow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(arow, false);

        int aw = (inner_w - 8 * sc) / 2;
        bool del_sel = (c->pin_cursor == 5 + nchars);
        bool ok_sel  = (c->pin_cursor == 5 + nchars + 1);
        lv_obj_t *db = fk_box(arow, aw, 56 * sc,
                              del_sel ? FK_BG_SEL_CYAN : FK_AMBER_BG,
                              del_sel ? FK_CYAN : FK_AMBER, 2 * sc, 10 * sc);
        lv_obj_set_flex_flow(db, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(db, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(db, "退格删除", fk_ftitle(16), FK_AMBER, 0);

        lv_obj_t *ob = fk_box(arow, aw, 56 * sc,
                              ok_sel ? FK_BG_SEL_CYAN : FK_GREEN_BG,
                              ok_sel ? FK_CYAN : FK_GREEN, 2 * sc, 10 * sc);
        lv_obj_set_flex_flow(ob, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ob, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(ob, "确认提交", fk_ftitle(16), FK_GREEN, 0);
    }

    fk_set_nav(c, "1 <", "2 >", "3 选择", FK_CYAN_BG, FK_CYAN,
               c->pin_len > 0U ? "4 退格" : "4 返回", FK_BG_CARD, FK_TEXT_SEC);
}

static void fk_render_dashboard(fido_ui_ctx_t *c, int inner_w, int sc)
{
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    uint8_t rk_n = c->vault.plain.rk_count;
    uint8_t totp_n = c->vault.plain.totp_count;
    int static_n = fk_count_used_static_slots(&c->vault);
    uint32_t pv_n = (c->pv && c->pv->loaded) ? c->pv->count : 0U;
    uint32_t signs = c->vault.plain.global_sign_count;
    xSemaphoreGive(c->vault_mtx);

    /* 1. Hero Shield Card (136px) */
    lv_obj_t *hero = fk_box(c->body, inner_w, 136 * sc, FK_BG_CARD_ALT, FK_ACCENT, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(hero, 12 * sc, 0);
    lv_obj_set_style_pad_ver(hero, 10 * sc, 0);
    lv_obj_set_style_pad_row(hero, 7 * sc, 0);
    c->hero_card = hero;

    c->hero_title_lbl = fk_lbl(hero, "FIDO2 / CTAP2.1 就绪", fk_ftitle(20), FK_GREEN, inner_w - 24 * sc);

    /* Protocol & isolation badge row */
    lv_obj_t *brow = lv_obj_create(hero);
    lv_obj_remove_style_all(brow);
    lv_obj_set_size(brow, inner_w - 24 * sc, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(brow, 5 * sc, 0);
    lv_obj_set_scrollable(brow, false);
    fk_pill(brow, "CTAP2.1", FK_CYAN_BG, FK_CYAN, sc);
    fk_pill(brow, "hmac-secret", FK_PURPLE_BG, FK_PURPLE, sc);
    fk_pill(brow, "HID键盘", FK_GREEN_BG, FK_GREEN, sc);
    fk_pill(brow, "串口已锁", FK_AMBER_BG, FK_AMBER, sc);

    /* 3 equal-width live metric tiles: Passkeys / Account Passwords / OTP */
    lv_obj_t *mrow = lv_obj_create(hero);
    lv_obj_remove_style_all(mrow);
    lv_obj_set_size(mrow, inner_w - 24 * sc, 52 * sc);
    lv_obj_set_flex_flow(mrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(mrow, 7 * sc, 0);
    lv_obj_set_scrollable(mrow, false);

    int tile_w = (inner_w - 24 * sc - 14 * sc) / 3;
    char m_val[3][16];
    snprintf(m_val[0], sizeof(m_val[0]), "%u/%u", (unsigned)rk_n, (unsigned)FIDO_VAULT_MAX_RK);
    snprintf(m_val[1], sizeof(m_val[1]), "%lu/%u", (unsigned long)pv_n, (unsigned)FIDO_PASSVAULT_MAX);
    snprintf(m_val[2], sizeof(m_val[2]), "%u/%u", (unsigned)totp_n, (unsigned)FIDO_VAULT_MAX_TOTP);
    const char *m_lbl[3] = { "通行密钥", "账户密码", "验证码" };
    const uint32_t m_col[3] = { FK_ACCENT, FK_CYAN, FK_GREEN };

    for (int i = 0; i < 3; i++) {
        lv_obj_t *t = fk_box(mrow, tile_w, 50 * sc, FK_BG_HDR, FK_BORDER, sc, 0);
        lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(t, 2 * sc, 0);
        fk_lbl(t, m_val[i], fk_fdisplay(18), m_col[i], 0);
        fk_lbl(t, m_lbl[i], fk_fbody(10), FK_TEXT_SEC, 0);
    }

    /* 2. Six full-width 74px action cards (sliding window of 5 visible cards = 398px) */
    char sub0[144], sub1[112], sub2[112], sub3[112], sub4[112];
    snprintf(sub0, sizeof(sub0), "签名 %lu 次 · 上次: %s",
             (unsigned long)signs, c->last_rp_id[0] ? c->last_rp_id : "待命");
    snprintf(sub1, sizeof(sub1), "已存 %lu/64 账号 · 账号->Tab->密码->回车", (unsigned long)pv_n);
    snprintf(sub2, sizeof(sub2), "已存 %u 账户 · USB 键盘一键键入", (unsigned)totp_n);
    snprintf(sub3, sizeof(sub3), "已启用 %d/8 槽 · 32 位高熵密码", static_n);
    snprintf(sub4, sizeof(sub4), "已存 %u/16 条 · credProtect 与删除", (unsigned)rk_n);

    const char *titles[6] = {
        "01 // FIDO2 待命状态",
        "02 // 账户密码库",
        "03 // TOTP · HOTP",
        "04 // 静态密码槽",
        "05 // FIDO2 通行密钥",
        "06 // 安全中心与备份",
    };
    const char *subs[6] = {
        sub0, sub1, sub2, sub3, sub4,
        "修改口令 · 纸质恢复码 · 销毁重置",
    };
    const uint32_t accs[6] = { FK_GREEN, FK_CYAN, FK_ACCENT, FK_PURPLE, FK_CYAN, FK_AMBER };

    if (c->menu_idx < 0) c->menu_idx = 0;
    if (c->menu_idx >= 6) c->menu_idx = 5;
    int win_start = (c->menu_idx >= 5) ? 1 : 0;
    for (int i = win_start; i < win_start + 5; i++) {
        fk_menu_card(c->body, inner_w, 74 * sc, sc,
                     (i == c->menu_idx), accs[i],
                     titles[i], subs[i], ">",
                     (i == c->menu_idx) ? accs[i] : FK_TEXT_MUTED);
    }

    fk_set_nav(c, "1 UP", "2 DN", "3 进入", FK_CYAN_BG, FK_CYAN, "4 锁屏", FK_RED_BG, FK_RED);
}

static void fk_render_passvault_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int cnt = (c->pv && c->pv->loaded) ? (int)c->pv->count : 0;
    if (cnt > (int)FIDO_PASSVAULT_MAX) cnt = (int)FIDO_PASSVAULT_MAX;
    fido_pw_entry_t *snap = NULL;
    if (cnt > 0) {
        snap = (fido_pw_entry_t *)malloc((size_t)cnt * sizeof(fido_pw_entry_t));
        if (snap) memcpy(snap, c->pv->entries, (size_t)cnt * sizeof(fido_pw_entry_t));
        else cnt = 0;
    }
    xSemaphoreGive(c->vault_mtx);

    int total_rows = cnt + 4; /* [0..cnt-1] accounts, +0 Import, +1 New, +2 Export, +3 Restore */
    if (c->pw_cursor < 0) c->pw_cursor = 0;
    if (c->pw_cursor >= total_rows) c->pw_cursor = total_rows - 1;
    if (cnt > 0) {
        if (c->pw_cursor < cnt) c->pw_active_idx = c->pw_cursor;
        if (c->pw_active_idx >= cnt) c->pw_active_idx = cnt - 1;
        if (c->pw_active_idx < 0) c->pw_active_idx = 0;
    } else {
        c->pw_active_idx = -1;
    }

    /* 1. Top 156px Focused Account Card */
    lv_obj_t *hero = fk_box(c->body, inner_w, 156 * sc, FK_BG_CARD_ALT, FK_CYAN, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(hero, 14 * sc, 0);
    lv_obj_set_style_pad_ver(hero, 10 * sc, 0);
    lv_obj_set_style_pad_row(hero, 6 * sc, 0);

    if (cnt == 0 || c->pw_active_idx < 0) {
        fk_lbl(hero, "离线硬件账户密码库 (0/64)", fk_ftitle(18), FK_CYAN, inner_w - 28 * sc);
        fk_lbl(hero,
               "免插件自动填表登录（账号 -> Tab -> 密码 -> 回车）。\n"
               "支持导入 Chrome/Edge/Bitwarden CSV 或管道符 TXT（导入后自动全零覆写销毁明文），并支持跨设备加密备份。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);
    } else {
        const fido_pw_entry_t *cur = &snap[c->pw_active_idx];
        lv_obj_t *trow = lv_obj_create(hero);
        lv_obj_remove_style_all(trow);
        lv_obj_set_size(trow, inner_w - 28 * sc, 28 * sc);
        lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(trow, false);

        lv_obj_t *sl = fk_lbl(trow, cur->site, fk_ftitle(20), FK_TEXT_PRI, inner_w - 118 * sc);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        lv_obj_set_height(sl, 26 * sc);

        if (cur->note[0]) {
            fk_pill(trow, cur->note, FK_PURPLE_BG, FK_PURPLE, sc);
        } else {
            char idx_pill[32];
            snprintf(idx_pill, sizeof(idx_pill), "#%d/%d", c->pw_active_idx + 1, cnt);
            fk_pill(trow, idx_pill, FK_CYAN_BG, FK_CYAN, sc);
        }

        char uline[96];
        snprintf(uline, sizeof(uline), "账号：%s", cur->username[0] ? cur->username : "(无用户名)");
        lv_obj_t *ul = fk_lbl(hero, uline, fk_ftitle(13), FK_CYAN, inner_w - 28 * sc);
        lv_label_set_long_mode(ul, LV_LABEL_LONG_DOT);
        lv_obj_set_height(ul, 18 * sc);

        char mline[96];
        snprintf(mline, sizeof(mline), "密码：•••••••••••• (%u 位 · 回车:%s)",
                 (unsigned)strlen(cur->password), cur->append_enter ? "开" : "关");
        fk_lbl(hero, mline, fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        lv_obj_t *hint = fk_box(hero, inner_w - 28 * sc, 30 * sc, FK_GREEN_BG, FK_GREEN, sc, 6 * sc);
        lv_obj_set_flex_flow(hint, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(hint, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(hint, "KEY3 打开自动填表 / 查看菜单", fk_ftitle(12), FK_GREEN, 0);
    }

    /* 2. Lower 374px Account & Action List (sliding window of 5 rows x 60px + 4*7px = 328px) */
    const int win_cap = 5;
    int win_start = 0;
    if (total_rows > win_cap) {
        win_start = c->pw_cursor - 2;
        if (win_start < 0) win_start = 0;
        if (win_start > total_rows - win_cap) win_start = total_rows - win_cap;
    }
    int win_end = win_start + win_cap;
    if (win_end > total_rows) win_end = total_rows;

    for (int i = win_start; i < win_end; i++) {
        bool sel = (i == c->pw_cursor);
        if (i < cnt) {
            char rs[160];
            snprintf(rs, sizeof(rs), "%s · %u 位 · 回车:%s",
                     snap[i].username[0] ? snap[i].username : "(无用户名)",
                     (unsigned)strlen(snap[i].password),
                     snap[i].append_enter ? "开" : "关");
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_CYAN,
                         snap[i].site, rs, ">", sel ? FK_CYAN : FK_TEXT_MUTED);
        } else if (i == cnt) {
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_GREEN,
                         "加密导入并销毁 pw_import.txt / .csv",
                         "兼容 Chrome/Edge/Bitwarden CSV 与管道 TXT · 自动覆写销毁",
                         "导入", FK_GREEN);
        } else if (i == cnt + 1) {
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_ACCENT,
                         "新建 20 位强密码账号",
                         "使用硬件熵池生成无偏 20 位强密码并存入 passvault.bin",
                         "+新建", FK_ACCENT);
        } else if (i == cnt + 2) {
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_PURPLE,
                         "导出跨设备加密备份 passvault.enc",
                         "优先写入 TF 卡 · Argon2id + AES-256-GCM（不绑本机 UID）",
                         "备份", FK_PURPLE);
        } else {
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_AMBER,
                         "从加密备份恢复 passvault.enc",
                         "查找 TF/Flash 备份 · 用当前主 PIN 解密合并导入",
                         "恢复", FK_AMBER);
        }
    }

    if (snap) {
        mbedtls_platform_zeroize(snap, (size_t)cnt * sizeof(fido_pw_entry_t));
        free(snap);
    }

    const char *k3_lbl = (c->pw_cursor < cnt) ? "3 操作"
                       : (c->pw_cursor == cnt) ? "3 导入"
                       : (c->pw_cursor == cnt + 1) ? "3 新建"
                       : (c->pw_cursor == cnt + 2) ? "3 备份" : "3 恢复";
    fk_set_nav(c, "1 UP", "2 DN", k3_lbl, FK_CYAN_BG, FK_CYAN, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
}

static void fk_render_pw_actions_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    fido_pw_entry_t cur;
    memset(&cur, 0, sizeof(cur));
    bool ok = false;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    if (c->pv && c->pv->loaded && c->pw_active_idx >= 0 && (uint32_t)c->pw_active_idx < c->pv->count) {
        cur = c->pv->entries[c->pw_active_idx];
        ok = true;
    }
    xSemaphoreGive(c->vault_mtx);
    if (!ok) {
        c->view = FK_VIEW_PASSVAULT;
        fk_render_passvault_page(c, inner_w, sc);
        return;
    }

    /* Compact 66px summary header + 6 full-width 69px action cards (66 + 6*69 + 6*7 = 522px <= 546px) */
    lv_obj_t *top = fk_box(c->body, inner_w, 66 * sc, FK_BG_CARD_ALT, FK_CYAN, 2 * sc, 0);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_hor(top, 12 * sc, 0);
    lv_obj_set_style_pad_row(top, 3 * sc, 0);
    fk_lbl(top, cur.site, fk_ftitle(16), FK_CYAN, inner_w - 24 * sc);
    char tsub[160];
    snprintf(tsub, sizeof(tsub), "账号：%s · %u 位 · 回车:%s",
             cur.username[0] ? cur.username : "(无)",
             (unsigned)strlen(cur.password),
             cur.append_enter ? "开" : "关");
    lv_obj_t *tsl = fk_lbl(top, tsub, fk_fbody(11), FK_TEXT_SEC, inner_w - 24 * sc);
    lv_label_set_long_mode(tsl, LV_LABEL_LONG_DOT);
    lv_obj_set_height(tsl, 16 * sc);

    const char *acts[6] = {
        "01 // 一键自动登录（账号->Tab->密码->回车）",
        "02 // 仅通过 USB 键盘键入账号",
        "03 // 仅通过 USB 键盘键入密码",
        "04 // 屏幕明文查看（5 秒自动隐藏）",
        cur.append_enter ? "05 // 切换末尾回车（当前：开启）" : "05 // 切换末尾回车（当前：关闭）",
        "06 // 删除此账号（需二次确认）",
    };
    const char *asubs[6] = {
        "将电脑光标点入账号输入框后按 KEY3 自动完成登录",
        "仅发送用户名字符串（不发 Tab 与回车）",
        cur.append_enter ? "仅发送密码字符串并自动按 Enter" : "仅发送密码字符串（不回车）",
        "防肩窥限时 5 秒显示，超时或按任意键立即擦除",
        "切换一键登录及键入密码后是否自动按下 Enter",
        "从加密 passvault.bin 中永久移除此账号记录",
    };
    const uint32_t acols[6] = { FK_GREEN, FK_CYAN, FK_ACCENT, FK_AMBER, FK_PURPLE, FK_RED };

    if (c->pw_act_idx < 0) c->pw_act_idx = 0;
    if (c->pw_act_idx >= 6) c->pw_act_idx = 5;
    for (int i = 0; i < 6; i++) {
        fk_menu_card(c->body, inner_w, 69 * sc, sc, i == c->pw_act_idx, acols[i],
                     acts[i], asubs[i], ">", i == c->pw_act_idx ? acols[i] : FK_TEXT_MUTED);
    }
    mbedtls_platform_zeroize(&cur, sizeof(cur));
    fk_set_nav(c, "1 UP", "2 DN", "3 执行", FK_GREEN_BG, FK_GREEN, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
}

static void fk_render_pw_reveal_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    fido_pw_entry_t cur;
    memset(&cur, 0, sizeof(cur));
    bool ok = false;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    if (c->pv && c->pv->loaded && c->pw_active_idx >= 0 && (uint32_t)c->pw_active_idx < c->pv->count) {
        cur = c->pv->entries[c->pw_active_idx];
        ok = true;
    }
    xSemaphoreGive(c->vault_mtx);
    if (!ok) {
        c->view = FK_VIEW_PASSVAULT;
        fk_render_passvault_page(c, inner_w, sc);
        return;
    }

    lv_obj_t *warn = fk_box(c->body, inner_w, 90 * sc, FK_AMBER_BG, FK_AMBER, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(warn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(warn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_hor(warn, 14 * sc, 0);
    lv_obj_set_style_pad_row(warn, 4 * sc, 0);
    lv_obj_t *whdr = lv_obj_create(warn);
    lv_obj_remove_style_all(whdr);
    lv_obj_set_size(whdr, inner_w - 28 * sc, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(whdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(whdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(whdr, 6 * sc, 0);
    lv_obj_set_scrollable(whdr, false);
    fk_lbl(whdr, UI_ICON_SHIELD, fk_ficon(14), FK_AMBER, 0);
    fk_lbl(whdr, "防肩窥临时明文查看", fk_ftitle(16), FK_AMBER, inner_w - 52 * sc);
    fk_lbl(warn, "5 秒倒计时结束或按任意实体键将立即清空屏幕并擦除缓存！", fk_fbody(12), FK_TEXT_PRI, inner_w - 28 * sc);

    lv_obj_t *card = fk_box(c->body, inner_w, 336 * sc, FK_BG_CARD_ALT, FK_CYAN, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_hor(card, 16 * sc, 0);
    lv_obj_set_style_pad_ver(card, 14 * sc, 0);

    fk_lbl(card, cur.site, fk_ftitle(20), FK_CYAN, inner_w - 32 * sc);

    fk_lbl(card, "账号 / 用户名", fk_fbody(11), FK_TEXT_MUTED, 0);
    c->reveal_user_lbl = fk_lbl(card, cur.username[0] ? cur.username : "(无)",
                                fk_ftitle(15), FK_TEXT_PRI, inner_w - 32 * sc);

    fk_lbl(card, "明文密码", fk_fbody(11), FK_TEXT_MUTED, 0);
    lv_obj_t *pwbox = fk_box(card, inner_w - 32 * sc, 108 * sc, FK_BG_HDR, FK_AMBER, sc, 10 * sc);
    lv_obj_set_flex_flow(pwbox, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pwbox, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(pwbox, 10 * sc, 0);
    c->reveal_pw_lbl = fk_lbl(pwbox, cur.password, fk_ftitle(17), FK_GREEN, inner_w - 52 * sc);

    c->reveal_cd_lbl = fk_lbl(card, "自动隐藏倒计时：5 秒", fk_fbody(12), FK_AMBER, inner_w - 32 * sc);
    c->reveal_cd_max_w = inner_w - 32 * sc;
    lv_obj_t *tr = fk_box(card, c->reveal_cd_max_w, 10 * sc, FK_BG_MAIN, 0, 0, 5 * sc);
    c->reveal_cd_fill = fk_box(tr, c->reveal_cd_max_w, 10 * sc, FK_AMBER, 0, 0, 5 * sc);

    lv_obj_t *hide_btn = fk_box(c->body, inner_w, 96 * sc, FK_RED_BG, FK_RED, 2 * sc, 10 * sc);
    lv_obj_set_flex_flow(hide_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hide_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    fk_lbl(hide_btn, "按任意实体键立即隐藏并清屏", fk_ftitle(15), FK_RED, 0);

    mbedtls_platform_zeroize(&cur, sizeof(cur));
    fk_set_nav(c, "1 隐藏", "2 隐藏", "3 隐藏", FK_RED_BG, FK_RED, "4 隐藏", FK_RED_BG, FK_RED);
}

static void fk_render_totp_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int cnt = (int)c->vault.plain.totp_count;
    fido_totp_entry_t list[FIDO_VAULT_MAX_TOTP];
    if (cnt > (int)FIDO_VAULT_MAX_TOTP) cnt = (int)FIDO_VAULT_MAX_TOTP;
    if (cnt > 0) memcpy(list, c->vault.plain.totp, (size_t)cnt * sizeof(fido_totp_entry_t));
    xSemaphoreGive(c->vault_mtx);

    int total_rows = cnt + 2; /* [0..cnt-1] accounts, [cnt]=Import, [cnt+1]=Delete */
    if (c->totp_cursor < 0) c->totp_cursor = 0;
    if (c->totp_cursor >= total_rows) c->totp_cursor = total_rows - 1;
    if (cnt > 0) {
        if (c->totp_cursor < cnt) c->totp_active_idx = c->totp_cursor;
        if (c->totp_active_idx >= cnt) c->totp_active_idx = cnt - 1;
        if (c->totp_active_idx < 0) c->totp_active_idx = 0;
    } else {
        c->totp_active_idx = -1;
    }

    /* 1. Top 186px Hero Authenticator Card */
    lv_obj_t *hero = fk_box(c->body, inner_w, 186 * sc, FK_BG_CARD_ALT, FK_ACCENT, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(hero, 14 * sc, 0);
    lv_obj_set_style_pad_ver(hero, 10 * sc, 0);
    lv_obj_set_style_pad_row(hero, 6 * sc, 0);

    if (cnt == 0) {
        fk_lbl(hero, "离线动态验证码 (TOTP / HOTP)", fk_ftitle(16), FK_ACCENT, inner_w - 28 * sc);
        fk_lbl(hero, "--- ---", fk_ftitle(36), FK_TEXT_MUTED, inner_w - 28 * sc);
        fk_lbl(hero,
               "在 1:/fido/totp_import.txt 或 0:/fido/totp_import.txt\n"
               "放入 otpauth://totp/... / otpauth://hotp/... 或管道行，\n"
               "选下方导入后将自动全零覆写销毁明文文件。",
               fk_fbody(11), FK_TEXT_SEC, inner_w - 28 * sc);
    } else {
        const fido_totp_entry_t *cur = &list[c->totp_active_idx];
        lv_obj_t *trow = lv_obj_create(hero);
        lv_obj_remove_style_all(trow);
        lv_obj_set_size(trow, inner_w - 28 * sc, 24 * sc);
        lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(trow, false);

        char hname[128];
        snprintf(hname, sizeof(hname), "%s · %s", cur->issuer, cur->account);
        lv_obj_t *nl = fk_lbl(trow, hname, fk_ftitle(14), FK_TEXT_PRI, inner_w - 118 * sc);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        lv_obj_set_height(nl, 20 * sc);

        char mtag[32];
        if (cur->is_hotp) {
            snprintf(mtag, sizeof(mtag), "HOTP #%llu", (unsigned long long)cur->counter);
            fk_pill(trow, mtag, FK_PURPLE_BG, FK_PURPLE, sc);
        } else {
            snprintf(mtag, sizeof(mtag), "TOTP %lus", (unsigned long)(cur->period ? cur->period : 30U));
            fk_pill(trow, mtag, FK_CYAN_BG, FK_ACCENT, sc);
        }

        c->totp_code_lbl = fk_lbl(hero, "000 000", fk_fdisplay(38), FK_GREEN, inner_w - 28 * sc);
        c->totp_rem_lbl = fk_lbl(hero, "正在计算...", fk_fbody(11), FK_TEXT_SEC, inner_w - 28 * sc);

        c->totp_bar_max_w = inner_w - 28 * sc;
        lv_obj_t *tr = fk_box(hero, c->totp_bar_max_w, 10 * sc, FK_BG_MAIN, 0, 0, 5 * sc);
        c->totp_bar_fill = fk_box(tr, c->totp_bar_max_w, 10 * sc, FK_GREEN, 0, 0, 5 * sc);

        lv_obj_t *hint = fk_box(hero, inner_w - 28 * sc, 28 * sc, FK_GREEN_BG, FK_GREEN, sc, 6 * sc);
        lv_obj_set_flex_flow(hint, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(hint, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(hint, "KEY3 一键通过 USB 键盘键入到电脑", fk_ftitle(12), FK_GREEN, 0);

        fk_update_totp_live(c);
    }

    /* 2. Lower 344px Account & Action List (window of 5 rows x 60px + 4*7px = 328px) */
    const int win_cap = 5;
    int win_start = 0;
    if (total_rows > win_cap) {
        win_start = c->totp_cursor - 2;
        if (win_start < 0) win_start = 0;
        if (win_start > total_rows - win_cap) win_start = total_rows - win_cap;
    }
    int win_end = win_start + win_cap;
    if (win_end > total_rows) win_end = total_rows;

    for (int i = win_start; i < win_end; i++) {
        bool sel = (i == c->totp_cursor);
        if (i < cnt) {
            char rt[112], rs[96];
            snprintf(rt, sizeof(rt), "%s · %s", list[i].issuer, list[i].account);
            if (list[i].is_hotp) {
                snprintf(rs, sizeof(rs), "HOTP 计数器 #%llu · %u 位 · 按 KEY3 键入",
                         (unsigned long long)list[i].counter, (unsigned)list[i].digits);
            } else {
                snprintf(rs, sizeof(rs), "TOTP %lus · %u 位 · 按 KEY3 键入到电脑",
                         (unsigned long)(list[i].period ? list[i].period : 30U), (unsigned)list[i].digits);
            }
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel,
                         list[i].is_hotp ? FK_PURPLE : FK_ACCENT,
                         rt, rs, list[i].is_hotp ? "HOTP" : "TOTP",
                         list[i].is_hotp ? FK_PURPLE : FK_ACCENT);
        } else if (i == cnt) {
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_GREEN,
                         "导入并销毁 totp_import.txt",
                         "支持 otpauth://totp|hotp 与管道格式 · 自动覆写销毁明文",
                         "导入", FK_GREEN);
        } else {
            char dsub[112];
            if (cnt > 0 && c->totp_active_idx >= 0) {
                snprintf(dsub, sizeof(dsub), "目标：%s · %s（需二次确认）",
                         list[c->totp_active_idx].issuer, list[c->totp_active_idx].account);
            } else {
                snprintf(dsub, sizeof(dsub), "当前无已存账户可删除");
            }
            fk_menu_card(c->body, inner_w, 60 * sc, sc, sel, FK_RED,
                         "删除当前选中账户", dsub, "删除", FK_RED);
        }
    }

    mbedtls_platform_zeroize(list, sizeof(list));

    const char *k3_lbl = (c->totp_cursor < cnt) ? "3 键入码"
                       : (c->totp_cursor == cnt) ? "3 导入" : "3 删除";
    uint32_t k3_bg = (c->totp_cursor == cnt + 1) ? FK_RED_BG : FK_GREEN_BG;
    uint32_t k3_fg = (c->totp_cursor == cnt + 1) ? FK_RED : FK_GREEN;
    fk_set_nav(c, "1 UP", "2 DN", k3_lbl, k3_bg, k3_fg, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
}

static void fk_render_static_page(fido_ui_ctx_t *c, int inner_w, int sc)
{
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    fido_static_slot_t slots[FIDO_MAX_STATIC_SLOTS];
    memcpy(slots, c->vault.plain.static_slots, sizeof(slots));
    xSemaphoreGive(c->vault_mtx);

    if (c->static_idx < 0) c->static_idx = 0;
    if (c->static_idx >= (int)FIDO_MAX_STATIC_SLOTS) c->static_idx = (int)FIDO_MAX_STATIC_SLOTS - 1;
    const fido_static_slot_t *cur = &slots[c->static_idx];

    /* 1. Top 148px Current Slot Detail Card */
    lv_obj_t *hero = fk_box(c->body, inner_w, 148 * sc, FK_BG_CARD_ALT,
                            cur->used ? FK_PURPLE : FK_BORDER, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(hero, 14 * sc, 0);
    lv_obj_set_style_pad_ver(hero, 11 * sc, 0);
    lv_obj_set_style_pad_row(hero, 7 * sc, 0);

    char stitle[80];
    snprintf(stitle, sizeof(stitle), "槽位 #%d · %s",
             c->static_idx + 1, cur->used ? cur->label : "未配置");
    fk_lbl(hero, stitle, fk_ftitle(17), cur->used ? FK_PURPLE : FK_TEXT_SEC, inner_w - 28 * sc);

    lv_obj_t *prow = lv_obj_create(hero);
    lv_obj_remove_style_all(prow);
    lv_obj_set_size(prow, inner_w - 28 * sc, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(prow, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(prow, 6 * sc, 0);
    lv_obj_set_scrollable(prow, false);

    if (cur->used) {
        char b1[40];
        snprintf(b1, sizeof(b1), "%u 位高熵密码", (unsigned)cur->secret_len);
        fk_pill(prow, b1, FK_PURPLE_BG, FK_PURPLE, sc);
        fk_pill(prow, cur->append_enter ? "自动回车: 开" : "自动回车: 关",
                cur->append_enter ? FK_GREEN_BG : FK_BG_HDR,
                cur->append_enter ? FK_GREEN : FK_TEXT_SEC, sc);
        fk_pill(prow, "AES-256-GCM", FK_CYAN_BG, FK_CYAN, sc);

        fk_lbl(hero, "按 KEY3 打开槽位操作菜单：一键经 USB HID 键盘自动键入密码、重新生成、切换回车或清空。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);
    } else {
        fk_pill(prow, "空闲槽位", FK_BG_HDR, FK_TEXT_SEC, sc);
        fk_pill(prow, "32 位无偏 CSPRNG", FK_CYAN_BG, FK_CYAN, sc);
        fk_lbl(hero, "按 KEY3 立即使用硬件多源熵池一键生成 32 位高熵静态密码并加密落盘（自动开启末尾回车）。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);
    }

    /* 2. Lower 382px 8-Slot List (window of 5 rows x 68px + 4*7px = 368px) */
    const int win_cap = 5;
    int win_start = c->static_idx - 2;
    if (win_start < 0) win_start = 0;
    if (win_start > (int)FIDO_MAX_STATIC_SLOTS - win_cap) win_start = (int)FIDO_MAX_STATIC_SLOTS - win_cap;
    int win_end = win_start + win_cap;

    for (int i = win_start; i < win_end; i++) {
        bool sel = (i == c->static_idx);
        char rt[80], rs[96];
        if (slots[i].used) {
            snprintf(rt, sizeof(rt), "#%d  %s", i + 1, slots[i].label);
            snprintf(rs, sizeof(rs), "%u 位高熵 · 自动回车: %s · 按 KEY3 键入/管理",
                     (unsigned)slots[i].secret_len, slots[i].append_enter ? "开" : "关");
        } else {
            snprintf(rt, sizeof(rt), "#%d  未配置空槽位", i + 1);
            snprintf(rs, sizeof(rs), "按 KEY3 一键生成 32 位高熵随机密码");
        }
        fk_menu_card(c->body, inner_w, 68 * sc, sc, sel,
                     slots[i].used ? FK_PURPLE : FK_ACCENT,
                     rt, rs, slots[i].used ? "已用" : "+生成",
                     slots[i].used ? FK_GREEN : FK_TEXT_MUTED);
    }

    mbedtls_platform_zeroize(slots, sizeof(slots));
    fk_set_nav(c, "1 UP", "2 DN", cur->used ? "3 操作" : "3 生成",
               FK_PURPLE_BG, FK_PURPLE, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
}

static void fk_render_view(fido_ui_ctx_t *c)
{
    const int sc = c->sc;
    const int pad_x = 12 * sc;
    const int inner_w = (int)c->scr_w - pad_x * 2;

    c->hero_card = NULL;
    c->hero_title_lbl = NULL;
    c->totp_code_lbl = NULL;
    c->totp_rem_lbl = NULL;
    c->totp_bar_fill = NULL;
    c->standby_usb_lbl = NULL;
    c->standby_rp_lbl = NULL;
    c->pin_status_lbl = NULL;
    c->reveal_user_lbl = NULL;
    c->reveal_pw_lbl = NULL;
    c->reveal_cd_lbl = NULL;
    c->reveal_cd_fill = NULL;

    lv_obj_clean(c->body);
    fk_update_header(c);

    if (c->view == FK_VIEW_ONBOARD) {
        /* Top security architecture overview card (166px) */
        lv_obj_t *hero = fk_box(c->body, inner_w, 166 * sc, FK_BG_CARD_ALT, FK_ACCENT, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(hero, 14 * sc, 0);
        lv_obj_set_style_pad_ver(hero, 12 * sc, 0);
        lv_obj_set_style_pad_row(hero, 7 * sc, 0);
        fk_lbl(hero, "ArkEPass 硬件安全密钥", fk_ftitle(19), FK_ACCENT, inner_w - 28 * sc);
        lv_obj_t *pr = lv_obj_create(hero);
        lv_obj_remove_style_all(pr);
        lv_obj_set_size(pr, inner_w - 28 * sc, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(pr, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(pr, 5 * sc, 0);
        lv_obj_set_scrollable(pr, false);
        fk_pill(pr, "Argon2id 8M", FK_CYAN_BG, FK_CYAN, sc);
        fk_pill(pr, "AES-256-GCM", FK_GREEN_BG, FK_GREEN, sc);
        fk_pill(pr, "UID 绑定", FK_PURPLE_BG, FK_PURPLE, sc);
        fk_pill(pr, "串口硬隔离", FK_AMBER_BG, FK_AMBER, sc);
        fk_lbl(hero,
               "KDF: Argon2id (8 MiB × 3 轮 · 抗GPU)，支持纯数字与字母符号增强口令。\n"
               "集成 CTAP2.1 Passkey、64 账户密码库、TOTP/HOTP 与 8 槽静态高熵密码。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        /* 3 large 114px onboarding cards */
        const char *t[3] = {
            "1. 新建硬件密钥库 (推荐)",
            "2. 用离线纸质恢复码恢复",
            "3. 暂不创建并退出",
        };
        const char *s[3] = {
            "16 次物理按键熵采集 -> 设主 PIN -> 导出纸质备份",
            "输入 55 位 Base32+CRC16 纸质恢复码重建确定性密钥",
            "解锁串口/HTTP 隔离并恢复原 USB 工作模式",
        };
        const uint32_t ac[3] = { FK_GREEN, FK_ACCENT, FK_TEXT_SEC };
        for (int i = 0; i < 3; i++) {
            fk_menu_card(c->body, inner_w, 114 * sc, sc, i == c->menu_idx, ac[i],
                         t[i], s[i], ">", i == c->menu_idx ? ac[i] : FK_TEXT_MUTED);
        }
        fk_set_nav(c, "1 UP", "2 DN", "3 选择", FK_GREEN_BG, FK_GREEN, "4 退出", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_ENTROPY) {
        lv_obj_t *top = fk_box(c->body, inner_w, 134 * sc, FK_BG_CARD_ALT, FK_ACCENT, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(top, 14 * sc, 0);
        lv_obj_set_style_pad_ver(top, 12 * sc, 0);
        lv_obj_set_style_pad_row(top, 6 * sc, 0);
        fk_lbl(top, "步骤 1/3 · 物理按键熵采集", fk_ftitle(18), FK_ACCENT, inner_w - 28 * sc);
        fk_lbl(top,
               "请以自然、不规则的节奏随机按压 KEY1 / KEY2 / KEY3 共 16 次。\n"
               "系统将混合微秒级按压时间抖动、ADC 底噪与芯片唯一 ID 注入 SHA-256 熵池。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        lv_obj_t *mid = fk_box(c->body, inner_w, 268 * sc, FK_BG_CARD,
                               (c->entropy_taps % 2) ? FK_CYAN : FK_GREEN, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(mid, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(mid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(mid, 16 * sc, 0);
        lv_obj_set_style_pad_row(mid, 14 * sc, 0);

        char cnt_s[40];
        snprintf(cnt_s, sizeof(cnt_s), "%d / %d", c->entropy_taps, FK_ENTROPY_TARGET_TAPS);
        fk_lbl(mid, cnt_s, fk_fdisplay(38), FK_GREEN, 0);

        int bar_w = inner_w - 36 * sc;
        lv_obj_t *tr = fk_box(mid, bar_w, 20 * sc, FK_BG_MAIN, FK_BORDER, sc, 0);
        (void)fk_box(tr, (bar_w * c->entropy_taps) / FK_ENTROPY_TARGET_TAPS, 20 * sc, FK_GREEN, 0, 0, 0);

        char jit[96];
        snprintf(jit, sizeof(jit), "实时抖动: %llu us  ·  熵指纹: 0x%08lX",
                 (unsigned long long)c->entropy_last_dt, (unsigned long)c->entropy_mix_hash);
        fk_lbl(mid, jit, fk_fbody(12), FK_CYAN, inner_w - 36 * sc);

        lv_obj_t *pulse = fk_box(mid, bar_w, 42 * sc,
                                 (c->entropy_taps % 2) ? FK_CYAN_BG : FK_GREEN_BG,
                                 (c->entropy_taps % 2) ? FK_CYAN : FK_GREEN, sc, 0);
        lv_obj_set_flex_flow(pulse, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(pulse, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(pulse, 6 * sc, 0);
        if (c->entropy_taps > 0) {
            fk_lbl(pulse, UI_ICON_BOLT, fk_ficon(13), (c->entropy_taps % 2) ? FK_CYAN : FK_GREEN, 0);
        }
        fk_lbl(pulse, c->entropy_taps > 0 ? "已捕获微秒级真随机脉冲，继续按压..." : "等待首次按键脉冲...",
               fk_fbody(12), (c->entropy_taps % 2) ? FK_CYAN : FK_GREEN, 0);

        lv_obj_t *bot = fk_box(c->body, inner_w, 120 * sc, FK_BG_HDR, FK_BORDER, sc, 10 * sc);
        lv_obj_set_flex_flow(bot, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(bot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_hor(bot, 14 * sc, 0);
        lv_obj_set_style_pad_row(bot, 5 * sc, 0);
        fk_lbl(bot, "安全提示", fk_ftitle(13), FK_AMBER, 0);
        fk_lbl(bot, "采集满 16 次后自动进入乱序主 PIN 设置；所有密钥由 256-bit 主种子确定性派生，可凭纸质恢复码跨设备找回。",
               fk_fbody(11), FK_TEXT_SEC, inner_w - 28 * sc);

        fk_set_nav(c, "1 注入熵", "2 注入熵", "3 注入熵", FK_GREEN_BG, FK_GREEN, "4 取消", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_PIN) {
        fk_render_pin_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_RECOVERY_SHOW) {
        lv_obj_t *warn = fk_box(c->body, inner_w, 104 * sc, FK_AMBER_BG, FK_AMBER, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(warn, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(warn, 14 * sc, 0);
        lv_obj_set_style_pad_ver(warn, 10 * sc, 0);
        lv_obj_set_style_pad_row(warn, 5 * sc, 0);
        fk_lbl(warn, "离线纸质恢复码 (Base32 + CRC16)", fk_ftitle(16), FK_AMBER, inner_w - 28 * sc);
        fk_lbl(warn, "请用纸笔抄写并妥善离线保管，勿拍照联网！遗忘主 PIN 或 8 次自毁后可凭此码恢复全部密钥。",
               fk_fbody(12), FK_TEXT_PRI, inner_w - 28 * sc);

        char lines[4][32];
        memset(lines, 0, sizeof(lines));
        const char *src = c->rec_text;
        size_t slen = strlen(src), pos = 0;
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
        for (int li = 0; li < 4; li++) {
            lv_obj_t *lc = fk_box(c->body, inner_w, 80 * sc, FK_BG_CARD_ALT, FK_ACCENT, sc, 10 * sc);
            lv_obj_set_flex_flow(lc, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(lc, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(lc, 2 * sc, 0);
            char gidx[24];
            snprintf(gidx, sizeof(gidx), "第 %d / 4 行", li + 1);
            fk_lbl(lc, gidx, fk_fbody(10), FK_TEXT_MUTED, 0);
            fk_lbl(lc, lines[li][0] ? lines[li] : "-", fk_ftitle(20), FK_TEXT_PRI, 0);
        }

        lv_obj_t *ok = fk_box(c->body, inner_w, 64 * sc, FK_GREEN_BG, FK_GREEN, 2 * sc, 10 * sc);
        lv_obj_set_flex_flow(ok, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ok, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(ok, "KEY3 已妥善抄写，进入控制台", fk_ftitle(15), FK_GREEN, 0);

        fk_set_nav(c, "-", "-", "3 已备份", FK_GREEN_BG, FK_GREEN, "-", FK_BG_CARD, FK_TEXT_MUTED);

    } else if (c->view == FK_VIEW_RECOVERY_INPUT) {
        static const char k_b32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
        lv_obj_t *top = fk_box(c->body, inner_w, 128 * sc, FK_BG_CARD_ALT, FK_ACCENT, sc, 10 * sc);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(top, 12 * sc, 0);
        lv_obj_set_style_pad_ver(top, 10 * sc, 0);
        lv_obj_set_style_pad_row(top, 6 * sc, 0);

        char tbuf[64];
        snprintf(tbuf, sizeof(tbuf), "输入纸质恢复码 (%u / %u)",
                 (unsigned)c->rec_in_len, (unsigned)FK_RECOVERY_LEN);
        fk_lbl(top, tbuf, fk_ftitle(16), FK_ACCENT, inner_w - 24 * sc);

        char preview[40];
        size_t start = (c->rec_in_len > 20U) ? (c->rec_in_len - 20U) : 0U;
        size_t po = 0;
        for (size_t i = start; i < c->rec_in_len && po + 2U < sizeof(preview); i++) {
            if (i > start && (i % 4U) == 0U) preview[po++] = '-';
            preview[po++] = c->rec_in[i];
        }
        preview[po] = '\0';
        fk_lbl(top, po ? preview : "(逐位选择下方 A-Z / 2-7 字符)", fk_ftitle(18), FK_GREEN, inner_w - 24 * sc);
        fk_lbl(top, c->rec_err[0] ? c->rec_err : "输满 55 位自动校验 CRC16 并进入设 PIN",
               fk_fbody(11), c->rec_err[0] ? FK_RED : FK_TEXT_SEC, inner_w - 24 * sc);

        lv_obj_t *grid = lv_obj_create(c->body);
        lv_obj_remove_style_all(grid);
        lv_obj_set_size(grid, inner_w, 404 * sc);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(grid, 6 * sc, 0);
        lv_obj_set_style_pad_column(grid, 6 * sc, 0);
        lv_obj_set_scrollable(grid, false);

        int cw = (inner_w - 30 * sc) / 6;
        int ch = 61 * sc;
        for (int i = 0; i < 34; i++) {
            bool sel = (i == c->rec_char_idx);
            char sym[8];
            uint32_t bg = sel ? FK_BG_SEL_CYAN : FK_BG_CARD;
            uint32_t bd = sel ? FK_CYAN : FK_BORDER;
            uint32_t tc = FK_TEXT_PRI;
            if (i < 32) { sym[0] = k_b32[i]; sym[1] = '\0'; }
            else if (i == 32) { fk_str_copy(sym, sizeof(sym), "删"); tc = FK_AMBER; if (!sel) bg = FK_AMBER_BG; }
            else { fk_str_copy(sym, sizeof(sym), "OK"); tc = FK_GREEN; if (!sel) bg = FK_GREEN_BG; }
            lv_obj_t *cell = fk_box(grid, cw, ch, bg, bd, sel ? (2 * sc) : sc, 8 * sc);
            lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            fk_lbl(cell, sym, fk_ftitle(18), tc, 0);
        }
        fk_set_nav(c, "1 <", "2 >", "3 输入", FK_CYAN_BG, FK_CYAN,
                   c->rec_in_len > 0U ? "4 退格" : "4 返回", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_DASHBOARD) {
        fk_render_dashboard(c, inner_w, sc);

    } else if (c->view == FK_VIEW_PASSVAULT) {
        fk_render_passvault_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_PW_ACTIONS) {
        fk_render_pw_actions_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_PW_REVEAL) {
        fk_render_pw_reveal_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_STANDBY) {
        lv_obj_t *hero = fk_box(c->body, inner_w, 168 * sc, FK_BG_CARD_ALT, FK_GREEN, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(hero, 14 * sc, 0);
        lv_obj_set_style_pad_ver(hero, 12 * sc, 0);
        lv_obj_set_style_pad_row(hero, 8 * sc, 0);
        c->hero_card = hero;
        c->hero_title_lbl = fk_lbl(hero, "FIDO2 / CTAP2.1 就绪", fk_ftitle(20), FK_GREEN, inner_w - 28 * sc);

        c->standby_usb_lbl = fk_lbl(hero,
                                    usb_service_is_configured()
                                    ? "● USB 复合 HID 已枚举 (CTAPHID + Boot 键盘)"
                                    : "○ 请将通行证通过 USB-C 插入电脑或手机",
                                    fk_fbody(13), usb_service_is_configured() ? FK_TEXT_PRI : FK_AMBER,
                                    inner_w - 28 * sc);

        char lrp[112];
        snprintf(lrp, sizeof(lrp), "上次认证域名：%s", c->last_rp_id[0] ? c->last_rp_id : "等待浏览器/系统发起请求...");
        c->standby_rp_lbl = fk_lbl(hero, lrp, fk_fbody(12), FK_CYAN, inner_w - 28 * sc);

        lv_obj_t *caps = fk_box(c->body, inner_w, 214 * sc, FK_BG_CARD, FK_BORDER, sc, 12 * sc);
        lv_obj_set_flex_flow(caps, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(caps, 14 * sc, 0);
        lv_obj_set_style_pad_ver(caps, 12 * sc, 0);
        lv_obj_set_style_pad_row(caps, 8 * sc, 0);
        fk_lbl(caps, "已启用的硬件协议与安全特性", fk_ftitle(15), FK_ACCENT, inner_w - 28 * sc);
        fk_lbl(caps,
               "• FIDO2 / CTAP2.1 + U2F_V2 双栈硬件认证\n"
               "• RFC 6979 确定性 ECDSA P-256（杜绝 k 泄露）\n"
               "• hmac-secret 扩展（支持 Bitwarden/KeePassXC/LUKS）\n"
               "• credProtect 保护 + Chrome 原生凭证管理 (0x0A)\n"
               "• UART0 串口 CLI 与 HTTP 远程通道全面硬锁死",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        lv_obj_t *tip = fk_box(c->body, inner_w, 140 * sc, FK_BG_HDR, FK_BORDER, sc, 10 * sc);
        lv_obj_set_flex_flow(tip, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(tip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_hor(tip, 14 * sc, 0);
        lv_obj_set_style_pad_row(tip, 6 * sc, 0);
        fk_lbl(tip, "使用方式", fk_ftitle(14), FK_AMBER, 0);
        fk_lbl(tip, "保持本页或任意已解锁页面，当浏览器/Windows Hello 发起注册或登录时，本屏将瞬间弹出全屏防钓鱼确认窗，按 KEY3 实体键授权即可。",
               fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        fk_set_nav(c, "-", "-", "待命中", FK_GREEN_BG, FK_GREEN, "4 返回", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_TOTP) {
        fk_render_totp_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_STATIC) {
        fk_render_static_page(c, inner_w, sc);

    } else if (c->view == FK_VIEW_STATIC_MENU) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        fido_static_slot_t slot = c->vault.plain.static_slots[c->static_idx];
        xSemaphoreGive(c->vault_mtx);

        lv_obj_t *top = fk_box(c->body, inner_w, 132 * sc, FK_BG_CARD_ALT, FK_PURPLE, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(top, 14 * sc, 0);
        lv_obj_set_style_pad_ver(top, 12 * sc, 0);
        lv_obj_set_style_pad_row(top, 6 * sc, 0);
        char st[80], ss[160];
        snprintf(st, sizeof(st), "槽位 #%d · %s", c->static_idx + 1, slot.label);
        snprintf(ss, sizeof(ss), "%u 位高熵密码 · 末尾自动回车：%s\n请将电脑光标点入密码输入框后再执行键入。",
                 (unsigned)slot.secret_len, slot.append_enter ? "开启" : "关闭");
        fk_lbl(top, st, fk_ftitle(18), FK_PURPLE, inner_w - 28 * sc);
        fk_lbl(top, ss, fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        const char *acts[4] = {
            "1. USB 键盘一键键入密码",
            "2. 重新生成 32 位高熵密码",
            "3. 切换末尾自动回车",
            "4. 清空此槽位",
        };
        const char *asubs[4] = {
            "通过 HID Boot 键盘向主机光标位置输入密码",
            "使用多源真随机熵池覆盖生成全新 32 位高熵密码",
            slot.append_enter ? "当前：键入后自动按 Enter（点击切为关闭）" : "当前：仅键入字符不回车（点击切为开启）",
            "彻底清零并释放此密码槽（需二次确认）",
        };
        const uint32_t acols[4] = { FK_GREEN, FK_ACCENT, FK_AMBER, FK_RED };
        for (int i = 0; i < 4; i++) {
            fk_menu_card(c->body, inner_w, 92 * sc, sc, i == c->static_menu_idx, acols[i],
                         acts[i], asubs[i], ">", i == c->static_menu_idx ? acols[i] : FK_TEXT_MUTED);
        }
        mbedtls_platform_zeroize(&slot, sizeof(slot));
        fk_set_nav(c, "1 UP", "2 DN", "3 执行", FK_GREEN_BG, FK_GREEN, "4 返回", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_PASSKEYS) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int cnt = (int)c->vault.plain.rk_count;
        fido_rk_entry_t list[FIDO_VAULT_MAX_RK];
        if (cnt > (int)FIDO_VAULT_MAX_RK) cnt = (int)FIDO_VAULT_MAX_RK;
        if (cnt > 0) memcpy(list, c->vault.plain.rk, (size_t)cnt * sizeof(fido_rk_entry_t));
        xSemaphoreGive(c->vault_mtx);

        lv_obj_t *top = fk_box(c->body, inner_w, 104 * sc, FK_BG_CARD_ALT, FK_CYAN, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(top, 14 * sc, 0);
        lv_obj_set_style_pad_ver(top, 10 * sc, 0);
        lv_obj_set_style_pad_row(top, 5 * sc, 0);
        char pt[64];
        snprintf(pt, sizeof(pt), "常驻通行密钥管理 (%d / %u)", cnt, (unsigned)FIDO_VAULT_MAX_RK);
        fk_lbl(top, pt, fk_ftitle(16), FK_CYAN, inner_w - 28 * sc);
        fk_lbl(top, "支持 CTAP2.1 CredentialManagement (0x0A)，可在 Chrome/Edge 安全密钥设置中原生管理。",
               fk_fbody(11), FK_TEXT_SEC, inner_w - 28 * sc);

        if (cnt == 0) {
            lv_obj_t *empty = fk_box(c->body, inner_w, 424 * sc, FK_BG_CARD, FK_BORDER, sc, 12 * sc);
            lv_obj_set_flex_flow(empty, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(empty, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(empty, 18 * sc, 0);
            lv_obj_set_style_pad_row(empty, 10 * sc, 0);
            fk_lbl(empty, "暂无常驻 Passkey", fk_ftitle(18), FK_AMBER, 0);
            fk_lbl(empty, "当网站注册 Discoverable Credential (rk=true) 时自动保存在此；无状态普通凭证支持无限个网站。",
                   fk_fbody(12), FK_TEXT_SEC, inner_w - 36 * sc);
            fk_set_nav(c, "-", "-", "-", FK_BG_CARD, FK_TEXT_MUTED, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
        } else {
            if (c->rk_idx >= cnt) c->rk_idx = cnt - 1;
            if (c->rk_idx < 0) c->rk_idx = 0;

            const int win_cap = 5;
            int win_start = c->rk_idx - 2;
            if (win_start < 0) win_start = 0;
            if (cnt > win_cap && win_start > cnt - win_cap) win_start = cnt - win_cap;
            if (cnt <= win_cap) win_start = 0;
            int win_end = win_start + win_cap;
            if (win_end > cnt) win_end = cnt;

            for (int i = win_start; i < win_end; i++) {
                bool sel = (i == c->rk_idx);
                char rsub[160];
                snprintf(rsub, sizeof(rsub), "%s · 签名 %lu · CP%u%s",
                         list[i].user_name[0] ? list[i].user_name : "(无用户名)",
                         (unsigned long)list[i].sign_count,
                         (unsigned)(list[i].cred_protect ? list[i].cred_protect : 1U),
                         list[i].hmac_secret_enabled ? " · HMAC" : "");
                fk_menu_card(c->body, inner_w, 78 * sc, sc, sel, FK_CYAN,
                             list[i].rp_id[0] ? list[i].rp_id : "(unknown rp)",
                             rsub, "删", sel ? FK_RED : FK_TEXT_MUTED);
            }
            fk_set_nav(c, "1 UP", "2 DN", "3 删除", FK_RED_BG, FK_RED, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
        }
        mbedtls_platform_zeroize(list, sizeof(list));

    } else if (c->view == FK_VIEW_SETTINGS) {
        lv_obj_t *top = fk_box(c->body, inner_w, 134 * sc, FK_BG_CARD_ALT, FK_AMBER, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(top, 14 * sc, 0);
        lv_obj_set_style_pad_ver(top, 12 * sc, 0);
        lv_obj_set_style_pad_row(top, 6 * sc, 0);
        fk_lbl(top, "安全中心与离线备份", fk_ftitle(18), FK_AMBER, inner_w - 28 * sc);
        uint32_t a2_mib = fido_vault_get_argon2_mem_mib(&c->vault);
        uint32_t a2_it  = c->vault.hdr.kdf_iters ? c->vault.hdr.kdf_iters : FIDO_VAULT_ARGON2_DEFAULT_ITERS;
        char kdf_desc[224];
        snprintf(kdf_desc, sizeof(kdf_desc),
                 "KDF: Argon2id (%lu MiB × %lu 轮 · 抗GPU) + AES-256-GCM\n"
                 "当前口令模式：%s · 8 次错 PIN 自动覆写销毁 vault.bin。",
                 (unsigned long)(a2_mib ? a2_mib : FIDO_VAULT_ARGON2_DEFAULT_MIB),
                 (unsigned long)a2_it,
                 (c->vault.hdr.flags & FIDO_VAULT_FLAG_PASSPHRASE) ? "增强口令" : "乱序数字 PIN");
        fk_lbl(top, kdf_desc, fk_fbody(12), FK_TEXT_SEC, inner_w - 28 * sc);

        const char *st[3] = {
            "1. 修改主 PIN / 切换增强口令",
            "2. 查看离线纸质恢复码",
            "3. 彻底销毁并重置密钥库",
        };
        const char *ss[3] = {
            "支持自由切换纯数字 PIN 与 6~24 位字母符号增强口令 (Argon2id)",
            "二次确认后分 4 行大字显示 55 位 Base32+CRC16 恢复码",
            "高危：全零覆写删除 vault.bin 并清空全部 Passkey/OTP/密码槽",
        };
        const uint32_t scols[3] = { FK_ACCENT, FK_AMBER, FK_RED };
        for (int i = 0; i < 3; i++) {
            fk_menu_card(c->body, inner_w, 124 * sc, sc, i == c->menu_idx, scols[i],
                         st[i], ss[i], ">", i == c->menu_idx ? scols[i] : FK_TEXT_MUTED);
        }
        fk_set_nav(c, "1 UP", "2 DN", "3 确认", FK_AMBER_BG, FK_AMBER, "4 返回", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_CONFIRM_LOCAL) {
        const char *title = "二次安全确认";
        const char *desc = "确认执行此操作吗？";
        uint32_t accent = FK_AMBER;
        uint32_t bg = FK_AMBER_BG;
        if (c->local_act == FK_LOCAL_ACT_DEL_TOTP) {
            title = "确认删除动态验证码";
            desc = "删除后该 TOTP/HOTP 账户密钥将从加密库中永久移除，确定继续？";
            accent = FK_RED; bg = FK_RED_BG;
        } else if (c->local_act == FK_LOCAL_ACT_DEL_RK) {
            title = "确认删除常驻 Passkey";
            desc = "删除后该网站将无法用此常驻通行密钥无密码登录，确定继续？";
            accent = FK_RED; bg = FK_RED_BG;
        } else if (c->local_act == FK_LOCAL_ACT_DEL_STATIC) {
            title = "确认清空静态密码槽";
            desc = "清空后该槽位 32 位高熵密码将被全零擦除且无法找回，确定继续？";
            accent = FK_RED; bg = FK_RED_BG;
        } else if (c->local_act == FK_LOCAL_ACT_DEL_PW) {
            title = "确认删除账号密码";
            desc = "删除后该站点的用户名与密码将从加密 passvault.bin 中永久清除，确定继续？";
            accent = FK_RED; bg = FK_RED_BG;
        } else if (c->local_act == FK_LOCAL_ACT_VIEW_RECOVERY) {
            title = "确认查看纸质恢复码";
            desc = "请确认周围无人窥屏或录像！屏幕将明文显示主种子纸质恢复码。";
        } else if (c->local_act == FK_LOCAL_ACT_WIPE_VAULT) {
            title = "高危：彻底销毁密钥库";
            desc = "将全零覆写并删除 vault.bin，清除全部 Passkey、TOTP/HOTP 与静态密码槽！仅凭纸质恢复码可找回。";
            accent = FK_RED; bg = FK_RED_BG;
        }

        lv_obj_t *card = fk_box(c->body, inner_w, 240 * sc, bg, accent, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_hor(card, 16 * sc, 0);
        lv_obj_set_style_pad_row(card, 12 * sc, 0);
        fk_lbl(card, title, fk_ftitle(19), accent, inner_w - 32 * sc);
        fk_lbl(card, desc, fk_fbody(14), FK_TEXT_PRI, inner_w - 32 * sc);

        fk_menu_card(c->body, inner_w, 128 * sc, sc, c->local_confirm_focus == 0, FK_ACCENT,
                     "取消并安全返回", "保留当前数据不做任何改动", "安全", FK_ACCENT);
        fk_menu_card(c->body, inner_w, 128 * sc, sc, c->local_confirm_focus == 1, accent,
                     "确认执行此操作", "按 KEY3 实体键立即生效", "确认", accent);

        fk_set_nav(c, "1 UP", "2 DN", "3 确认",
                   c->local_confirm_focus == 1 ? bg : FK_CYAN_BG,
                   c->local_confirm_focus == 1 ? accent : FK_CYAN,
                   "4 取消", FK_BG_CARD, FK_TEXT_SEC);

    } else if (c->view == FK_VIEW_MESSAGE) {
        lv_obj_t *card = fk_box(c->body, inner_w, 420 * sc, c->msg_bg, c->msg_accent, 2 * sc, 12 * sc);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_hor(card, 18 * sc, 0);
        lv_obj_set_style_pad_row(card, 14 * sc, 0);
        fk_lbl(card, c->msg_title, fk_ftitle(20), c->msg_accent, inner_w - 36 * sc);
        fk_lbl(card, c->msg_body, fk_fbody(14), FK_TEXT_PRI, inner_w - 36 * sc);

        lv_obj_t *ok = fk_box(c->body, inner_w, 96 * sc, FK_BG_CARD_ALT, c->msg_accent, sc, 10 * sc);
        lv_obj_set_flex_flow(ok, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(ok, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        fk_lbl(ok, "按 KEY3 或 KEY4 继续", fk_ftitle(15), FK_TEXT_PRI, 0);

        fk_set_nav(c, "-", "-", "3 继续", FK_CYAN_BG, FK_CYAN, "4 返回", FK_BG_CARD, FK_TEXT_SEC);
    }
}

/* ---- PIN Submission Handler ---- */

static void fk_submit_pin(fido_ui_ctx_t *c)
{
    if (c->pin_mode == FK_PIN_UNLOCK) {
        if (c->pin_len < 4U) {
            fk_str_copy(c->pin_err, sizeof(c->pin_err), "PIN 长度至少 4 位");
            fk_render_view(c);
            return;
        }
        if (c->pin_status_lbl) {
            lv_label_set_text(c->pin_status_lbl, "正在运行 Argon2id (8MB 抗GPU)...");
            lv_obj_set_style_text_color(c->pin_status_lbl, lv_color_hex(FK_CYAN), 0);
            lv_timer_handler();
        }
        int rem = 0;
        const char *vpath = fido_vault_default_path();
        const char *pvpath = fido_passvault_default_path();
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_unlock(&c->vault, vpath, c->uid16,
                                   c->pin_buf, c->pin_len, &rem);
        if (rc == FIDO_OK && c->pv) {
            (void)fido_passvault_open_or_init(c->pv, &c->vault, pvpath);
            memcpy(c->session_pin, c->pin_buf, c->pin_len + 1U);
            c->session_pin_len = c->pin_len;
        } else if (rc == FIDO_ERR_WIPED) {
            if (c->pv) (void)fido_passvault_wipe(c->pv, pvpath);
            mbedtls_platform_zeroize(c->session_pin, sizeof(c->session_pin));
            c->session_pin_len = 0;
        }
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
                        "连续 8 次输入错误 PIN，设备已自动全零覆写并彻底删除 vault.bin 与 passvault.bin。\n"
                        "您可使用离线纸质恢复码重建确定性密钥，并凭 passvault.enc 恢复账户密码。",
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
        size_t lim = fk_pin_active_max_len(c);
        if (c->pin_len < FK_PIN_MIN_LEN || c->pin_len > lim) {
            snprintf(c->pin_err, sizeof(c->pin_err),
                     c->pin_use_passphrase ? "增强口令需为 %u~%u 位字符" : "PIN 需为 %u~%u 位数字",
                     FK_PIN_MIN_LEN, (unsigned)lim);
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
            fk_str_copy(c->pin_err, sizeof(c->pin_err), "请输入当前有效口令");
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
        fk_str_copy(c->pin_err, sizeof(c->pin_err), "两次输入的口令不一致，请重新输入");
        fk_render_view(c);
        return;
    }

    if (c->pin_status_lbl) {
        lv_label_set_text(c->pin_status_lbl, "正在运行 Argon2id (8MB 抗GPU)...");
        lv_obj_set_style_text_color(c->pin_status_lbl, lv_color_hex(FK_CYAN), 0);
        lv_timer_handler();
    }

    if (c->pin_mode == FK_PIN_CHANGE_NEW_2) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_change_pin_ex(&c->vault,
                                          c->pin_old, c->pin_old_len,
                                          c->pin_buf, c->pin_len,
                                          c->pin_use_passphrase);
        if (rc == FIDO_OK) {
            memcpy(c->session_pin, c->pin_buf, c->pin_len + 1U);
            c->session_pin_len = c->pin_len;
        }
        xSemaphoreGive(c->vault_mtx);
        fk_clear_all_pin_drafts(c);
        if (rc == FIDO_OK) {
            fk_show_msg(c, "主口令修改成功", "已使用全新随机盐值与 Argon2id (抗GPU) 重新加密保存保险库。",
                        FK_GREEN, FK_GREEN_BG, FK_VIEW_SETTINGS);
        } else {
            fk_show_msg(c, "主口令修改失败",
                        (rc == FIDO_ERR_BAD_PIN) ? "原口令验证不通过，请核对后重试。" : "写入加密保险库失败。",
                        FK_RED, FK_RED_BG, FK_VIEW_SETTINGS);
        }
        fk_render_view(c);
        return;
    }

    const uint8_t *seed_ptr = (c->pin_mode == FK_PIN_RESTORE_2 && c->rec_has_seed) ? c->rec_seed : NULL;
    const char *vpath = fido_vault_default_path();
    const char *pvpath = fido_passvault_default_path();
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int rc = fido_vault_create_argon2(&c->vault, vpath, c->uid16,
                                      c->pin_buf, c->pin_len, 0U, 0U,
                                      c->pin_use_passphrase, seed_ptr);
    if (rc == FIDO_OK) {
        (void)fido_vault_export_recovery(c->vault.plain.master_seed, c->rec_text, sizeof(c->rec_text));
        if (c->pv) (void)fido_passvault_open_or_init(c->pv, &c->vault, pvpath);
        memcpy(c->session_pin, c->pin_buf, c->pin_len + 1U);
        c->session_pin_len = c->pin_len;
    }
    xSemaphoreGive(c->vault_mtx);
    fk_clear_all_pin_drafts(c);
    mbedtls_platform_zeroize(c->rec_seed, sizeof(c->rec_seed));
    c->rec_has_seed = false;

    if (rc != FIDO_OK) {
        char emsg[128];
        snprintf(emsg, sizeof(emsg), "无法写入 %s，请检查存储空间。", vpath);
        fk_show_msg(c, "创建密钥库失败", emsg,
                    FK_RED, FK_RED_BG, FK_VIEW_ONBOARD);
    } else if (seed_ptr != NULL) {
        mbedtls_platform_zeroize(c->rec_text, sizeof(c->rec_text));
        c->menu_idx = 0;
        fk_show_msg(c, "恢复成功", "已从纸质恢复码还原全部确定性 FIDO2 密钥并设定新主 PIN！",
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
            if (c->totp_active_idx > 0) c->totp_active_idx--;
            if (c->totp_cursor > 0) c->totp_cursor--;
            fk_show_msg(c, "已删除验证码账户", "该 TOTP/HOTP 密钥已从加密保险库中永久清除。",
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
    } else if (c->local_act == FK_LOCAL_ACT_DEL_STATIC) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = fido_vault_static_delete(&c->vault, (size_t)c->local_target_idx);
        xSemaphoreGive(c->vault_mtx);
        if (rc == FIDO_OK) {
            c->view = FK_VIEW_STATIC;
            fk_render_view(c);
            fk_show_toast(c, "已清空该静态密码槽", FK_AMBER, FK_AMBER_BG);
            c->local_act = FK_LOCAL_ACT_NONE;
            return;
        }
        fk_show_msg(c, "清空失败", "无法更新保险库文件。", FK_RED, FK_RED_BG, FK_VIEW_STATIC);
    } else if (c->local_act == FK_LOCAL_ACT_DEL_PW) {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int rc = (c->pv && c->pv->loaded) ? fido_passvault_delete(c->pv, (size_t)c->local_target_idx) : FIDO_ERR_LOCKED;
        xSemaphoreGive(c->vault_mtx);
        if (rc == FIDO_OK) {
            if (c->pw_active_idx > 0) c->pw_active_idx--;
            if (c->pw_cursor > 0) c->pw_cursor--;
            c->view = FK_VIEW_PASSVAULT;
            fk_render_view(c);
            fk_show_toast(c, "已永久删除该账号密码", FK_AMBER, FK_AMBER_BG);
            c->local_act = FK_LOCAL_ACT_NONE;
            return;
        }
        fk_show_msg(c, "删除失败", "无法更新 passvault.bin。", FK_RED, FK_RED_BG, FK_VIEW_PASSVAULT);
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
        (void)fido_vault_wipe(&c->vault, fido_vault_default_path());
        if (c->pv) (void)fido_passvault_wipe(c->pv, fido_passvault_default_path());
        mbedtls_platform_zeroize(c->session_pin, sizeof(c->session_pin));
        c->session_pin_len = 0;
        xSemaphoreGive(c->vault_mtx);
        c->last_rp_id[0] = '\0';
        c->menu_idx = 0;
        fk_show_msg(c, "密钥库已彻底销毁", "vault.bin 与 passvault.bin 均已全零覆写删除，RAM 敏感缓存已清零。",
                    FK_AMBER, FK_AMBER_BG, FK_VIEW_ONBOARD);
    }
    c->local_act = FK_LOCAL_ACT_NONE;
    fk_render_view(c);
}

/* ---- PassVault Import / Export / Restore / Auto-Fill Helpers ---- */

static void fk_import_pw_files(fido_ui_ctx_t *c)
{
    static const char *const k_paths[4] = {
        "1:/fido/pw_import.txt",
        "0:/fido/pw_import.txt",
        "1:/fido/pw_import.csv",
        "0:/fido/pw_import.csv",
    };
    int total_added = 0;
    bool found = false;

    for (int pi = 0; pi < 4; pi++) {
        FIL fil;
        if (f_open(&fil, k_paths[pi], FA_READ) != FR_OK) continue;
        found = true;
        FSIZE_t sz = f_size(&fil);
        if (sz > 0 && sz <= 32768U) {
            char *buf = (char *)malloc((size_t)sz + 1U);
            if (buf) {
                UINT br = 0;
                if (f_read(&fil, buf, (UINT)sz, &br) == FR_OK) {
                    buf[br] = '\0';
                    int added = 0;
                    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                    if (c->pv && c->pv->loaded) {
                        (void)fido_passvault_import_text(c->pv, buf, &added);
                    }
                    xSemaphoreGive(c->vault_mtx);
                    total_added += added;
                }
                mbedtls_platform_zeroize(buf, (size_t)sz + 1U);
                free(buf);
            }
        }
        f_close(&fil);
        /* Immediately zero-overwrite + f_sync + f_unlink plaintext file */
        fk_shred_and_unlink_file(k_paths[pi]);
    }

    if (!found) {
        fk_show_toast(c, "未找到 pw_import.txt / .csv", FK_AMBER, FK_AMBER_BG);
    } else {
        c->pw_cursor = 0;
        c->pw_active_idx = 0;
        fk_render_view(c);
        char tbuf[96];
        snprintf(tbuf, sizeof(tbuf), "已加密导入 %d 条账号并销毁明文", total_added);
        fk_show_toast(c, tbuf, FK_GREEN, FK_GREEN_BG);
    }
}

static void fk_export_pw_backup(fido_ui_ctx_t *c)
{
    if (!c->pv || !c->pv->loaded || c->session_pin_len == 0U) {
        fk_show_toast(c, "密码库未解锁，无法导出备份", FK_RED, FK_RED_BG);
        return;
    }
    const mmc_card_info_t *mmc = bsp_mmc_get_info();
    const char *dst = (mmc && mmc->present) ? "0:/fido/passvault.enc" : "1:/fido/passvault.enc";

    fk_show_toast(c, "正在运行 Argon2id (8MB 抗GPU)...", FK_CYAN, FK_CYAN_BG);
    lv_timer_handler();

    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int rc = fido_passvault_export_backup(c->pv, dst, c->session_pin, c->session_pin_len, 0U);
    xSemaphoreGive(c->vault_mtx);

    if (rc == FIDO_OK) {
        char msg[176];
        snprintf(msg, sizeof(msg), "已导出 %s\n由主口令 Argon2id (抗GPU) + AES-256-GCM 加密，可跨设备恢复。", dst);
        fk_show_msg(c, "加密备份导出成功", msg, FK_GREEN, FK_GREEN_BG, FK_VIEW_PASSVAULT);
        fk_render_view(c);
    } else {
        fk_show_toast(c, "导出 passvault.enc 失败", FK_RED, FK_RED_BG);
    }
}

static void fk_restore_pw_backup(fido_ui_ctx_t *c)
{
    if (!c->pv || !c->pv->loaded || c->session_pin_len == 0U) {
        fk_show_toast(c, "密码库未解锁，无法恢复备份", FK_RED, FK_RED_BG);
        return;
    }
    static const char *const k_bpaths[2] = {
        "0:/fido/passvault.enc",
        "1:/fido/passvault.enc",
    };
    const char *found_path = NULL;
    for (int i = 0; i < 2; i++) {
        FILINFO fno;
        if (f_stat(k_bpaths[i], &fno) == FR_OK && fno.fsize > 0) {
            found_path = k_bpaths[i];
            break;
        }
    }
    if (!found_path) {
        fk_show_toast(c, "未找到 TF/Flash 中的 passvault.enc", FK_AMBER, FK_AMBER_BG);
        return;
    }

    fk_show_toast(c, "正在用主 PIN 解密合并备份...", FK_CYAN, FK_CYAN_BG);
    lv_timer_handler();

    int added = 0;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int rc = fido_passvault_import_backup(c->pv, found_path, c->session_pin, c->session_pin_len, &added);
    xSemaphoreGive(c->vault_mtx);

    if (rc == FIDO_OK) {
        c->pw_cursor = 0;
        c->pw_active_idx = 0;
        fk_render_view(c);
        char tbuf[96];
        snprintf(tbuf, sizeof(tbuf), "已从加密备份合并恢复 %d 条账号", added);
        fk_show_toast(c, tbuf, FK_GREEN, FK_GREEN_BG);
    } else if (rc == FIDO_ERR_BAD_PIN) {
        fk_show_toast(c, "备份解密失败：当前主 PIN 不匹配", FK_RED, FK_RED_BG);
    } else {
        fk_show_toast(c, "备份文件损坏或读取失败", FK_RED, FK_RED_BG);
    }
}

static void fk_close_pw_reveal(fido_ui_ctx_t *c)
{
    if (c->reveal_user_lbl) lv_label_set_text(c->reveal_user_lbl, "");
    if (c->reveal_pw_lbl)   lv_label_set_text(c->reveal_pw_lbl, "");
    c->reveal_until_us = 0ULL;
    c->view = FK_VIEW_PW_ACTIONS;
    fk_render_view(c);
}

static void fk_type_pw_action(fido_ui_ctx_t *c, int mode)
{
    if (!usb_service_is_configured()) {
        fk_show_toast(c, "USB 未连接主机，请先插入电脑", FK_AMBER, FK_AMBER_BG);
        return;
    }
    fido_pw_entry_t cur;
    memset(&cur, 0, sizeof(cur));
    bool ok = false;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    if (c->pv && c->pv->loaded && c->pw_active_idx >= 0 && (uint32_t)c->pw_active_idx < c->pv->count) {
        cur = c->pv->entries[c->pw_active_idx];
        ok = true;
    }
    xSemaphoreGive(c->vault_mtx);
    if (!ok) return;

    int rc = -1;
    const char *ok_msg = "已通过 USB 键盘完成键入";
    if (mode == 0) {
        rc = usb_fido_kbd_type_login(cur.username, cur.password, cur.append_enter != 0U);
        ok_msg = cur.append_enter ? "已自动填表（账号->Tab->密码->回车）" : "已自动填表（账号->Tab->密码）";
    } else if (mode == 1) {
        rc = usb_fido_kbd_type_ascii(cur.username, false);
        ok_msg = "已通过 USB 键盘键入账号";
    } else if (mode == 2) {
        rc = usb_fido_kbd_type_ascii(cur.password, cur.append_enter != 0U);
        ok_msg = cur.append_enter ? "已键入密码并回车" : "已通过 USB 键盘键入密码";
    }
    mbedtls_platform_zeroize(&cur, sizeof(cur));

    if (rc == 0) {
        fk_show_toast(c, ok_msg, FK_GREEN, FK_GREEN_BG);
    } else {
        fk_show_toast(c, "USB 键盘发送失败，请检查连接", FK_RED, FK_RED_BG);
    }
}

/* ---- USB HID Keyboard Typing Actions ---- */

static void fk_type_current_otp(fido_ui_ctx_t *c)
{
    if (!usb_service_is_configured()) {
        fk_show_toast(c, "USB 未连接主机，请先插入电脑", FK_AMBER, FK_AMBER_BG);
        return;
    }
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    int cnt = (int)c->vault.plain.totp_count;
    if (!c->vault.unlocked || c->totp_active_idx < 0 || c->totp_active_idx >= cnt) {
        xSemaphoreGive(c->vault_mtx);
        return;
    }
    fido_totp_entry_t entry = c->vault.plain.totp[c->totp_active_idx];
    uint32_t code = 0;
    int rc = FIDO_ERR_INVALID;
    if (entry.is_hotp) {
        rc = fido_vault_totp_next_hotp(&c->vault, (size_t)c->totp_active_idx, &code);
    } else {
        if (soft_clock_is_set()) {
            rc = fido_totp_compute(entry.secret, entry.secret_len, soft_clock_now_epoch(),
                                   entry.period ? entry.period : 30U, entry.digits, entry.algo,
                                   &code, NULL);
        }
    }
    xSemaphoreGive(c->vault_mtx);
    mbedtls_platform_zeroize(&entry.secret, sizeof(entry.secret));

    if (rc != FIDO_OK) {
        fk_show_toast(c, entry.is_hotp ? "HOTP 计数写入失败" : "TOTP 未校时，无法键入", FK_RED, FK_RED_BG);
        return;
    }

    char code_str[16];
    fk_format_otp_code(code, entry.digits, false, code_str, sizeof(code_str));
    int trc = usb_fido_kbd_type_ascii(code_str, false);
    mbedtls_platform_zeroize(code_str, sizeof(code_str));

    if (entry.is_hotp) {
        fk_render_view(c); /* Refresh incremented HOTP counter badge & next preview */
    }
    if (trc == 0) {
        fk_show_toast(c, "已通过 USB 键盘键入验证码", FK_GREEN, FK_GREEN_BG);
    } else {
        fk_show_toast(c, "USB 键盘发送失败，请检查连接", FK_RED, FK_RED_BG);
    }
}

static void fk_type_static_slot(fido_ui_ctx_t *c, int slot_idx)
{
    if (!usb_service_is_configured()) {
        fk_show_toast(c, "USB 未连接主机，请先插入电脑", FK_AMBER, FK_AMBER_BG);
        return;
    }
    char pw[FIDO_STATIC_MAX_LEN + 1];
    bool enter = false;
    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
    bool ok = (c->vault.unlocked && slot_idx >= 0 && slot_idx < (int)FIDO_MAX_STATIC_SLOTS &&
               c->vault.plain.static_slots[slot_idx].used != 0U);
    if (ok) {
        fk_str_copy(pw, sizeof(pw), c->vault.plain.static_slots[slot_idx].secret);
        enter = (c->vault.plain.static_slots[slot_idx].append_enter != 0U);
    }
    xSemaphoreGive(c->vault_mtx);

    if (!ok) return;
    int trc = usb_fido_kbd_type_ascii(pw, enter);
    mbedtls_platform_zeroize(pw, sizeof(pw));

    c->view = FK_VIEW_STATIC;
    fk_render_view(c);
    if (trc == 0) {
        fk_show_toast(c, enter ? "已键入高熵密码并回车" : "已通过 USB 键盘键入密码", FK_GREEN, FK_GREEN_BG);
    } else {
        fk_show_toast(c, "USB 键盘发送失败，请检查连接", FK_RED, FK_RED_BG);
    }
}

/* ---- Physical 4-Key Input Dispatcher ---- */

static void fk_handle_key(fido_ui_ctx_t *c, hal_key_t k)
{
    c->last_activity_us = bsp_timer_get_us64();

    /* Full-screen anti-phishing physical confirmation modal intercepts ALL keys */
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
                c->entropy_last_dt = 0;
                c->entropy_mix_hash = 0x811C9DC5UL;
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
            c->entropy_last_dt = dt;
            uint8_t sample[12];
            memcpy(sample, &dt, 8);
            uint32_t kv = (uint32_t)k;
            memcpy(sample + 8, &kv, 4);
            fido_entropy_mix(sample, sizeof(sample));
            for (size_t i = 0; i < sizeof(sample); i++) {
                c->entropy_mix_hash ^= sample[i];
                c->entropy_mix_hash *= 16777619UL;
            }
            c->entropy_taps++;
            if (c->entropy_taps >= FK_ENTROPY_TARGET_TAPS) {
                fk_clear_all_pin_drafts(c);
                fk_enter_pin_view(c, FK_PIN_CREATE_1);
            }
            fk_render_view(c);
        }
        break;

    case FK_VIEW_PIN:
        if (!c->pin_use_passphrase) {
            if (k == HAL_KEY_1) {
                c->pin_cursor = (c->pin_cursor + 12) % 13;
                fk_render_view(c);
            } else if (k == HAL_KEY_2) {
                c->pin_cursor = (c->pin_cursor + 1) % 13;
                fk_render_view(c);
            } else if (k == HAL_KEY_3) {
                if (c->pin_cursor < 10) {
                    if (c->pin_len < FK_PIN_NUM_MAX_LEN) {
                        c->pin_buf[c->pin_len++] = (char)('0' + c->pin_map[c->pin_cursor]);
                        c->pin_buf[c->pin_len] = '\0';
                        c->pin_err[0] = '\0';
                    }
                    fk_render_view(c);
                } else if (c->pin_cursor == 10) {
                    if (c->pin_len > 0U) c->pin_buf[--c->pin_len] = '\0';
                    fk_render_view(c);
                } else if (c->pin_cursor == 11) {
                    fk_submit_pin(c);
                } else {
                    c->pin_use_passphrase = true;
                    c->pin_charset_tab = 0;
                    c->pin_cursor = 5;
                    c->pin_err[0] = '\0';
                    fk_render_view(c);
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
        } else {
            const char *charset = k_fk_pp_sets[c->pin_charset_tab & 3];
            int nchars = (int)strlen(charset);
            int total_cells = 5 + nchars + 2; /* 0..4 tabs/numpad, 5..5+n-1 chars, +0 DEL, +1 OK */
            if (k == HAL_KEY_1) {
                c->pin_cursor = (c->pin_cursor + total_cells - 1) % total_cells;
                fk_render_view(c);
            } else if (k == HAL_KEY_2) {
                c->pin_cursor = (c->pin_cursor + 1) % total_cells;
                fk_render_view(c);
            } else if (k == HAL_KEY_3) {
                if (c->pin_cursor < 4) {
                    c->pin_charset_tab = c->pin_cursor;
                    c->pin_cursor = 5;
                    fk_render_view(c);
                } else if (c->pin_cursor == 4) {
                    c->pin_use_passphrase = false;
                    if (c->pin_len > FK_PIN_NUM_MAX_LEN) {
                        fk_clear_pin_input(c);
                    }
                    fk_shuffle_pin_pad(c);
                    c->pin_err[0] = '\0';
                    fk_render_view(c);
                } else if (c->pin_cursor < 5 + nchars) {
                    if (c->pin_len < FK_PASSPHRASE_MAX_LEN) {
                        c->pin_buf[c->pin_len++] = charset[c->pin_cursor - 5];
                        c->pin_buf[c->pin_len] = '\0';
                        c->pin_err[0] = '\0';
                    }
                    fk_render_view(c);
                } else if (c->pin_cursor == 5 + nchars) {
                    if (c->pin_len > 0U) c->pin_buf[--c->pin_len] = '\0';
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
        if (k == HAL_KEY_1) { c->rec_char_idx = (c->rec_char_idx + 33) % 34; fk_render_view(c); }
        else if (k == HAL_KEY_2) { c->rec_char_idx = (c->rec_char_idx + 1) % 34; fk_render_view(c); }
        else if (k == HAL_KEY_3) {
            if (c->rec_char_idx < 32) {
                if (c->rec_in_len < FK_RECOVERY_LEN) {
                    c->rec_in[c->rec_in_len++] = k_b32[c->rec_char_idx];
                    c->rec_in[c->rec_in_len] = '\0';
                    c->rec_err[0] = '\0';
                }
                if (c->rec_in_len == FK_RECOVERY_LEN) {
                    if (fido_vault_parse_recovery(c->rec_in, c->rec_seed) == FIDO_OK) {
                        mbedtls_platform_zeroize(c->rec_in, sizeof(c->rec_in));
                        c->rec_in_len = 0;
                        c->rec_has_seed = true;
                        fk_clear_all_pin_drafts(c);
                        fk_enter_pin_view(c, FK_PIN_RESTORE_1);
                    } else {
                        fk_str_copy(c->rec_err, sizeof(c->rec_err), "CRC16 校验失败，请退格检查字符");
                    }
                }
                fk_render_view(c);
            } else if (c->rec_char_idx == 32) {
                if (c->rec_in_len > 0U) c->rec_in[--c->rec_in_len] = '\0';
                fk_render_view(c);
            } else {
                if (fido_vault_parse_recovery(c->rec_in, c->rec_seed) == FIDO_OK) {
                    mbedtls_platform_zeroize(c->rec_in, sizeof(c->rec_in));
                    c->rec_in_len = 0;
                    c->rec_has_seed = true;
                    fk_clear_all_pin_drafts(c);
                    fk_enter_pin_view(c, FK_PIN_RESTORE_1);
                } else {
                    fk_str_copy(c->rec_err, sizeof(c->rec_err), "恢复码需满 55 位且 CRC16 校验通过");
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
        if (k == HAL_KEY_1) { c->menu_idx = (c->menu_idx + 5) % 6; fk_render_view(c); }
        else if (k == HAL_KEY_2) { c->menu_idx = (c->menu_idx + 1) % 6; fk_render_view(c); }
        else if (k == HAL_KEY_3) {
            if (c->menu_idx == 0) {
                c->view = FK_VIEW_STANDBY;
            } else if (c->menu_idx == 1) {
                c->pw_cursor = 0;
                c->pw_active_idx = 0;
                c->view = FK_VIEW_PASSVAULT;
            } else if (c->menu_idx == 2) {
                c->totp_cursor = 0;
                c->totp_active_idx = 0;
                c->view = FK_VIEW_TOTP;
            } else if (c->menu_idx == 3) {
                c->static_idx = 0;
                c->view = FK_VIEW_STATIC;
            } else if (c->menu_idx == 4) {
                c->rk_idx = 0;
                c->view = FK_VIEW_PASSKEYS;
            } else {
                c->menu_idx = 0;
                c->view = FK_VIEW_SETTINGS;
            }
            fk_render_view(c);
        } else if (k == HAL_KEY_4) {
            c->running = false; /* Lock, zeroize RAM & exit */
        }
        break;

    case FK_VIEW_PASSVAULT: {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int cnt = (c->pv && c->pv->loaded) ? (int)c->pv->count : 0;
        xSemaphoreGive(c->vault_mtx);
        int total_rows = cnt + 4;

        if (k == HAL_KEY_4) {
            c->menu_idx = 1;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        } else if (k == HAL_KEY_1) {
            c->pw_cursor = (c->pw_cursor + total_rows - 1) % total_rows;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->pw_cursor = (c->pw_cursor + 1) % total_rows;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->pw_cursor < cnt) {
                c->pw_active_idx = c->pw_cursor;
                c->pw_act_idx = 0;
                c->view = FK_VIEW_PW_ACTIONS;
                fk_render_view(c);
            } else if (c->pw_cursor == cnt) {
                fk_import_pw_files(c);
            } else if (c->pw_cursor == cnt + 1) {
                char gen_pw[32];
                char site_name[40];
                if (fido_passvault_gen_password(gen_pw, FIDO_PASSVAULT_GEN_DEFAULT) == FIDO_OK) {
                    xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                    uint32_t next_id = (c->pv && c->pv->loaded) ? (c->pv->count + 1U) : 1U;
                    snprintf(site_name, sizeof(site_name), "账号 #%lu", (unsigned long)next_id);
                    int rc = (c->pv && c->pv->loaded)
                             ? fido_passvault_add_or_update(c->pv, site_name, "user", gen_pw, "20位强密", true)
                             : FIDO_ERR_LOCKED;
                    int new_idx = (c->pv && c->pv->count > 0U) ? (int)(c->pv->count - 1U) : 0;
                    xSemaphoreGive(c->vault_mtx);
                    mbedtls_platform_zeroize(gen_pw, sizeof(gen_pw));
                    if (rc == FIDO_OK) {
                        c->pw_cursor = new_idx;
                        c->pw_active_idx = new_idx;
                        fk_render_view(c);
                        fk_show_toast(c, "已新建 20 位高熵强密码账号", FK_GREEN, FK_GREEN_BG);
                    } else if (rc == FIDO_ERR_FULL) {
                        fk_show_toast(c, "密码库已满 (最多 64 个账号)", FK_AMBER, FK_AMBER_BG);
                    } else {
                        fk_show_toast(c, "保存 passvault.bin 失败", FK_RED, FK_RED_BG);
                    }
                }
            } else if (c->pw_cursor == cnt + 2) {
                fk_export_pw_backup(c);
            } else {
                fk_restore_pw_backup(c);
            }
        }
        break;
    }

    case FK_VIEW_PW_ACTIONS:
        if (k == HAL_KEY_4) {
            c->view = FK_VIEW_PASSVAULT;
            fk_render_view(c);
        } else if (k == HAL_KEY_1) {
            c->pw_act_idx = (c->pw_act_idx + 5) % 6;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->pw_act_idx = (c->pw_act_idx + 1) % 6;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->pw_act_idx == 0) {
                fk_type_pw_action(c, 0);
            } else if (c->pw_act_idx == 1) {
                fk_type_pw_action(c, 1);
            } else if (c->pw_act_idx == 2) {
                fk_type_pw_action(c, 2);
            } else if (c->pw_act_idx == 3) {
                c->reveal_until_us = bsp_timer_get_us64() + 5000000ULL;
                c->view = FK_VIEW_PW_REVEAL;
                fk_render_view(c);
            } else if (c->pw_act_idx == 4) {
                xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                int rc = (c->pv && c->pv->loaded) ? fido_passvault_toggle_enter(c->pv, (size_t)c->pw_active_idx) : FIDO_ERR_LOCKED;
                bool ent = (rc == FIDO_OK && c->pv->entries[c->pw_active_idx].append_enter != 0U);
                xSemaphoreGive(c->vault_mtx);
                fk_render_view(c);
                if (rc == FIDO_OK) {
                    fk_show_toast(c, ent ? "已开启末尾自动回车" : "已关闭末尾自动回车", FK_CYAN, FK_CYAN_BG);
                }
            } else {
                c->local_act = FK_LOCAL_ACT_DEL_PW;
                c->local_target_idx = c->pw_active_idx;
                c->local_confirm_focus = 0;
                c->local_ret_view = FK_VIEW_PW_ACTIONS;
                c->view = FK_VIEW_CONFIRM_LOCAL;
                fk_render_view(c);
            }
        }
        break;

    case FK_VIEW_PW_REVEAL:
        /* Any key immediately clears plaintext & exits anti-shoulder-surfing view */
        fk_close_pw_reveal(c);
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
        int total_rows = cnt + 2;

        if (k == HAL_KEY_4) {
            c->menu_idx = 2;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        } else if (k == HAL_KEY_1) {
            c->totp_cursor = (c->totp_cursor + total_rows - 1) % total_rows;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->totp_cursor = (c->totp_cursor + 1) % total_rows;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->totp_cursor < cnt) {
                fk_type_current_otp(c);
            } else if (c->totp_cursor == cnt) {
                int added = 0;
                bool found = false;
                (void)fk_import_totp_files(c, &added, &found);
                if (!found) {
                    fk_show_msg(c, "未找到导入文件",
                                "未检测到 1:/fido/totp_import.txt 或 0:/fido/totp_import.txt。\n"
                                "支持 otpauth://totp/...、otpauth://hotp/... 或管道格式行。",
                                FK_AMBER, FK_AMBER_BG, FK_VIEW_TOTP);
                } else {
                    char mbuf[160];
                    snprintf(mbuf, sizeof(mbuf),
                             "成功导入 %d 条 TOTP/HOTP 账户至加密保险库，原明文 totp_import.txt 已全零覆写销毁。",
                             added);
                    c->totp_cursor = 0;
                    c->totp_active_idx = 0;
                    fk_show_msg(c, "导入并销毁完成", mbuf, FK_GREEN, FK_GREEN_BG, FK_VIEW_TOTP);
                }
                fk_render_view(c);
            } else {
                if (cnt > 0 && c->totp_active_idx >= 0 && c->totp_active_idx < cnt) {
                    c->local_act = FK_LOCAL_ACT_DEL_TOTP;
                    c->local_target_idx = c->totp_active_idx;
                    c->local_confirm_focus = 0;
                    c->local_ret_view = FK_VIEW_TOTP;
                    c->view = FK_VIEW_CONFIRM_LOCAL;
                    fk_render_view(c);
                } else {
                    fk_show_toast(c, "当前没有可删除的验证码账户", FK_AMBER, FK_AMBER_BG);
                }
            }
        }
        break;
    }

    case FK_VIEW_STATIC:
        if (k == HAL_KEY_4) {
            c->menu_idx = 3;
            c->view = FK_VIEW_DASHBOARD;
            fk_render_view(c);
        } else if (k == HAL_KEY_1) {
            c->static_idx = (c->static_idx + (int)FIDO_MAX_STATIC_SLOTS - 1) % (int)FIDO_MAX_STATIC_SLOTS;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->static_idx = (c->static_idx + 1) % (int)FIDO_MAX_STATIC_SLOTS;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
            bool used = (c->vault.plain.static_slots[c->static_idx].used != 0U);
            xSemaphoreGive(c->vault_mtx);
            if (!used) {
                char lbl[32];
                snprintf(lbl, sizeof(lbl), "高熵密码槽 #%d", c->static_idx + 1);
                xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                int rc = fido_vault_static_generate(&c->vault, (size_t)c->static_idx,
                                                    lbl, FK_STATIC_GEN_LEN, true);
                xSemaphoreGive(c->vault_mtx);
                fk_render_view(c);
                if (rc == FIDO_OK) {
                    fk_show_toast(c, "已生成 32 位高熵密码并加密保存", FK_GREEN, FK_GREEN_BG);
                } else {
                    fk_show_toast(c, "密码生成或落盘失败", FK_RED, FK_RED_BG);
                }
            } else {
                c->static_menu_idx = 0;
                c->view = FK_VIEW_STATIC_MENU;
                fk_render_view(c);
            }
        }
        break;

    case FK_VIEW_STATIC_MENU:
        if (k == HAL_KEY_4) {
            c->view = FK_VIEW_STATIC;
            fk_render_view(c);
        } else if (k == HAL_KEY_1) {
            c->static_menu_idx = (c->static_menu_idx + 3) % 4;
            fk_render_view(c);
        } else if (k == HAL_KEY_2) {
            c->static_menu_idx = (c->static_menu_idx + 1) % 4;
            fk_render_view(c);
        } else if (k == HAL_KEY_3) {
            if (c->static_menu_idx == 0) {
                fk_type_static_slot(c, c->static_idx);
            } else if (c->static_menu_idx == 1) {
                xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                char lbl[32];
                fk_str_copy(lbl, sizeof(lbl), c->vault.plain.static_slots[c->static_idx].label);
                bool ent = (c->vault.plain.static_slots[c->static_idx].append_enter != 0U);
                int rc = fido_vault_static_generate(&c->vault, (size_t)c->static_idx,
                                                    lbl, FK_STATIC_GEN_LEN, ent);
                xSemaphoreGive(c->vault_mtx);
                c->view = FK_VIEW_STATIC;
                fk_render_view(c);
                fk_show_toast(c, rc == FIDO_OK ? "已重新生成 32 位高熵密码" : "重新生成失败",
                              rc == FIDO_OK ? FK_GREEN : FK_RED,
                              rc == FIDO_OK ? FK_GREEN_BG : FK_RED_BG);
            } else if (c->static_menu_idx == 2) {
                xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                c->vault.plain.static_slots[c->static_idx].append_enter ^= 1U;
                bool ent = (c->vault.plain.static_slots[c->static_idx].append_enter != 0U);
                (void)fido_vault_save(&c->vault);
                xSemaphoreGive(c->vault_mtx);
                fk_render_view(c);
                fk_show_toast(c, ent ? "已开启末尾自动回车" : "已关闭末尾自动回车", FK_CYAN, FK_CYAN_BG);
            } else {
                c->local_act = FK_LOCAL_ACT_DEL_STATIC;
                c->local_target_idx = c->static_idx;
                c->local_confirm_focus = 0;
                c->local_ret_view = FK_VIEW_STATIC_MENU;
                c->view = FK_VIEW_CONFIRM_LOCAL;
                fk_render_view(c);
            }
        }
        break;

    case FK_VIEW_PASSKEYS: {
        xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
        int cnt = (int)c->vault.plain.rk_count;
        xSemaphoreGive(c->vault_mtx);

        if (k == HAL_KEY_4) {
            c->menu_idx = 4;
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
            c->menu_idx = 5;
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

    /* 1. Engage Air-Gap hardware security lock (locks UART0 CLI + HTTP + remote keys) & composite HID */
    fido_security_lock_set(true);
    c->saved_usb = usb_service_get_mode();
    (void)usb_service_enter_temp_fido(&c->saved_usb);

    c->running = true;
    c->confirm_result = -1;
    c->pv = (fido_passvault_t *)calloc(1, sizeof(fido_passvault_t));
    c->vault_mtx = xSemaphoreCreateMutex();
    c->confirm_mtx = xSemaphoreCreateMutex();
    if (!c->pv || !c->vault_mtx || !c->confirm_mtx) {
        if (c->pv) free(c->pv);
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
    fido_ctap_init(&c->ctap, &c->vault, fido_vault_default_path(), c->uid16,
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
    fk_sync_theme_palette();

    const int sc = c->sc;
    const int W = (int)c->scr_w;
    const int H = (int)c->scr_h;
    const int pad_x = 12 * sc;
    const int hdr_h = 40 * sc;
    const int ftr_h = 46 * sc;
    const int body_y = hdr_h + 4 * sc;
    const int body_h = H - hdr_h - ftr_h - 8 * sc; /* 546px @ 360x640 */

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(FK_BG_MAIN), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    c->root = fk_box(scr, W, H, FK_BG_MAIN, 0, 0, 0);

    /* Top Status Bar (y=0..40) */
    c->hdr = fk_box(c->root, W, hdr_h, FK_BG_HDR, 0, 0, 0);
    lv_obj_set_pos(c->hdr, 0, 0);
    lv_obj_set_style_border_color(c->hdr, lv_color_hex(FK_BORDER), 0);
    lv_obj_set_style_border_width(c->hdr, sc, 0);
    lv_obj_set_style_border_side(c->hdr, LV_BORDER_SIDE_BOTTOM, 0);

    c->hdr_left = fk_lbl(c->hdr, "FIDO2 // HID 隔离", fk_fdisplay(15), FK_ACCENT, 0);
    lv_obj_align(c->hdr_left, LV_ALIGN_LEFT_MID, pad_x, 0);

    c->hdr_right = fk_lbl(c->hdr, "", fk_fbody(11), FK_AMBER, 0);
    lv_obj_align(c->hdr_right, LV_ALIGN_RIGHT_MID, -pad_x, 0);

    /* Main Content Area (y=44..590, full 546px height) */
    c->body = lv_obj_create(c->root);
    lv_obj_remove_style_all(c->body);
    lv_obj_set_pos(c->body, 0, body_y);
    lv_obj_set_size(c->body, W, body_h);
    lv_obj_set_style_pad_hor(c->body, pad_x, 0);
    lv_obj_set_style_pad_ver(c->body, 2 * sc, 0);
    lv_obj_set_style_pad_row(c->body, 7 * sc, 0);
    lv_obj_set_flex_flow(c->body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(c->body, false);

    /* Bottom Pinned 4-Key Physical Navigation Capsule Bar (y=594..640, h=46px) */
    lv_obj_t *ftr = fk_box(c->root, W, ftr_h, FK_BG_HDR, 0, 0, 0);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_style_border_color(ftr, lv_color_hex(FK_BORDER), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(ftr, 8 * sc, 0);

    int cap_w = (W - 16 * sc - 18 * sc) / 4; /* ~81px @ 360px */
    int cap_h = 34 * sc;
    for (int i = 0; i < 4; i++) {
        c->nav_caps[i] = fk_box(ftr, cap_w, cap_h, FK_BG_CARD, FK_BORDER, sc, 9 * sc);
        lv_obj_set_flex_flow(c->nav_caps[i], LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(c->nav_caps[i], LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        c->nav_lbls[i] = fk_lbl(c->nav_caps[i], "", fk_ftitle(12), FK_TEXT_PRI, 0);
    }

    /* Floating Toast Banner (pinned above bottom nav bar) */
    c->toast_box = fk_box(c->root, W - 24 * sc, 40 * sc, FK_GREEN_BG, FK_GREEN, 2 * sc, 10 * sc);
    lv_obj_set_pos(c->toast_box, 12 * sc, H - ftr_h - 48 * sc);
    lv_obj_set_flex_flow(c->toast_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->toast_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    c->toast_lbl = fk_lbl(c->toast_box, "", fk_ftitle(13), FK_GREEN, 0);
    lv_obj_set_hidden(c->toast_box, true);

    /* Full-Screen Top-most Anti-Phishing Physical Confirmation Modal (0..640px) */
    c->confirm_overlay = fk_box(c->root, W, H, FK_BG_MAIN, 0, 0, 0);
    lv_obj_set_pos(c->confirm_overlay, 0, 0);
    lv_obj_set_style_bg_opa(c->confirm_overlay, 246, 0);
    lv_obj_set_flex_flow(c->confirm_overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->confirm_overlay, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(c->confirm_overlay, pad_x, 0);
    lv_obj_set_style_pad_top(c->confirm_overlay, 36 * sc, 0);
    lv_obj_set_style_pad_bottom(c->confirm_overlay, 26 * sc, 0);
    lv_obj_set_hidden(c->confirm_overlay, true);

    int cw = W - pad_x * 2;
    c->confirm_card = fk_box(c->confirm_overlay, cw, 432 * sc, FK_BG_CARD_ALT, FK_AMBER, 2 * sc, 0);
    lv_obj_set_flex_flow(c->confirm_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->confirm_card, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(c->confirm_card, 16 * sc, 0);
    lv_obj_set_style_pad_ver(c->confirm_card, 18 * sc, 0);

    lv_obj_t *chdr = lv_obj_create(c->confirm_card);
    lv_obj_remove_style_all(chdr);
    lv_obj_set_size(chdr, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(chdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chdr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chdr, 6 * sc, 0);
    lv_obj_set_scrollable(chdr, false);
    fk_lbl(chdr, UI_ICON_SHIELD, fk_ficon(13), FK_CYAN, 0);
    fk_lbl(chdr, "硬件防钓鱼物理确认", fk_ftitle(14), FK_CYAN, 0);
    c->confirm_op_lbl = fk_lbl(c->confirm_card, "网站登录验证", fk_ftitle(22), FK_AMBER, cw - 32 * sc);

    /* Standalone large domain verification box (24px bold rp_id) */
    lv_obj_t *rp_box = fk_box(c->confirm_card, cw - 32 * sc, 118 * sc, FK_BG_HDR, FK_ACCENT, 2 * sc, 12 * sc);
    lv_obj_set_flex_flow(rp_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rp_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(rp_box, 12 * sc, 0);
    lv_obj_set_style_pad_row(rp_box, 6 * sc, 0);
    fk_lbl(rp_box, "请核对当前请求站点域名", fk_fbody(11), FK_TEXT_MUTED, 0);
    c->confirm_rp_lbl = fk_lbl(rp_box, "example.com", fk_ftitle(24), FK_TEXT_PRI, cw - 56 * sc);

    c->confirm_user_lbl = fk_lbl(c->confirm_card, "", fk_fbody(14), FK_TEXT_PRI, cw - 32 * sc);
    c->confirm_badge_lbl = fk_lbl(c->confirm_card, "", fk_fbody(11), FK_CYAN, cw - 32 * sc);

    lv_obj_t *cd_wrap = lv_obj_create(c->confirm_card);
    lv_obj_remove_style_all(cd_wrap);
    lv_obj_set_size(cd_wrap, cw - 32 * sc, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(cd_wrap, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(cd_wrap, 6 * sc, 0);
    lv_obj_set_scrollable(cd_wrap, false);

    c->confirm_cd_lbl = fk_lbl(cd_wrap, "剩余确认时间：25 秒", fk_fbody(12), FK_AMBER, cw - 32 * sc);
    c->confirm_cd_max_w = cw - 32 * sc;
    lv_obj_t *cd_tr = fk_box(cd_wrap, c->confirm_cd_max_w, 12 * sc, FK_BG_MAIN, 0, 0, 6 * sc);
    c->confirm_cd_fill = fk_box(cd_tr, c->confirm_cd_max_w, 12 * sc, FK_AMBER, 0, 0, 6 * sc);

    /* Bottom oversized side-by-side physical confirmation blocks */
    lv_obj_t *brow = lv_obj_create(c->confirm_overlay);
    lv_obj_remove_style_all(brow);
    lv_obj_set_size(brow, cw, 118 * sc);
    lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(brow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(brow, false);

    int b_w = (cw - 12 * sc) / 2;
    lv_obj_t *ok_b = fk_box(brow, b_w, 114 * sc, FK_GREEN_BG, FK_GREEN, 2 * sc, 0);
    lv_obj_set_flex_flow(ok_b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ok_b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(ok_b, 6 * sc, 0);
    fk_lbl(ok_b, "KEY3", fk_fdisplay(26), FK_GREEN, 0);
    fk_lbl(ok_b, "确认放行", fk_ftitle(15), FK_TEXT_PRI, 0);

    lv_obj_t *no_b = fk_box(brow, b_w, 114 * sc, FK_RED_BG, FK_RED, 2 * sc, 0);
    lv_obj_set_flex_flow(no_b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(no_b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(no_b, 6 * sc, 0);
    fk_lbl(no_b, "KEY4", fk_fdisplay(26), FK_RED, 0);
    fk_lbl(no_b, "拒绝取消", fk_ftitle(15), FK_TEXT_PRI, 0);

    /* Initial view: Unlock PIN Pad if vault exists, else First-Boot Setup Wizard */
    c->last_activity_us = bsp_timer_get_us64();
    if (fido_vault_exists(fido_vault_default_path())) {
        fk_enter_pin_view(c, FK_PIN_UNLOCK);
    } else {
        c->menu_idx = 0;
        c->view = FK_VIEW_ONBOARD;
    }
    fk_render_view(c);
    lv_timer_handler();

    /* Main Event & Refresh Loop */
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

            /* 3-minute idle auto-lock */
            if (c->vault.unlocked && !c->confirm_active &&
                (now - c->last_activity_us) >= FK_IDLE_LOCK_US) {
                if (c->view == FK_VIEW_PW_REVEAL) {
                    if (c->reveal_user_lbl) lv_label_set_text(c->reveal_user_lbl, "");
                    if (c->reveal_pw_lbl)   lv_label_set_text(c->reveal_pw_lbl, "");
                    c->reveal_until_us = 0ULL;
                }
                xSemaphoreTake(c->vault_mtx, portMAX_DELAY);
                fido_vault_lock(&c->vault);
                if (c->pv) fido_passvault_lock(c->pv);
                mbedtls_platform_zeroize(c->session_pin, sizeof(c->session_pin));
                c->session_pin_len = 0;
                xSemaphoreGive(c->vault_mtx);
                mbedtls_platform_zeroize(c->rec_text, sizeof(c->rec_text));
                fk_clear_all_pin_drafts(c);
                fk_enter_pin_view(c, FK_PIN_UNLOCK);
                fk_str_copy(c->pin_err, sizeof(c->pin_err), "3 分钟无操作，已自动锁定并清零内存");
                fk_render_view(c);
            }

            if (c->view == FK_VIEW_PW_REVEAL && c->reveal_until_us != 0ULL) {
                if (now >= c->reveal_until_us) {
                    fk_close_pw_reveal(c);
                } else {
                    uint64_t rem_us = c->reveal_until_us - now;
                    uint32_t rem_s = (uint32_t)((rem_us + 999999ULL) / 1000000ULL);
                    if (c->reveal_cd_lbl) {
                        char cdbuf[48];
                        snprintf(cdbuf, sizeof(cdbuf), "自动隐藏倒计时：%lu 秒", (unsigned long)rem_s);
                        lv_label_set_text(c->reveal_cd_lbl, cdbuf);
                    }
                    if (c->reveal_cd_fill) {
                        int rw = (int)(((uint64_t)c->reveal_cd_max_w * rem_us) / 5000000ULL);
                        if (rw < 0) rw = 0;
                        lv_obj_set_width(c->reveal_cd_fill, rw);
                    }
                }
            } else if (c->view == FK_VIEW_TOTP) {
                fk_update_totp_live(c);
            } else if (c->view == FK_VIEW_STANDBY && c->standby_usb_lbl) {
                bool uok = usb_service_is_configured();
                lv_label_set_text(c->standby_usb_lbl,
                                  uok ? "● USB 复合 HID 已枚举 (CTAPHID + Boot 键盘)"
                                      : "○ 请将通行证通过 USB-C 插入电脑或手机");
                lv_obj_set_style_text_color(c->standby_usb_lbl, lv_color_hex(uok ? FK_TEXT_PRI : FK_AMBER), 0);
                if (c->standby_rp_lbl && c->last_rp_id[0]) {
                    char lrp[112];
                    snprintf(lrp, sizeof(lrp), "上次认证域名：%s", c->last_rp_id);
                    lv_label_set_text(c->standby_rp_lbl, lrp);
                }
            }
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    /* Unified secure teardown: stop worker -> zeroize RAM -> restore USB -> release Air-Gap */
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
    if (c->pv) {
        fido_passvault_lock(c->pv);
        mbedtls_platform_zeroize(c->pv, sizeof(*c->pv));
        free(c->pv);
        c->pv = NULL;
    }
    mbedtls_platform_zeroize(c->session_pin, sizeof(c->session_pin));
    c->session_pin_len = 0;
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
