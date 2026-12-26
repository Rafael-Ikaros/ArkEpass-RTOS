#include "wifi_sta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "bsp_timer.h"
#include "mbedtls/aes.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/sha256.h"
#include "net_service.h"
#include "syscfg.h"
#include "vfs_storage.h"
#include "xr819_hif.h"

/* 802.11 frame control fields (little-endian) */
#define IEEE80211_FTYPE_MGMT        0x0000U
#define IEEE80211_FTYPE_DATA        0x0008U
#define IEEE80211_STYPE_ASSOC_REQ   0x0000U
#define IEEE80211_STYPE_ASSOC_RESP  0x0010U
#define IEEE80211_STYPE_PROBE_REQ   0x0040U
#define IEEE80211_STYPE_PROBE_RESP  0x0050U
#define IEEE80211_STYPE_BEACON      0x0080U
#define IEEE80211_STYPE_DISASSOC    0x00A0U
#define IEEE80211_STYPE_AUTH        0x00B0U
#define IEEE80211_STYPE_DEAUTH      0x00C0U
#define IEEE80211_STYPE_NULLFUNC    0x0040U
#define IEEE80211_STYPE_QOS_DATA    0x0080U

#define IEEE80211_FCTL_TODS         0x0100U
#define IEEE80211_FCTL_FROMDS       0x0200U
#define IEEE80211_FCTL_PROTECTED    0x4000U

#define ETH_P_EAPOL                 0x888EU

/* Standard WPA2-PSK (RSN CCMP + PSK) Information Element (22 bytes) */
static const uint8_t k_rsn_ie_wpa2_ccmp[22] = {
    0x30, 20,                       /* Element ID = RSN (48), Len = 20 */
    0x01, 0x00,                     /* RSN Version 1 */
    0x00, 0x0F, 0xAC, 0x04,         /* Group Cipher: AES-CCMP */
    0x01, 0x00,                     /* Pairwise Cipher Count: 1 */
    0x00, 0x0F, 0xAC, 0x04,         /* Pairwise Cipher: AES-CCMP */
    0x01, 0x00,                     /* AKM Suite Count: 1 */
    0x00, 0x0F, 0xAC, 0x02,         /* AKM Suite: PSK (00-0F-AC-02) */
    0x00, 0x00                      /* RSN Capabilities */
};

static const uint8_t k_llc_snap[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };
static const uint8_t k_bcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

typedef struct {
    wifi_sta_status_t st;
    SemaphoreHandle_t api_mtx;
    SemaphoreHandle_t scan_sem;
    SemaphoreHandle_t auth_sem;
    SemaphoreHandle_t assoc_sem;
    SemaphoreHandle_t wpa_sem;

    wifi_ap_info_t    scan_aps[WIFI_STA_MAX_SCAN_APS];
    size_t            scan_cnt;
    volatile bool     scanning;

    /* Auth / Assoc results */
    volatile int      auth_res;
    volatile int      assoc_res;
    volatile uint16_t assoc_aid;
    uint16_t          tx_seq;

    /* WPA2-PSK 4-Way Handshake state */
    bool              use_wpa2;
    volatile bool     keys_installed;
    uint8_t           pmk[32];
    uint8_t           anonce[32];
    uint8_t           snonce[32];
    uint8_t           ptk[48]; /* KCK[16] | KEK[16] | TK[16] */
    uint8_t           gtk[16];
    uint8_t           gtk_id;
    uint8_t           gtk_rsc[8];
    uint64_t          tx_pn;
    uint8_t           wpa_step;

    /* Link resilience, GTK rekey & auto-reconnect state */
    volatile bool     need_wsm_reset;
    volatile bool     user_disconnected;
    volatile bool     bss_lost_pending;
    volatile uint64_t bss_lost_us;
    volatile bool     gtk_rekey_pending;
    volatile uint64_t last_traffic_us;
} wifi_sta_ctx_t;

static wifi_sta_ctx_t s_sta;
static bool s_sta_inited = false;

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint16_t rd_be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | (uint16_t)p[1];
}

static inline void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

/* ---------- WPA2-PSK Cryptographic Primitives (mbedTLS) ---------- */

static int wpa2_derive_pmk(const char *pass, const char *ssid, uint8_t pmk_out[32])
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (!info) {
        mbedtls_md_free(&ctx);
        return -1;
    }
    int rc = mbedtls_md_setup(&ctx, info, 1);
    if (rc == 0) {
        rc = mbedtls_pkcs5_pbkdf2_hmac(&ctx,
                                       (const unsigned char *)pass, strlen(pass),
                                       (const unsigned char *)ssid, strlen(ssid),
                                       4096U, 32U, pmk_out);
    }
    mbedtls_md_free(&ctx);
    return rc;
}

/* IEEE 802.11i PRF-384 using HMAC-SHA1 (outputs 48 bytes = KCK+KEK+TK) */
static int wpa2_derive_ptk(const uint8_t pmk[32],
                           const uint8_t aa[6], const uint8_t spa[6],
                           const uint8_t anonce[32], const uint8_t snonce[32],
                           uint8_t ptk_out[48])
{
    const char *label = "Pairwise key expansion";
    size_t label_len = strlen(label);
    uint8_t data[6 + 6 + 32 + 32];

    if (memcmp(aa, spa, 6) < 0) {
        memcpy(data + 0, aa, 6);
        memcpy(data + 6, spa, 6);
    } else {
        memcpy(data + 0, spa, 6);
        memcpy(data + 6, aa, 6);
    }
    if (memcmp(anonce, snonce, 32) < 0) {
        memcpy(data + 12, anonce, 32);
        memcpy(data + 44, snonce, 32);
    } else {
        memcpy(data + 12, snonce, 32);
        memcpy(data + 44, anonce, 32);
    }

    uint8_t msg[128];
    memcpy(msg, label, label_len);
    msg[label_len] = 0x00U;
    memcpy(msg + label_len + 1U, data, sizeof(data));
    size_t msg_len = label_len + 1U + sizeof(data) + 1U;

    const mbedtls_md_info_t *sha1 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (!sha1) return -1;

    uint8_t digest[60];
    for (uint8_t i = 0; i < 3U; i++) {
        msg[msg_len - 1U] = i;
        if (mbedtls_md_hmac(sha1, pmk, 32U, msg, msg_len, digest + i * 20U) != 0) {
            return -2;
        }
    }
    memcpy(ptk_out, digest, 48U);
    return 0;
}

static int wpa2_compute_mic(const uint8_t kck[16], const uint8_t *eapol, size_t len, uint8_t mic_out[16])
{
    const mbedtls_md_info_t *sha1 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (!sha1) return -1;
    uint8_t full[20];
    if (mbedtls_md_hmac(sha1, kck, 16U, eapol, len, full) != 0) {
        return -2;
    }
    memcpy(mic_out, full, 16U);
    return 0;
}

static void wpa2_gen_snonce(uint8_t out[32])
{
    uint8_t seed[64];
    uint64_t t1 = bsp_timer_get_us64();
    uint32_t t2 = (uint32_t)xTaskGetTickCount();
    memcpy(seed + 0, &t1, 8);
    memcpy(seed + 8, &t2, 4);
    memcpy(seed + 12, s_sta.st.mac, 6);
    memcpy(seed + 18, s_sta.st.bssid, 6);
    memcpy(seed + 24, s_sta.anonce, 32);
    uint64_t t3 = bsp_timer_get_us64() ^ 0xA55A5AA5C33C3CC3ULL;
    memcpy(seed + 56, &t3, 8);
    (void)mbedtls_sha256_ret(seed, sizeof(seed), out, 0);
}

/* ---------- 802.11 Frame Builders & TX Bridge ---------- */

static uint16_t next_seq_ctrl(void)
{
    uint16_t seq = (uint16_t)((s_sta.tx_seq & 0x0FFFU) << 4);
    s_sta.tx_seq++;
    return seq;
}

