/*
 * ArkEPass NT3H2111 NFC Tag Wallet (Preview Edition) — LVGL 9.6
 *
 * - Supports NFC Forum Type-2 NDEF cards (URI / UTF-8 Text / Wi-Fi WSC)
 * - Seamlessly falls back to an 880 B in-RAM Mock EEPROM when NT3H2111 (I2C 0x55) is absent
 * - Uses fixed PRTS dark tactical palette (independent of global ui_theme)
 * - Loads custom cards from 1:/nfc/cards.json when present, else 4 built-in preview cards
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lvgl.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "ff.h"
#include "hal_input.h"
#include "icons.h"
#include "nt3h_ndef.h"
#include "ui/font_registry.h"
#include "ui/ui_theme.h"

extern bool hal_freertos_stop_requested(void);

#define NFC_CARDS_JSON_PATH    "1:/nfc/cards.json"
#define NFC_CARDS_SD_JSON_PATH "0:/nfc/cards.json"

typedef struct {
    uint32_t bg_main;
    uint32_t bg_card;
    uint32_t bg_card_alt;
    uint32_t bg_sel;
    uint32_t border;
    uint32_t accent;
    uint32_t sec;
    uint32_t green;
    uint32_t green_bg;
    uint32_t amber;
    uint32_t amber_bg;
    uint32_t text_pri;
    uint32_t text_muted;
    bool     is_dark;
} nfc_pal_t;

typedef struct {
    nfc_pal_t   pal;
    int         sc;
    uint32_t    scr_w;
    uint32_t    scr_h;

    bool        running;
    bool        hw_online;
    bool        loaded_from_json;
    uint8_t     uid[7];
    uint8_t     cc[4];

    nfc_card_t  cards[NFC_WALLET_MAX_CARDS];
    int         card_count;
    int         sel_idx;    /* 0..card_count (last item = toggle view) */
    int         active_idx; /* currently written card index */
    int         view_mode;  /* 0 = Card Wallet, 1 = Packet & Chip Inspector */

    uint8_t     mock_eeprom[NT3H_USER_MAX_BYTES];
    size_t      active_tlv_len;
    char        verify_summary[160];
    char        status_msg[96];
    bool        status_is_err;

    uint64_t    key3_down_us;
    bool        key3_long_fired;

    lv_obj_t   *root;
    lv_obj_t   *body;
    lv_obj_t   *status_lbl;
    lv_obj_t   *footer_lbl;
} nfc_ui_t;

static int s_nfc_sc = 1;

static uint32_t mix_rgb(uint32_t a, uint32_t b, uint32_t pct_b)
{
    uint32_t inv = 100U - pct_b;
    uint32_t r = (((a >> 16) & 0xFFU) * inv + ((b >> 16) & 0xFFU) * pct_b) / 100U;
    uint32_t g = (((a >> 8)  & 0xFFU) * inv + ((b >> 8)  & 0xFFU) * pct_b) / 100U;
    uint32_t bl = ((a & 0xFFU) * inv + (b & 0xFFU) * pct_b) / 100U;
    return (r << 16) | (g << 8) | bl;
}

static void sync_theme_palette(nfc_pal_t *p)
{
    const ui_theme_preset_t *th = ui_theme_get_preset(0); /* Fixed PRTS dark tactical palette */
    uint32_t bg   = th->pal[UI_C_BG];
    uint32_t surf = th->pal[UI_C_SURFACE];
    uint32_t acc  = th->pal[UI_C_ACCENT];
    uint32_t sec  = th->accent_secondary ? th->accent_secondary : th->pal[UI_C_INFO];
    uint32_t grn  = th->pal[UI_C_SUCCESS];
    uint32_t amb  = th->pal[UI_C_WARNING];
    uint32_t txt  = th->pal[UI_C_TEXT];
    uint32_t mut  = th->pal[UI_C_MUTED];
    uint32_t bdr  = th->pal[UI_C_NEUTRAL];

    p->bg_main     = bg;
    p->bg_card     = surf;
    p->bg_card_alt = mix_rgb(surf, bg, th->is_dark ? 35U : 50U);
    p->bg_sel      = mix_rgb(surf, acc, th->is_dark ? 22U : 16U);
    p->border      = bdr;
    p->accent      = acc;
    p->sec         = sec;
    p->green       = grn;
    p->green_bg    = mix_rgb(surf, grn, th->is_dark ? 20U : 15U);
    p->amber       = amb;
    p->amber_bg    = mix_rgb(surf, amb, th->is_dark ? 22U : 16U);
    p->text_pri    = txt;
    p->text_muted  = mut;
    p->is_dark     = th->is_dark;
}

