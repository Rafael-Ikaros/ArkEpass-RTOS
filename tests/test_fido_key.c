#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fido_cbor.h"
#include "fido_ctap.h"
#include "fido_vault.h"

#include "mbedtls/aes.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

static int test_rng_cb(void *p, unsigned char *buf, size_t len)
{
    (void)p;
    fido_entropy_read(buf, len);
    return 0;
}

static bool verify_p256_der(const uint8_t pub_x[32], const uint8_t pub_y[32],
                            const uint8_t hash32[32], const uint8_t *sig, size_t sig_len)
{
    mbedtls_ecdsa_context ecdsa;
    mbedtls_ecdsa_init(&ecdsa);
    bool ok = false;
    if (mbedtls_ecp_group_load(&ecdsa.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_mpi_read_binary(&ecdsa.Q.X, pub_x, 32) == 0 &&
        mbedtls_mpi_read_binary(&ecdsa.Q.Y, pub_y, 32) == 0 &&
        mbedtls_mpi_lset(&ecdsa.Q.Z, 1) == 0 &&
        mbedtls_ecdsa_read_signature(&ecdsa, hash32, 32, sig, sig_len) == 0) {
        ok = true;
    }
    mbedtls_ecdsa_free(&ecdsa);
    return ok;
}

/* ---- 1. Canonical CBOR tests ---- */
static void test_cbor(void)
{
    uint8_t buf[128];
    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, buf, sizeof(buf));

    assert(fido_cbor_enc_map(&e, 4));
    assert(fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_nint(&e, -7));
    assert(fido_cbor_enc_uint(&e, 2));
    assert(fido_cbor_enc_bytes(&e, (const uint8_t *)"\xAA\xBB\xCC", 3));
    assert(fido_cbor_enc_uint(&e, 3));
    assert(fido_cbor_enc_map(&e, 2));
    assert(fido_cbor_enc_text(&e, "id"));
    assert(fido_cbor_enc_text(&e, "example.com"));
    assert(fido_cbor_enc_text(&e, "rk"));
    assert(fido_cbor_enc_bool(&e, true));
    assert(fido_cbor_enc_uint(&e, 99));
    assert(fido_cbor_enc_nint(&e, -25));
    assert(!e.err && e.len > 0);

    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, buf, e.len);
    size_t mcnt = 0;
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 4);

    uint64_t k = 0;
    int64_t iv = 0;
    const uint8_t *bp = NULL;
    size_t bl = 0;
    assert(fido_cbor_dec_uint(&d, &k) && k == 1);
    assert(fido_cbor_dec_int(&d, &iv) && iv == -7);

    assert(fido_cbor_dec_uint(&d, &k) && k == 2);
    assert(fido_cbor_dec_bytes(&d, &bp, &bl) && bl == 3 && bp[0] == 0xAA && bp[2] == 0xCC);

    assert(fido_cbor_dec_uint(&d, &k) && k == 3);
    size_t sub = 0;
    assert(fido_cbor_dec_map(&d, &sub) && sub == 2);
    char kbuf[16], vbuf[32];
    bool bv = false;
    assert(fido_cbor_dec_text_copy(&d, kbuf, sizeof(kbuf)) && strcmp(kbuf, "id") == 0);
    assert(fido_cbor_dec_text_copy(&d, vbuf, sizeof(vbuf)) && strcmp(vbuf, "example.com") == 0);
    assert(fido_cbor_dec_text_copy(&d, kbuf, sizeof(kbuf)) && strcmp(kbuf, "rk") == 0);
    assert(fido_cbor_dec_bool(&d, &bv) && bv == true);

    /* Skip unknown key 99 */
    assert(fido_cbor_dec_uint(&d, &k) && k == 99);
    assert(fido_cbor_dec_skip(&d));
    assert(d.pos == d.len);

    /* Overflow protection on tiny buffer */
    uint8_t tiny[3];
    fido_cbor_enc_init(&e, tiny, sizeof(tiny));
    assert(!fido_cbor_enc_bytes(&e, (const uint8_t *)"12345", 5));
    assert(e.err);

    /* Truncated input rejection */
    fido_cbor_dec_init(&d, buf, e.len > 4 ? 4 : 2);
    assert(!fido_cbor_dec_skip(&d));

    printf("[PASS] test_cbor\n");
}