static int wifi_send_80211_data(const uint8_t da[6], uint16_t ethertype,
                                const uint8_t *payload, size_t payload_len,
                                bool encrypt)
{
    size_t hdr_len = 24U;
    size_t iv_len  = encrypt ? 8U : 0U;
    size_t mic_len = encrypt ? 8U : 0U;
    size_t total   = hdr_len + iv_len + 8U + payload_len + mic_len;
    if (total > 1600U) {
        return -1;
    }

    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) {
        return -2;
    }

    uint16_t fc = IEEE80211_FTYPE_DATA | IEEE80211_FCTL_TODS;
    if (encrypt) {
        fc |= IEEE80211_FCTL_PROTECTED;
    }
    wr_le16(buf + 0U, fc);
    wr_le16(buf + 2U, 0U);                 /* Duration */
    memcpy(buf + 4U,  s_sta.st.bssid, 6U); /* Addr1: BSSID */
    memcpy(buf + 10U, s_sta.st.mac,   6U); /* Addr2: SA (STA) */
    memcpy(buf + 16U, da,             6U); /* Addr3: DA */
    wr_le16(buf + 22U, next_seq_ctrl());

    size_t off = hdr_len;
    if (encrypt) {
        /* 8-byte CCMP IV header (ExtIV = 1, KeyID = 0, monotonic 48-bit PN) */
        uint64_t pn = ++s_sta.tx_pn;
        buf[off + 0U] = (uint8_t)(pn & 0xFFU);
        buf[off + 1U] = (uint8_t)((pn >> 8) & 0xFFU);
        buf[off + 2U] = 0x00U;
        buf[off + 3U] = 0x20U; /* ExtIV bit */
        buf[off + 4U] = (uint8_t)((pn >> 16) & 0xFFU);
        buf[off + 5U] = (uint8_t)((pn >> 24) & 0xFFU);
        buf[off + 6U] = (uint8_t)((pn >> 32) & 0xFFU);
        buf[off + 7U] = (uint8_t)((pn >> 40) & 0xFFU);
        off += 8U;
    }

    /* LLC/SNAP encapsulation */
    memcpy(buf + off, k_llc_snap, 6U);
    wr_be16(buf + off + 6U, ethertype);
    off += 8U;

    memcpy(buf + off, payload, payload_len);
    off += payload_len;

    if (encrypt) {
        /* Reserve 8 bytes for XR819 hardware CCMP MIC */
        memset(buf + off, 0, 8U);
        off += 8U;
    }

    uint8_t rate = (ethertype == ETH_P_EAPOL) ? XR819_RATE_6M : XR819_RATE_54M;
    int rc = xr819_wsm_tx_80211(buf, off, rate, 0U, 0U);
    free(buf);
    if (rc == 0) {
        s_sta.last_traffic_us = bsp_timer_get_us64();
        if (ethertype == ETH_P_EAPOL) s_sta.st.eapol_tx_pkts++;
        else s_sta.st.tx_data_pkts++;
    }
    return rc;
}

static int wifi_lwip_tx_cb(const uint8_t *eth_frame, uint16_t len, void *ctx)
{
    (void)ctx;
    if (!eth_frame || len < 14U || s_sta.st.state != WIFI_STATE_CONNECTED) {
        return -1;
    }
    const uint8_t *da = eth_frame;
    uint16_t etype = rd_be16(eth_frame + 12U);
    return wifi_send_80211_data(da, etype, eth_frame + 14U, (size_t)len - 14U,
                                s_sta.use_wpa2 && s_sta.keys_installed);
}

static int wifi_send_mgmt_auth(const uint8_t bssid[6])
{
    uint8_t f[30];
    memset(f, 0, sizeof(f));
    wr_le16(f + 0U, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH);
    memcpy(f + 4U,  bssid,        6U);
    memcpy(f + 10U, s_sta.st.mac, 6U);
    memcpy(f + 16U, bssid,        6U);
    wr_le16(f + 22U, next_seq_ctrl());
    wr_le16(f + 24U, 0U); /* Open System */
    wr_le16(f + 26U, 1U); /* Auth Seq #1 */
    wr_le16(f + 28U, 0U); /* Status = Success */
    return xr819_wsm_tx_80211(f, sizeof(f), XR819_RATE_1M, 0U, 0U);
}

static int wifi_send_mgmt_assoc_req(const wifi_ap_info_t *ap)
{
    uint8_t f[160];
    memset(f, 0, sizeof(f));
    wr_le16(f + 0U, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_REQ);
    memcpy(f + 4U,  ap->bssid,    6U);
    memcpy(f + 10U, s_sta.st.mac, 6U);
    memcpy(f + 16U, ap->bssid,    6U);
    wr_le16(f + 22U, next_seq_ctrl());

    uint16_t cap = 0x0401U; /* ESS + Short Slot */
    if (ap->sec != WIFI_SEC_OPEN) {
        cap |= 0x0010U;     /* Privacy */
    }
    wr_le16(f + 24U, cap);
    wr_le16(f + 26U, 10U);  /* Listen Interval */

    size_t off = 28U;
    size_t slen = strlen(ap->ssid);
    if (slen > 32U) slen = 32U;
    f[off++] = 0U;          /* SSID IE */
    f[off++] = (uint8_t)slen;
    memcpy(f + off, ap->ssid, slen);
    off += slen;

    /* Supported Rates IE (1, 2, 5.5, 11, 6, 9, 12, 18 Mbps) */
    static const uint8_t supp_rates[] = { 1U, 8U, 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24 };
    memcpy(f + off, supp_rates, sizeof(supp_rates));
    off += sizeof(supp_rates);

    /* Extended Supported Rates IE (24, 36, 48, 54 Mbps) */
    static const uint8_t ext_rates[] = { 50U, 4U, 0x30, 0x48, 0x60, 0x6C };
    memcpy(f + off, ext_rates, sizeof(ext_rates));
    off += sizeof(ext_rates);

    if (ap->sec == WIFI_SEC_WPA2_PSK) {
        memcpy(f + off, k_rsn_ie_wpa2_ccmp, sizeof(k_rsn_ie_wpa2_ccmp));
        off += sizeof(k_rsn_ie_wpa2_ccmp);
    }
    return xr819_wsm_tx_80211(f, off, XR819_RATE_1M, 0U, 0U);
}

static int wifi_send_mgmt_deauth(const uint8_t bssid[6], uint16_t reason)
{
    uint8_t f[26];
    memset(f, 0, sizeof(f));
    wr_le16(f + 0U, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DEAUTH);
    memcpy(f + 4U,  bssid,        6U);
    memcpy(f + 10U, s_sta.st.mac, 6U);
    memcpy(f + 16U, bssid,        6U);
    wr_le16(f + 22U, next_seq_ctrl());
    wr_le16(f + 24U, reason);
    return xr819_wsm_tx_80211(f, sizeof(f), XR819_RATE_1M, 0U, 0U);
}

static int wifi_upload_probe_req_template(void)
{
    uint8_t f[64];
    memset(f, 0, sizeof(f));
    wr_le16(f + 0U, IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ);
    memcpy(f + 4U,  k_bcast_mac,  6U);
    memcpy(f + 10U, s_sta.st.mac, 6U);
    memcpy(f + 16U, k_bcast_mac,  6U);
    size_t off = 24U;
    f[off++] = 0U; /* Wildcard SSID IE */
    f[off++] = 0U;
    static const uint8_t supp_rates[] = { 1U, 8U, 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24 };
    memcpy(f + off, supp_rates, sizeof(supp_rates));
    off += sizeof(supp_rates);
    static const uint8_t ext_rates[] = { 50U, 4U, 0x30, 0x48, 0x60, 0x6C };
    memcpy(f + off, ext_rates, sizeof(ext_rates));
    off += sizeof(ext_rates);
    return xr819_wsm_set_template_frame(0U /* PROBE_REQUEST */, XR819_RATE_1M, f, off, 0U);
}

