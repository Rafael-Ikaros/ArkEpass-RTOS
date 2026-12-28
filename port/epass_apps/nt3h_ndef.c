/*
 * NXP NT3H2111 (NTAG I2C plus 1K) Type-2 NDEF TLV Codec, JSON Card Loader & I2C Driver
 */

#include "nt3h_ndef.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "utils/cJSON.h"

#ifndef EPASS_HOST_TEST
#include "bsp_i2c.h"
#include "bsp_timer.h"
#endif

typedef struct {
    uint8_t     code;
    const char *prefix;
    size_t      len;
} uri_prefix_t;

static const uri_prefix_t k_uri_prefixes[] = {
    { 0x02U, "https://www.", 12U },
    { 0x01U, "http://www.",  11U },
    { 0x04U, "https://",      8U },
    { 0x03U, "http://",       7U },
    { 0x06U, "mailto:",       7U },
    { 0x05U, "tel:",          4U },
};

static const char *uri_prefix_from_code(uint8_t code)
{
    switch (code) {
    case 0x01U: return "http://www.";
    case 0x02U: return "https://www.";
    case 0x03U: return "http://";
    case 0x04U: return "https://";
    case 0x05U: return "tel:";
    case 0x06U: return "mailto:";
    default:    return "";
    }
}

/* Wrap a raw NDEF message into a Type-2 NDEF TLV: [0x03, L(1 or 3), <ndef>, 0xFE] */
static int wrap_ndef_tlv(const uint8_t *ndef, size_t ndef_len,
                         uint8_t *out, size_t cap, size_t *out_len)
{
    if (!ndef || ndef_len == 0U || !out || !out_len) {
        return -1;
    }
    size_t hdr_len = (ndef_len < 0xFFU) ? 2U : 4U;
    size_t total = hdr_len + ndef_len + 1U;
    if (total > NT3H_USER_MAX_BYTES || total > cap) {
        return -2;
    }

    size_t pos = 0U;
    out[pos++] = 0x03U; /* NDEF Message TLV */
    if (ndef_len < 0xFFU) {
        out[pos++] = (uint8_t)ndef_len;
    } else {
        out[pos++] = 0xFFU;
        out[pos++] = (uint8_t)((ndef_len >> 8) & 0xFFU);
        out[pos++] = (uint8_t)(ndef_len & 0xFFU);
    }
    memcpy(out + pos, ndef, ndef_len);
    pos += ndef_len;
    out[pos++] = 0xFEU; /* Terminator TLV */
    *out_len = pos;
    return 0;
}

static int build_ndef_record(uint8_t tnf, const uint8_t *type, uint8_t type_len,
                             const uint8_t *payload, size_t payload_len,
                             uint8_t *out_tlv, size_t cap, size_t *out_len)
{
    if (!type || type_len == 0U || (!payload && payload_len > 0U) || !out_tlv || !out_len) {
        return -1;
    }
    bool sr = (payload_len <= 255U);
    size_t rec_hdr = 2U + (sr ? 1U : 4U) + type_len;
    size_t ndef_len = rec_hdr + payload_len;
    if (ndef_len + 5U > NT3H_USER_MAX_BYTES) {
        return -2;
    }

    uint8_t ndef[NT3H_USER_MAX_BYTES];
    size_t pos = 0U;
    uint8_t flags = (uint8_t)(0xC0U | (sr ? 0x10U : 0x00U) | (tnf & 0x07U)); /* MB=1, ME=1 */
    ndef[pos++] = flags;
    ndef[pos++] = type_len;
    if (sr) {
        ndef[pos++] = (uint8_t)payload_len;
    } else {
        ndef[pos++] = (uint8_t)((payload_len >> 24) & 0xFFU);
        ndef[pos++] = (uint8_t)((payload_len >> 16) & 0xFFU);
        ndef[pos++] = (uint8_t)((payload_len >> 8) & 0xFFU);
        ndef[pos++] = (uint8_t)(payload_len & 0xFFU);
    }
    memcpy(ndef + pos, type, type_len);
    pos += type_len;
    if (payload_len > 0U) {
        memcpy(ndef + pos, payload, payload_len);
        pos += payload_len;
    }

    return wrap_ndef_tlv(ndef, pos, out_tlv, cap, out_len);
}