/* ---- 2 & 3 & 4. Vault, Recovery, Retries/Wipe, CredID isolation, RFC 6979 ---- */
static void test_vault_and_crypto(void)
{
    const char *vpath = "/tmp/test_arkepass_fido_vault.bin";
    const uint8_t uid16[16] = {
        0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
        0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F
    };
    const uint8_t extra_ent[8] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x23, 0x45, 0x67 };
    fido_entropy_mix(extra_ent, sizeof(extra_ent));

    /* Air-gap security lock toggle */
    assert(!fido_security_lock_is_active());
    fido_security_lock_set(true);
    assert(fido_security_lock_is_active());
    fido_security_lock_set(false);
    assert(!fido_security_lock_is_active());

    fido_vault_t v;
    memset(&v, 0, sizeof(v));
    (void)fido_vault_wipe(&v, vpath);
    assert(!fido_vault_exists(vpath));

    assert(fido_vault_create(&v, vpath, uid16, "123456", 6, 1000, NULL) == FIDO_OK);
    assert(fido_vault_exists(vpath));
    assert(v.unlocked);

    /* Export & parse offline paper recovery code */
    char rec_str[96];
    uint8_t orig_seed[32], parsed_seed[32];
    memcpy(orig_seed, v.plain.master_seed, 32);
    assert(fido_vault_export_recovery(orig_seed, rec_str, sizeof(rec_str)) == FIDO_OK);
    assert(strchr(rec_str, '-') != NULL);
    assert(fido_vault_parse_recovery(rec_str, parsed_seed) == FIDO_OK);
    assert(memcmp(orig_seed, parsed_seed, 32) == 0);

    /* Tamper 1 char -> CRC16 must fail */
    char bad_rec[96];
    snprintf(bad_rec, sizeof(bad_rec), "%s", rec_str);
    bad_rec[0] = (bad_rec[0] == 'A') ? 'B' : 'A';
    assert(fido_vault_parse_recovery(bad_rec, parsed_seed) != FIDO_OK);

    /* Stateless Credential ID wrapping & cross-RP isolation */
    uint8_t rp1[32], rp2[32], nonce[32], unwrapped[32], cid[FIDO_CRED_ID_LEN];
    (void)mbedtls_sha256_ret((const uint8_t *)"github.com", 10, rp1, 0);
    (void)mbedtls_sha256_ret((const uint8_t *)"evil.example", 12, rp2, 0);
    fido_entropy_read(nonce, sizeof(nonce));

    assert(fido_vault_wrap_cred_id(&v, rp1, nonce, cid) == FIDO_OK);
    assert(fido_vault_unwrap_cred_id(&v, rp1, cid, sizeof(cid), unwrapped) == FIDO_OK);
    assert(memcmp(nonce, unwrapped, 32) == 0);

    /* Wrong RP must fail */
    assert(fido_vault_unwrap_cred_id(&v, rp2, cid, sizeof(cid), unwrapped) != FIDO_OK);

    /* 1-bit tamper in CID must fail */
    uint8_t bad_cid[FIDO_CRED_ID_LEN];
    memcpy(bad_cid, cid, sizeof(cid));
    bad_cid[20] ^= 0x01U;
    assert(fido_vault_unwrap_cred_id(&v, rp1, bad_cid, sizeof(bad_cid), unwrapped) != FIDO_OK);

    /* RFC 6979 deterministic ECDSA P-256 signing & verification */
    uint8_t pub_x[32], pub_y[32], msg_hash[32];
    assert(fido_vault_derive_p256(&v, rp1, nonce, NULL, pub_x, pub_y) == FIDO_OK);
    (void)mbedtls_sha256_ret((const uint8_t *)"ArkEPass deterministic test", 27, msg_hash, 0);

    uint8_t sig1[80], sig2[80];
    size_t sl1 = sizeof(sig1), sl2 = sizeof(sig2);
    assert(fido_vault_sign_p256_der(&v, rp1, nonce, msg_hash, sig1, &sl1) == FIDO_OK);
    assert(fido_vault_sign_p256_der(&v, rp1, nonce, msg_hash, sig2, &sl2) == FIDO_OK);
    assert(sl1 == sl2 && memcmp(sig1, sig2, sl1) == 0);
    assert(verify_p256_der(pub_x, pub_y, msg_hash, sig1, sl1));

    uint8_t bad_hash[32];
    memcpy(bad_hash, msg_hash, 32);
    bad_hash[0] ^= 0x80U;
    assert(!verify_p256_der(pub_x, pub_y, bad_hash, sig1, sl1));

    /* Change PIN */
    assert(fido_vault_change_pin(&v, "000000", "654321") == FIDO_ERR_BAD_PIN);
    assert(fido_vault_change_pin(&v, "123456", "654321") == FIDO_OK);

    /* Add a TOTP secret so we can verify zeroization on lock */
    fido_totp_entry_t te;
    memset(&te, 0, sizeof(te));
    snprintf(te.issuer, sizeof(te.issuer), "GitHub");
    snprintf(te.account, sizeof(te.account), "ikaros");
    memcpy(te.secret, "12345678901234567890", 20);
    te.secret_len = 20;
    te.digits = 6;
    te.period = 30;
    te.algo = FIDO_TOTP_ALGO_SHA1;
    assert(fido_vault_add_totp(&v, &te) == FIDO_OK);

    /* Lock must zeroize RAM (kek, master_seed, totp secret) */
    fido_vault_lock(&v);
    assert(!v.unlocked);
    uint8_t zeros32[32];
    memset(zeros32, 0, sizeof(zeros32));
    assert(memcmp(v.kek, zeros32, 32) == 0);
    assert(memcmp(v.plain.master_seed, zeros32, 32) == 0);
    assert(memcmp(v.plain.totp[0].secret, zeros32, 20) == 0);

    /* Old PIN fails, new PIN unlocks and resets retries */
    int retries = -1;
    assert(fido_vault_unlock(&v, vpath, uid16, "123456", 6, &retries) == FIDO_ERR_BAD_PIN);
    assert(retries == 7);
    assert(fido_vault_unlock(&v, vpath, uid16, "654321", 6, &retries) == FIDO_OK);
    assert(retries == 8 && v.unlocked && v.plain.totp_count == 1);
    fido_vault_lock(&v);

    /* 8 consecutive wrong PINs -> automatic secure wipe */
    for (int attempt = 1; attempt <= 7; attempt++) {
        int rc = fido_vault_unlock(&v, vpath, uid16, "999999", 6, &retries);
        assert(rc == FIDO_ERR_BAD_PIN);
        assert(retries == 8 - attempt);
        assert(fido_vault_exists(vpath));
    }
    int final_rc = fido_vault_unlock(&v, vpath, uid16, "999999", 6, &retries);
    assert(final_rc == FIDO_ERR_WIPED);
    assert(retries == 0);
    assert(!fido_vault_exists(vpath));

    /* Cross-vault recovery from paper code reproduces exact same derived P-256 public key */
    uint8_t recovered_seed[32];
    assert(fido_vault_parse_recovery(rec_str, recovered_seed) == FIDO_OK);
    assert(fido_vault_create(&v, vpath, uid16, "246810", 6, 1000, recovered_seed) == FIDO_OK);
    uint8_t pub_x2[32], pub_y2[32];
    assert(fido_vault_derive_p256(&v, rp1, nonce, NULL, pub_x2, pub_y2) == FIDO_OK);
    assert(memcmp(pub_x, pub_x2, 32) == 0 && memcmp(pub_y, pub_y2, 32) == 0);

    (void)fido_vault_wipe(&v, vpath);
    printf("[PASS] test_vault_and_crypto\n");
}