static int wifi_upload_null_frame_template(void)
{
    uint8_t f[24];
    memset(f, 0, sizeof(f));
    wr_le16(f + 0U, IEEE80211_FTYPE_DATA | IEEE80211_STYPE_NULLFUNC | IEEE80211_FCTL_TODS);
    memcpy(f + 4U,  s_sta.st.bssid, 6U); /* Addr1: BSSID */
    memcpy(f + 10U, s_sta.st.mac,   6U); /* Addr2: SA (STA) */
    memcpy(f + 16U, s_sta.st.bssid, 6U); /* Addr3: DA (BSSID) */
    return xr819_wsm_set_template_frame(2U /* NULL_DATA */, XR819_RATE_1M, f, sizeof(f), 0U);
}

/* ---------- WPA2-PSK 4-Way & Group Key Handshake Handler ---------- */

static void wpa2_send_eapol_reply(const uint8_t replay_cnt[8], uint16_t key_info,
                                  const uint8_t *nonce32, const uint8_t *key_data,
                                  uint16_t key_data_len, bool encrypt_frame)
{
    size_t body_len = 95U + (size_t)key_data_len;
    size_t total = 4U + body_len;
    uint8_t *eapol = (uint8_t *)calloc(1, total);
    if (!eapol) return;

    eapol[0] = 0x01U; /* 802.1X Version 1 */
    eapol[1] = 0x03U; /* Type = EAPOL-Key */
    wr_be16(eapol + 2U, (uint16_t)body_len);

    uint8_t *k = eapol + 4U;
    k[0] = 0x02U; /* Descriptor Type = RSN (2) */
    wr_be16(k + 1U, key_info);
    wr_be16(k + 3U, 0U); /* Key Length = 0 in M2/M4/G2 */
    memcpy(k + 5U, replay_cnt, 8U);
    if (nonce32) {
        memcpy(k + 13U, nonce32, 32U);
    }
    wr_be16(k + 93U, key_data_len);
    if (key_data && key_data_len > 0U) {
        memcpy(k + 95U, key_data, key_data_len);
    }

    uint8_t mic[16];
    if (wpa2_compute_mic(s_sta.ptk, eapol, total, mic) == 0) {
        memcpy(k + 77U, mic, 16U);
    }

    (void)wifi_send_80211_data(s_sta.st.bssid, ETH_P_EAPOL, eapol, total, encrypt_frame);
    free(eapol);
}

/* RFC 3394 AES-128 Key Unwrap (KEK = 16 bytes, in_len = 8 * (n + 1), n >= 2) */
static int wpa2_aes_kw_unwrap(const uint8_t kek[16],
                              const uint8_t *in, size_t in_len,
                              uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!kek || !in || !out || !out_len) return -1;
    if (in_len < 24U || (in_len & 7U) != 0U) return -1;

    size_t n = (in_len / 8U) - 1U;
    size_t plain_len = n * 8U;
    if (plain_len > out_cap) return -1;

    uint8_t a[8];
    memcpy(a, in, 8U);
    memcpy(out, in + 8U, plain_len);

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    int rc = mbedtls_aes_setkey_dec(&aes, kek, 128U);
    if (rc != 0) {
        mbedtls_aes_free(&aes);
        memset(out, 0, plain_len);
        return rc;
    }

    uint8_t b[16];
    for (int j = 5; j >= 0; j--) {
        for (size_t i = n; i >= 1U; i--) {
            uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
            uint8_t *ri = out + (i - 1U) * 8U;
            for (int k = 0; k < 8; k++) {
                b[k] = (uint8_t)(a[k] ^ (uint8_t)(t >> ((7 - k) * 8)));
            }
            memcpy(b + 8U, ri, 8U);
            rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, b, b);
            if (rc != 0) {
                mbedtls_aes_free(&aes);
                memset(out, 0, plain_len);
                return rc;
            }
            memcpy(a, b, 8U);
            memcpy(ri, b + 8U, 8U);
        }
    }
    mbedtls_aes_free(&aes);

    uint8_t diff = 0U;
    for (int k = 0; k < 8; k++) {
        diff |= (uint8_t)(a[k] ^ 0xA6U);
    }
    if (diff != 0U) {
        memset(out, 0, plain_len);
        return -2;
    }

    *out_len = plain_len;
    return 0;
}

static bool wpa2_extract_gtk_from_kde(const uint8_t *buf, size_t len,
                                      uint8_t gtk_out[16], uint8_t *key_id_out)
{
    size_t pos = 0U;
    while (pos + 2U <= len) {
        uint8_t tag = buf[pos];
        uint8_t tlen = buf[pos + 1U];
        if (tag == 0xDDU && tlen == 0U) break; /* KDE padding */
        if (pos + 2U + (size_t)tlen > len) break;
        /* GTK KDE: Tag=0xDD, OUI=00-0F-AC, DataType=0x01, Flags(2B), GTK(16B) */
        if (tag == 0xDDU && tlen >= 22U &&
            buf[pos + 2U] == 0x00U && buf[pos + 3U] == 0x0FU &&
            buf[pos + 4U] == 0xACU && buf[pos + 5U] == 0x01U) {
            *key_id_out = (uint8_t)(buf[pos + 6U] & 0x03U);
            memcpy(gtk_out, &buf[pos + 8U], 16U);
            return true;
        }
        pos += 2U + (size_t)tlen;
    }
    return false;
}