int nt3h_encode_uri_tlv(const char *uri, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!uri || !uri[0] || !out || !out_len) {
        return -1;
    }
    uint8_t code = 0x00U;
    const char *rest = uri;
    for (size_t i = 0; i < sizeof(k_uri_prefixes) / sizeof(k_uri_prefixes[0]); i++) {
        if (strncmp(uri, k_uri_prefixes[i].prefix, k_uri_prefixes[i].len) == 0) {
            code = k_uri_prefixes[i].code;
            rest = uri + k_uri_prefixes[i].len;
            break;
        }
    }

    size_t rest_len = strlen(rest);
    if (1U + rest_len > NT3H_USER_MAX_BYTES - 12U) {
        return -2;
    }

    uint8_t payload[NT3H_USER_MAX_BYTES];
    payload[0] = code;
    if (rest_len > 0U) {
        memcpy(payload + 1U, rest, rest_len);
    }
    static const uint8_t k_type_u[1] = { 'U' };
    return build_ndef_record(0x01U, k_type_u, 1U, payload, 1U + rest_len, out, cap, out_len);
}

int nt3h_encode_text_tlv(const char *lang, const char *text, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!text || !text[0] || !out || !out_len) {
        return -1;
    }
    if (!lang || !lang[0]) {
        lang = "zh";
    }
    size_t lang_len = strlen(lang);
    if (lang_len > 32U) {
        lang_len = 32U;
    }
    size_t text_len = strlen(text);
    if (1U + lang_len + text_len > NT3H_USER_MAX_BYTES - 12U) {
        return -2;
    }

    uint8_t payload[NT3H_USER_MAX_BYTES];
    payload[0] = (uint8_t)(lang_len & 0x3FU); /* bit7=0 => UTF-8 */
    memcpy(payload + 1U, lang, lang_len);
    memcpy(payload + 1U + lang_len, text, text_len);

    static const uint8_t k_type_t[1] = { 'T' };
    return build_ndef_record(0x01U, k_type_t, 1U, payload, 1U + lang_len + text_len, out, cap, out_len);
}

static size_t wsc_put_attr(uint8_t *buf, size_t pos, size_t max_len,
                           uint16_t attr_id, const void *val, uint16_t val_len)
{
    if (pos + 4U + val_len > max_len) {
        return 0U;
    }
    buf[pos++] = (uint8_t)((attr_id >> 8) & 0xFFU);
    buf[pos++] = (uint8_t)(attr_id & 0xFFU);
    buf[pos++] = (uint8_t)((val_len >> 8) & 0xFFU);
    buf[pos++] = (uint8_t)(val_len & 0xFFU);
    if (val_len > 0U && val) {
        memcpy(buf + pos, val, val_len);
        pos += val_len;
    }
    return pos;
}

int nt3h_encode_wifi_tlv(const char *ssid, const char *pass, bool open_net,
                         uint8_t *out, size_t cap, size_t *out_len)
{
    if (!ssid || !ssid[0] || !out || !out_len) {
        return -1;
    }
    size_t ssid_len = strlen(ssid);
    size_t pass_len = (open_net || !pass) ? 0U : strlen(pass);
    if (ssid_len > 64U || pass_len > 64U) {
        return -2;
    }

    uint8_t cred_body[256];
    size_t cpos = 0U;
    uint8_t net_idx[1] = { 0x01U };
    uint8_t auth_val[2] = { 0x00U, open_net ? 0x01U : 0x20U }; /* Open=0x0001, WPA2-Personal=0x0020 */
    uint8_t enc_val[2]  = { 0x00U, open_net ? 0x01U : 0x08U }; /* None=0x0001, AES=0x0008 */
    uint8_t mac_bcast[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };

    cpos = wsc_put_attr(cred_body, cpos, sizeof(cred_body), 0x1026U, net_idx, 1U);
    if (cpos == 0U) return -2;
    cpos = wsc_put_attr(cred_body, cpos, sizeof(cred_body), 0x1045U, ssid, (uint16_t)ssid_len);
    if (cpos == 0U) return -2;
    cpos = wsc_put_attr(cred_body, cpos, sizeof(cred_body), 0x1003U, auth_val, 2U);
    if (cpos == 0U) return -2;
    cpos = wsc_put_attr(cred_body, cpos, sizeof(cred_body), 0x100FU, enc_val, 2U);
    if (cpos == 0U) return -2;
    cpos = wsc_put_attr(cred_body, cpos, sizeof(cred_body), 0x1027U, pass, (uint16_t)pass_len);
    if (cpos == 0U) return -2;
    cpos = wsc_put_attr(cred_body, cpos, sizeof(cred_body), 0x1020U, mac_bcast, 6U);
    if (cpos == 0U) return -2;

    uint8_t wsc_payload[264];
    size_t wpos = wsc_put_attr(wsc_payload, 0U, sizeof(wsc_payload), 0x100EU, cred_body, (uint16_t)cpos);
    if (wpos == 0U) {
        return -2;
    }

    static const char k_mime[] = "application/vnd.wfa.wsc";
    return build_ndef_record(0x02U, (const uint8_t *)k_mime, (uint8_t)(sizeof(k_mime) - 1U),
                             wsc_payload, wpos, out, cap, out_len);
}

