#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NXP NT3H2111 (NTAG I2C plus 1K) constants */
#define NT3H_I2C_ADDR          0x55U
#define NT3H_BLOCK_SIZE        16U
#define NT3H_USER_FIRST_BLOCK  1U
#define NT3H_USER_MAX_BYTES    880U /* 55 blocks x 16 B; Block 0 (UID + CC) is never overwritten */

#define NFC_WALLET_MAX_CARDS   12

typedef enum {
    NFC_CARD_URI  = 0,
    NFC_CARD_TEXT = 1,
    NFC_CARD_WIFI = 2,
} nfc_card_type_t;

typedef struct {
    char            title[48];
    nfc_card_type_t type;
    char            payload_a[192]; /* URI, UTF-8 Text, or Wi-Fi SSID */
    char            payload_b[96];  /* Language code (e.g. "zh") or Wi-Fi password */
    bool            auth_open;      /* Wi-Fi open network flag */
} nfc_card_t;

/* Pure NDEF Type-2 TLV encoders (host-testable)
 * Output format: [0x03, len(1 or 3 bytes), <NDEF Record>, 0xFE]
 * Returns 0 on success, negative error code on invalid args or overflow (> NT3H_USER_MAX_BYTES). */
int nt3h_encode_uri_tlv(const char *uri, uint8_t *out, size_t cap, size_t *out_len);
int nt3h_encode_text_tlv(const char *lang, const char *text, uint8_t *out, size_t cap, size_t *out_len);
int nt3h_encode_wifi_tlv(const char *ssid, const char *pass, bool open_net,
                         uint8_t *out, size_t cap, size_t *out_len);
int nt3h_encode_card_tlv(const nfc_card_t *card, uint8_t *out, size_t cap, size_t *out_len);

/* Decode a Type-2 NDEF TLV buffer back into type + human-readable summary string.
 * Returns 0 on success, negative error code on malformed TLV/NDEF. */
int nt3h_decode_tlv_summary(const uint8_t *tlv, size_t len,
                            nfc_card_type_t *type_out, char *summary, size_t summary_cap);

/* Parse 1:/nfc/cards.json (array or {"cards":[...]}) into cards[]. Returns parsed count (>=0) or <0 on error. */
int nt3h_parse_cards_json(const char *json_str, nfc_card_t *cards, int max_cards);

/* Populate the 4 built-in preview cards. Returns number of cards populated. */
int nt3h_load_default_cards(nfc_card_t *cards, int max_cards);

#ifndef EPASS_HOST_TEST
/* Real NT3H2111 hardware access over F1C200s TWI0 (PD0 SCK / PD12 SDA) */
bool nt3h_hw_probe(uint8_t uid_out[7], uint8_t cc_out[4]);
int  nt3h_hw_write_tlv(const uint8_t *tlv, size_t len);
int  nt3h_hw_read_tlv(uint8_t *out, size_t cap, size_t *out_len);
#endif

#ifdef __cplusplus
}
#endif
