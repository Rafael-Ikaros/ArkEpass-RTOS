#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli_shell.h"
#include "fido_argon2.h"
#include "fido_cbor.h"
#include "fido_ctap.h"
#include "fido_passvault.h"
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
    assert(fido_cbor_dec_map(&d, &icnt) && icnt == 6);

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

/* ---- 7. RFC 4226 HOTP Standard Vectors & Counter Persistence ---- */
static void test_hotp_rfc4226(void)
{
    const uint8_t key_sha1[20] = "12345678901234567890";
    const uint32_t expected[4] = { 755224U, 287082U, 359152U, 969429U };
    for (uint64_t ctr = 0; ctr < 4; ctr++) {
        uint32_t code = 0;
        assert(fido_hotp_compute(key_sha1, 20, ctr, 6U, FIDO_TOTP_ALGO_SHA1, &code) == FIDO_OK);
        assert(code == expected[ctr]);
    }

    const char *vpath = "/tmp/test_arkepass_hotp_vault.bin";
    const uint8_t uid16[16] = { 0xA1,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,0xA8,0xB1,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8 };
    fido_vault_t v;
    memset(&v, 0, sizeof(v));
    (void)fido_vault_wipe(&v, vpath);
    assert(fido_vault_create(&v, vpath, uid16, "135790", 6, 1000, NULL) == FIDO_OK);

    fido_totp_entry_t he;
    memset(&he, 0, sizeof(he));
    snprintf(he.issuer, sizeof(he.issuer), "YubiTest");
    snprintf(he.account, sizeof(he.account), "hotp-user");
    memcpy(he.secret, key_sha1, 20);
    he.secret_len = 20;
    he.digits = 6;
    he.algo = FIDO_TOTP_ALGO_SHA1;
    he.is_hotp = 1;
    he.counter = 0;
    assert(fido_vault_add_totp(&v, &he) == FIDO_OK);

    uint32_t c0 = 0, c1 = 0, c2 = 0;
    assert(fido_vault_totp_next_hotp(&v, 0, &c0) == FIDO_OK && c0 == 755224U);
    assert(fido_vault_totp_next_hotp(&v, 0, &c1) == FIDO_OK && c1 == 287082U);
    assert(v.plain.totp[0].counter == 2ULL);

    /* Lock & reopen to verify incremented counter persisted encrypted */
    fido_vault_lock(&v);
    int retries = 0;
    assert(fido_vault_unlock(&v, vpath, uid16, "135790", 6, &retries) == FIDO_OK);
    assert(v.plain.totp_count == 1U && v.plain.totp[0].is_hotp == 1U && v.plain.totp[0].counter == 2ULL);
    assert(fido_vault_totp_next_hotp(&v, 0, &c2) == FIDO_OK && c2 == 359152U);
    assert(v.plain.totp[0].counter == 3ULL);

    (void)fido_vault_wipe(&v, vpath);
    printf("[PASS] test_hotp_rfc4226\n");
}

/* ---- 8. 8-Slot Static High-Entropy Password Manager ---- */
static void test_static_password_slots(void)
{
    const char *vpath = "/tmp/test_arkepass_static_vault.bin";
    const uint8_t uid16[16] = { 9,8,7,6,5,4,3,2,1,0,11,12,13,14,15,16 };
    const char *allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!@#$%^&*-_=+?";
    const size_t lens[FIDO_MAX_STATIC_SLOTS] = { 32, 36, 40, 48, 52, 56, 60, 64 };

    fido_vault_t v;
    memset(&v, 0, sizeof(v));
    (void)fido_vault_wipe(&v, vpath);
    assert(fido_vault_create(&v, vpath, uid16, "246813", 6, 1000, NULL) == FIDO_OK);

    /* Reject out-of-range lengths & slot index */
    assert(fido_vault_static_generate(&v, 0, "short", 16, true) == FIDO_ERR_INVALID);
    assert(fido_vault_static_generate(&v, 0, "long", 65, true) == FIDO_ERR_INVALID);
    assert(fido_vault_static_generate(&v, FIDO_MAX_STATIC_SLOTS, "oob", 32, true) == FIDO_ERR_INVALID);

    char saved_secrets[FIDO_MAX_STATIC_SLOTS][FIDO_STATIC_MAX_LEN + 1];
    for (size_t i = 0; i < FIDO_MAX_STATIC_SLOTS; i++) {
        char lbl[24];
        snprintf(lbl, sizeof(lbl), "KeySlot-%u", (unsigned)i);
        assert(fido_vault_static_generate(&v, i, lbl, lens[i], (i % 2U) == 0U) == FIDO_OK);
        const fido_static_slot_t *s = &v.plain.static_slots[i];
        assert(s->used == 1U && s->secret_len == lens[i] && strlen(s->secret) == lens[i]);
        assert(strcmp(s->label, lbl) == 0);
        assert(s->append_enter == ((i % 2U) == 0U ? 1U : 0U));
        for (size_t k = 0; k < lens[i]; k++) {
            assert(strchr(allowed, s->secret[k]) != NULL);
        }
        memcpy(saved_secrets[i], s->secret, lens[i] + 1U);
    }

    /* Lock must zeroize all static password slots in RAM */
    fido_vault_lock(&v);
    uint8_t zero_sec[FIDO_STATIC_MAX_LEN + 1];
    memset(zero_sec, 0, sizeof(zero_sec));
    for (size_t i = 0; i < FIDO_MAX_STATIC_SLOTS; i++) {
        assert(v.plain.static_slots[i].used == 0U);
        assert(memcmp(v.plain.static_slots[i].secret, zero_sec, sizeof(zero_sec)) == 0);
    }

    /* Reopen & verify all 8 slots match exactly */
    int retries = 0;
    assert(fido_vault_unlock(&v, vpath, uid16, "246813", 6, &retries) == FIDO_OK);
    for (size_t i = 0; i < FIDO_MAX_STATIC_SLOTS; i++) {
        assert(v.plain.static_slots[i].used == 1U);
        assert(v.plain.static_slots[i].secret_len == lens[i]);
        assert(strcmp(v.plain.static_slots[i].secret, saved_secrets[i]) == 0);
    }

    /* Delete slot 3 and confirm persistence */
    assert(fido_vault_static_delete(&v, 3) == FIDO_OK);
    assert(v.plain.static_slots[3].used == 0U);
    fido_vault_lock(&v);
    assert(fido_vault_unlock(&v, vpath, uid16, "246813", 6, &retries) == FIDO_OK);
    assert(v.plain.static_slots[3].used == 0U);
    assert(memcmp(v.plain.static_slots[3].secret, zero_sec, sizeof(zero_sec)) == 0);
    assert(v.plain.static_slots[4].used == 1U && strcmp(v.plain.static_slots[4].secret, saved_secrets[4]) == 0);

    (void)fido_vault_wipe(&v, vpath);
    printf("[PASS] test_static_password_slots\n");
}