int nt3h_encode_card_tlv(const nfc_card_t *card, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!card || !out || !out_len) {
        return -1;
    }
    switch (card->type) {
    case NFC_CARD_URI:
        return nt3h_encode_uri_tlv(card->payload_a, out, cap, out_len);
    case NFC_CARD_TEXT:
        return nt3h_encode_text_tlv(card->payload_b[0] ? card->payload_b : "zh",
                                    card->payload_a, out, cap, out_len);
    case NFC_CARD_WIFI:
        return nt3h_encode_wifi_tlv(card->payload_a, card->payload_b, card->auth_open,
                                    out, cap, out_len);
    default:
        return -1;
    }
}

static int parse_tlv_ndef_slice(const uint8_t *tlv, size_t len,
                                const uint8_t **ndef_out, size_t *ndef_len_out)
{
    if (!tlv || len < 3U) {
        return -1;
    }
    size_t pos = 0U;
    while (pos < len) {
        uint8_t tag = tlv[pos++];
        if (tag == 0x00U) {
            continue; /* NULL TLV */
        }
        if (tag == 0xFEU) {
            return -2; /* Terminator reached before NDEF TLV */
        }
        if (pos >= len) {
            return -3;
        }
        size_t vlen = tlv[pos++];
        if (vlen == 0xFFU) {
            if (pos + 2U > len) return -3;
            vlen = ((size_t)tlv[pos] << 8) | (size_t)tlv[pos + 1U];
            pos += 2U;
        }
        if (pos + vlen > len) {
            return -4;
        }
        if (tag == 0x03U) {
            *ndef_out = tlv + pos;
            *ndef_len_out = vlen;
            return 0;
        }
        pos += vlen;
    }
    return -2;
}