/* ---- 5. Full CTAPHID + CTAP2 + U2F End-to-End Simulation ---- */

typedef struct {
    uint8_t  pkts[64][64];
    size_t   pkt_count;
    int      keepalive_count;
    int      confirm_count;
    int      wink_count;
    fido_confirm_res_t next_confirm;
} mock_hid_bus_t;

static int mock_tx_packet(const uint8_t pkt[64], void *user)
{
    mock_hid_bus_t *b = (mock_hid_bus_t *)user;
    if ((pkt[4] & 0x80U) && (pkt[4] & 0x7FU) == FIDO_HID_CMD_KEEPALIVE) {
        b->keepalive_count++;
        return 0;
    }
    assert(b->pkt_count < 64U);
    memcpy(b->pkts[b->pkt_count++], pkt, 64);
    return 0;
}

static fido_confirm_res_t mock_confirm(const fido_confirm_req_t *req, void *user)
{
    mock_hid_bus_t *b = (mock_hid_bus_t *)user;
    b->confirm_count++;
    /* Simulate UI emitting an extra KEEPALIVE(UPNEEDED) while waiting for physical key */
    fido_ctap_send_keepalive(req->ctap, FIDO_KEEPALIVE_UPNEEDED);
    return b->next_confirm;
}

static void mock_wink(void *user)
{
    mock_hid_bus_t *b = (mock_hid_bus_t *)user;
    b->wink_count++;
}

static uint64_t mock_now_ms(void *user)
{
    (void)user;
    return 1700000100000ULL;
}