/* ---- 9 & 10. CTAP2.1 hmac-secret, credProtect=3 & CredentialManagement (0x0A) ---- */
static void test_ctap21_extensions_and_cred_mgmt(void)
{
    const char *vpath = "/tmp/test_arkepass_ctap21_vault.bin";
    const uint8_t uid16[16] = { 0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48 };

    fido_vault_t vault;
    memset(&vault, 0, sizeof(vault));
    (void)fido_vault_wipe(&vault, vpath);
    assert(fido_vault_create(&vault, vpath, uid16, "987654", 6, 1000, NULL) == FIDO_OK);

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

    uint8_t rcmd = 0, rbuf[1536], req_buf[512];
    size_t rlen = sizeof(rbuf);
    fido_cbor_enc_t e;
    fido_cbor_dec_t d;

    /* CTAPHID_INIT */
    const uint8_t nonce8[8] = { 1,2,3,4,5,6,7,8 };
    send_hid_cmd(&ctap, &bus, FIDO_CTAPHID_BROADCAST_CID, FIDO_HID_CMD_INIT, nonce8, 8, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_INIT && rlen == 17U);
    uint32_t cid = ((uint32_t)rbuf[8] << 24) | ((uint32_t)rbuf[9] << 16) |
                   ((uint32_t)rbuf[10] << 8) | rbuf[11];

    /* ClientPIN getKeyAgreement */
    req_buf[0] = CTAP2_CMD_CLIENT_PIN;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 2));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_uint(&e, 2));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    uint8_t auth_x[32], auth_y[32];
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    size_t mcnt = 0; uint64_t mk = 0;
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 1);
    assert(fido_cbor_dec_uint(&d, &mk) && mk == 1);
    size_t ccnt = 0;
    assert(fido_cbor_dec_map(&d, &ccnt) && ccnt == 5);
    for (size_t i = 0; i < ccnt; i++) {
        int64_t ck = 0;
        assert(fido_cbor_dec_int(&d, &ck));
        if (ck == -2) {
            const uint8_t *p = NULL; size_t n = 0;
            assert(fido_cbor_dec_bytes(&d, &p, &n) && n == 32);
            memcpy(auth_x, p, 32);
        } else if (ck == -3) {
            const uint8_t *p = NULL; size_t n = 0;
            assert(fido_cbor_dec_bytes(&d, &p, &n) && n == 32);
            memcpy(auth_y, p, 32);
        } else {
            assert(fido_cbor_dec_skip(&d));
        }
    }

    /* Compute host ephemeral ECDH key & shared_secret */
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
    assert(mbedtls_mpi_read_binary(&auth_Q.X, auth_x, 32) == 0);
    assert(mbedtls_mpi_read_binary(&auth_Q.Y, auth_y, 32) == 0);
    assert(mbedtls_mpi_lset(&auth_Q.Z, 1) == 0);
    assert(mbedtls_ecdh_compute_shared(&grp, &host_z, &auth_Q, &host_d, test_rng_cb, NULL) == 0);
    uint8_t host_x[32], host_y[32], z_raw[32], shared[32];
    assert(mbedtls_mpi_write_binary(&host_Q.X, host_x, 32) == 0);
    assert(mbedtls_mpi_write_binary(&host_Q.Y, host_y, 32) == 0);
    assert(mbedtls_mpi_write_binary(&host_z, z_raw, 32) == 0);
    (void)mbedtls_sha256_ret(z_raw, 32, shared, 0);
    mbedtls_ecp_point_free(&auth_Q);
    mbedtls_ecp_point_free(&host_Q);
    mbedtls_mpi_free(&host_z);
    mbedtls_mpi_free(&host_d);
    mbedtls_ecp_group_free(&grp);

    /* getPinToken */
    uint8_t pin_sha[32], pin_hash_enc[16], pin_token[32];
    (void)mbedtls_sha256_ret((const uint8_t *)"987654", 6, pin_sha, 0);
    host_aes256_cbc_zero(true, shared, pin_sha, pin_hash_enc, 16);

    req_buf[0] = CTAP2_CMD_CLIENT_PIN;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 4));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_uint(&e, 5));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_map(&e, 5) &&
           fido_cbor_enc_int(&e, 1) && fido_cbor_enc_int(&e, 2) &&
           fido_cbor_enc_int(&e, 3) && fido_cbor_enc_int(&e, -25) &&
           fido_cbor_enc_int(&e, -1) && fido_cbor_enc_int(&e, 1) &&
           fido_cbor_enc_int(&e, -2) && fido_cbor_enc_bytes(&e, host_x, 32) &&
           fido_cbor_enc_int(&e, -3) && fido_cbor_enc_bytes(&e, host_y, 32));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pin_hash_enc, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    const uint8_t *pt_enc = NULL; size_t pt_len = 0;
    assert(fido_cbor_dec_map(&d, &mcnt) && fido_cbor_dec_uint(&d, &mk) && mk == 2);
    assert(fido_cbor_dec_bytes(&d, &pt_enc, &pt_len) && pt_len == 32);
    host_aes256_cbc_zero(false, shared, pt_enc, pin_token, 32);

    const mbedtls_md_info_t *sha256_md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);

    /* 1. MakeCredential with hmac-secret=true & credProtect=3 on vault.example */
    uint8_t cdh[32], pauth[32];
    (void)mbedtls_sha256_ret((const uint8_t *)"cdh-ctap21-1", 12, cdh, 0);
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, cdh, 32, pauth) == 0);

    req_buf[0] = CTAP2_CMD_MAKE_CREDENTIAL;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 8));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_text(&e, "vault.example"));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_map(&e, 3) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, (const uint8_t *)"uid-a", 5) &&
           fido_cbor_enc_text(&e, "name") && fido_cbor_enc_text(&e, "alice") &&
           fido_cbor_enc_text(&e, "displayName") && fido_cbor_enc_text(&e, "Alice"));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "alg") && fido_cbor_enc_int(&e, -7) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "credProtect") && fido_cbor_enc_uint(&e, 3) &&
           fido_cbor_enc_text(&e, "hmac-secret") && fido_cbor_enc_bool(&e, true));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "rk") && fido_cbor_enc_bool(&e, true));
    assert(fido_cbor_enc_uint(&e, 8) && fido_cbor_enc_bytes(&e, pauth, 16));
    assert(fido_cbor_enc_uint(&e, 9) && fido_cbor_enc_uint(&e, 1));

    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    const uint8_t *ad_ptr = NULL; size_t ad_len = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 3);
    for (size_t i = 0; i < mcnt; i++) {
        assert(fido_cbor_dec_uint(&d, &mk));
        if (mk == 2) assert(fido_cbor_dec_bytes(&d, &ad_ptr, &ad_len));
        else assert(fido_cbor_dec_skip(&d));
    }
    assert(ad_ptr && (ad_ptr[32] & 0xC5U) == 0xC5U); /* UP | UV | AT | ED */
    uint8_t cid1[FIDO_CRED_ID_LEN];
    memcpy(cid1, ad_ptr + 37 + 16 + 2, FIDO_CRED_ID_LEN);

    /* Verify authData trailing CBOR extensions map contains credProtect=3 & hmac-secret=true */
    const uint8_t *tail = ad_ptr + 37 + 16 + 2 + FIDO_CRED_ID_LEN;
    size_t tail_len = ad_len - (37 + 16 + 2 + FIDO_CRED_ID_LEN);
    fido_cbor_dec_t td;
    fido_cbor_dec_init(&td, tail, tail_len);
    assert(fido_cbor_dec_skip(&td)); /* skip COSE pubkey */
    size_t xcnt = 0;
    assert(fido_cbor_dec_map(&td, &xcnt) && xcnt == 2);
    bool seen_cp = false, seen_hs = false;
    for (size_t i = 0; i < xcnt; i++) {
        char xk[24];
        assert(fido_cbor_dec_text_copy(&td, xk, sizeof(xk)));
        if (strcmp(xk, "credProtect") == 0) {
            uint64_t cpv = 0;
            assert(fido_cbor_dec_uint(&td, &cpv) && cpv == 3ULL);
            seen_cp = true;
        } else if (strcmp(xk, "hmac-secret") == 0) {
            bool hsv = false;
            assert(fido_cbor_dec_bool(&td, &hsv) && hsv);
            seen_hs = true;
        }
    }
    assert(seen_cp && seen_hs);

    /* Unwrap cred_nonce to independently compute expected hmac-secret values */
    uint8_t rp1_hash[32], cred1_nonce[32];
    (void)mbedtls_sha256_ret((const uint8_t *)"vault.example", 13, rp1_hash, 0);
    assert(fido_vault_unwrap_cred_id(&vault, rp1_hash, cid1, FIDO_CRED_ID_LEN, cred1_nonce) == FIDO_OK);

    /* 2. credProtect=3 enforcement: GetAssertion WITHOUT pinUvAuthParam must return CTAP2_ERR_PIN_REQUIRED */
    req_buf[0] = CTAP2_CMD_GET_ASSERTION;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 3));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_text(&e, "vault.example"));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, cid1, FIDO_CRED_ID_LEN) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_ERR_PIN_REQUIRED);

    /* 3a. hmac-secret with BAD saltAuth must return CTAP2_ERR_PIN_AUTH_INVALID */
    uint8_t salt1[32], salt2[32], salts64[64], salt_enc32[32], salt_enc64[64], salt_auth[32];
    memset(salt1, 0x11, 32);
    memset(salt2, 0x22, 32);
    memcpy(salts64, salt1, 32);
    memcpy(salts64 + 32, salt2, 32);
    host_aes256_cbc_zero(true, shared, salt1, salt_enc32, 32);
    host_aes256_cbc_zero(true, shared, salts64, salt_enc64, 64);
    assert(mbedtls_md_hmac(sha256_md, shared, 32, salt_enc32, 32, salt_auth) == 0);

    uint8_t bad_salt_auth[16];
    memcpy(bad_salt_auth, salt_auth, 16);
    bad_salt_auth[0] ^= 0xFFU;

    req_buf[0] = CTAP2_CMD_GET_ASSERTION;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 6));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_text(&e, "vault.example"));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, cid1, FIDO_CRED_ID_LEN) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "hmac-secret") && fido_cbor_enc_map(&e, 3) &&
           fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_map(&e, 5) &&
           fido_cbor_enc_int(&e, 1) && fido_cbor_enc_int(&e, 2) &&
           fido_cbor_enc_int(&e, 3) && fido_cbor_enc_int(&e, -25) &&
           fido_cbor_enc_int(&e, -1) && fido_cbor_enc_int(&e, 1) &&
           fido_cbor_enc_int(&e, -2) && fido_cbor_enc_bytes(&e, host_x, 32) &&
           fido_cbor_enc_int(&e, -3) && fido_cbor_enc_bytes(&e, host_y, 32) &&
           fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, salt_enc32, 32) &&
           fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_bytes(&e, bad_salt_auth, 16));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pauth, 16));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_uint(&e, 1));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_ERR_PIN_AUTH_INVALID);

    /* 3b. hmac-secret SINGLE salt (32B) E2E */
    req_buf[0] = CTAP2_CMD_GET_ASSERTION;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 6));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_text(&e, "vault.example"));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, cid1, FIDO_CRED_ID_LEN) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "hmac-secret") && fido_cbor_enc_map(&e, 3) &&
           fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_map(&e, 5) &&
           fido_cbor_enc_int(&e, 1) && fido_cbor_enc_int(&e, 2) &&
           fido_cbor_enc_int(&e, 3) && fido_cbor_enc_int(&e, -25) &&
           fido_cbor_enc_int(&e, -1) && fido_cbor_enc_int(&e, 1) &&
           fido_cbor_enc_int(&e, -2) && fido_cbor_enc_bytes(&e, host_x, 32) &&
           fido_cbor_enc_int(&e, -3) && fido_cbor_enc_bytes(&e, host_y, 32) &&
           fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, salt_enc32, 32) &&
           fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_bytes(&e, salt_auth, 16));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pauth, 16));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_uint(&e, 1));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    const uint8_t *ga_ad = NULL; size_t ga_ad_len = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt));
    for (size_t i = 0; i < mcnt; i++) {
        assert(fido_cbor_dec_uint(&d, &mk));
        if (mk == 2) assert(fido_cbor_dec_bytes(&d, &ga_ad, &ga_ad_len));
        else assert(fido_cbor_dec_skip(&d));
    }
    assert(ga_ad && ga_ad_len > 37U && (ga_ad[32] & 0x80U) != 0U);
    fido_cbor_dec_init(&td, ga_ad + 37, ga_ad_len - 37U);
    assert(fido_cbor_dec_map(&td, &xcnt) && xcnt == 1);
    char hk[24];
    const uint8_t *hs_out_enc = NULL; size_t hs_out_len = 0;
    assert(fido_cbor_dec_text_copy(&td, hk, sizeof(hk)) && strcmp(hk, "hmac-secret") == 0);
    assert(fido_cbor_dec_bytes(&td, &hs_out_enc, &hs_out_len) && hs_out_len == 32U);
    uint8_t got_h1[32], exp_h1[32], exp_h2[32];
    host_aes256_cbc_zero(false, shared, hs_out_enc, got_h1, 32);
    assert(fido_vault_derive_hmac_secret(&vault, rp1_hash, cred1_nonce, salt1, exp_h1) == FIDO_OK);
    assert(fido_vault_derive_hmac_secret(&vault, rp1_hash, cred1_nonce, salt2, exp_h2) == FIDO_OK);
    assert(memcmp(got_h1, exp_h1, 32) == 0);

    /* 3c. hmac-secret DUAL salt (64B) E2E */
    assert(mbedtls_md_hmac(sha256_md, shared, 32, salt_enc64, 64, salt_auth) == 0);
    req_buf[0] = CTAP2_CMD_GET_ASSERTION;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 6));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_text(&e, "vault.example"));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, cid1, FIDO_CRED_ID_LEN) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "hmac-secret") && fido_cbor_enc_map(&e, 3) &&
           fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_map(&e, 5) &&
           fido_cbor_enc_int(&e, 1) && fido_cbor_enc_int(&e, 2) &&
           fido_cbor_enc_int(&e, 3) && fido_cbor_enc_int(&e, -25) &&
           fido_cbor_enc_int(&e, -1) && fido_cbor_enc_int(&e, 1) &&
           fido_cbor_enc_int(&e, -2) && fido_cbor_enc_bytes(&e, host_x, 32) &&
           fido_cbor_enc_int(&e, -3) && fido_cbor_enc_bytes(&e, host_y, 32) &&
           fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_bytes(&e, salt_enc64, 64) &&
           fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_bytes(&e, salt_auth, 16));
    assert(fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, pauth, 16));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_uint(&e, 1));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    ga_ad = NULL; ga_ad_len = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt));
    for (size_t i = 0; i < mcnt; i++) {
        assert(fido_cbor_dec_uint(&d, &mk));
        if (mk == 2) assert(fido_cbor_dec_bytes(&d, &ga_ad, &ga_ad_len));
        else assert(fido_cbor_dec_skip(&d));
    }
    assert(ga_ad && ga_ad_len > 37U);
    fido_cbor_dec_init(&td, ga_ad + 37, ga_ad_len - 37U);
    assert(fido_cbor_dec_map(&td, &xcnt) && xcnt == 1);
    assert(fido_cbor_dec_text_copy(&td, hk, sizeof(hk)) && strcmp(hk, "hmac-secret") == 0);
    assert(fido_cbor_dec_bytes(&td, &hs_out_enc, &hs_out_len) && hs_out_len == 64U);
    uint8_t got_h64[64];
    host_aes256_cbc_zero(false, shared, hs_out_enc, got_h64, 64);
    assert(memcmp(got_h64, exp_h1, 32) == 0 && memcmp(got_h64 + 32, exp_h2, 32) == 0);

    /* Register a second discoverable passkey on second.example */
    req_buf[0] = CTAP2_CMD_MAKE_CREDENTIAL;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 7));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_bytes(&e, cdh, 32));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_text(&e, "second.example"));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "id") && fido_cbor_enc_bytes(&e, (const uint8_t *)"uid-b", 5) &&
           fido_cbor_enc_text(&e, "name") && fido_cbor_enc_text(&e, "bob"));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_array(&e, 1) &&
           fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_text(&e, "alg") && fido_cbor_enc_int(&e, -7) &&
           fido_cbor_enc_text(&e, "type") && fido_cbor_enc_text(&e, "public-key"));
    assert(fido_cbor_enc_uint(&e, 7) && fido_cbor_enc_map(&e, 1) &&
           fido_cbor_enc_text(&e, "rk") && fido_cbor_enc_bool(&e, true));
    assert(fido_cbor_enc_uint(&e, 8) && fido_cbor_enc_bytes(&e, pauth, 16));
    assert(fido_cbor_enc_uint(&e, 9) && fido_cbor_enc_uint(&e, 1));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    /* 4. CTAP2.1 CredentialManagement (0x0A): getCredsMetadata -> enumerateRPs -> enumerateCredentials -> deleteCredential */
    uint8_t sub_b = 0x01;
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, &sub_b, 1, pauth) == 0);
    req_buf[0] = CTAP2_CMD_CRED_MGMT;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 3));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_bytes(&e, pauth, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    uint64_t cur_rks = 0, rem_rks = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 2);
    assert(fido_cbor_dec_uint(&d, &mk) && mk == 1 && fido_cbor_dec_uint(&d, &cur_rks) && cur_rks == 2ULL);
    assert(fido_cbor_dec_uint(&d, &mk) && mk == 2 && fido_cbor_dec_uint(&d, &rem_rks) && rem_rks == FIDO_VAULT_MAX_RK - 2ULL);

    /* enumerateRPsBegin (0x02) + enumerateRPsGetNextRP (0x03) */
    sub_b = 0x02;
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, &sub_b, 1, pauth) == 0);
    req_buf[0] = CTAP2_CMD_CRED_MGMT;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 3));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 2));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_bytes(&e, pauth, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    uint64_t total_rps = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 3);
    for (size_t i = 0; i < mcnt; i++) {
        assert(fido_cbor_dec_uint(&d, &mk));
        if (mk == 5) assert(fido_cbor_dec_uint(&d, &total_rps));
        else assert(fido_cbor_dec_skip(&d));
    }
    assert(total_rps == 2ULL);

    req_buf[0] = CTAP2_CMD_CRED_MGMT;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 1) && fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 3));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    /* enumerateCredentialsBegin (0x04) for vault.example */
    uint8_t params_buf[128], hmac_in[140];
    fido_cbor_enc_t pe;
    fido_cbor_enc_init(&pe, params_buf, sizeof(params_buf));
    assert(fido_cbor_enc_map(&pe, 1) && fido_cbor_enc_uint(&pe, 1) && fido_cbor_enc_bytes(&pe, rp1_hash, 32));
    hmac_in[0] = 0x04;
    memcpy(hmac_in + 1, params_buf, pe.len);
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, hmac_in, 1 + pe.len, pauth) == 0);

    req_buf[0] = CTAP2_CMD_CRED_MGMT;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 4));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 4));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_raw(&e, params_buf, pe.len));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_bytes(&e, pauth, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    uint64_t cm_total_creds = 0, cm_cp = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 5);
    for (size_t i = 0; i < mcnt; i++) {
        assert(fido_cbor_dec_uint(&d, &mk));
        if (mk == 9) assert(fido_cbor_dec_uint(&d, &cm_total_creds));
        else if (mk == 10) assert(fido_cbor_dec_uint(&d, &cm_cp));
        else assert(fido_cbor_dec_skip(&d));
    }
    assert(cm_total_creds == 1ULL && cm_cp == 3ULL);

    /* deleteCredential (0x06) for cid1 */
    fido_cbor_enc_init(&pe, params_buf, sizeof(params_buf));
    assert(fido_cbor_enc_map(&pe, 1) && fido_cbor_enc_uint(&pe, 2) &&
           fido_cbor_enc_map(&pe, 2) &&
           fido_cbor_enc_text(&pe, "id") && fido_cbor_enc_bytes(&pe, cid1, FIDO_CRED_ID_LEN) &&
           fido_cbor_enc_text(&pe, "type") && fido_cbor_enc_text(&pe, "public-key"));
    hmac_in[0] = 0x06;
    memcpy(hmac_in + 1, params_buf, pe.len);
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, hmac_in, 1 + pe.len, pauth) == 0);

    req_buf[0] = CTAP2_CMD_CRED_MGMT;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 4));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 6));
    assert(fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_raw(&e, params_buf, pe.len));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_bytes(&e, pauth, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    /* Confirm metadata count decremented to 1 (also verify preview alias 0x41) */
    sub_b = 0x01;
    assert(mbedtls_md_hmac(sha256_md, pin_token, 32, &sub_b, 1, pauth) == 0);
    req_buf[0] = CTAP2_CMD_CRED_MGMT_PREVIEW;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 3));
    assert(fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_uint(&e, 1));
    assert(fido_cbor_enc_uint(&e, 4) && fido_cbor_enc_bytes(&e, pauth, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt) && mcnt == 2);
    assert(fido_cbor_dec_uint(&d, &mk) && mk == 1 && fido_cbor_dec_uint(&d, &cur_rks) && cur_rks == 1ULL);

    fido_ctap_deinit(&ctap);
    (void)fido_vault_wipe(&vault, vpath);
    printf("[PASS] test_ctap21_extensions_and_cred_mgmt\n");
}