static void wifi_handle_eapol_rx(const uint8_t *eapol, size_t len)
{
    if (!s_sta.use_wpa2 || len < 99U) return;
    if (eapol[1] != 0x03U) return; /* Not EAPOL-Key */

    uint16_t body_len = rd_be16(eapol + 2U);
    if (4U + (size_t)body_len > len || body_len < 95U) return;

    const uint8_t *k = eapol + 4U;
    uint16_t key_info = rd_be16(k + 1U);
    uint8_t  key_ver  = (uint8_t)(key_info & 0x0007U);
    bool     pairwise = (key_info & (1U << 3)) != 0U;
    bool     install  = (key_info & (1U << 6)) != 0U;
    bool     ack      = (key_info & (1U << 7)) != 0U;
    bool     mic_set  = (key_info & (1U << 8)) != 0U;
    bool     secure   = (key_info & (1U << 9)) != 0U;
    bool     enc_data = (key_info & (1U << 12)) != 0U;
    const uint8_t *replay = k + 5U;
    const uint8_t *nonce  = k + 13U;
    const uint8_t *rsc    = k + 61U;
    const uint8_t *rx_mic = k + 77U;
    uint16_t kd_len = rd_be16(k + 93U);
    const uint8_t *kd = k + 95U;

    if (95U + (size_t)kd_len > (size_t)body_len) return;
    s_sta.st.eapol_rx_pkts++;

    /* Message 1 of 4: Pairwise=1, Ack=1, MIC=0, Install=0 */
    if (pairwise && ack && !mic_set && !install) {
        memcpy(s_sta.anonce, nonce, 32U);
        wpa2_gen_snonce(s_sta.snonce);
        if (wpa2_derive_ptk(s_sta.pmk, s_sta.st.bssid, s_sta.st.mac,
                            s_sta.anonce, s_sta.snonce, s_sta.ptk) != 0) {
            return;
        }
        s_sta.wpa_step = 1U;
        uint16_t m2_info = (uint16_t)(key_ver | (1U << 3) | (1U << 8)); /* Pairwise | MIC */
        wpa2_send_eapol_reply(replay, m2_info, s_sta.snonce,
                              k_rsn_ie_wpa2_ccmp, sizeof(k_rsn_ie_wpa2_ccmp), false);
        return;
    }

    /* Verify MIC for M3 or Group G1 */
    if (!mic_set) return;
    size_t eapol_total = 4U + (size_t)body_len;
    uint8_t *copy = (uint8_t *)malloc(eapol_total);
    if (!copy) return;
    memcpy(copy, eapol, eapol_total);
    memset(copy + 4U + 77U, 0, 16U);
    uint8_t calc_mic[16];
    int mrc = wpa2_compute_mic(s_sta.ptk, copy, eapol_total, calc_mic);
    free(copy);
    if (mrc != 0 || memcmp(calc_mic, rx_mic, 16U) != 0) {
        printf("[wifi] EAPOL MIC mismatch (wrong password?)\n");
        return;
    }

    /* Decrypt Key Data via RFC 3394 AES-128 Key Unwrap (KEK = ptk[16..31]) */
    uint8_t unwrapped[256];
    size_t unwrapped_len = 0U;
    if (enc_data && kd_len >= 24U && kd_len <= sizeof(unwrapped)) {
        int kw_rc = wpa2_aes_kw_unwrap(s_sta.ptk + 16U, kd, kd_len,
                                       unwrapped, sizeof(unwrapped), &unwrapped_len);
        if (kw_rc != 0) {
            printf("[wifi] EAPOL AES-KW unwrap failed (rc=%d)\n", kw_rc);
            return;
        }
    }

    /* Message 3 of 4: Pairwise=1, Ack=1, MIC=1, Install=1 */
    if (pairwise && ack && install) {
        uint8_t gtk_tmp[16] = {0};
        uint8_t kid = 1U;
        if (unwrapped_len > 0U && wpa2_extract_gtk_from_kde(unwrapped, unwrapped_len, gtk_tmp, &kid)) {
            memcpy(s_sta.gtk, gtk_tmp, 16U);
            s_sta.gtk_id = kid;
            memcpy(s_sta.gtk_rsc, rsc, 8U);
        }

        /* Send M4 UNENCRYPTED before installing PTK into XR819 hardware */
        uint16_t m4_info = (uint16_t)(key_ver | (1U << 3) | (1U << 8) | (1U << 9)); /* Pairwise|MIC|Secure */
        wpa2_send_eapol_reply(replay, m4_info, NULL, NULL, 0U, false);

        s_sta.wpa_step = 4U;
        if (s_sta.wpa_sem) {
            (void)xSemaphoreGive(s_sta.wpa_sem);
        }
        return;
    }

    /* Group Key Handshake G1 (rekey): Pairwise=0, Ack=1, MIC=1, Secure=1 */
    if (!pairwise && ack && secure) {
        uint8_t gtk_tmp[16] = {0};
        uint8_t kid = 1U;
        if (unwrapped_len > 0U && wpa2_extract_gtk_from_kde(unwrapped, unwrapped_len, gtk_tmp, &kid)) {
            memcpy(s_sta.gtk, gtk_tmp, 16U);
            s_sta.gtk_id = kid;
            memcpy(s_sta.gtk_rsc, rsc, 8U);
            uint16_t g2_info = (uint16_t)(key_ver | (1U << 8) | (1U << 9)); /* MIC | Secure */
            wpa2_send_eapol_reply(replay, g2_info, NULL, NULL, 0U, s_sta.keys_installed);
            /* Defer hardware GTK install to supervisor task context (cannot block inside BH) */
            s_sta.gtk_rekey_pending = true;
        }
    }
}

/* ---------- 802.11 Management & Data RX Parser (runs in xr819_bh_task) ---------- */

static void wifi_parse_beacon_or_probe(const xr819_rx_meta_t *meta,
                                       const uint8_t *frame, size_t len)
{
    if (len < 36U) return;
    const uint8_t *bssid = frame + 16U;
    uint16_t bcn_int = rd_le16(frame + 32U);
    uint16_t cap_info = rd_le16(frame + 34U);

    char ssid[33];
    memset(ssid, 0, sizeof(ssid));
    uint8_t ch = (uint8_t)meta->channel;
    wifi_sec_t sec = (cap_info & 0x0010U) ? WIFI_SEC_WEP : WIFI_SEC_OPEN;

    size_t pos = 36U;
    while (pos + 2U <= len) {
        uint8_t eid = frame[pos];
        uint8_t elen = frame[pos + 1U];
        if (pos + 2U + (size_t)elen > len) break;
        const uint8_t *ed = &frame[pos + 2U];

        if (eid == 0U && elen <= 32U) {
            memcpy(ssid, ed, elen);
            ssid[elen] = '\0';
        } else if (eid == 3U && elen == 1U) {
            ch = ed[0];
        } else if (eid == 48U) {
            sec = WIFI_SEC_WPA2_PSK;
        } else if (eid == 221U && elen >= 4U &&
                   ed[0] == 0x00U && ed[1] == 0x50U && ed[2] == 0xF2U && ed[3] == 0x01U) {
            if (sec != WIFI_SEC_WPA2_PSK) {
                sec = WIFI_SEC_WPA_TKIP;
            }
        }
        pos += 2U + (size_t)elen;
    }

    /* Update existing entry or append */
    for (size_t i = 0; i < s_sta.scan_cnt; i++) {
        if (memcmp(s_sta.scan_aps[i].bssid, bssid, 6U) == 0) {
            if (ssid[0] != '\0') {
                memcpy(s_sta.scan_aps[i].ssid, ssid, sizeof(s_sta.scan_aps[i].ssid));
                s_sta.scan_aps[i].ssid[32] = '\0';
            }
            if (meta->rssi_dbm > s_sta.scan_aps[i].rssi) {
                s_sta.scan_aps[i].rssi = meta->rssi_dbm;
            }
            if (ch >= 1U && ch <= 14U) s_sta.scan_aps[i].channel = ch;
            s_sta.scan_aps[i].sec = sec;
            return;
        }
    }
    if (s_sta.scan_cnt < WIFI_STA_MAX_SCAN_APS) {
        wifi_ap_info_t *ap = &s_sta.scan_aps[s_sta.scan_cnt++];
        memset(ap, 0, sizeof(*ap));
        memcpy(ap->ssid, ssid, sizeof(ap->ssid));
        ap->ssid[32] = '\0';
        memcpy(ap->bssid, bssid, 6U);
        ap->channel = (ch >= 1U && ch <= 14U) ? ch : (uint8_t)meta->channel;
        ap->rssi = meta->rssi_dbm;
        ap->beacon_int = bcn_int ? bcn_int : 100U;
        ap->cap_info = cap_info;
        ap->sec = sec;
    }
}