static void send_hid_cmd(fido_ctap_t *ctap, mock_hid_bus_t *bus,
                         uint32_t cid, uint8_t cmd,
                         const uint8_t *payload, size_t len,
                         uint8_t *out_cmd, uint8_t *out_buf, size_t *out_len)
{
    bus->pkt_count = 0;
    uint8_t pkt[64];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (uint8_t)(cid >> 24);
    pkt[1] = (uint8_t)(cid >> 16);
    pkt[2] = (uint8_t)(cid >> 8);
    pkt[3] = (uint8_t)cid;
    pkt[4] = (uint8_t)(0x80U | (cmd & 0x7FU));
    pkt[5] = (uint8_t)(len >> 8);
    pkt[6] = (uint8_t)len;

    size_t first = (len > 57U) ? 57U : len;
    if (first > 0U && payload) memcpy(pkt + 7, payload, first);
    fido_ctap_on_hid_packet(ctap, pkt);

    size_t off = first;
    uint8_t seq = 0;
    while (off < len) {
        memset(pkt, 0, sizeof(pkt));
        pkt[0] = (uint8_t)(cid >> 24);
        pkt[1] = (uint8_t)(cid >> 16);
        pkt[2] = (uint8_t)(cid >> 8);
        pkt[3] = (uint8_t)cid;
        pkt[4] = seq++;
        size_t chunk = len - off;
        if (chunk > 59U) chunk = 59U;
        memcpy(pkt + 5, payload + off, chunk);
        fido_ctap_on_hid_packet(ctap, pkt);
        off += chunk;
    }

    assert(bus->pkt_count >= 1U);
    assert((bus->pkts[0][4] & 0x80U) != 0U);
    if (out_cmd) *out_cmd = (uint8_t)(bus->pkts[0][4] & 0x7FU);
    size_t total = ((size_t)bus->pkts[0][5] << 8) | bus->pkts[0][6];
    assert(total <= *out_len);
    size_t got = (total > 57U) ? 57U : total;
    if (got > 0U) memcpy(out_buf, bus->pkts[0] + 7, got);
    for (size_t pi = 1; pi < bus->pkt_count && got < total; pi++) {
        assert(bus->pkts[pi][4] == (uint8_t)(pi - 1U));
        size_t rem = total - got;
        size_t chunk = (rem > 59U) ? 59U : rem;
        memcpy(out_buf + got, bus->pkts[pi] + 5, chunk);
        got += chunk;
    }
    assert(got == total);
    *out_len = total;
}

static void host_aes256_cbc_zero(bool enc, const uint8_t key[32], const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t iv[16];
    memset(iv, 0, sizeof(iv));
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (enc) assert(mbedtls_aes_setkey_enc(&aes, key, 256) == 0);
    else     assert(mbedtls_aes_setkey_dec(&aes, key, 256) == 0);
    assert(mbedtls_aes_crypt_cbc(&aes, enc ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, len, iv, in, out) == 0);
    mbedtls_aes_free(&aes);
}