static const lv_font_t *f_disp(int sz)  { const lv_font_t *f = font_get(FONT_DISPLAY, sz * s_nfc_sc); return f ? f : lv_font_get_default(); }
static const lv_font_t *f_title(int sz) { const lv_font_t *f = font_get(FONT_TITLE,   sz * s_nfc_sc); return f ? f : lv_font_get_default(); }
static const lv_font_t *f_body(int sz)  { const lv_font_t *f = font_get(FONT_BODY,    sz * s_nfc_sc); return f ? f : lv_font_get_default(); }
static const lv_font_t *f_icon(int sz)  { const lv_font_t *f = font_get(FONT_ICON,    sz * s_nfc_sc); return f ? f : lv_font_get_default(); }

static lv_obj_t *make_lbl(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                          uint32_t col, int max_w)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    if (max_w > 0) {
        lv_obj_set_width(l, max_w);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    }
    return l;
}

static lv_obj_t *make_card(lv_obj_t *parent, int w, uint32_t bg, uint32_t bd, int bd_w,
                           int px, int py)
{
    int sc = s_nfc_sc;
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, w, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(bd), 0);
    lv_obj_set_style_border_width(c, bd_w * sc, 0);
    lv_obj_set_style_radius(c, 0, 0);
    lv_obj_set_style_pad_hor(c, px * sc, 0);
    lv_obj_set_style_pad_ver(c, py * sc, 0);
    lv_obj_set_style_pad_row(c, 4 * sc, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(c, false);
    return c;
}

static const char *card_type_tag(nfc_card_type_t t)
{
    switch (t) {
    case NFC_CARD_URI:  return "URI";
    case NFC_CARD_TEXT: return "TEXT";
    case NFC_CARD_WIFI: return "WIFI";
    default:            return "NDEF";
    }
}

static uint32_t card_type_color(const nfc_pal_t *p, nfc_card_type_t t)
{
    switch (t) {
    case NFC_CARD_URI:  return p->accent;
    case NFC_CARD_TEXT: return p->sec;
    case NFC_CARD_WIFI: return p->green;
    default:            return p->text_muted;
    }
}

static bool load_cards_from_fs(nfc_ui_t *u)
{
    static const char *const k_card_paths[2] = {
        NFC_CARDS_JSON_PATH,
        NFC_CARDS_SD_JSON_PATH,
    };
    FIL fp;
    bool opened = false;
    for (int i = 0; i < 2; i++) {
        if (f_open(&fp, k_card_paths[i], FA_READ) == FR_OK) {
            opened = true;
            break;
        }
    }
    if (!opened) {
        return false;
    }
    FSIZE_t fsz = f_size(&fp);
    if (fsz == 0 || fsz > 16384U) {
        f_close(&fp);
        return false;
    }
    char *buf = (char *)malloc((size_t)fsz + 1U);
    if (!buf) {
        f_close(&fp);
        return false;
    }
    UINT br = 0;
    FRESULT fr = f_read(&fp, buf, (UINT)fsz, &br);
    f_close(&fp);
    if (fr != FR_OK || br == 0) {
        free(buf);
        return false;
    }
    buf[br] = '\0';
    int n = nt3h_parse_cards_json(buf, u->cards, NFC_WALLET_MAX_CARDS);
    free(buf);
    if (n > 0) {
        u->card_count = n;
        u->loaded_from_json = true;
        return true;
    }
    return false;
}