static void wifi_rx_cb(const xr819_rx_meta_t *meta, const uint8_t *frame, size_t len, void *ctx)
{
    (void)ctx;
    if (!meta || !frame || len < 24U) return;

    uint16_t fc = rd_le16(frame);
    uint16_t ftype = fc & 0x000CU;
    uint16_t stype = fc & 0x00F0U;

    if (meta->status != 0U) {
        if (s_sta.st.state == WIFI_STATE_JOINING && ftype == IEEE80211_FTYPE_MGMT &&
            stype != IEEE80211_STYPE_BEACON && stype != IEEE80211_STYPE_PROBE_RESP) {
            printf("[wifi] RX mgmt drop(st=%lu): fc=0x%04x len=%u da=%02X:%02X:%02X:%02X:%02X:%02X\n",
                   (unsigned long)meta->status, (unsigned)fc, (unsigned)len,
                   frame[4], frame[5], frame[6], frame[7], frame[8], frame[9]);
        }
        return;
    }

    if (ftype == IEEE80211_FTYPE_MGMT) {
        if (stype == IEEE80211_STYPE_BEACON || stype == IEEE80211_STYPE_PROBE_RESP) {
            if (s_sta.scanning) {
                wifi_parse_beacon_or_probe(meta, frame, len);
            } else if (s_sta.st.state == WIFI_STATE_CONNECTED &&
                       memcmp(frame + 16U, s_sta.st.bssid, 6U) == 0) {
                s_sta.st.rssi = meta->rssi_dbm;
                s_sta.bss_lost_pending = false;
            }
            return;
        }
        if (s_sta.st.state == WIFI_STATE_JOINING) {
            printf("[wifi] RX mgmt(JOINING): fc=0x%04x len=%u rssi=%d da=%02X:%02X:%02X:%02X:%02X:%02X sa=%02X:%02X:%02X:%02X:%02X:%02X\n",
                   (unsigned)fc, (unsigned)len, (int)meta->rssi_dbm,
                   frame[4], frame[5], frame[6], frame[7], frame[8], frame[9],
                   frame[10], frame[11], frame[12], frame[13], frame[14], frame[15]);
        }
        /* Filter unicast management frames addressed to us */
        if (memcmp(frame + 4U, s_sta.st.mac, 6U) != 0) return;

        if (stype == IEEE80211_STYPE_AUTH && len >= 30U) {
            uint16_t seq = rd_le16(frame + 26U);
            uint16_t status = rd_le16(frame + 28U);
            if (seq == 2U) {
                s_sta.auth_res = (status == 0U) ? 0 : -(int)status;
                if (s_sta.auth_sem) (void)xSemaphoreGive(s_sta.auth_sem);
            }
        } else if (stype == IEEE80211_STYPE_ASSOC_RESP && len >= 30U) {
            uint16_t status = rd_le16(frame + 26U);
            uint16_t aid = rd_le16(frame + 28U) & 0x3FFFU;
            s_sta.assoc_res = (status == 0U) ? 0 : -(int)status;
            s_sta.assoc_aid = aid;
            if (s_sta.assoc_sem) (void)xSemaphoreGive(s_sta.assoc_sem);
        } else if (stype == IEEE80211_STYPE_DEAUTH || stype == IEEE80211_STYPE_DISASSOC) {
            if (s_sta.st.state >= WIFI_STATE_HANDSHAKING &&
                memcmp(frame + 16U, s_sta.st.bssid, 6U) == 0) {
                uint16_t reason = (len >= 26U) ? rd_le16(frame + 24U) : 0U;
                printf("[wifi] received deauth/disassoc from AP (reason=%u)\n", (unsigned)reason);
                s_sta.st.deauth_cnt++;
                s_sta.st.state = WIFI_STATE_IDLE;
                s_sta.keys_installed = false;
                s_sta.need_wsm_reset = true;
                s_sta.bss_lost_pending = false;
                s_sta.gtk_rekey_pending = false;
                net_service_wifi_set_link(false);
            }
        }
        return;
    }

    if (ftype == IEEE80211_FTYPE_DATA) {
        /* Only accept FromDS=1, ToDS=0 data frames from our associated BSSID */
        if ((fc & (IEEE80211_FCTL_FROMDS | IEEE80211_FCTL_TODS)) != IEEE80211_FCTL_FROMDS) {
            return;
        }
        if (s_sta.st.state < WIFI_STATE_HANDSHAKING) return;
        if (memcmp(frame + 10U, s_sta.st.bssid, 6U) != 0) return;

        size_t hdr_len = 24U;
        if (stype & IEEE80211_STYPE_QOS_DATA) {
            hdr_len += 2U;
        }
        /* Strip hardware-decrypted CCMP/TKIP IV & MIC */
        size_t iv_len = 0U, icv_len = 0U;
        uint32_t enc = XR819_RX_ENC_MASK(meta->flags);
        if (enc == XR819_RX_ENC_AES) {
            iv_len = 8U;
            icv_len = 8U;
        } else if (enc == XR819_RX_ENC_TKIP) {
            iv_len = 8U;
            icv_len = 12U;
        } else if (enc == XR819_RX_ENC_WEP) {
            iv_len = 4U;
            icv_len = 4U;
        }

        if (len < hdr_len + iv_len + 8U + icv_len) return;
        const uint8_t *llc = frame + hdr_len + iv_len;
        size_t payload_total = len - hdr_len - iv_len - icv_len;
        if (memcmp(llc, k_llc_snap, 6U) != 0) return;

        uint16_t ethertype = rd_be16(llc + 6U);
        const uint8_t *payload = llc + 8U;
        size_t payload_len = payload_total - 8U;

        if (ethertype == ETH_P_EAPOL) {
            s_sta.last_traffic_us = bsp_timer_get_us64();
            wifi_handle_eapol_rx(payload, payload_len);
            return;
        }

        if (s_sta.st.state != WIFI_STATE_CONNECTED) return;
        if (14U + payload_len > 1536U) return;

        /* Reconstruct Ethernet II frame: DA=Addr1, SA=Addr3, EtherType, Payload */
        uint8_t eth[1536];
        memcpy(eth + 0U,  frame + 4U,  6U); /* DA */
        memcpy(eth + 6U,  frame + 16U, 6U); /* SA */
        wr_be16(eth + 12U, ethertype);
        memcpy(eth + 14U, payload, payload_len);
        s_sta.st.rx_data_pkts++;
        if ((eth[0] & 0x01U) == 0U) {
            /* Unicast RX frame: mark active while ignoring idle LAN broadcast/multicast chatter */
            s_sta.last_traffic_us = bsp_timer_get_us64();
            s_sta.bss_lost_pending = false;
        }
        net_service_wifi_rx_eth(eth, (uint16_t)(14U + payload_len));
    }
}

static void wifi_scan_done_cb(uint32_t status, uint8_t num_ch, void *ctx)
{
    (void)status;
    (void)num_ch;
    (void)ctx;
    s_sta.scanning = false;
    if (s_sta.scan_sem) {
        (void)xSemaphoreGive(s_sta.scan_sem);
    }
}

static void wifi_event_cb(uint32_t event_id, uint32_t event_data, void *ctx)
{
    (void)ctx;
    if (event_id == XR819_EVENT_BSS_LOST && s_sta.st.state == WIFI_STATE_CONNECTED) {
        s_sta.st.bss_lost_cnt++;
        if (!s_sta.bss_lost_pending) {
            s_sta.bss_lost_pending = true;
            s_sta.bss_lost_us = bsp_timer_get_us64();
            printf("[wifi] WSM event: BSS lost (miss=%lu ev=0x%lx, waiting 5s for regain)\n",
                   (unsigned long)((event_data >> 8) & 0xFFU),
                   (unsigned long)(event_data & 0xFFU));
        }
    } else if (event_id == XR819_EVENT_BSS_REGAINED) {
        if (s_sta.bss_lost_pending) {
            s_sta.bss_lost_pending = false;
            printf("[wifi] WSM event: BSS regained\n");
        }
    }
}

/* ---------- Public STA APIs ---------- */

static void sta_ensure_objects(void)
{
    if (s_sta_inited) return;
    memset(&s_sta, 0, sizeof(s_sta));
    /* Deterministic locally-administered B0.1 Wi-Fi MAC */
    s_sta.st.mac[0] = 0x02U;
    s_sta.st.mac[1] = 0xE5U;
    s_sta.st.mac[2] = 0x50U;
    s_sta.st.mac[3] = 0xB0U;
    s_sta.st.mac[4] = 0x01U;
    s_sta.st.mac[5] = 0x01U;

    s_sta.api_mtx   = xSemaphoreCreateMutex();
    s_sta.scan_sem  = xSemaphoreCreateBinary();
    s_sta.auth_sem  = xSemaphoreCreateBinary();
    s_sta.assoc_sem = xSemaphoreCreateBinary();
    s_sta.wpa_sem   = xSemaphoreCreateBinary();
    s_sta_inited = true;
}

int wifi_sta_probe(void)
{
    sta_ensure_objects();
    xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);

    xr819_hif_set_callbacks(wifi_rx_cb, wifi_scan_done_cb, wifi_event_cb, NULL);
    int rc = xr819_hif_init(s_sta.st.mac);
    if (rc == 0) {
        s_sta.st.hw_ready = true;
        if (s_sta.st.state == WIFI_STATE_DOWN) {
            s_sta.st.state = WIFI_STATE_IDLE;
        }
        net_service_wifi_register(s_sta.st.mac, wifi_lwip_tx_cb, NULL);
    }

    xSemaphoreGive(s_sta.api_mtx);
    return rc;
}