/* ---- 11. UART / CLI Hardware Security Lock Interception ---- */
static void cli_capture_cb(const char *s, void *ctx)
{
    char *dst = (char *)ctx;
    if (!s || !dst) return;
    size_t cur = strlen(dst);
    size_t n = strlen(s);
    if (cur + n >= 4095U) n = 4095U - cur;
    if (n > 0U) {
        memcpy(dst + cur, s, n);
        dst[cur + n] = '\0';
    }
}

static void test_cli_hardware_security_lock(void)
{
    char out[4096];

    fido_security_lock_set(false);
    out[0] = '\0';
    cli_shell_process_line("help", cli_capture_cb, out);
    assert(strstr(out, "ArkEPass FreeRTOS CLI") != NULL);

    fido_security_lock_set(true);
    const char *cmds[] = { "help", "ls 1:/fido", "mpy demo", "usb status", "screenshot" };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        out[0] = '\0';
        cli_shell_process_line(cmds[i], cli_capture_cb, out);
        assert(strstr(out, "[fido] CLI locked") != NULL);
    }

    fido_security_lock_set(false);
    out[0] = '\0';
    cli_shell_process_line("ls", cli_capture_cb, out);
    assert(strcmp(out, "OK:ls:1\n") == 0);

    printf("[PASS] test_cli_hardware_security_lock\n");
}

