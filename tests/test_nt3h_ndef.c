#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "nt3h_ndef.h"

static void test_uri_encoding_and_roundtrip(void)
{
    uint8_t buf[NT3H_USER_MAX_BYTES];
    size_t len = 0;
    nfc_card_type_t dtype = NFC_CARD_TEXT;
    char sum[256];

    /* 1. https:// prefix compression -> code 0x04 */
    assert(nt3h_encode_uri_tlv("https://github.com/rhodesepass/ArkEpass-RTOS", buf, sizeof(buf), &len) == 0);
    assert(buf[0] == 0x03U && buf[len - 1U] == 0xFEU);
    assert(buf[5] == 'U' && buf[6] == 0x04U);
    assert(nt3h_decode_tlv_summary(buf, len, &dtype, sum, sizeof(sum)) == 0);
    assert(dtype == NFC_CARD_URI);
    assert(strcmp(sum, "https://github.com/rhodesepass/ArkEpass-RTOS") == 0);

    /* 2. mailto: prefix compression -> code 0x06 */
    assert(nt3h_encode_uri_tlv("mailto:doctor@rhodes.island", buf, sizeof(buf), &len) == 0);
    assert(buf[6] == 0x06U);
    assert(nt3h_decode_tlv_summary(buf, len, &dtype, sum, sizeof(sum)) == 0);
    assert(dtype == NFC_CARD_URI);
    assert(strcmp(sum, "mailto:doctor@rhodes.island") == 0);

    /* 3. No known prefix -> code 0x00 */
    assert(nt3h_encode_uri_tlv("arkepass://pass/001", buf, sizeof(buf), &len) == 0);
    assert(buf[6] == 0x00U);
    assert(nt3h_decode_tlv_summary(buf, len, &dtype, sum, sizeof(sum)) == 0);
    assert(dtype == NFC_CARD_URI);
    assert(strcmp(sum, "arkepass://pass/001") == 0);
}

static void test_text_utf8_encoding_and_roundtrip(void)
{
    uint8_t buf[NT3H_USER_MAX_BYTES];
    size_t len = 0;
    nfc_card_type_t dtype = NFC_CARD_URI;
    char sum[256];

    const char *msg = "罗德岛 PRTS // 博士电子通行证";
    assert(nt3h_encode_text_tlv("zh", msg, buf, sizeof(buf), &len) == 0);
    assert(buf[0] == 0x03U && buf[len - 1U] == 0xFEU);
    assert(buf[5] == 'T' && (buf[6] & 0x80U) == 0U && (buf[6] & 0x3FU) == 2U);
    assert(nt3h_decode_tlv_summary(buf, len, &dtype, sum, sizeof(sum)) == 0);
    assert(dtype == NFC_CARD_TEXT);
    assert(strcmp(sum, msg) == 0);
}

static void test_wifi_wsc_wpa2_and_open(void)
{
    uint8_t buf[NT3H_USER_MAX_BYTES];
    size_t len = 0;
    nfc_card_type_t dtype = NFC_CARD_URI;
    char sum[256];

    /* WPA2-Personal */
    assert(nt3h_encode_wifi_tlv("ArkEPass-Guest", "rhodes2026", false, buf, sizeof(buf), &len) == 0);
    assert(buf[0] == 0x03U && buf[len - 1U] == 0xFEU);
    assert(nt3h_decode_tlv_summary(buf, len, &dtype, sum, sizeof(sum)) == 0);
    assert(dtype == NFC_CARD_WIFI);
    assert(strcmp(sum, "Wi-Fi: ArkEPass-Guest (WPA2)") == 0);

    /* Open network */
    assert(nt3h_encode_wifi_tlv("Rhodes-Open", "", true, buf, sizeof(buf), &len) == 0);
    assert(nt3h_decode_tlv_summary(buf, len, &dtype, sum, sizeof(sum)) == 0);
    assert(dtype == NFC_CARD_WIFI);
    assert(strcmp(sum, "Wi-Fi: Rhodes-Open (Open)") == 0);
}

static void test_overflow_rejected(void)
{
    char huge[1000];
    memset(huge, 'A', sizeof(huge) - 1U);
    huge[sizeof(huge) - 1U] = '\0';

    uint8_t buf[NT3H_USER_MAX_BYTES];
    size_t len = 0;
    assert(nt3h_encode_text_tlv("en", huge, buf, sizeof(buf), &len) < 0);
    assert(nt3h_encode_uri_tlv(huge, buf, sizeof(buf), &len) < 0);

    /* Tight caller buffer must also be rejected */
    uint8_t tiny[8];
    assert(nt3h_encode_uri_tlv("https://github.com/rhodesepass/ArkEpass-RTOS", tiny, sizeof(tiny), &len) < 0);
}

static void test_json_cards_and_defaults(void)
{
    nfc_card_t cards[6];
    int def_n = nt3h_load_default_cards(cards, 6);
    assert(def_n == 4);
    assert(cards[0].type == NFC_CARD_URI);
    assert(cards[1].type == NFC_CARD_TEXT);
    assert(cards[2].type == NFC_CARD_WIFI);
    assert(cards[3].type == NFC_CARD_URI);

    /* Every default card must encode and decode cleanly within 880 B */
    for (int i = 0; i < def_n; i++) {
        uint8_t tlv[NT3H_USER_MAX_BYTES];
        size_t len = 0;
        nfc_card_type_t dtype = NFC_CARD_URI;
        char sum[256];
        assert(nt3h_encode_card_tlv(&cards[i], tlv, sizeof(tlv), &len) == 0);
        assert(len > 4U && len <= NT3H_USER_MAX_BYTES);
        assert(nt3h_decode_tlv_summary(tlv, len, &dtype, sum, sizeof(sum)) == 0);
        assert(dtype == cards[i].type);
    }

    /* Parse JSON array with boundary truncation (max_cards=2) */
    const char *json =
        "{\"cards\":["
        "{\"title\":\"Card1\",\"type\":\"uri\",\"payload_a\":\"https://example.com\"},"
        "{\"title\":\"Card2\",\"type\":\"wifi\",\"payload_a\":\"LabNet\",\"payload_b\":\"12345678\",\"auth_open\":false},"
        "{\"title\":\"Card3\",\"type\":\"text\",\"payload_a\":\"IgnoredDueToMax\"}"
        "]}";
    nfc_card_t parsed[2];
    int pn = nt3h_parse_cards_json(json, parsed, 2);
    assert(pn == 2);
    assert(parsed[0].type == NFC_CARD_URI && strcmp(parsed[0].title, "Card1") == 0);
    assert(parsed[1].type == NFC_CARD_WIFI && strcmp(parsed[1].payload_a, "LabNet") == 0 && !parsed[1].auth_open);

    /* Invalid JSON returns negative */
    assert(nt3h_parse_cards_json("{bad json", parsed, 2) < 0);
}

int main(void)
{
    test_uri_encoding_and_roundtrip();
    test_text_utf8_encoding_and_roundtrip();
    test_wifi_wsc_wpa2_and_open();
    test_overflow_rejected();
    test_json_cards_and_defaults();
    printf("ALL NT3H2111 NDEF CODEC & JSON CARD TESTS PASSED\n");
    return 0;
}