int nt3h_decode_tlv_summary(const uint8_t *tlv, size_t len,
                            nfc_card_type_t *type_out, char *summary, size_t summary_cap)
{
    if (!tlv || len == 0U || !summary || summary_cap < 8U) {
        return -1;
    }
    const uint8_t *ndef = NULL;
    size_t ndef_len = 0U;
    int rc = parse_tlv_ndef_slice(tlv, len, &ndef, &ndef_len);
    if (rc != 0 || ndef_len < 4U) {
        return -2;
    }

    uint8_t flags = ndef[0];
    uint8_t tnf = flags & 0x07U;
    bool sr = (flags & 0x10U) != 0U;
    bool il = (flags & 0x08U) != 0U;

    size_t pos = 1U;
    uint8_t type_len = ndef[pos++];
    size_t payload_len = 0U;
    if (sr) {
        if (pos >= ndef_len) return -3;
        payload_len = ndef[pos++];
    } else {
        if (pos + 4U > ndef_len) return -3;
        payload_len = ((size_t)ndef[pos] << 24) | ((size_t)ndef[pos + 1U] << 16) |
                      ((size_t)ndef[pos + 2U] << 8) | (size_t)ndef[pos + 3U];
        pos += 4U;
    }
    uint8_t id_len = 0U;
    if (il) {
        if (pos >= ndef_len) return -3;
        id_len = ndef[pos++];
    }
    if (pos + type_len + id_len + payload_len > ndef_len) {
        return -4;
    }

    const uint8_t *type = ndef + pos;
    pos += type_len + id_len;
    const uint8_t *payload = ndef + pos;

    /* 1. Well-known URI Record */
    if (tnf == 0x01U && type_len == 1U && type[0] == 'U' && payload_len >= 1U) {
        const char *pfx = uri_prefix_from_code(payload[0]);
        if (type_out) *type_out = NFC_CARD_URI;
        snprintf(summary, summary_cap, "%s%.*s", pfx, (int)(payload_len - 1U), (const char *)(payload + 1U));
        return 0;
    }

    /* 2. Well-known Text Record */
    if (tnf == 0x01U && type_len == 1U && type[0] == 'T' && payload_len >= 1U) {
        size_t lang_len = (size_t)(payload[0] & 0x3FU);
        if (1U + lang_len > payload_len) return -5;
        if (type_out) *type_out = NFC_CARD_TEXT;
        snprintf(summary, summary_cap, "%.*s",
                 (int)(payload_len - 1U - lang_len),
                 (const char *)(payload + 1U + lang_len));
        return 0;
    }

    /* 3. MIME Wi-Fi Simple Config (WSC) Record */
    static const char k_mime[] = "application/vnd.wfa.wsc";
    if (tnf == 0x02U && type_len == sizeof(k_mime) - 1U &&
        memcmp(type, k_mime, sizeof(k_mime) - 1U) == 0) {
        char ssid[68] = "";
        bool is_open = false;
        size_t wpos = 0U;
        while (wpos + 4U <= payload_len) {
            uint16_t aid = (uint16_t)(((uint16_t)payload[wpos] << 8) | payload[wpos + 1U]);
            uint16_t alen = (uint16_t)(((uint16_t)payload[wpos + 2U] << 8) | payload[wpos + 3U]);
            wpos += 4U;
            if (wpos + alen > payload_len) break;
            if (aid == 0x100EU) {
                /* Unwrap Credential container */
                size_t cpos = 0U;
                const uint8_t *cb = payload + wpos;
                while (cpos + 4U <= alen) {
                    uint16_t cid = (uint16_t)(((uint16_t)cb[cpos] << 8) | cb[cpos + 1U]);
                    uint16_t clen = (uint16_t)(((uint16_t)cb[cpos + 2U] << 8) | cb[cpos + 3U]);
                    cpos += 4U;
                    if (cpos + clen > alen) break;
                    if (cid == 0x1045U) {
                        size_t n = clen < sizeof(ssid) - 1U ? clen : sizeof(ssid) - 1U;
                        memcpy(ssid, cb + cpos, n);
                        ssid[n] = '\0';
                    } else if (cid == 0x1003U && clen == 2U) {
                        uint16_t auth = (uint16_t)(((uint16_t)cb[cpos] << 8) | cb[cpos + 1U]);
                        is_open = (auth == 0x0001U);
                    }
                    cpos += clen;
                }
            }
            wpos += alen;
        }
        if (type_out) *type_out = NFC_CARD_WIFI;
        snprintf(summary, summary_cap, "Wi-Fi: %s (%s)",
                 ssid[0] ? ssid : "<empty>", is_open ? "Open" : "WPA2");
        return 0;
    }

    return -6;
}

static bool str_ieq(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void copy_trunc(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, cap, "%s", src);
}