/* ---- 12. Hardware Account Password Vault: Crypto, Bulk Import & Portable Backup ---- */
static void test_passvault_crypto_import_and_backup(void)
{
    const char *vpath_a  = "/tmp/test_arkepass_pv_vault_a.bin";
    const char *vpath_b  = "/tmp/test_arkepass_pv_vault_b.bin";
    const char *pvpath_a = "/tmp/test_arkepass_passvault_a.bin";
    const char *pvpath_b = "/tmp/test_arkepass_passvault_b.bin";
    const char *enc_path = "/tmp/test_arkepass_passvault_backup.enc";

    const uint8_t uid_a[16] = { 0x01,0x11,0x21,0x31,0x41,0x51,0x61,0x71,0x81,0x91,0xA1,0xB1,0xC1,0xD1,0xE1,0xF1 };
    const uint8_t uid_b[16] = { 0xFE,0xEE,0xDE,0xCE,0xBE,0xAE,0x9E,0x8E,0x7E,0x6E,0x5E,0x4E,0x3E,0x2E,0x1E,0x0E };

    fido_vault_t va, vb;
    memset(&va, 0, sizeof(va));
    memset(&vb, 0, sizeof(vb));
    (void)fido_vault_wipe(&va, vpath_a);
    (void)fido_vault_wipe(&vb, vpath_b);
    (void)fido_passvault_wipe(NULL, pvpath_a);
    (void)fido_passvault_wipe(NULL, pvpath_b);
    (void)fido_passvault_wipe(NULL, enc_path);

    /* Device A: create master vault & open/init passvault */
    assert(fido_vault_create(&va, vpath_a, uid_a, "884422", 6, 1000, NULL) == FIDO_OK);

    fido_passvault_t *pva = (fido_passvault_t *)calloc(1, sizeof(fido_passvault_t));
    fido_passvault_t *pvb = (fido_passvault_t *)calloc(1, sizeof(fido_passvault_t));
    assert(pva && pvb);

    assert(fido_passvault_open_or_init(pva, &va, pvpath_a) == FIDO_OK);
    assert(pva->loaded && pva->count == 0U);

    /* Generate 20-char strong password & CRUD */
    char gen_pw[32];
    assert(fido_passvault_gen_password(gen_pw, 20) == FIDO_OK);
    assert(strlen(gen_pw) == 20U);

    assert(fido_passvault_add_or_update(pva, "NAS", "admin", gen_pw, "HomeLab", true) == FIDO_OK);
    assert(pva->count == 1U && pva->entries[0].append_enter == 1U);
    assert(fido_passvault_toggle_enter(pva, 0) == FIDO_OK);
    assert(pva->entries[0].append_enter == 0U);

    /* Bulk import: Pipe TXT + Chrome/Edge CSV + Bitwarden quoted CSV with dedup */
    const char *pipe_txt =
        "# comment line\n"
        "\n"
        "GitHub|ikaros@example.com|Gh!Pass#2026|Dev\n"
        "NAS|admin|UpdatedNasPw99|HomeLab\n";
    int added = 0;
    assert(fido_passvault_import_text(pva, pipe_txt, &added) == FIDO_OK);
    assert(added == 2 && pva->count == 2U); /* NAS updated in-place, GitHub added */
    assert(strcmp(pva->entries[0].site, "NAS") == 0 && strcmp(pva->entries[0].password, "UpdatedNasPw99") == 0);
    assert(strcmp(pva->entries[1].site, "GitHub") == 0 && strcmp(pva->entries[1].note, "Dev") == 0);

    const char *chrome_csv =
        "\xEF\xBB\xBF"
        "name,url,username,password,note\r\n"
        "Google,https://accounts.google.com,user@gmail.com,\"P@ss,with\"\"quote\",Main\r\n"
        ",https://www.cloudflare.com/login,ops@cf.io,CfSecret!42,DNS\r\n";
    added = 0;
    assert(fido_passvault_import_text(pva, chrome_csv, &added) == FIDO_OK);
    assert(added == 2 && pva->count == 4U);
    assert(strcmp(pva->entries[2].site, "Google") == 0 && strcmp(pva->entries[2].password, "P@ss,with\"quote") == 0);
    assert(strcmp(pva->entries[3].site, "cloudflare.com") == 0 && strcmp(pva->entries[3].username, "ops@cf.io") == 0);

    /* Lock must zeroize key & entries in RAM */
    fido_passvault_lock(pva);
    uint8_t z32[32];
    memset(z32, 0, sizeof(z32));
    assert(!pva->loaded && pva->count == 0U);
    assert(memcmp(pva->key, z32, 32) == 0);
    assert(pva->entries[0].used == 0U && pva->entries[0].password[0] == '\0');

    /* Reopen with same vault A -> restores all 4 entries */
    assert(fido_passvault_open_or_init(pva, &va, pvpath_a) == FIDO_OK);
    assert(pva->count == 4U && strcmp(pva->entries[2].password, "P@ss,with\"quote") == 0);

    /* Device B (different UID & seed) MUST fail to open Device A's local passvault.bin */
    assert(fido_vault_create(&vb, vpath_b, uid_b, "884422", 6, 1000, NULL) == FIDO_OK);
    assert(fido_passvault_open_or_init(pvb, &vb, pvpath_a) == FIDO_ERR_CRYPTO);
    assert(!pvb->loaded);

    /* Tamper 1 bit in local passvault.bin -> GCM auth must reject */
    FILE *fp = fopen(pvpath_a, "r+b");
    assert(fp != NULL);
    assert(fseek(fp, 64, SEEK_SET) == 0);
    int ch = fgetc(fp);
    assert(ch != EOF);
    assert(fseek(fp, 64, SEEK_SET) == 0);
    assert(fputc(ch ^ 0x01, fp) != EOF);
    fclose(fp);
    assert(fido_passvault_open_or_init(pvb, &va, pvpath_a) == FIDO_ERR_CRYPTO);

    /* Re-save valid Device A passvault & export portable cross-device backup passvault.enc */
    assert(fido_passvault_save(pva) == FIDO_OK);
    assert(fido_passvault_export_backup(pva, enc_path, "884422", 6, 1000) == FIDO_OK);

    /* Device B initializes its own local passvault, rejects wrong backup PIN, then restores with right PIN */
    assert(fido_passvault_open_or_init(pvb, &vb, pvpath_b) == FIDO_OK);
    assert(pvb->count == 0U);

    assert(fido_passvault_import_backup(pvb, enc_path, "000000", 6, &added) == FIDO_ERR_BAD_PIN);
    assert(pvb->count == 0U);

    added = 0;
    assert(fido_passvault_import_backup(pvb, enc_path, "884422", 6, &added) == FIDO_OK);
    assert(added == 4 && pvb->count == 4U);
    assert(strcmp(pvb->entries[1].site, "GitHub") == 0 && strcmp(pvb->entries[1].password, "Gh!Pass#2026") == 0);
    assert(strcmp(pvb->entries[2].password, "P@ss,with\"quote") == 0);

    /* Delete entry on Device B & verify persistence */
    assert(fido_passvault_delete(pvb, 0) == FIDO_OK);
    assert(pvb->count == 3U && strcmp(pvb->entries[0].site, "GitHub") == 0);
    fido_passvault_lock(pvb);
    assert(fido_passvault_open_or_init(pvb, &vb, pvpath_b) == FIDO_OK);
    assert(pvb->count == 3U && strcmp(pvb->entries[0].site, "GitHub") == 0);

    /* Cleanup */
    (void)fido_passvault_wipe(pva, pvpath_a);
    (void)fido_passvault_wipe(pvb, pvpath_b);
    (void)fido_passvault_wipe(NULL, enc_path);
    (void)fido_vault_wipe(&va, vpath_a);
    (void)fido_vault_wipe(&vb, vpath_b);
    free(pva);
    free(pvb);
    printf("[PASS] test_passvault_crypto_import_and_backup\n");
}