static void test_ctap_and_u2f_e2e(void)
{
    const char *vpath = "/tmp/test_arkepass_ctap_vault.bin";
    const uint8_t uid16[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };

    fido_vault_t vault;
    memset(&vault, 0, sizeof(vault));
    (void)fido_vault_wipe(&vault, vpath);
    assert(fido_vault_create(&vault, vpath, uid16, "2580", 4, 1000, NULL) == FIDO_OK);

    mock_hid_bus_t bus;
    memset(&bus, 0, sizeof(bus));
    bus.next_confirm = FIDO_CONFIRM_ACCEPT;

    fido_ctap_callbacks_t cbs = {
        .tx_packet = mock_tx_packet,
        .request_user_confirm = mock_confirm,
        .on_wink = mock_wink,
        .now_ms = mock_now_ms,
        .user = &bus,
    };

    fido_ctap_t ctap;
    fido_ctap_init(&ctap, &vault, vpath, uid16, 1000, &cbs);

    uint8_t rcmd = 0, rbuf[1536];
    size_t rlen = sizeof(rbuf);

    /* 1. CTAPHID_INIT */
    const uint8_t init_nonce[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    send_hid_cmd(&ctap, &bus, FIDO_CTAPHID_BROADCAST_CID, FIDO_HID_CMD_INIT,
                 init_nonce, 8, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_INIT && rlen == 17U);
    assert(memcmp(rbuf, init_nonce, 8) == 0);
    uint32_t cid = ((uint32_t)rbuf[8] << 24) | ((uint32_t)rbuf[9] << 16) |
                   ((uint32_t)rbuf[10] << 8) | rbuf[11];
    assert(cid != 0U && cid != FIDO_CTAPHID_BROADCAST_CID);
    assert(rbuf[12] == 2U && (rbuf[16] & 0x05U) == 0x05U);

    /* 2. Multi-packet CTAPHID_PING (120 bytes > 57) */
    uint8_t ping_in[120];
    for (size_t i = 0; i < sizeof(ping_in); i++) ping_in[i] = (uint8_t)(i ^ 0x5A);
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_PING, ping_in, sizeof(ping_in), &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_PING && rlen == sizeof(ping_in) && memcmp(rbuf, ping_in, sizeof(ping_in)) == 0);

    /* 3. CTAP2 authenticatorGetInfo */
    uint8_t getinfo_req[1] = { CTAP2_CMD_GET_INFO };
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, getinfo_req, 1, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rlen > 10U && rbuf[0] == CTAP2_OK);
    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    size_t icnt = 0;
    assert(fido_cbor_dec_map(&d, &icnt) && icnt == 5);

    /* 4. CTAP2 ClientPIN: getKeyAgreement + getPinToken */
    uint8_t req_buf[512];
    fido_cbor_enc_t e;
    req_buf[0] = CTAP2_CMD_CLIENT_PIN;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 2));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_uint(&e, 2)); /* getKeyAgreement */
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    /* Extract authenticator ECDH public key (x, y) */
    uint8_t auth_ecdh_x[32], auth_ecdh_y[32];
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    size_t ka_mcnt = 0;
    uint64_t ka_k = 0;
    assert(fido_cbor_dec_map(&d, &ka_mcnt) && ka_mcnt == 1);
    assert(fido_cbor_dec_uint(&d, &ka_k) && ka_k == 1);
    size_t cose_cnt = 0;
    assert(fido_cbor_dec_map(&d, &cose_cnt) && cose_cnt == 5);
    bool gx = false, gy = false;
    for (size_t i = 0; i < cose_cnt; i++) {
        int64_t ck = 0;
        assert(fido_cbor_dec_int(&d, &ck));
        if (ck == -2) {
            const uint8_t *p = NULL; size_t n = 0;
            assert(fido_cbor_dec_bytes(&d, &p, &n) && n == 32);
            memcpy(auth_ecdh_x, p, 32); gx = true;
        } else if (ck == -3) {
            const uint8_t *p = NULL; size_t n = 0;
            assert(fido_cbor_dec_bytes(&d, &p, &n) && n == 32);
            memcpy(auth_ecdh_y, p, 32); gy = true;
        } else {
            assert(fido_cbor_dec_skip(&d));
        }
    }
    assert(gx && gy);

    /* Host generates ephemeral P-256 keypair and computes sharedSecret = SHA256(ECDH_X) */
    mbedtls_ecp_group grp;
    mbedtls_mpi host_d, host_z;
    mbedtls_ecp_point host_Q, auth_Q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&host_d);
    mbedtls_mpi_init(&host_z);
    mbedtls_ecp_point_init(&host_Q);
    mbedtls_ecp_point_init(&auth_Q);
    assert(mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0);
    assert(mbedtls_ecdh_gen_public(&grp, &host_d, &host_Q, test_rng_cb, NULL) == 0);
    assert(mbedtls_mpi_read_binary(&auth_Q.X, auth_ecdh_x, 32) == 0);
    assert(mbedtls_mpi_read_binary(&auth_Q.Y, auth_ecdh_y, 32) == 0);
    assert(mbedtls_mpi_lset(&auth_Q.Z, 1) == 0);
    assert(mbedtls_ecdh_compute_shared(&grp, &host_z, &auth_Q, &host_d, test_rng_cb, NULL) == 0);

    uint8_t host_x[32], host_y[32], z_raw[32], shared_secret[32];
    assert(mbedtls_mpi_write_binary(&host_Q.X, host_x, 32) == 0);
    assert(mbedtls_mpi_write_binary(&host_Q.Y, host_y, 32) == 0);
    assert(mbedtls_mpi_write_binary(&host_z, z_raw, 32) == 0);
    (void)mbedtls_sha256_ret(z_raw, 32, shared_secret, 0);
    mbedtls_ecp_point_free(&auth_Q);
    mbedtls_ecp_point_free(&host_Q);
    mbedtls_mpi_free(&host_z);
    mbedtls_mpi_free(&host_d);
    mbedtls_ecp_group_free(&grp);

    /* Encrypt SHA256("2580")[0..15] and request getPinToken (0x05) */
    uint8_t pin_sha[32], pin_hash_enc[16];
    (void)mbedtls_sha256_ret((const uint8_t *)"2580", 4, pin_sha, 0);
    host_aes256_cbc_zero(true, shared_secret, pin_sha, pin_hash_enc, 16);

    req_buf[0] = CTAP2_CMD_CLIENT_PIN;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 4));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_uint(&e, 5)); /* getPinToken */
    assert(fido_cbor_enc_uint(&e, 3));
    assert(fido_cbor_enc_map(&e, 5));
    assert(fido_cbor_enc_int(&e, 1) && fido_cbor_enc_int(&e, 2));
    assert(fido_cbor_enc_int(&e, 3) && fido_cbor_enc_int(&e, -25));
    assert(fido_cbor_enc_int(&e, -1) && fido_cbor_enc_int(&e, 1));
    assert(fido_cbor_enc_int(&e, -2) && fido_cbor_enc_bytes(&e, host_x, 32));
    assert(fido_cbor_enc_int(&e, -3) && fido_cbor_enc_bytes(&e, host_y, 32));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pin_hash_enc, 16));

    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    uint8_t pin_token[32];
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    size_t pt_cnt = 0; uint64_t pt_k = 0;
    const uint8_t *pt_enc = NULL; size_t pt_enc_len = 0;
    assert(fido_cbor_dec_map(&d, &pt_cnt) && pt_cnt == 1);
    assert(fido_cbor_dec_uint(&d, &pt_k) && pt_k == 2);
    assert(fido_cbor_dec_bytes(&d, &pt_enc, &pt_enc_len) && pt_enc_len == 32U);
    host_aes256_cbc_zero(false, shared_secret, pt_enc, pin_token, 32);

    /* 5. CTAP2 authenticatorMakeCredential (rk=true, with pinUvAuthParam, verify KEEPALIVE) */
    uint8_t cdh[32], pin_auth_full[32];
    (void)mbedtls_sha256_ret((const uint8_t *)"clientData-reg-1", 16, cdh, 0);
    const mbedtls_md_info_t *sha256_md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, cdh, 32, pin_auth_full) == 0);

    req_buf[0] = CTAP2_CMD_MAKE_CREDENTIAL;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 7));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_text(&e, "github.com"));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_map(&e, 3) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, (const uint8_t *)"u1", 2) &&
           fido_cbor_enc_text(&e, "name") && fido_cbor_enc_text(&e, "ikaros") &&
           fido_cbor_enc_text(&e, "displayName") && fido_cbor_enc_text(&e, "Ikaros"));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "alg") && fido_cbor_enc_int(&e, -7) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "rk") && fido_cbor_enc_bool(&e, true));
    assert(fido_cbor_enc_uint(&e, 8) && fido_cbor_enc_bytes(&e, pin_auth_full, 16));
    assert(fido_cbor_enc_uint(&e, 9) && fido_cbor_enc_uint(&e, 1));

    int ka_before = bus.keepalive_count;
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    assert(bus.keepalive_count >= ka_before + 2); /* auto UPNEEDED + UI callback keepalive */
    assert(bus.confirm_count == 1);

    /* Parse authData, extract credId & COSE pubkey, verify self-attestation sig */
    const uint8_t *ad_ptr = NULL; size_t ad_len = 0;
    const uint8_t *att_sig = NULL; size_t att_sig_len = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    size_t mc_cnt = 0;
    assert(fido_cbor_dec_map(&d, &mc_cnt) && mc_cnt == 3);
    for (size_t i = 0; i < mc_cnt; i++) {
        uint64_t mk = 0;
        assert(fido_cbor_dec_uint(&d, &mk));
        if (mk == 1) {
            char fmt[16];
            assert(fido_cbor_dec_text_copy(&d, fmt, sizeof(fmt)) && strcmp(fmt, "packed") == 0);
        } else if (mk == 2) {
            assert(fido_cbor_dec_bytes(&d, &ad_ptr, &ad_len) && ad_len > 37 + 16 + 2 + 64);
        } else if (mk == 3) {
            size_t scnt = 0;
            assert(fido_cbor_dec_map(&d, &scnt) && scnt == 2);
            for (size_t j = 0; j < scnt; j++) {
                char sk[16];
                assert(fido_cbor_dec_text_copy(&d, sk, sizeof(sk)));
                if (strcmp(sk, "sig") == 0) {
                    assert(fido_cbor_dec_bytes(&d, &att_sig, &att_sig_len));
                } else {
                    assert(fido_cbor_dec_skip(&d));
                }
            }
        }
    }
    assert(ad_ptr && att_sig);
    assert((ad_ptr[32] & 0x45U) == 0x45U); /* UP | UV | AT */
    uint8_t cred_id[FIDO_CRED_ID_LEN];
    memcpy(cred_id, ad_ptr + 37 + 16 + 2, FIDO_CRED_ID_LEN);

    /* Extract COSE P-256 public key from authData */
    uint8_t cred_pub_x[32], cred_pub_y[32];
    const uint8_t *cose_ptr = ad_ptr + 37 + 16 + 2 + FIDO_CRED_ID_LEN;
    size_t cose_len = ad_len - (37 + 16 + 2 + FIDO_CRED_ID_LEN);
    fido_cbor_dec_t cd;
    fido_cbor_dec_init(&cd, cose_ptr, cose_len);
    size_t cpk_cnt = 0;
    assert(fido_cbor_dec_map(&cd, &cpk_cnt) && cpk_cnt == 5);
    for (size_t i = 0; i < cpk_cnt; i++) {
        int64_t ck = 0;
        assert(fido_cbor_dec_int(&cd, &ck));
        if (ck == -2) {
            const uint8_t *p = NULL; size_t n = 0;
            assert(fido_cbor_dec_bytes(&cd, &p, &n) && n == 32);
            memcpy(cred_pub_x, p, 32);
        } else if (ck == -3) {
            const uint8_t *p = NULL; size_t n = 0;
            assert(fido_cbor_dec_bytes(&cd, &p, &n) && n == 32);
            memcpy(cred_pub_y, p, 32);
        } else {
            assert(fido_cbor_dec_skip(&cd));
        }
    }
    mbedtls_sha256_context sh;
    uint8_t att_dig[32];
    mbedtls_sha256_init(&sh);
    assert(mbedtls_sha256_starts_ret(&sh, 0) == 0);
    assert(mbedtls_sha256_update_ret(&sh, ad_ptr, ad_len) == 0);
    assert(mbedtls_sha256_update_ret(&sh, cdh, 32) == 0);
    assert(mbedtls_sha256_finish_ret(&sh, att_dig) == 0);
    mbedtls_sha256_free(&sh);
    assert(verify_p256_der(cred_pub_x, cred_pub_y, att_dig, att_sig, att_sig_len));

    /* 6a. GetAssertion with allowList */
    uint8_t cdh2[32], pin_auth2[32];
    (void)mbedtls_sha256_ret((const uint8_t *)"clientData-auth-1", 17, cdh2, 0);
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, cdh2, 32, pin_auth2) == 0);

    req_buf[0] = CTAP2_CMD_GET_ASSERTION;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 5));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_text(&e, "github.com"));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, cdh2, 32));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, cred_id, FIDO_CRED_ID_LEN) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pin_auth2, 16));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_uint(&e, 1));

    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    const uint8_t *ga_ad = NULL; size_t ga_ad_len = 0;
    const uint8_t *ga_sig = NULL; size_t ga_sig_len = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    size_t ga_cnt = 0;
    assert(fido_cbor_dec_map(&d, &ga_cnt) && ga_cnt == 3);
    for (size_t i = 0; i < ga_cnt; i++) {
        uint64_t gk = 0;
        assert(fido_cbor_dec_uint(&d, &gk));
        if (gk == 2) assert(fido_cbor_dec_bytes(&d, &ga_ad, &ga_ad_len) && ga_ad_len == 37U);
        else if (gk == 3) assert(fido_cbor_dec_bytes(&d, &ga_sig, &ga_sig_len));
        else assert(fido_cbor_dec_skip(&d));
    }
    uint8_t ga_dig[32];
    mbedtls_sha256_init(&sh);
    assert(mbedtls_sha256_starts_ret(&sh, 0) == 0);
    assert(mbedtls_sha256_update_ret(&sh, ga_ad, ga_ad_len) == 0);
    assert(mbedtls_sha256_update_ret(&sh, cdh2, 32) == 0);
    assert(mbedtls_sha256_finish_ret(&sh, ga_dig) == 0);
    mbedtls_sha256_free(&sh);
    assert(verify_p256_der(cred_pub_x, cred_pub_y, ga_dig, ga_sig, ga_sig_len));

    /* 6b. GetAssertion WITHOUT allowList (Discoverable Passkey lookup) */
    req_buf[0] = CTAP2_CMD_GET_ASSERTION;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 4));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_text(&e, "github.com"));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, cdh2, 32));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pin_auth2, 16));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_uint(&e, 1));

    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &ga_cnt) && ga_cnt == 4); /* includes key 4: user */
    bool got_user = false;
    ga_ad = NULL; ga_sig = NULL;
    for (size_t i = 0; i < ga_cnt; i++) {
        uint64_t gk = 0;
        assert(fido_cbor_dec_uint(&d, &gk));
        if (gk == 2) assert(fido_cbor_dec_bytes(&d, &ga_ad, &ga_ad_len) && ga_ad_len == 37U);
        else if (gk == 3) assert(fido_cbor_dec_bytes(&d, &ga_sig, &ga_sig_len));
        else if (gk == 4) { got_user = true; assert(fido_cbor_dec_skip(&d)); }
        else assert(fido_cbor_dec_skip(&d));
    }
    assert(got_user && ga_ad && ga_sig);
    mbedtls_sha256_init(&sh);
    assert(mbedtls_sha256_starts_ret(&sh, 0) == 0);
    assert(mbedtls_sha256_update_ret(&sh, ga_ad, ga_ad_len) == 0);
    assert(mbedtls_sha256_update_ret(&sh, cdh2, 32) == 0);
    assert(mbedtls_sha256_finish_ret(&sh, ga_dig) == 0);
    mbedtls_sha256_free(&sh);
    assert(verify_p256_der(cred_pub_x, cred_pub_y, ga_dig, ga_sig, ga_sig_len));

    /* 7. U2F / CTAP1 VERSION, REGISTER, AUTHENTICATE */
    const uint8_t u2f_ver_apdu[] = { 0x00, 0x03, 0x00, 0x00, 0x00 };
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_MSG, u2f_ver_apdu, sizeof(u2f_ver_apdu), &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_MSG && rlen == 8U);
    assert(memcmp(rbuf, "U2F_V2", 6) == 0 && rbuf[6] == 0x90 && rbuf[7] == 0x00);

    uint8_t u2f_reg_apdu[7 + 64];
    memset(u2f_reg_apdu, 0, sizeof(u2f_reg_apdu));
    u2f_reg_apdu[1] = 0x01; /* U2F_REGISTER */
    u2f_reg_apdu[6] = 64;
    memset(u2f_reg_apdu + 7, 0xAB, 32);      /* challenge */
    memset(u2f_reg_apdu + 7 + 32, 0xCD, 32); /* application */
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_MSG, u2f_reg_apdu, sizeof(u2f_reg_apdu), &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_MSG && rlen > 150U);
    assert(rbuf[0] == 0x05 && rbuf[1] == 0x04 && rbuf[66] == FIDO_CRED_ID_LEN);
    assert(rbuf[rlen - 2] == 0x90 && rbuf[rlen - 1] == 0x00);

    uint8_t u2f_pub_x[32], u2f_pub_y[32], u2f_kh[FIDO_CRED_ID_LEN];
    memcpy(u2f_pub_x, rbuf + 2, 32);
    memcpy(u2f_pub_y, rbuf + 34, 32);
    memcpy(u2f_kh, rbuf + 67, FIDO_CRED_ID_LEN);

    /* U2F_AUTHENTICATE check-only (P1=0x07) -> 6985 */
    uint8_t u2f_auth_apdu[7 + 65 + FIDO_CRED_ID_LEN];
    memset(u2f_auth_apdu, 0, sizeof(u2f_auth_apdu));
    u2f_auth_apdu[1] = 0x02;
    u2f_auth_apdu[2] = 0x07; /* check-only */
    u2f_auth_apdu[6] = 65 + FIDO_CRED_ID_LEN;
    memset(u2f_auth_apdu + 7, 0x22, 32);      /* challenge */
    memset(u2f_auth_apdu + 7 + 32, 0xCD, 32); /* application */
    u2f_auth_apdu[7 + 64] = FIDO_CRED_ID_LEN;
    memcpy(u2f_auth_apdu + 7 + 65, u2f_kh, FIDO_CRED_ID_LEN);
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_MSG, u2f_auth_apdu, sizeof(u2f_auth_apdu), &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_MSG && rlen == 2U && rbuf[0] == 0x69 && rbuf[1] == 0x85);

    /* U2F_AUTHENTICATE enforce-UP (P1=0x03) -> 01 | counter | sig | 9000 */
    u2f_auth_apdu[2] = 0x03;
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_MSG, u2f_auth_apdu, sizeof(u2f_auth_apdu), &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_MSG && rlen > 70U && rbuf[0] == 0x01);
    assert(rbuf[rlen - 2] == 0x90 && rbuf[rlen - 1] == 0x00);

    /* Verify U2F auth signature */
    uint8_t u2f_dig[32];
    mbedtls_sha256_init(&sh);
    assert(mbedtls_sha256_starts_ret(&sh, 0) == 0);
    assert(mbedtls_sha256_update_ret(&sh, u2f_auth_apdu + 7 + 32, 32) == 0); /* app */
    assert(mbedtls_sha256_update_ret(&sh, rbuf, 5) == 0);                    /* up + counter */
    assert(mbedtls_sha256_update_ret(&sh, u2f_auth_apdu + 7, 32) == 0);      /* challenge */
    assert(mbedtls_sha256_finish_ret(&sh, u2f_dig) == 0);
    mbedtls_sha256_free(&sh);
    assert(verify_p256_der(u2f_pub_x, u2f_pub_y, u2f_dig, rbuf + 5, rlen - 7U));

    fido_ctap_deinit(&ctap);
    (void)fido_vault_wipe(&vault, vpath);
    printf("[PASS] test_ctap_and_u2f_e2e\n");
}