static int sta_scan_locked(const char *target_ssid, uint32_t timeout_ms)
{
    static const uint16_t ch_2g[13] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
    s_sta.scan_cnt = 0U;
    s_sta.scanning = true;
    (void)xSemaphoreTake(s_sta.scan_sem, 0);

    int rc = wifi_upload_probe_req_template();
    if (rc != 0) {
        s_sta.scanning = false;
        return rc;
    }

    size_t slen = (target_ssid && target_ssid[0]) ? strlen(target_ssid) : 0U;
    rc = xr819_wsm_scan(ch_2g, 13U, target_ssid, slen, 0U);
    if (rc != 0) {
        s_sta.scanning = false;
        return rc;
    }

    if (xSemaphoreTake(s_sta.scan_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        s_sta.scanning = false;
        (void)xr819_wsm_stop_scan(0U);
    }

    /* Sort by RSSI descending */
    for (size_t i = 0; i + 1U < s_sta.scan_cnt; i++) {
        for (size_t j = i + 1U; j < s_sta.scan_cnt; j++) {
            if (s_sta.scan_aps[j].rssi > s_sta.scan_aps[i].rssi) {
                wifi_ap_info_t tmp = s_sta.scan_aps[i];
                s_sta.scan_aps[i] = s_sta.scan_aps[j];
                s_sta.scan_aps[j] = tmp;
            }
        }
    }
    return (int)s_sta.scan_cnt;
}

int wifi_sta_scan(wifi_ap_info_t *out_aps, size_t max_aps, uint32_t timeout_ms)
{
    if (!s_sta_inited || !s_sta.st.hw_ready) {
        int prc = wifi_sta_probe();
        if (prc != 0) return prc;
    }

    xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);
    wifi_state_t prev = s_sta.st.state;
    if (prev == WIFI_STATE_IDLE) s_sta.st.state = WIFI_STATE_SCANNING;

    int cnt = sta_scan_locked(NULL, timeout_ms ? timeout_ms : 5000U);
    if (cnt >= 0 && out_aps && max_aps > 0U) {
        size_t copy_n = ((size_t)cnt < max_aps) ? (size_t)cnt : max_aps;
        memcpy(out_aps, s_sta.scan_aps, copy_n * sizeof(wifi_ap_info_t));
    }
    if (s_sta.st.state == WIFI_STATE_SCANNING) s_sta.st.state = prev;
    xSemaphoreGive(s_sta.api_mtx);
    return cnt;
}

static int sta_install_wpa2_keys_locked(void)
{
    xr819_wsm_add_key_t k;

    /* 1. Pairwise AES-CCMP key (PTK.TK = ptk[32..47]) */
    memset(&k, 0, sizeof(k));
    k.type = XR819_KEY_TYPE_AES_PAIRWISE;
    k.entry_index = 0U;
    memcpy(k.u.aes_pairwise.peer_addr, s_sta.st.bssid, 6U);
    memcpy(k.u.aes_pairwise.aes_key, s_sta.ptk + 32U, 16U);
    int rc = xr819_wsm_add_key(&k, 0U);
    if (rc != 0) return rc;

    /* 2. Group AES-CCMP key (GTK) */
    memset(&k, 0, sizeof(k));
    k.type = XR819_KEY_TYPE_AES_GROUP;
    k.entry_index = 1U;
    memcpy(k.u.aes_group.aes_key, s_sta.gtk, 16U);
    k.u.aes_group.key_id = s_sta.gtk_id;
    memcpy(k.u.aes_group.rx_seq_counter, s_sta.gtk_rsc, 8U);
    rc = xr819_wsm_add_key(&k, 0U);
    if (rc == 0) {
        s_sta.keys_installed = true;
    }
    return rc;
}