/* ---- 13. RFC 9106 §5.3 Argon2id v1.3 Vector, Passphrase Mode & v2->v3 Migration ---- */
static void test_argon2id_rfc9106_and_passphrase_migration(void)
{
    /* 1. RFC 9106 Section 5.3 Official Argon2id v1.3 Test Vector:
     *    p=4, T=32, m=32, t=3, v=0x13, P=0x01*32, S=0x02*16, K=0x03*8, X=0x04*12
     */
    uint8_t pwd[32], salt[16], secret[8], ad[12], tag[32];
    memset(pwd,    0x01, sizeof(pwd));
    memset(salt,   0x02, sizeof(salt));
    memset(secret, 0x03, sizeof(secret));
    memset(ad,     0x04, sizeof(ad));

    const uint8_t expected_rfc9106[32] = {
        0x0d, 0x64, 0x0d, 0xf5, 0x8d, 0x78, 0x76, 0x6c,
        0x08, 0xc0, 0x37, 0xa3, 0x4a, 0x8b, 0x53, 0xc9,
        0xd0, 0x1e, 0xf0, 0x45, 0x2d, 0x75, 0xb6, 0x5e,
        0xb5, 0x25, 0x20, 0xe9, 0x6b, 0x01, 0xe6, 0x59
    };

    assert(fido_argon2id_raw_ext(pwd, sizeof(pwd), salt, sizeof(salt),
                                 secret, sizeof(secret), ad, sizeof(ad),
                                 3U, 32U, 4U, tag, sizeof(tag)) == FIDO_ARGON2_OK);
    assert(memcmp(tag, expected_rfc9106, sizeof(expected_rfc9106)) == 0);

    /* 2. Argon2id vault with alphanumeric + symbol passphrase ("Ark@2026#Fido!") + CTAP2 ClientPIN */
    const char *vpath_pp = "/tmp/test_arkepass_argon2_pp.bin";
    const char *vpath_pb = "/tmp/test_arkepass_pbkdf2_mig.bin";
    const char *vpath_b  = "/tmp/test_arkepass_argon2_devb.bin";
    const char *pvp_a    = "/tmp/test_arkepass_argon2_pva.bin";
    const char *pvp_b    = "/tmp/test_arkepass_argon2_pvb.bin";
    const char *enc_a2   = "/tmp/test_arkepass_argon2_bak.enc";
    const uint8_t uid_a[16] = { 0x10,0x20,0x30,0x40,0x50,0x60,0x70,0x80,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88 };
    const uint8_t uid_b[16] = { 0xAA,0xBB,0xCC,0xDD,0xEE,0xFF,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A };
    const char *passphrase = "Ark@2026#Fido!";
    const size_t pp_len = strlen(passphrase);

    fido_vault_t v, vb;
    memset(&v, 0, sizeof(v));
    memset(&vb, 0, sizeof(vb));
    (void)fido_vault_wipe(&v, vpath_pp);
    (void)fido_vault_wipe(&v, vpath_pb);
    (void)fido_vault_wipe(&vb, vpath_b);
    (void)fido_passvault_wipe(NULL, pvp_a);
    (void)fido_passvault_wipe(NULL, pvp_b);
    (void)fido_passvault_wipe(NULL, enc_a2);

    assert(fido_vault_create_argon2(&v, vpath_pp, uid_a, passphrase, pp_len,
                                    FIDO_VAULT_ARGON2_TEST_KIB, 2U, true, NULL) == FIDO_OK);
    assert(v.hdr.version == FIDO_VAULT_VERSION);
    assert((v.hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) != 0U);
    assert((v.hdr.flags & FIDO_VAULT_FLAG_PASSPHRASE) != 0U);
    assert(fido_vault_peek_is_passphrase(vpath_pp, uid_a) == true);

    fido_vault_lock(&v);
    int retries = 0;
    assert(fido_vault_unlock(&v, vpath_pp, uid_a, "wrong-pass!", 11, &retries) == FIDO_ERR_BAD_PIN);
    assert(retries == 7);
    assert(fido_vault_unlock(&v, vpath_pp, uid_a, passphrase, pp_len, &retries) == FIDO_OK);
    assert(retries == 8);

    /* Verify CTAP2 ClientPIN getPinToken works with alphanumeric+symbol passphrase */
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
    fido_ctap_init(&ctap, &v, vpath_pp, uid_a, 1000, &cbs);

    uint8_t rcmd = 0, rbuf[1024], req_buf[256];
    size_t rlen = sizeof(rbuf);
    const uint8_t n8[8] = { 9,8,7,6,5,4,3,2 };
    send_hid_cmd(&ctap, &bus, FIDO_CTAPHID_BROADCAST_CID, FIDO_HID_CMD_INIT, n8, 8, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_INIT && rlen == 17U);
    uint32_t cid = ((uint32_t)rbuf[8] << 24) | ((uint32_t)rbuf[9] << 16) |
                   ((uint32_t)rbuf[10] << 8) | rbuf[11];

    fido_cbor_enc_t e;
    fido_cbor_dec_t d;
    req_buf[0] = CTAP2_CMD_CLIENT_PIN;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 2) &&
           fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1) &&
           fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_uint(&e, 2));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);

    uint8_t ax[32], ay[32];
    size_t mcnt = 0, ccnt = 0; uint64_t mk = 0;
    fido_cbor_dec_init(&d, rbuf + 1, rlen - 1U);
    assert(fido_cbor_dec_map(&d, &mcnt) && fido_cbor_dec_uint(&d, &mk) && mk == 1);
    assert(fido_cbor_dec_map(&d, &ccnt) && ccnt == 5);
    for (size_t i = 0; i < ccnt; i++) {
        int64_t ck = 0;
        assert(fido_cbor_dec_int(&d, &ck));
        if (ck == -2) { const uint8_t *p = NULL; size_t n = 0; assert(fido_cbor_dec_bytes(&d, &p, &n) && n == 32); memcpy(ax, p, 32); }
        else if (ck == -3) { const uint8_t *p = NULL; size_t n = 0; assert(fido_cbor_dec_bytes(&d, &p, &n) && n == 32); memcpy(ay, p, 32); }
        else assert(fido_cbor_dec_skip(&d));
    }

    mbedtls_ecp_group grp;
    mbedtls_mpi hd, hz;
    mbedtls_ecp_point hQ, aQ;
    mbedtls_ecp_group_init(&grp); mbedtls_mpi_init(&hd); mbedtls_mpi_init(&hz);
    mbedtls_ecp_point_init(&hQ); mbedtls_ecp_point_init(&aQ);
    assert(mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0);
    assert(mbedtls_ecdh_gen_public(&grp, &hd, &hQ, test_rng_cb, NULL) == 0);
    assert(mbedtls_mpi_read_binary(&aQ.X, ax, 32) == 0 && mbedtls_mpi_read_binary(&aQ.Y, ay, 32) == 0);
    assert(mbedtls_mpi_lset(&aQ.Z, 1) == 0);
    assert(mbedtls_ecdh_compute_shared(&grp, &hz, &aQ, &hd, test_rng_cb, NULL) == 0);
    uint8_t hx[32], hy[32], zr[32], sh[32], psha[32], phenc[16];
    assert(mbedtls_mpi_write_binary(&hQ.X, hx, 32) == 0 && mbedtls_mpi_write_binary(&hQ.Y, hy, 32) == 0);
    assert(mbedtls_mpi_write_binary(&hz, zr, 32) == 0);
    (void)mbedtls_sha256_ret(zr, 32, sh, 0);
    mbedtls_ecp_point_free(&aQ); mbedtls_ecp_point_free(&hQ);
    mbedtls_mpi_free(&hz); mbedtls_mpi_free(&hd); mbedtls_ecp_group_free(&grp);

    (void)mbedtls_sha256_ret((const uint8_t *)passphrase, pp_len, psha, 0);
    host_aes256_cbc_zero(true, sh, psha, phenc, 16);
    req_buf[0] = CTAP2_CMD_CLIENT_PIN;
    fido_cbor_enc_init(&e, req_buf + 1, sizeof(req_buf) - 1);
    assert(fido_cbor_enc_map(&e, 4) &&
           fido_cbor_enc_uint(&e, 1) && fido_cbor_enc_uint(&e, 1) &&
           fido_cbor_enc_uint(&e, 2) && fido_cbor_enc_uint(&e, 5) &&
           fido_cbor_enc_uint(&e, 3) && fido_cbor_enc_map(&e, 5) &&
           fido_cbor_enc_int(&e, 1) && fido_cbor_enc_int(&e, 2) &&
           fido_cbor_enc_int(&e, 3) && fido_cbor_enc_int(&e, -25) &&
           fido_cbor_enc_int(&e, -1) && fido_cbor_enc_int(&e, 1) &&
           fido_cbor_enc_int(&e, -2) && fido_cbor_enc_bytes(&e, hx, 32) &&
           fido_cbor_enc_int(&e, -3) && fido_cbor_enc_bytes(&e, hy, 32) &&
           fido_cbor_enc_uint(&e, 6) && fido_cbor_enc_bytes(&e, phenc, 16));
    rlen = sizeof(rbuf);
    send_hid_cmd(&ctap, &bus, cid, FIDO_HID_CMD_CBOR, req_buf, 1 + e.len, &rcmd, rbuf, &rlen);
    assert(rcmd == FIDO_HID_CMD_CBOR && rbuf[0] == CTAP2_OK);
    fido_ctap_deinit(&ctap);

    /* 3. Legacy PBKDF2 v2 vault transparent auto-migration to Argon2id v3 on unlock */
    fido_vault_t vm;
    memset(&vm, 0, sizeof(vm));
    assert(fido_vault_create(&vm, vpath_pb, uid_a, "741852", 6, 1000, NULL) == FIDO_OK);
    assert(vm.hdr.version == FIDO_VAULT_VERSION_V2 && (vm.hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) == 0U);

    fido_rk_entry_t rk;
    memset(&rk, 0, sizeof(rk));
    snprintf(rk.rp_id, sizeof(rk.rp_id), "migrate.example");
    memset(rk.rp_id_hash, 0x5A, 32);
    memcpy(rk.user_id, "mig", 3); rk.user_id_len = 3;
    snprintf(rk.user_name, sizeof(rk.user_name), "miguser");
    memset(rk.cred_nonce, 0x33, 32);
    assert(fido_vault_upsert_rk(&vm, &rk) == FIDO_OK);

    fido_totp_entry_t te;
    memset(&te, 0, sizeof(te));
    snprintf(te.issuer, sizeof(te.issuer), "MigOTP");
    snprintf(te.account, sizeof(te.account), "mig@ex");
    memcpy(te.secret, "12345678901234567890", 20);
    te.secret_len = 20; te.digits = 6; te.period = 30;
    assert(fido_vault_add_totp(&vm, &te) == FIDO_OK);
    fido_vault_lock(&vm);

    /* Unlock triggers seamless v2 PBKDF2 -> v3 Argon2id re-encryption on disk */
    assert(fido_vault_unlock(&vm, vpath_pb, uid_a, "741852", 6, &retries) == FIDO_OK);
    assert(vm.hdr.version == FIDO_VAULT_VERSION);
    assert((vm.hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) != 0U);
    assert(fido_vault_get_argon2_mem_mib(&vm) == FIDO_VAULT_ARGON2_DEFAULT_MIB);
    assert(vm.plain.rk_count == 1U && strcmp(vm.plain.rk[0].rp_id, "migrate.example") == 0);
    assert(vm.plain.totp_count == 1U && strcmp(vm.plain.totp[0].issuer, "MigOTP") == 0);

    /* Verify persisted disk header is actually v3 Argon2id and unlocks cleanly again */
    FILE *dfp = fopen(vpath_pb, "rb");
    assert(dfp != NULL);
    fido_vault_header_t disk_hdr;
    assert(fread(&disk_hdr, 1, sizeof(disk_hdr), dfp) == sizeof(disk_hdr));
    fclose(dfp);
    assert(disk_hdr.version == FIDO_VAULT_VERSION);
    assert((disk_hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) != 0U);
    fido_vault_lock(&vm);
    assert(fido_vault_unlock(&vm, vpath_pb, uid_a, "741852", 6, &retries) == FIDO_OK);
    assert(vm.plain.rk_count == 1U && vm.plain.totp_count == 1U);

    /* 4. Portable passvault.enc backup using Argon2id + passphrase restored on Device B (different UID) */
    fido_passvault_t *pva = (fido_passvault_t *)calloc(1, sizeof(fido_passvault_t));
    fido_passvault_t *pvb = (fido_passvault_t *)calloc(1, sizeof(fido_passvault_t));
    assert(pva && pvb);

    assert(fido_passvault_open_or_init(pva, &v, pvp_a) == FIDO_OK);
    assert(fido_passvault_add_or_update(pva, "Proton", "ikaros@pm.me", "Argon2!Strong#Pw", "Mail", true) == FIDO_OK);
    assert(fido_passvault_export_backup(pva, enc_a2, passphrase, pp_len, 2U) == FIDO_OK);

    assert(fido_vault_create_argon2(&vb, vpath_b, uid_b, passphrase, pp_len,
                                    FIDO_VAULT_ARGON2_TEST_KIB, 2U, true, NULL) == FIDO_OK);
    assert(fido_passvault_open_or_init(pvb, &vb, pvp_b) == FIDO_OK);
    int added = 0;
    assert(fido_passvault_import_backup(pvb, enc_a2, "Wrong@Pass!", 11, &added) == FIDO_ERR_BAD_PIN);
    assert(fido_passvault_import_backup(pvb, enc_a2, passphrase, pp_len, &added) == FIDO_OK);
    assert(added == 1 && pvb->count == 1U);
    assert(strcmp(pvb->entries[0].site, "Proton") == 0 && strcmp(pvb->entries[0].password, "Argon2!Strong#Pw") == 0);

    (void)fido_passvault_wipe(pva, pvp_a);
    (void)fido_passvault_wipe(pvb, pvp_b);
    (void)fido_passvault_wipe(NULL, enc_a2);
    (void)fido_vault_wipe(&v, vpath_pp);
    (void)fido_vault_wipe(&vm, vpath_pb);
    (void)fido_vault_wipe(&vb, vpath_b);
    free(pva);
    free(pvb);
    printf("[PASS] test_argon2id_rfc9106_and_passphrase_migration\n");
}

int main(void)
{
    test_cbor();
    test_vault_and_crypto();
    test_ctap_and_u2f_e2e();
    test_totp_rfc6238();
    test_hotp_rfc4226();
    test_static_password_slots();
    test_ctap21_extensions_and_cred_mgmt();
    test_cli_hardware_security_lock();
    test_passvault_crypto_import_and_backup();
    test_argon2id_rfc9106_and_passphrase_migration();
    printf("ALL FIDO2/CTAP2.1/U2F/TOTP/HOTP/STATIC/PASSVAULT/ARGON2ID/LOCK TESTS PASSED!\n");
    return 0;
}