int nt3h_parse_cards_json(const char *json_str, nfc_card_t *cards, int max_cards)
{
    if (!json_str || !cards || max_cards <= 0) {
        return -1;
    }
    cJSON *root = cJSON_Parse(json_str);
    if (!root) {
        return -2;
    }
    cJSON *arr = NULL;
    if (cJSON_IsArray(root)) {
        arr = root;
    } else if (cJSON_IsObject(root)) {
        cJSON *jc = cJSON_GetObjectItemCaseSensitive(root, "cards");
        if (cJSON_IsArray(jc)) {
            arr = jc;
        }
    }
    if (!arr) {
        cJSON_Delete(root);
        return -3;
    }

    int count = 0;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (count >= max_cards) break;
        if (!cJSON_IsObject(it)) continue;

        cJSON *jtype = cJSON_GetObjectItemCaseSensitive(it, "type");
        cJSON *jtitle = cJSON_GetObjectItemCaseSensitive(it, "title");
        cJSON *jpa = cJSON_GetObjectItemCaseSensitive(it, "payload_a");
        cJSON *jpb = cJSON_GetObjectItemCaseSensitive(it, "payload_b");
        cJSON *jopen = cJSON_GetObjectItemCaseSensitive(it, "auth_open");

        nfc_card_t c;
        memset(&c, 0, sizeof(c));
        const char *ts = cJSON_IsString(jtype) ? jtype->valuestring : "uri";
        if (str_ieq(ts, "text")) {
            c.type = NFC_CARD_TEXT;
        } else if (str_ieq(ts, "wifi")) {
            c.type = NFC_CARD_WIFI;
        } else {
            c.type = NFC_CARD_URI;
        }

        if (!cJSON_IsString(jpa)) {
            if (c.type == NFC_CARD_URI) jpa = cJSON_GetObjectItemCaseSensitive(it, "uri");
            else if (c.type == NFC_CARD_TEXT) jpa = cJSON_GetObjectItemCaseSensitive(it, "text");
            else jpa = cJSON_GetObjectItemCaseSensitive(it, "ssid");
        }
        if (!cJSON_IsString(jpb)) {
            if (c.type == NFC_CARD_TEXT) jpb = cJSON_GetObjectItemCaseSensitive(it, "lang");
            else if (c.type == NFC_CARD_WIFI) jpb = cJSON_GetObjectItemCaseSensitive(it, "password");
        }
        if (!cJSON_IsString(jpa) || !jpa->valuestring || !jpa->valuestring[0]) {
            continue;
        }

        copy_trunc(c.title, sizeof(c.title),
                   (cJSON_IsString(jtitle) && jtitle->valuestring && jtitle->valuestring[0])
                       ? jtitle->valuestring : "NFC 卡片");
        copy_trunc(c.payload_a, sizeof(c.payload_a), jpa->valuestring);
        if (cJSON_IsString(jpb) && jpb->valuestring) {
            copy_trunc(c.payload_b, sizeof(c.payload_b), jpb->valuestring);
        } else if (c.type == NFC_CARD_TEXT) {
            copy_trunc(c.payload_b, sizeof(c.payload_b), "zh");
        }
        c.auth_open = cJSON_IsTrue(jopen);
        cards[count++] = c;
    }

    cJSON_Delete(root);
    return count;
}

int nt3h_load_default_cards(nfc_card_t *cards, int max_cards)
{
    if (!cards || max_cards <= 0) {
        return 0;
    }
    static const nfc_card_t k_defaults[4] = {
        {
            .title     = "ArkEPass 项目主页",
            .type      = NFC_CARD_URI,
            .payload_a = "https://github.com/rhodesepass/ArkEpass-RTOS",
            .payload_b = "",
            .auth_open = false,
        },
        {
            .title     = "博士电子名片",
            .type      = NFC_CARD_TEXT,
            .payload_a = "Rhodes Island PRTS // Doctor Pass (NT3H2111 Preview)",
            .payload_b = "zh",
            .auth_open = false,
        },
        {
            .title     = "访客 Wi-Fi 一碰连",
            .type      = NFC_CARD_WIFI,
            .payload_a = "ArkEPass-Guest",
            .payload_b = "rhodes2026",
            .auth_open = false,
        },
        {
            .title     = "个人主页 / 扩列直达",
            .type      = NFC_CARD_URI,
            .payload_a = "https://arkepass.local/card",
            .payload_b = "",
            .auth_open = false,
        },
    };
    int n = (max_cards < 4) ? max_cards : 4;
    for (int i = 0; i < n; i++) {
        cards[i] = k_defaults[i];
    }
    return n;
}

#ifndef EPASS_HOST_TEST