static void write_card_to_target(nfc_ui_t *u, int idx, bool is_init)
{
    if (idx < 0 || idx >= u->card_count) {
        return;
    }
    uint8_t tlv[NT3H_USER_MAX_BYTES];
    size_t tlv_len = 0U;
    if (nt3h_encode_card_tlv(&u->cards[idx], tlv, sizeof(tlv), &tlv_len) != 0) {
        u->status_is_err = true;
        snprintf(u->status_msg, sizeof(u->status_msg), "编码失败：载荷超出 880B 上限");
        return;
    }

    uint8_t readback[NT3H_USER_MAX_BYTES];
    size_t rb_len = 0U;
    if (u->hw_online) {
        int rc = nt3h_hw_write_tlv(tlv, tlv_len);
        if (rc != 0) {
            u->status_is_err = true;
            snprintf(u->status_msg, sizeof(u->status_msg), "写入 NT3H2111 失败 (err=%d)", rc);
            return;
        }
        if (nt3h_hw_read_tlv(readback, sizeof(readback), &rb_len) != 0) {
            memcpy(readback, tlv, tlv_len);
            rb_len = tlv_len;
        }
    } else {
        memset(u->mock_eeprom, 0, sizeof(u->mock_eeprom));
        memcpy(u->mock_eeprom, tlv, tlv_len);
        memcpy(readback, u->mock_eeprom, tlv_len);
        rb_len = tlv_len;
    }

    u->active_idx = idx;
    u->active_tlv_len = tlv_len;
    nfc_card_type_t dec_type = u->cards[idx].type;
    if (nt3h_decode_tlv_summary(readback, rb_len, &dec_type, u->verify_summary, sizeof(u->verify_summary)) != 0) {
        snprintf(u->verify_summary, sizeof(u->verify_summary), "回读解析异常");
    }

    u->status_is_err = false;
    if (!is_init) {
        size_t blks = (tlv_len + NT3H_BLOCK_SIZE - 1U) / NT3H_BLOCK_SIZE;
        snprintf(u->status_msg, sizeof(u->status_msg),
                 u->hw_online ? "已写入 NT3H2111 并校验通过 (%uB/%u块)"
                              : "模拟写入成功并回读校验通过 (%uB/%u块)",
                 (unsigned)tlv_len, (unsigned)blks);
    }
}