/* ---- 6. RFC 6238 Standard TOTP Test Vectors ---- */
static void test_totp_rfc6238(void)
{
    const uint8_t key_sha1[20] = "12345678901234567890";
    uint32_t code = 0, rem = 0;

    assert(fido_totp_compute(key_sha1, 20, 59ULL, 30U, 8U, FIDO_TOTP_ALGO_SHA1, &code, &rem) == FIDO_OK);
    assert(code == 94287082U && rem == 1U);

    assert(fido_totp_compute(key_sha1, 20, 59ULL, 30U, 6U, FIDO_TOTP_ALGO_SHA1, &code, &rem) == FIDO_OK);
    assert(code == 287082U && rem == 1U);

    const uint8_t key_sha256[32] = "12345678901234567890123456789012";
    assert(fido_totp_compute(key_sha256, 32, 59ULL, 30U, 8U, FIDO_TOTP_ALGO_SHA256, &code, &rem) == FIDO_OK);
    assert(code == 46119246U && rem == 1U);

    printf("[PASS] test_totp_rfc6238\n");
}

int main(void)
{
    test_cbor();
    test_vault_and_crypto();
    test_ctap_and_u2f_e2e();
    test_totp_rfc6238();
    printf("ALL FIDO2/CTAP2/U2F/TOTP TESTS PASSED!\n");
    return 0;
}