bool nt3h_hw_probe(uint8_t uid_out[7], uint8_t cc_out[4])
{
    bsp_i2c0_init(100000U);

    uint8_t blk0 = 0x00U;
    uint8_t buf[NT3H_BLOCK_SIZE];
    memset(buf, 0, sizeof(buf));
    if (bsp_i2c0_write_read(NT3H_I2C_ADDR, &blk0, 1U, buf, NT3H_BLOCK_SIZE) != 0) {
        return false;
    }

    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0; i < NT3H_BLOCK_SIZE; i++) {
        if (buf[i] != 0x00U) all_zero = false;
        if (buf[i] != 0xFFU) all_ff = false;
    }
    if (all_zero || all_ff) {
        return false;
    }
    /* NTAG I2C plus Capability Container starts at byte 12 of Block 0 with magic 0xE1 */
    if (buf[12] != 0xE1U) {
        return false;
    }

    if (uid_out) {
        memcpy(uid_out, buf, 7U);
    }
    if (cc_out) {
        memcpy(cc_out, buf + 12U, 4U);
    }
    return true;
}

int nt3h_hw_write_tlv(const uint8_t *tlv, size_t len)
{
    if (!tlv || len == 0U || len > NT3H_USER_MAX_BYTES) {
        return -1;
    }
    size_t blocks = (len + NT3H_BLOCK_SIZE - 1U) / NT3H_BLOCK_SIZE;
    if (blocks > (NT3H_USER_MAX_BYTES / NT3H_BLOCK_SIZE)) {
        return -2;
    }

    for (size_t b = 0; b < blocks; b++) {
        uint8_t blk_addr = (uint8_t)(NT3H_USER_FIRST_BLOCK + b);
        uint8_t frame[1U + NT3H_BLOCK_SIZE];
        frame[0] = blk_addr;
        memset(frame + 1U, 0x00U, NT3H_BLOCK_SIZE);

        size_t off = b * NT3H_BLOCK_SIZE;
        size_t chunk = (len - off >= NT3H_BLOCK_SIZE) ? NT3H_BLOCK_SIZE : (len - off);
        memcpy(frame + 1U, tlv + off, chunk);

        if (bsp_i2c0_write(NT3H_I2C_ADDR, frame, sizeof(frame)) != 0) {
            return -3;
        }
        /* Wait for NT3H2111 internal EEPROM page programming cycle (~4.5ms typical, 6ms safe) */
        bsp_mdelay(6U);

        /* Read back and verify block integrity */
        uint8_t verify[NT3H_BLOCK_SIZE];
        if (bsp_i2c0_write_read(NT3H_I2C_ADDR, &blk_addr, 1U, verify, NT3H_BLOCK_SIZE) != 0) {
            return -4;
        }
        if (memcmp(verify, frame + 1U, NT3H_BLOCK_SIZE) != 0) {
            return -5;
        }
    }
    return 0;
}

int nt3h_hw_read_tlv(uint8_t *out, size_t cap, size_t *out_len)
{
    if (!out || cap < NT3H_BLOCK_SIZE || !out_len) {
        return -1;
    }

    uint8_t blk = NT3H_USER_FIRST_BLOCK;
    if (bsp_i2c0_write_read(NT3H_I2C_ADDR, &blk, 1U, out, NT3H_BLOCK_SIZE) != 0) {
        return -2;
    }

    size_t total = NT3H_BLOCK_SIZE;
    if (out[0] == 0x03U) {
        if (out[1] == 0xFFU) {
            size_t vlen = ((size_t)out[2] << 8) | (size_t)out[3];
            total = 4U + vlen + 1U;
        } else {
            total = 2U + (size_t)out[1] + 1U;
        }
    }
    if (total > NT3H_USER_MAX_BYTES) {
        total = NT3H_USER_MAX_BYTES;
    }
    if (total > cap) {
        return -3;
    }

    size_t blocks = (total + NT3H_BLOCK_SIZE - 1U) / NT3H_BLOCK_SIZE;
    for (size_t b = 1U; b < blocks; b++) {
        uint8_t addr = (uint8_t)(NT3H_USER_FIRST_BLOCK + b);
        if (bsp_i2c0_write_read(NT3H_I2C_ADDR, &addr, 1U,
                                out + b * NT3H_BLOCK_SIZE, NT3H_BLOCK_SIZE) != 0) {
            return -4;
        }
    }
    *out_len = total;
    return 0;
}

#endif /* !EPASS_HOST_TEST */