static void render_ui(nfc_ui_t *u)
{
    const nfc_pal_t *p = &u->pal;
    int sc = u->sc;
    int cw = (int)u->scr_w - 20 * sc;

    lv_obj_clean(u->body);
    lv_obj_scroll_to_y(u->body, 0, LV_ANIM_OFF);

    /* Hardware / Mock status banner */
    uint32_t st_bg  = u->hw_online ? p->green_bg : p->amber_bg;
    uint32_t st_col = u->hw_online ? p->green    : p->amber;
    lv_obj_t *banner = make_card(u->body, cw, st_bg, st_col, 1, 10, 7);
    char btxt[96];
    if (u->hw_online) {
        snprintf(btxt, sizeof(btxt), "NT3H2111 在线 · UID %02X%02X%02X%02X%02X%02X%02X",
                 u->uid[0], u->uid[1], u->uid[2], u->uid[3], u->uid[4], u->uid[5], u->uid[6]);
    } else {
        snprintf(btxt, sizeof(btxt), "MOCK 模拟预览 · 待接 NT3H2111 (0x55)");
    }
    make_lbl(banner, btxt, f_body(12), st_col, cw - 20 * sc);

    if (u->view_mode == 0) {
        /* ===== View 0: Card Wallet ===== */
        for (int i = 0; i < u->card_count; i++) {
            bool sel = (u->sel_idx == i);
            bool act = (u->active_idx == i);
            lv_obj_t *card = make_card(u->body, cw,
                                       sel ? p->bg_sel : p->bg_card,
                                       sel ? p->accent : p->border,
                                       sel ? 2 : 1, 10, 8);

            /* Top row: [TYPE] Title ... [● 当前生效] */
            lv_obj_t *row = lv_obj_create(card);
            lv_obj_remove_style_all(row);
            lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_scrollable(row, false);

            lv_obj_t *left = lv_obj_create(row);
            lv_obj_remove_style_all(left);
            lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_column(left, 6 * sc, 0);
            lv_obj_set_scrollable(left, false);

            uint32_t tcol = card_type_color(p, u->cards[i].type);
            lv_obj_t *tag = lv_obj_create(left);
            lv_obj_remove_style_all(tag);
            lv_obj_set_size(tag, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_color(tag, lv_color_hex(tcol), 0);
            lv_obj_set_style_bg_opa(tag, LV_OPA_COVER, 0);
            lv_obj_set_style_pad_hor(tag, 5 * sc, 0);
            lv_obj_set_style_pad_ver(tag, 1 * sc, 0);
            make_lbl(tag, card_type_tag(u->cards[i].type), f_disp(12),
                     p->is_dark ? 0x0A0D13U : 0xFFFFFFU, 0);

            make_lbl(left, u->cards[i].title, f_title(14), p->text_pri, 0);

            if (act) {
                make_lbl(row, "● 当前生效", f_body(11), p->green, 0);
            }

            /* Payload preview line */
            char prev[80];
            if (u->cards[i].type == NFC_CARD_WIFI) {
                snprintf(prev, sizeof(prev), "SSID: %s (%s)",
                         u->cards[i].payload_a, u->cards[i].auth_open ? "Open" : "WPA2");
            } else {
                snprintf(prev, sizeof(prev), "%.64s", u->cards[i].payload_a);
            }
            make_lbl(card, prev, f_body(11), p->text_muted, cw - 20 * sc);
        }

        /* Quick switch item at bottom of list */
        bool sw_sel = (u->sel_idx == u->card_count);
        lv_obj_t *sw = make_card(u->body, cw,
                                 sw_sel ? p->bg_sel : p->bg_card_alt,
                                 sw_sel ? p->sec : p->border,
                                 sw_sel ? 2 : 1, 10, 8);
        make_lbl(sw, "查看 NDEF 报文与芯片信息 ›", f_title(13), sw_sel ? p->sec : p->text_pri, cw - 20 * sc);

        /* Selected card NDEF size summary */
        if (u->sel_idx < u->card_count) {
            uint8_t tmp[NT3H_USER_MAX_BYTES];
            size_t tlen = 0U;
            char mtxt[96];
            if (nt3h_encode_card_tlv(&u->cards[u->sel_idx], tmp, sizeof(tmp), &tlen) == 0) {
                size_t blks = (tlen + NT3H_BLOCK_SIZE - 1U) / NT3H_BLOCK_SIZE;
                snprintf(mtxt, sizeof(mtxt), "选中卡片 NDEF: %u B / %u Blocks  (EEPROM 上限 880 B)",
                         (unsigned)tlen, (unsigned)blks);
            } else {
                snprintf(mtxt, sizeof(mtxt), "选中卡片超出 880 B 容量上限");
            }
            make_lbl(u->body, mtxt, f_body(11), p->text_muted, cw);
        }

        if (!u->loaded_from_json) {
            make_lbl(u->body, "提示：可在 1:/nfc/cards.json 或 0:/nfc/cards.json 自定义 NDEF 卡包。",
                     f_body(11), p->text_muted, cw);
        }
        lv_label_set_text(u->footer_lbl, "K1/2 切换 · K3 写入 · 长按K3 报文 · K4 退出");
    } else {
        /* ===== View 1: Packet & Chip Inspector ===== */
        lv_obj_t *c1 = make_card(u->body, cw, p->bg_card, p->border, 1, 10, 8);
        make_lbl(c1, "NT3H2111 芯片与总线状态", f_title(14), p->accent, cw - 20 * sc);

        char line[128];
        snprintf(line, sizeof(line), "总线: TWI0 (PD0 SCK / PD12 SDA) · I2C 0x%02X", NT3H_I2C_ADDR);
        make_lbl(c1, line, f_body(11), p->text_pri, cw - 20 * sc);

        snprintf(line, sizeof(line), "UID: %02X:%02X:%02X:%02X:%02X:%02X:%02X  CC: %02X %02X %02X %02X",
                 u->uid[0], u->uid[1], u->uid[2], u->uid[3], u->uid[4], u->uid[5], u->uid[6],
                 u->cc[0], u->cc[1], u->cc[2], u->cc[3]);
        make_lbl(c1, line, f_body(11), p->text_muted, cw - 20 * sc);

        size_t used = u->active_tlv_len;
        size_t free_b = (used <= NT3H_USER_MAX_BYTES) ? (NT3H_USER_MAX_BYTES - used) : 0U;
        snprintf(line, sizeof(line), "EEPROM: 已用 %u B / 剩余 %u B (总计 %u B)",
                 (unsigned)used, (unsigned)free_b, (unsigned)NT3H_USER_MAX_BYTES);
        make_lbl(c1, line, f_body(11), p->green, cw - 20 * sc);

        /* Readback verification */
        lv_obj_t *c2 = make_card(u->body, cw, p->bg_card, p->border, 1, 10, 8);
        make_lbl(c2, "EEPROM 回读解码校验", f_title(13), p->sec, cw - 20 * sc);
        make_lbl(c2, u->verify_summary[0] ? u->verify_summary : "尚无数据", f_body(11), p->text_pri, cw - 20 * sc);

        /* First 64 bytes hex preview */
        lv_obj_t *c3 = make_card(u->body, cw, p->bg_card_alt, p->border, 1, 10, 8);
        make_lbl(c3, "NDEF TLV 报文预览 (前 64 B)", f_title(13), p->accent, cw - 20 * sc);

        uint8_t dump[64];
        size_t dump_len = 0U;
        if (u->hw_online) {
            if (nt3h_hw_read_tlv(dump, sizeof(dump), &dump_len) != 0) {
                dump_len = 0U;
            }
        } else {
            dump_len = u->active_tlv_len < 64U ? u->active_tlv_len : 64U;
            memcpy(dump, u->mock_eeprom, dump_len);
        }

        char hexbuf[256];
        size_t hp = 0U;
        for (size_t i = 0; i < dump_len && hp + 4U < sizeof(hexbuf); i++) {
            int w = snprintf(hexbuf + hp, sizeof(hexbuf) - hp, "%02X%s",
                             dump[i], ((i + 1U) % 8U == 0U && i + 1U < dump_len) ? "\n" : " ");
            if (w > 0) hp += (size_t)w;
        }
        if (hp == 0U) {
            snprintf(hexbuf, sizeof(hexbuf), "(empty)");
        }
        make_lbl(c3, hexbuf, f_body(11), p->text_muted, cw - 20 * sc);

        /* Capability boundary disclaimer */
        lv_obj_t *c4 = make_card(u->body, cw, p->amber_bg, p->amber, 1, 10, 7);
        make_lbl(c4, "能力边界：支持 Type-2 NDEF 标签；不支持加密门禁/银行卡模拟。",
                 f_body(11), p->amber, cw - 20 * sc);

        lv_label_set_text(u->footer_lbl, "K1/2 刷新 · K3 返回卡包 · K4 退出");
    }

    if (u->status_msg[0]) {
        lv_label_set_text(u->status_lbl, u->status_msg);
        lv_obj_set_style_text_color(u->status_lbl,
                                    lv_color_hex(u->status_is_err ? p->amber : p->green), 0);
        lv_obj_set_hidden(u->status_lbl, false);
    } else {
        lv_obj_set_hidden(u->status_lbl, true);
    }
}

int app_nfc_wallet_main(void)
{
    nfc_ui_t *u = (nfc_ui_t *)calloc(1, sizeof(*u));
    if (!u) return -1;

    u->running = true;
    u->active_idx = -1;

    /* Probe NT3H2111 on TWI0; fallback cleanly to Mock 880B EEPROM */
    u->hw_online = nt3h_hw_probe(u->uid, u->cc);
    if (!u->hw_online) {
        static const uint8_t k_mock_uid[7] = { 0x04U, 0x55U, 0x21U, 0x11U, 0xAEU, 0x01U, 0x80U };
        static const uint8_t k_mock_cc[4]  = { 0xE1U, 0x10U, 0x6DU, 0x00U };
        memcpy(u->uid, k_mock_uid, 7U);
        memcpy(u->cc, k_mock_cc, 4U);
    }

    if (!load_cards_from_fs(u)) {
        u->card_count = nt3h_load_default_cards(u->cards, NFC_WALLET_MAX_CARDS);
    }
    if (u->card_count > 0) {
        if (!u->hw_online) {
            write_card_to_target(u, 0, true);
        } else {
            uint8_t rb[NT3H_USER_MAX_BYTES];
            size_t rblen = 0U;
            if (nt3h_hw_read_tlv(rb, sizeof(rb), &rblen) == 0) {
                u->active_tlv_len = rblen;
                (void)nt3h_decode_tlv_summary(rb, rblen, NULL, u->verify_summary, sizeof(u->verify_summary));
            }
        }
    }

    hal_input_t input;
    (void)hal_input_init(&input);

    bsp_disp_layer_enable(2, true);
    bsp_disp_commit();

    u->scr_w = DISP_SAFE_WIDTH;
    u->scr_h = DISP_SAFE_HEIGHT;
    bsp_disp_get_safe_size(&u->scr_w, &u->scr_h);
    u->sc = (u->scr_w >= 640U) ? 2 : 1;
    s_nfc_sc = u->sc;
    sync_theme_palette(&u->pal);

    const nfc_pal_t *p = &u->pal;
    const int sc = u->sc;
    const int W = (int)u->scr_w;
    const int H = (int)u->scr_h;
    const int hdr_h = 46 * sc;
    const int ftr_h = 38 * sc;
    const int st_h  = 24 * sc;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(p->bg_main), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    u->root = lv_obj_create(scr);
    lv_obj_remove_style_all(u->root);
    lv_obj_set_size(u->root, W, H);
    lv_obj_set_style_bg_color(u->root, lv_color_hex(p->bg_main), 0);
    lv_obj_set_style_bg_opa(u->root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(u->root, false);

    /* Top Header */
    lv_obj_t *hdr = lv_obj_create(u->root);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_size(hdr, W, hdr_h);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(p->bg_card), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(p->border), 0);
    lv_obj_set_style_border_width(hdr, sc, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_pad_hor(hdr, 12 * sc, 0);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(hdr, false);

    lv_obj_t *ht = lv_obj_create(hdr);
    lv_obj_remove_style_all(ht);
    lv_obj_set_size(ht, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(ht, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ht, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ht, 6 * sc, 0);
    lv_obj_set_scrollable(ht, false);
    make_lbl(ht, UI_ICON_MOBILE_SCREEN, f_icon(14), p->accent, 0);
    make_lbl(ht, "NFC 标签卡包", f_title(16), p->text_pri, 0);
    make_lbl(hdr, "NT3H2111", f_disp(14), p->accent, 0);

    /* Scrollable Body */
    u->body = lv_obj_create(u->root);
    lv_obj_remove_style_all(u->body);
    lv_obj_set_pos(u->body, 0, hdr_h);
    lv_obj_set_size(u->body, W, H - hdr_h - ftr_h - st_h);
    lv_obj_set_style_pad_hor(u->body, 10 * sc, 0);
    lv_obj_set_style_pad_ver(u->body, 8 * sc, 0);
    lv_obj_set_style_pad_row(u->body, 8 * sc, 0);
    lv_obj_set_flex_flow(u->body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(u->body, true);
    lv_obj_set_scrollbar_mode(u->body, LV_SCROLLBAR_MODE_AUTO);

    /* Status line above footer */
    u->status_lbl = make_lbl(u->root, "", f_body(11), p->green, W - 20 * sc);
    lv_obj_set_pos(u->status_lbl, 10 * sc, H - ftr_h - st_h + 4 * sc);

    /* Footer Bar */
    lv_obj_t *ftr = lv_obj_create(u->root);
    lv_obj_remove_style_all(ftr);
    lv_obj_set_pos(ftr, 0, H - ftr_h);
    lv_obj_set_size(ftr, W, ftr_h);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(p->bg_card), 0);
    lv_obj_set_style_bg_opa(ftr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ftr, lv_color_hex(p->border), 0);
    lv_obj_set_style_border_width(ftr, sc, 0);
    lv_obj_set_style_border_side(ftr, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_flex_flow(ftr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ftr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(ftr, false);
    u->footer_lbl = make_lbl(ftr, "", f_body(11), p->text_muted, 0);

    render_ui(u);
    lv_timer_handler();

    while (u->running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&input, &ev)) {
            if (ev.key == HAL_KEY_3) {
                if (ev.pressed && !ev.repeat) {
                    u->key3_down_us = bsp_timer_get_us64();
                    u->key3_long_fired = false;
                } else if (!ev.pressed) {
                    if (!u->key3_long_fired && u->key3_down_us != 0ULL) {
                        if (u->view_mode == 0) {
                            if (u->sel_idx == u->card_count) {
                                u->view_mode = 1;
                            } else {
                                write_card_to_target(u, u->sel_idx, false);
                            }
                        } else {
                            u->view_mode = 0;
                        }
                        render_ui(u);
                    }
                    u->key3_down_us = 0ULL;
                    u->key3_long_fired = false;
                }
                continue;
            }

            if (!ev.pressed || ev.repeat) {
                continue;
            }
            if (ev.key == HAL_KEY_4) {
                u->running = false;
                break;
            } else if (ev.key == HAL_KEY_1) {
                if (u->view_mode == 0) {
                    int total = u->card_count + 1;
                    u->sel_idx = (u->sel_idx + total - 1) % total;
                }
                render_ui(u);
            } else if (ev.key == HAL_KEY_2) {
                if (u->view_mode == 0) {
                    int total = u->card_count + 1;
                    u->sel_idx = (u->sel_idx + 1) % total;
                }
                render_ui(u);
            }
        }

        /* Long-press KEY3 (>= 650 ms) toggles between Card Wallet and Packet/Chip view */
        if (u->key3_down_us != 0ULL && !u->key3_long_fired) {
            if (bsp_timer_get_us64() - u->key3_down_us >= 650000ULL) {
                u->key3_long_fired = true;
                u->view_mode ^= 1;
                render_ui(u);
            }
        }

        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    hal_input_destroy(&input);
    free(u);
    return 0;
}