int wifi_sta_join(const char *ssid, const char *password, uint32_t timeout_ms)
{
    if (!ssid || !ssid[0]) return -1;
    if (!s_sta_inited || !s_sta.st.hw_ready) {
        int prc = wifi_sta_probe();
        if (prc != 0) return prc;
    }

    bool has_pass = (password && password[0] != '\0');
    uint8_t pmk_local[32];
    if (has_pass) {
        printf("[wifi] deriving WPA2 PMK (PBKDF2-SHA1 x4096)...\n");
        if (wpa2_derive_pmk(password, ssid, pmk_local) != 0) {
            return -2;
        }
    }

    xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);

    /* Tear down any previous connection or stale firmware BSS state */
    if (s_sta.st.state >= WIFI_STATE_JOINING || s_sta.need_wsm_reset) {
        net_service_wifi_set_link(false);
        if (s_sta.st.state >= WIFI_STATE_JOINING) {
            (void)wifi_send_mgmt_deauth(s_sta.st.bssid, 3U);
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        (void)xr819_wsm_remove_key(0U, 0U);
        (void)xr819_wsm_remove_key(1U, 0U);
        (void)xr819_wsm_reset(true, 0U);
        s_sta.need_wsm_reset = false;
    }
    s_sta.user_disconnected = false;
    s_sta.bss_lost_pending = false;
    s_sta.gtk_rekey_pending = false;

    /* Locate target AP (check cached scan list first, otherwise scan) */
    wifi_ap_info_t target;
    bool found = false;
    for (size_t i = 0; i < s_sta.scan_cnt; i++) {
        if (strcmp(s_sta.scan_aps[i].ssid, ssid) == 0) {
            target = s_sta.scan_aps[i];
            found = true;
            break;
        }
    }
    if (!found) {
        (void)sta_scan_locked(ssid, 4000U);
        for (size_t i = 0; i < s_sta.scan_cnt; i++) {
            if (strcmp(s_sta.scan_aps[i].ssid, ssid) == 0) {
                target = s_sta.scan_aps[i];
                found = true;
                break;
            }
        }
    }
    if (!found) {
        printf("[wifi] AP '%s' not found in 2.4 GHz scan\n", ssid);
        xSemaphoreGive(s_sta.api_mtx);
        return -3;
    }

    printf("[wifi] joining '%s' (%02X:%02X:%02X:%02X:%02X:%02X ch=%u rssi=%d sec=%s)\n",
           target.ssid,
           target.bssid[0], target.bssid[1], target.bssid[2],
           target.bssid[3], target.bssid[4], target.bssid[5],
           (unsigned)target.channel, (int)target.rssi, wifi_sec_name(target.sec));

    s_sta.st.state = WIFI_STATE_JOINING;
    strncpy(s_sta.st.ssid, target.ssid, 32U);
    s_sta.st.ssid[32] = '\0';
    memcpy(s_sta.st.bssid, target.bssid, 6U);
    s_sta.st.channel = target.channel;
    s_sta.st.rssi = target.rssi;
    s_sta.st.sec = has_pass ? WIFI_SEC_WPA2_PSK : WIFI_SEC_OPEN;
    s_sta.use_wpa2 = has_pass;
    s_sta.keys_installed = false;
    s_sta.tx_pn = 0ULL;
    s_sta.wpa_step = 0U;
    if (has_pass) {
        memcpy(s_sta.pmk, pmk_local, 32U);
    }

    /* Do not call wsm_reset before join (matches xradio sta.c:1569) */
    (void)xr819_wsm_configure_sta_defaults(0U);

    /* 1. WSM_JOIN (0x000B) */
    uint8_t preamble = (target.cap_info & 0x0020U)
        ? XR819_JOIN_PREAMBLE_SHORT
        : XR819_JOIN_PREAMBLE_LONG;
    xr819_wsm_join_t j;
    memset(&j, 0, sizeof(j));
    j.mode            = XR819_JOIN_MODE_BSS;
    j.band            = XR819_BAND_2_4G;
    j.channel         = target.channel;
    memcpy(j.bssid, target.bssid, 6U);
    j.preamble_type   = preamble;
    j.probe_for_join  = 1U;
    j.dtim_period     = 1U;
    j.ssid_len        = (uint32_t)strlen(target.ssid);
    memcpy(j.ssid, target.ssid, j.ssid_len);
    j.beacon_interval = target.beacon_int ? target.beacon_int : 100U;
    j.basic_rate_set  = 0x0000000FUL; /* 1, 2, 5.5, 11 Mbps (matches AssocReq) */

    int rc = xr819_wsm_join(&j, 0U);
    if (rc != 0) {
        printf("[wifi] wsm_join failed (rc=%d)\n", rc);
        s_sta.st.state = WIFI_STATE_IDLE;
        s_sta.need_wsm_reset = true;
        s_sta.scan_cnt = 0U;
        xSemaphoreGive(s_sta.api_mtx);
        return -4;
    }

    /* 2. 802.11 Open System Authentication */
    s_sta.auth_res = -1;
    (void)xSemaphoreTake(s_sta.auth_sem, 0);
    rc = wifi_send_mgmt_auth(target.bssid);
    if (rc != 0 || xSemaphoreTake(s_sta.auth_sem, pdMS_TO_TICKS(2000)) != pdTRUE || s_sta.auth_res != 0) {
        printf("[wifi] 802.11 Auth failed (rc=%d status=%d)\n", rc, s_sta.auth_res);
        s_sta.st.state = WIFI_STATE_IDLE;
        s_sta.need_wsm_reset = true;
        s_sta.scan_cnt = 0U;
        xSemaphoreGive(s_sta.api_mtx);
        return -5;
    }

    /* 3. 802.11 Association */
    s_sta.assoc_res = -1;
    (void)xSemaphoreTake(s_sta.assoc_sem, 0);
    rc = wifi_send_mgmt_assoc_req(&target);
    if (rc != 0 || xSemaphoreTake(s_sta.assoc_sem, pdMS_TO_TICKS(2000)) != pdTRUE || s_sta.assoc_res != 0) {
        printf("[wifi] 802.11 Assoc failed (rc=%d status=%d)\n", rc, s_sta.assoc_res);
        s_sta.st.state = WIFI_STATE_IDLE;
        s_sta.need_wsm_reset = true;
        s_sta.scan_cnt = 0U;
        xSemaphoreGive(s_sta.api_mtx);
        return -6;
    }
    s_sta.st.aid = s_sta.assoc_aid;

    /* 4. Post-association WSM MIB sequence matching upstream xradio/ap.c BSS_CHANGED_ASSOC */
    (void)xr819_wsm_set_association_mode(0x1FU, preamble, 0x0000000FUL, 0U);
    (void)wifi_upload_null_frame_template();
    uint8_t ka_period[4] = { 30U, 0U, 0U, 0U }; /* 30 seconds */
    (void)xr819_wsm_write_mib(XR819_MIB_KEEP_ALIVE_PERIOD, ka_period, sizeof(ka_period), 0U);
    (void)xr819_wsm_set_bss_params(80U, s_sta.st.aid, 0x00003FFFUL, 0U);
    (void)xr819_wsm_set_beacon_wakeup_period(1U, 0U, 0U);
    uint32_t slot_us = (target.cap_info & 0x0400U) ? 9UL : 20UL;
    (void)xr819_wsm_write_mib(XR819_MIB_DOT11_SLOT_TIME, &slot_us, 4U, 0U);
    (void)xr819_wsm_set_pm(XR819_PSM_ACTIVE, 0U);

    /* 5. WPA2-PSK 4-Way Handshake (if password provided) */
    if (s_sta.use_wpa2) {
        s_sta.st.state = WIFI_STATE_HANDSHAKING;
        (void)xSemaphoreTake(s_sta.wpa_sem, 0);
        uint32_t hs_tmo = (timeout_ms >= 3000U) ? timeout_ms : 6000U;
        if (xSemaphoreTake(s_sta.wpa_sem, pdMS_TO_TICKS(hs_tmo)) != pdTRUE || s_sta.wpa_step != 4U) {
            printf("[wifi] WPA2 4-Way handshake timeout (step=%u)\n", (unsigned)s_sta.wpa_step);
            (void)wifi_send_mgmt_deauth(target.bssid, 2U);
            s_sta.st.state = WIFI_STATE_IDLE;
            s_sta.need_wsm_reset = true;
            s_sta.scan_cnt = 0U;
            xSemaphoreGive(s_sta.api_mtx);
            return -7;
        }
        /* Wait briefly so unencrypted M4 hits air before installing hardware keys */
        vTaskDelay(pdMS_TO_TICKS(25));
        rc = sta_install_wpa2_keys_locked();
        if (rc != 0) {
            printf("[wifi] wsm_add_key failed (rc=%d)\n", rc);
            s_sta.st.state = WIFI_STATE_IDLE;
            s_sta.need_wsm_reset = true;
            s_sta.scan_cnt = 0U;
            xSemaphoreGive(s_sta.api_mtx);
            return -8;
        }
    }

    s_sta.st.state = WIFI_STATE_CONNECTED;
    net_service_wifi_set_link(true);
    printf("[wifi] associated (AID=%u, %s) -> wl0 UP, requesting DHCP...\n",
           (unsigned)s_sta.st.aid, s_sta.use_wpa2 ? "WPA2-CCMP" : "Open");

    xSemaphoreGive(s_sta.api_mtx);
    return 0;
}

int wifi_sta_disconnect(void)
{
    if (!s_sta_inited || !s_sta.st.hw_ready) return 0;
    xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);
    net_service_wifi_set_link(false);
    if (s_sta.st.state >= WIFI_STATE_JOINING) {
        (void)wifi_send_mgmt_deauth(s_sta.st.bssid, 3U);
        vTaskDelay(pdMS_TO_TICKS(20));
        (void)xr819_wsm_remove_key(0U, 0U);
        (void)xr819_wsm_remove_key(1U, 0U);
        (void)xr819_wsm_reset(true, 0U);
    }
    s_sta.keys_installed = false;
    s_sta.need_wsm_reset = false;
    s_sta.user_disconnected = true;
    s_sta.bss_lost_pending = false;
    s_sta.gtk_rekey_pending = false;
    s_sta.st.state = WIFI_STATE_IDLE;
    s_sta.st.ssid[0] = '\0';
    xSemaphoreGive(s_sta.api_mtx);
    return 0;
}

void wifi_sta_get_status(wifi_sta_status_t *out)
{
    if (!out) return;
    if (!s_sta_inited) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = s_sta.st;
}

bool wifi_sta_is_active(void)
{
    if (xr819_hif_is_busy()) {
        return true;
    }
    if (!s_sta_inited) {
        return false;
    }
    if (s_sta.scanning || s_sta.gtk_rekey_pending ||
        s_sta.st.state == WIFI_STATE_SCANNING ||
        s_sta.st.state == WIFI_STATE_JOINING ||
        s_sta.st.state == WIFI_STATE_HANDSHAKING) {
        return true;
    }
    if (s_sta.st.state == WIFI_STATE_CONNECTED && s_sta.last_traffic_us != 0ULL) {
        uint64_t now = bsp_timer_get_us64();
        if (now >= s_sta.last_traffic_us && (now - s_sta.last_traffic_us) < 1500000ULL) {
            return true;
        }
    }
    return false;
}

const char *wifi_sec_name(wifi_sec_t sec)
{
    switch (sec) {
    case WIFI_SEC_OPEN:     return "OPEN";
    case WIFI_SEC_WEP:      return "WEP";
    case WIFI_SEC_WPA_TKIP: return "WPA";
    case WIFI_SEC_WPA2_PSK: return "WPA2-PSK";
    default:                return "?";
    }
}

const char *wifi_state_name(wifi_state_t st)
{
    switch (st) {
    case WIFI_STATE_DOWN:        return "DOWN";
    case WIFI_STATE_IDLE:        return "IDLE";
    case WIFI_STATE_SCANNING:    return "SCANNING";
    case WIFI_STATE_JOINING:     return "JOINING";
    case WIFI_STATE_HANDSHAKING: return "4WAY-HS";
    case WIFI_STATE_CONNECTED:   return "CONNECTED";
    default:                     return "?";
    }
}

static bool s_auto_task_started = false;

static void sta_install_gtk_rekey(void)
{
    if (!s_sta_inited || !s_sta.st.hw_ready) return;
    xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);
    if (s_sta.gtk_rekey_pending && s_sta.st.state == WIFI_STATE_CONNECTED && s_sta.use_wpa2) {
        xr819_wsm_add_key_t k;
        memset(&k, 0, sizeof(k));
        k.type = XR819_KEY_TYPE_AES_GROUP;
        k.entry_index = 1U;
        memcpy(k.u.aes_group.aes_key, s_sta.gtk, 16U);
        k.u.aes_group.key_id = s_sta.gtk_id;
        memcpy(k.u.aes_group.rx_seq_counter, s_sta.gtk_rsc, 8U);
        int rc = xr819_wsm_add_key(&k, 0U);
        s_sta.gtk_rekey_pending = false;
        printf("[wifi] GTK rekey installed (id=%u rc=%d)\n", (unsigned)s_sta.gtk_id, rc);
    } else {
        s_sta.gtk_rekey_pending = false;
    }
    xSemaphoreGive(s_sta.api_mtx);
}

static void wifi_auto_connect_task(void *arg)
{
    (void)arg;
    /* Let splash fade-out, LVGL first frame, and USB settle before SDIO init */
    vTaskDelay(pdMS_TO_TICKS(1500));

    uint32_t backoff_ms = 2000U;
    uint32_t consec_fail = 0U;
    uint64_t next_reconnect_us = 0ULL;

    for (;;) {
        /* 1. Service deferred WPA2 GTK hardware key installation outside BH task */
        if (s_sta_inited && s_sta.gtk_rekey_pending) {
            sta_install_gtk_rekey();
        }

        /* 2. Confirm BSS_LOST only if not regained and no recent live traffic within 5s window */
        if (s_sta_inited && s_sta.bss_lost_pending && s_sta.st.state == WIFI_STATE_CONNECTED &&
            !s_sta.scanning) {
            uint64_t now_bss = bsp_timer_get_us64();
            if (now_bss - s_sta.bss_lost_us >= 5000000ULL) {
                xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);
                if (s_sta.bss_lost_pending && s_sta.st.state == WIFI_STATE_CONNECTED) {
                    if (s_sta.last_traffic_us != 0ULL &&
                        now_bss >= s_sta.last_traffic_us &&
                        (now_bss - s_sta.last_traffic_us) < 5000000ULL) {
                        s_sta.bss_lost_pending = false;
                        printf("[wifi] BSS lost suppressed (live traffic %llums ago)\n",
                               (unsigned long long)((now_bss - s_sta.last_traffic_us) / 1000ULL));
                    } else {
                        printf("[wifi] BSS lost confirmed after 5s -> wl0 DOWN\n");
                        s_sta.bss_lost_pending = false;
                        s_sta.gtk_rekey_pending = false;
                        s_sta.keys_installed = false;
                        s_sta.need_wsm_reset = true;
                        s_sta.st.state = WIFI_STATE_IDLE;
                        net_service_wifi_set_link(false);
                        next_reconnect_us = bsp_timer_get_us64() + 2000000ULL;
                        backoff_ms = 2000U;
                    }
                }
                xSemaphoreGive(s_sta.api_mtx);
            }
        }

        /* 3. Background auto-connect / auto-reconnect when enabled in syscfg */
        syscfg_data_t *cfg = vfs_get_syscfg();
        if (cfg && cfg->wifi_auto_connect && syscfg_has_wifi(cfg) &&
            (!s_sta_inited || !s_sta.user_disconnected)) {
            wifi_sta_status_t wst;
            wifi_sta_get_status(&wst);
            if (wst.state == WIFI_STATE_CONNECTED) {
                backoff_ms = 2000U;
                consec_fail = 0U;
            } else if (wst.state == WIFI_STATE_DOWN || wst.state == WIFI_STATE_IDLE) {
                uint64_t now = bsp_timer_get_us64();
                if (now >= next_reconnect_us) {
                    char ssid[SYSCFG_WIFI_SSID_MAX + 1U];
                    char pass[SYSCFG_WIFI_PASS_MAX + 1U];
                    snprintf(ssid, sizeof(ssid), "%s", cfg->wifi_ssid);
                    snprintf(pass, sizeof(pass), "%s", cfg->wifi_pass);

                    int rc = 0;
                    bool need_hard_reset = (consec_fail >= 2U) ||
                                           (wst.hw_ready && !xr819_hif_is_ready());
                    if (need_hard_reset) {
                        sta_ensure_objects();
                        xSemaphoreTake(s_sta.api_mtx, portMAX_DELAY);
                        printf("[wifi] auto-connect: hard-resetting XR819 (consec_fail=%lu, hif_ready=%d)\n",
                               (unsigned long)consec_fail, xr819_hif_is_ready() ? 1 : 0);
                        net_service_wifi_set_link(false);
                        xr819_hif_deinit();
                        s_sta.st.hw_ready = false;
                        s_sta.st.state = WIFI_STATE_DOWN;
                        s_sta.scan_cnt = 0U;
                        s_sta.need_wsm_reset = false;
                        s_sta.bss_lost_pending = false;
                        s_sta.gtk_rekey_pending = false;
                        s_sta.st.hard_reset_cnt++;
                        xSemaphoreGive(s_sta.api_mtx);
                        vTaskDelay(pdMS_TO_TICKS(200));
                        wst.hw_ready = false;
                    }

                    if (!wst.hw_ready) {
                        rc = wifi_sta_probe();
                        if (rc != 0) {
                            printf("[wifi] auto-connect: XR819 probe failed (rc=%d)\n", rc);
                        }
                    }
                    if (rc == 0) {
                        printf("[wifi] auto-connect -> '%s'\n", ssid);
                        rc = wifi_sta_join(ssid, pass[0] ? pass : NULL, 10000U);
                        if (rc == 0) {
                            char ip[20], gw[20];
                            bool bound = false;
                            for (int i = 0; i < 80; i++) {
                                if (net_service_wifi_get_ip(ip, sizeof(ip), gw, sizeof(gw))) {
                                    bound = true;
                                    break;
                                }
                                vTaskDelay(pdMS_TO_TICKS(100));
                            }
                            if (bound) {
                                printf("[wifi] auto-connect OK: '%s' -> IP=%s GW=%s\n", ssid, ip, gw);
                            } else {
                                printf("[wifi] auto-connect associated '%s' (DHCP still pending)\n", ssid);
                            }
                            consec_fail = 0U;
                            backoff_ms = 2000U;
                            next_reconnect_us = bsp_timer_get_us64() + 5000000ULL;
                        } else {
                            consec_fail++;
                            printf("[wifi] auto-connect failed (rc=%d, fail#%lu), retry in %lums\n",
                                   rc, (unsigned long)consec_fail, (unsigned long)backoff_ms);
                            next_reconnect_us = bsp_timer_get_us64() + (uint64_t)backoff_ms * 1000ULL;
                            if (backoff_ms < 15000U) {
                                backoff_ms += 3000U;
                                if (backoff_ms > 15000U) backoff_ms = 15000U;
                            }
                        }
                    } else {
                        consec_fail++;
                        next_reconnect_us = bsp_timer_get_us64() + (uint64_t)backoff_ms * 1000ULL;
                        if (backoff_ms < 15000U) {
                            backoff_ms += 3000U;
                            if (backoff_ms > 15000U) backoff_ms = 15000U;
                        }
                    }
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void wifi_sta_start_auto_connect_task(void)
{
    if (s_auto_task_started) {
        return;
    }
    s_auto_task_started = true;
    (void)xTaskCreate(wifi_auto_connect_task, "wifi_auto", 4096, NULL, 2, NULL);
}
