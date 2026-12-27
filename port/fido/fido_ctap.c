#include "fido_ctap.h"
#include "fido_cbor.h"

#include <stdio.h>
#include <string.h>

#include "mbedtls/aes.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

/* Fixed 16-byte ArkEPass AAGUID: "ARKEPASSFIDO0001" */
const uint8_t FIDO_ARKEPASS_AAGUID[16] = {
    0x41, 0x52, 0x4B, 0x45, 0x50, 0x41, 0x53, 0x53,
    0x46, 0x49, 0x44, 0x4F, 0x30, 0x30, 0x30, 0x31
};

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static bool ct_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0U;
}

static int ctap_rng_cb(void *p, unsigned char *buf, size_t len)
{
    (void)p;
    fido_entropy_read(buf, len);
    return 0;
}

static uint64_t ctap_now_ms(fido_ctap_t *ctx)
{
    return (ctx && ctx->cb.now_ms) ? ctx->cb.now_ms(ctx->cb.user) : 0ULL;
}

/* ---- CTAPHID Framing TX ---- */

static void hid_send_msg(fido_ctap_t *ctx, uint32_t cid, uint8_t cmd,
                         const uint8_t *payload, size_t len)
{
    if (!ctx || !ctx->cb.tx_packet) return;
    uint8_t pkt[FIDO_HID_PACKET_LEN];
    memset(pkt, 0, sizeof(pkt));
    wr_be32(pkt, cid);
    pkt[4] = (uint8_t)(0x80U | (cmd & 0x7FU));
    wr_be16(pkt + 5, (uint16_t)len);

    size_t off = 0;
    size_t first = (len > 57U) ? 57U : len;
    if (first > 0U && payload) {
        memcpy(pkt + 7, payload, first);
    }
    (void)ctx->cb.tx_packet(pkt, ctx->cb.user);
    off += first;

    uint8_t seq = 0;
    while (off < len && seq < 128U) {
        memset(pkt, 0, sizeof(pkt));
        wr_be32(pkt, cid);
        pkt[4] = seq++;
        size_t chunk = len - off;
        if (chunk > 59U) chunk = 59U;
        memcpy(pkt + 5, payload + off, chunk);
        (void)ctx->cb.tx_packet(pkt, ctx->cb.user);
        off += chunk;
    }
}

static void hid_send_error(fido_ctap_t *ctx, uint32_t cid, uint8_t err_code)
{
    hid_send_msg(ctx, cid, FIDO_HID_CMD_ERROR, &err_code, 1);
}

void fido_ctap_send_keepalive(fido_ctap_t *ctx, uint8_t status)
{
    if (!ctx || ctx->active_cid == 0U) return;
    hid_send_msg(ctx, ctx->active_cid, FIDO_HID_CMD_KEEPALIVE, &status, 1);
}

static fido_confirm_res_t ask_user_confirm(fido_ctap_t *ctx, fido_confirm_op_t op,
                                           const char *rp_id, const char *user_name,
                                           const char *user_display, bool rk, bool uv)
{
    fido_ctap_send_keepalive(ctx, FIDO_KEEPALIVE_UPNEEDED);
    if (!ctx->cb.request_user_confirm) {
        return FIDO_CONFIRM_DENY;
    }
    fido_confirm_req_t req;
    memset(&req, 0, sizeof(req));
    req.op = op;
    req.rp_id = rp_id ? rp_id : "";
    req.user_name = user_name ? user_name : "";
    req.user_display = user_display ? user_display : "";
    req.resident_key = rk;
    req.uv_verified = uv;
    req.ctap = ctx;
    return ctx->cb.request_user_confirm(&req, ctx->cb.user);
}

/* ---- COSE P-256 Key Helper (Canonical CBOR map order: 1, 3, -1, -2, -3) ---- */

static bool encode_cose_p256_key(fido_cbor_enc_t *e, int64_t alg,
                                 const uint8_t x32[32], const uint8_t y32[32])
{
    if (!fido_cbor_enc_map(e, 5)) return false;
    if (!fido_cbor_enc_int(e, 1) || !fido_cbor_enc_int(e, 2)) return false;   /* kty = EC2 */
    if (!fido_cbor_enc_int(e, 3) || !fido_cbor_enc_int(e, alg)) return false; /* alg = -7 or -25 */
    if (!fido_cbor_enc_int(e, -1) || !fido_cbor_enc_int(e, 1)) return false;  /* crv = P-256 */
    if (!fido_cbor_enc_int(e, -2) || !fido_cbor_enc_bytes(e, x32, 32)) return false;
    if (!fido_cbor_enc_int(e, -3) || !fido_cbor_enc_bytes(e, y32, 32)) return false;
    return true;
}

static bool decode_cose_p256_key(const uint8_t *raw, size_t len,
                                 uint8_t out_x32[32], uint8_t out_y32[32])
{
    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, raw, len);
    size_t cnt = 0;
    if (!fido_cbor_dec_map(&d, &cnt)) return false;
    bool got_x = false, got_y = false;
    for (size_t i = 0; i < cnt; i++) {
        int64_t k = 0;
        if (!fido_cbor_dec_int(&d, &k)) return false;
        if (k == -2) {
            const uint8_t *p = NULL; size_t n = 0;
            if (!fido_cbor_dec_bytes(&d, &p, &n) || n != 32U) return false;
            memcpy(out_x32, p, 32U);
            got_x = true;
        } else if (k == -3) {
            const uint8_t *p = NULL; size_t n = 0;
            if (!fido_cbor_dec_bytes(&d, &p, &n) || n != 32U) return false;
            memcpy(out_y32, p, 32U);
            got_y = true;
        } else {
            if (!fido_cbor_dec_skip(&d)) return false;
        }
    }
    return got_x && got_y;
}

/* ---- CTAP2 ClientPIN Protocol 1 Crypto Helpers ---- */

static bool ensure_ecdh_keypair(fido_ctap_t *ctx)
{
    if (ctx->ecdh_ready) return true;
    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    bool ok = false;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecdh_gen_public(&grp, &d, &Q, ctap_rng_cb, NULL) == 0 &&
        mbedtls_mpi_write_binary(&d, ctx->ecdh_priv, 32) == 0 &&
        mbedtls_mpi_write_binary(&Q.X, ctx->ecdh_pub_x, 32) == 0 &&
        mbedtls_mpi_write_binary(&Q.Y, ctx->ecdh_pub_y, 32) == 0) {
        ctx->ecdh_ready = true;
        ok = true;
    }

    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

static bool compute_pin_shared_secret(fido_ctap_t *ctx,
                                      const uint8_t peer_x[32], const uint8_t peer_y[32],
                                      uint8_t out_secret[32])
{
    if (!ctx->ecdh_ready) return false;
    mbedtls_ecp_group grp;
    mbedtls_mpi d, z;
    mbedtls_ecp_point Qp;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&z);
    mbedtls_ecp_point_init(&Qp);

    bool ok = false;
    uint8_t z_raw[32];
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_mpi_read_binary(&d, ctx->ecdh_priv, 32) == 0 &&
        mbedtls_mpi_read_binary(&Qp.X, peer_x, 32) == 0 &&
        mbedtls_mpi_read_binary(&Qp.Y, peer_y, 32) == 0 &&
        mbedtls_mpi_lset(&Qp.Z, 1) == 0 &&
        mbedtls_ecp_check_pubkey(&grp, &Qp) == 0 &&
        mbedtls_ecdh_compute_shared(&grp, &z, &Qp, &d, ctap_rng_cb, NULL) == 0 &&
        mbedtls_mpi_write_binary(&z, z_raw, 32) == 0) {
        /* CTAP2 PIN Protocol 1: sharedSecret = SHA-256(ECDH_X) */
        (void)mbedtls_sha256_ret(z_raw, 32, out_secret, 0);
        ok = true;
    }

    mbedtls_platform_zeroize(z_raw, sizeof(z_raw));
    mbedtls_ecp_point_free(&Qp);
    mbedtls_mpi_free(&z);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ok;
}

static bool aes256_cbc_zero_iv(bool encrypt, const uint8_t key[32],
                               const uint8_t *in, uint8_t *out, size_t len)
{
    if ((len % 16U) != 0U || len == 0U) return false;
    uint8_t iv[16];
    memset(iv, 0, sizeof(iv));
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    int rc = encrypt ? mbedtls_aes_setkey_enc(&aes, key, 256)
                     : mbedtls_aes_setkey_dec(&aes, key, 256);
    if (rc == 0) {
        rc = mbedtls_aes_crypt_cbc(&aes, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                   len, iv, in, out);
    }
    mbedtls_aes_free(&aes);
    return rc == 0;
}

static bool verify_hmac_left16(const uint8_t key[32],
                               const uint8_t *m1, size_t m1_len,
                               const uint8_t *m2, size_t m2_len,
                               const uint8_t expected16[16])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return false;
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    uint8_t mac[32];
    bool ok = false;
    if (mbedtls_md_setup(&ctx, md, 1) == 0 &&
        mbedtls_md_hmac_starts(&ctx, key, 32) == 0 &&
        (!m1 || m1_len == 0U || mbedtls_md_hmac_update(&ctx, m1, m1_len) == 0) &&
        (!m2 || m2_len == 0U || mbedtls_md_hmac_update(&ctx, m2, m2_len) == 0) &&
        mbedtls_md_hmac_finish(&ctx, mac) == 0) {
        ok = ct_eq(mac, expected16, 16);
    }
    mbedtls_md_free(&ctx);
    mbedtls_platform_zeroize(mac, sizeof(mac));
    return ok;
}

/* ---- CTAP2 Handlers ---- */

static size_t handle_get_info(fido_ctap_t *ctx, uint8_t *resp, size_t cap)
{
    resp[0] = CTAP2_OK;
    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, resp + 1, cap - 1U);

    bool pin_set = (ctx->vault && ctx->vault->unlocked) || fido_vault_exists(ctx->vault_path);

    fido_cbor_enc_map(&e, 6);
    /* 1: versions */
    fido_cbor_enc_uint(&e, 1);
    fido_cbor_enc_array(&e, 4);
    fido_cbor_enc_text(&e, "FIDO_2_0");
    fido_cbor_enc_text(&e, "FIDO_2_1_PRE");
    fido_cbor_enc_text(&e, "FIDO_2_1");
    fido_cbor_enc_text(&e, "U2F_V2");
    /* 2: extensions */
    fido_cbor_enc_uint(&e, 2);
    fido_cbor_enc_array(&e, 2);
    fido_cbor_enc_text(&e, "hmac-secret");
    fido_cbor_enc_text(&e, "credProtect");
    /* 3: aaguid */
    fido_cbor_enc_uint(&e, 3);
    fido_cbor_enc_bytes(&e, FIDO_ARKEPASS_AAGUID, 16);
    /* 4: options (canonical key order: length asc, then lex asc) */
    fido_cbor_enc_uint(&e, 4);
    fido_cbor_enc_map(&e, 7);
    fido_cbor_enc_text(&e, "rk");                    fido_cbor_enc_bool(&e, true);
    fido_cbor_enc_text(&e, "up");                    fido_cbor_enc_bool(&e, true);
    fido_cbor_enc_text(&e, "uv");                    fido_cbor_enc_bool(&e, true);
    fido_cbor_enc_text(&e, "plat");                  fido_cbor_enc_bool(&e, false);
    fido_cbor_enc_text(&e, "credMgmt");              fido_cbor_enc_bool(&e, true);
    fido_cbor_enc_text(&e, "clientPin");             fido_cbor_enc_bool(&e, pin_set);
    fido_cbor_enc_text(&e, "credentialMgmtPreview"); fido_cbor_enc_bool(&e, true);
    /* 5: maxMsgSize */
    fido_cbor_enc_uint(&e, 5);
    fido_cbor_enc_uint(&e, 1200);
    /* 6: pinProtocols */
    fido_cbor_enc_uint(&e, 6);
    fido_cbor_enc_array(&e, 1);
    fido_cbor_enc_uint(&e, 1);

    if (e.err) {
        resp[0] = CTAP1_ERR_INVALID_LENGTH;
        return 1;
    }
    return 1U + e.len;
}

static size_t handle_client_pin(fido_ctap_t *ctx, const uint8_t *req, size_t req_len,
                                uint8_t *resp, size_t cap)
{
    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, req, req_len);
    size_t mcnt = 0;
    if (!fido_cbor_dec_map(&d, &mcnt)) {
        resp[0] = CTAP2_ERR_INVALID_CBOR;
        return 1;
    }

    uint64_t pin_proto = 0, sub_cmd = 0;
    const uint8_t *ka_raw = NULL; size_t ka_len = 0;
    const uint8_t *pin_auth = NULL; size_t pin_auth_len = 0;
    const uint8_t *new_pin_enc = NULL; size_t new_pin_enc_len = 0;
    const uint8_t *pin_hash_enc = NULL; size_t pin_hash_enc_len = 0;

    for (size_t i = 0; i < mcnt; i++) {
        uint64_t k = 0;
        if (!fido_cbor_dec_uint(&d, &k)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
        switch (k) {
        case 1:
            if (!fido_cbor_dec_uint(&d, &pin_proto)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 2:
            if (!fido_cbor_dec_uint(&d, &sub_cmd)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 3:
            if (!fido_cbor_dec_item_raw(&d, &ka_raw, &ka_len)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        case 4:
            if (!fido_cbor_dec_bytes(&d, &pin_auth, &pin_auth_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 5:
            if (!fido_cbor_dec_bytes(&d, &new_pin_enc, &new_pin_enc_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 6:
            if (!fido_cbor_dec_bytes(&d, &pin_hash_enc, &pin_hash_enc_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        default:
            if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        }
    }

    if (pin_proto != 1ULL) {
        resp[0] = CTAP1_ERR_INVALID_PARAMETER;
        return 1;
    }

    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, resp + 1, cap - 1U);

    if (sub_cmd == 1ULL) {
        /* 0x01 getRetries */
        int retries = 0;
        if (ctx->vault && ctx->vault->unlocked) {
            retries = (int)ctx->vault->hdr.pin_retries;
        } else if (fido_vault_get_retries(ctx->vault_path, ctx->uid16, &retries) != FIDO_OK) {
            retries = FIDO_VAULT_MAX_RETRIES;
        }
        resp[0] = CTAP2_OK;
        fido_cbor_enc_map(&e, 1);
        fido_cbor_enc_uint(&e, 3);
        fido_cbor_enc_uint(&e, (uint64_t)(retries >= 0 ? retries : 0));
        return e.err ? 1U : (1U + e.len);
    }

    if (sub_cmd == 2ULL) {
        /* 0x02 getKeyAgreement */
        if (!ensure_ecdh_keypair(ctx)) {
            resp[0] = CTAP1_ERR_INVALID_PARAMETER;
            return 1;
        }
        resp[0] = CTAP2_OK;
        fido_cbor_enc_map(&e, 1);
        fido_cbor_enc_uint(&e, 1);
        encode_cose_p256_key(&e, -25, ctx->ecdh_pub_x, ctx->ecdh_pub_y);
        return e.err ? 1U : (1U + e.len);
    }

    if (sub_cmd == 3ULL || sub_cmd == 4ULL || sub_cmd == 5ULL) {
        if (!ka_raw || !ctx->ecdh_ready) {
            resp[0] = CTAP2_ERR_MISSING_PARAMETER;
            return 1;
        }
        uint8_t peer_x[32], peer_y[32], shared[32];
        if (!decode_cose_p256_key(ka_raw, ka_len, peer_x, peer_y) ||
            !compute_pin_shared_secret(ctx, peer_x, peer_y, shared)) {
            resp[0] = CTAP1_ERR_INVALID_PARAMETER;
            return 1;
        }

        if (sub_cmd == 3ULL) {
            /* 0x03 setPIN */
            if (!pin_auth || pin_auth_len != 16U || !new_pin_enc ||
                new_pin_enc_len < 64U || new_pin_enc_len > 64U) {
                mbedtls_platform_zeroize(shared, sizeof(shared));
                resp[0] = CTAP2_ERR_MISSING_PARAMETER;
                return 1;
            }
            if (!verify_hmac_left16(shared, new_pin_enc, new_pin_enc_len, NULL, 0, pin_auth)) {
                mbedtls_platform_zeroize(shared, sizeof(shared));
                resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
                return 1;
            }
            uint8_t dec_pin[64];
            if (!aes256_cbc_zero_iv(false, shared, new_pin_enc, dec_pin, 64)) {
                mbedtls_platform_zeroize(shared, sizeof(shared));
                resp[0] = CTAP1_ERR_INVALID_PARAMETER;
                return 1;
            }
            mbedtls_platform_zeroize(shared, sizeof(shared));
            size_t plen = 0;
            while (plen < 64U && dec_pin[plen] != 0U) plen++;
            if (plen < 4U || plen > 63U) {
                mbedtls_platform_zeroize(dec_pin, sizeof(dec_pin));
                resp[0] = CTAP2_ERR_PIN_POLICY_VIOLATION;
                return 1;
            }
            if (fido_vault_exists(ctx->vault_path)) {
                mbedtls_platform_zeroize(dec_pin, sizeof(dec_pin));
                resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
                return 1;
            }
            int rc = fido_vault_create(ctx->vault, ctx->vault_path, ctx->uid16,
                                       (const char *)dec_pin, plen, ctx->kdf_iters, NULL);
            mbedtls_platform_zeroize(dec_pin, sizeof(dec_pin));
            resp[0] = (rc == FIDO_OK) ? CTAP2_OK : CTAP2_ERR_OPERATION_DENIED;
            return 1;
        }

        if (sub_cmd == 4ULL) {
            /* 0x04 changePIN */
            if (!pin_auth || pin_auth_len != 16U || !new_pin_enc || new_pin_enc_len != 64U ||
                !pin_hash_enc || pin_hash_enc_len != 16U) {
                mbedtls_platform_zeroize(shared, sizeof(shared));
                resp[0] = CTAP2_ERR_MISSING_PARAMETER;
                return 1;
            }
            if (!verify_hmac_left16(shared, new_pin_enc, new_pin_enc_len,
                                    pin_hash_enc, pin_hash_enc_len, pin_auth)) {
                mbedtls_platform_zeroize(shared, sizeof(shared));
                resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
                return 1;
            }
            if (!ctx->vault || !ctx->vault->unlocked) {
                mbedtls_platform_zeroize(shared, sizeof(shared));
                resp[0] = CTAP2_ERR_PIN_REQUIRED;
                return 1;
            }
            uint8_t dec_old_hash[16], dec_new_pin[64];
            bool ok = aes256_cbc_zero_iv(false, shared, pin_hash_enc, dec_old_hash, 16) &&
                      aes256_cbc_zero_iv(false, shared, new_pin_enc, dec_new_pin, 64);
            mbedtls_platform_zeroize(shared, sizeof(shared));
            if (!ok) {
                mbedtls_platform_zeroize(dec_old_hash, sizeof(dec_old_hash));
                mbedtls_platform_zeroize(dec_new_pin, sizeof(dec_new_pin));
                resp[0] = CTAP1_ERR_INVALID_PARAMETER;
                return 1;
            }
            if (!ct_eq(dec_old_hash, ctx->vault->plain.pin_sha256_left16, 16)) {
                mbedtls_platform_zeroize(dec_old_hash, sizeof(dec_old_hash));
                mbedtls_platform_zeroize(dec_new_pin, sizeof(dec_new_pin));
                resp[0] = CTAP2_ERR_PIN_INVALID;
                return 1;
            }
            mbedtls_platform_zeroize(dec_old_hash, sizeof(dec_old_hash));
            size_t nlen = 0;
            while (nlen < 64U && dec_new_pin[nlen] != 0U) nlen++;
            if (nlen < 4U || nlen > 63U) {
                mbedtls_platform_zeroize(dec_new_pin, sizeof(dec_new_pin));
                resp[0] = CTAP2_ERR_PIN_POLICY_VIOLATION;
                return 1;
            }
            /* Re-key vault with new PIN directly since old PIN hash matched */
            uint8_t seed_copy[32];
            fido_vault_plain_t plain_copy = ctx->vault->plain;
            memcpy(seed_copy, ctx->vault->plain.master_seed, 32);
            int rc = fido_vault_create(ctx->vault, ctx->vault_path, ctx->uid16,
                                       (const char *)dec_new_pin, nlen, ctx->vault->hdr.kdf_iters,
                                       seed_copy);
            if (rc == FIDO_OK) {
                plain_copy.global_sign_count = ctx->vault->plain.global_sign_count > plain_copy.global_sign_count
                                               ? ctx->vault->plain.global_sign_count : plain_copy.global_sign_count;
                memcpy(plain_copy.pin_sha256_left16, ctx->vault->plain.pin_sha256_left16, 16);
                ctx->vault->plain = plain_copy;
                rc = fido_vault_save(ctx->vault);
            }
            mbedtls_platform_zeroize(seed_copy, sizeof(seed_copy));
            mbedtls_platform_zeroize(&plain_copy, sizeof(plain_copy));
            mbedtls_platform_zeroize(dec_new_pin, sizeof(dec_new_pin));
            ctx->pin_token_valid = false;
            resp[0] = (rc == FIDO_OK) ? CTAP2_OK : CTAP2_ERR_OPERATION_DENIED;
            return 1;
        }

        /* 0x05 getPinToken */
        if (!pin_hash_enc || pin_hash_enc_len != 16U) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            resp[0] = CTAP2_ERR_MISSING_PARAMETER;
            return 1;
        }
        if (!ctx->vault || !ctx->vault->unlocked) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            resp[0] = fido_vault_exists(ctx->vault_path) ? CTAP2_ERR_PIN_REQUIRED : CTAP2_ERR_PIN_NOT_SET;
            return 1;
        }
        uint8_t dec_h16[16];
        if (!aes256_cbc_zero_iv(false, shared, pin_hash_enc, dec_h16, 16)) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            resp[0] = CTAP1_ERR_INVALID_PARAMETER;
            return 1;
        }
        bool match = ct_eq(dec_h16, ctx->vault->plain.pin_sha256_left16, 16);
        mbedtls_platform_zeroize(dec_h16, sizeof(dec_h16));

        if (!match) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            if (ctx->vault->hdr.pin_retries > 0U) {
                ctx->vault->hdr.pin_retries--;
            }
            if (ctx->vault->hdr.pin_retries == 0U) {
                (void)fido_vault_wipe(ctx->vault, ctx->vault_path);
                resp[0] = CTAP2_ERR_PIN_BLOCKED;
                return 1;
            }
            (void)fido_vault_save(ctx->vault);
            resp[0] = CTAP2_ERR_PIN_INVALID;
            return 1;
        }

        if (ctx->vault->hdr.pin_retries != FIDO_VAULT_MAX_RETRIES) {
            ctx->vault->hdr.pin_retries = FIDO_VAULT_MAX_RETRIES;
            (void)fido_vault_save(ctx->vault);
        }

        fido_entropy_read(ctx->pin_token, sizeof(ctx->pin_token));
        ctx->pin_token_valid = true;

        uint8_t token_enc[32];
        bool eok = aes256_cbc_zero_iv(true, shared, ctx->pin_token, token_enc, 32);
        mbedtls_platform_zeroize(shared, sizeof(shared));
        if (!eok) {
            resp[0] = CTAP1_ERR_INVALID_PARAMETER;
            return 1;
        }
        resp[0] = CTAP2_OK;
        fido_cbor_enc_map(&e, 1);
        fido_cbor_enc_uint(&e, 2);
        fido_cbor_enc_bytes(&e, token_enc, 32);
        return e.err ? 1U : (1U + e.len);
    }

    resp[0] = CTAP1_ERR_INVALID_PARAMETER;
    return 1;
}

static size_t handle_make_credential(fido_ctap_t *ctx, const uint8_t *req, size_t req_len,
                                     uint8_t *resp, size_t cap)
{
    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, req, req_len);
    size_t mcnt = 0;
    if (!fido_cbor_dec_map(&d, &mcnt)) {
        resp[0] = CTAP2_ERR_INVALID_CBOR;
        return 1;
    }

    const uint8_t *cdh = NULL; size_t cdh_len = 0;
    char rp_id[64] = {0};
    uint8_t user_id[64] = {0}; size_t user_id_len = 0;
    char user_name[64] = {0};
    char user_display[64] = {0};
    bool has_rp = false, has_user = false, has_es256 = false;
    bool opt_rk = false, opt_uv = false;
    bool ext_hmac_secret = false;
    uint8_t ext_cred_protect = 0;
    const uint8_t *pin_auth = NULL; size_t pin_auth_len = 0;
    uint64_t pin_proto = 0;
    const uint8_t *excl_raw = NULL; size_t excl_len = 0;

    for (size_t i = 0; i < mcnt; i++) {
        uint64_t k = 0;
        if (!fido_cbor_dec_uint(&d, &k)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
        switch (k) {
        case 1:
            if (!fido_cbor_dec_bytes(&d, &cdh, &cdh_len) || cdh_len != 32U) {
                resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1;
            }
            break;
        case 2: {
            size_t rcnt = 0;
            if (!fido_cbor_dec_map(&d, &rcnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < rcnt; j++) {
                const char *rk = NULL; size_t rkl = 0;
                if (!fido_cbor_dec_text(&d, &rk, &rkl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                if (rkl == 2U && memcmp(rk, "id", 2) == 0) {
                    if (!fido_cbor_dec_text_copy(&d, rp_id, sizeof(rp_id))) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                    has_rp = (rp_id[0] != '\0');
                } else {
                    if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                }
            }
            break;
        }
        case 3: {
            size_t ucnt = 0;
            if (!fido_cbor_dec_map(&d, &ucnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < ucnt; j++) {
                const char *uk = NULL; size_t ukl = 0;
                if (!fido_cbor_dec_text(&d, &uk, &ukl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                if (ukl == 2U && memcmp(uk, "id", 2) == 0) {
                    const uint8_t *uidp = NULL; size_t uidl = 0;
                    if (!fido_cbor_dec_bytes(&d, &uidp, &uidl) || uidl > sizeof(user_id)) {
                        resp[0] = CTAP2_ERR_INVALID_CBOR; return 1;
                    }
                    memcpy(user_id, uidp, uidl);
                    user_id_len = uidl;
                    has_user = true;
                } else if (ukl == 4U && memcmp(uk, "name", 4) == 0) {
                    if (!fido_cbor_dec_text_copy(&d, user_name, sizeof(user_name))) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                } else if (ukl == 11U && memcmp(uk, "displayName", 11) == 0) {
                    if (!fido_cbor_dec_text_copy(&d, user_display, sizeof(user_display))) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                } else {
                    if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                }
            }
            break;
        }
        case 4: {
            size_t acnt = 0;
            if (!fido_cbor_dec_array(&d, &acnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < acnt; j++) {
                size_t pcnt = 0;
                if (!fido_cbor_dec_map(&d, &pcnt)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                bool is_pk = false;
                int64_t alg = 0;
                for (size_t t = 0; t < pcnt; t++) {
                    const char *pk = NULL; size_t pkl = 0;
                    if (!fido_cbor_dec_text(&d, &pk, &pkl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                    if (pkl == 4U && memcmp(pk, "type", 4) == 0) {
                        const char *tv = NULL; size_t tvl = 0;
                        if (!fido_cbor_dec_text(&d, &tv, &tvl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                        is_pk = (tvl == 10U && memcmp(tv, "public-key", 10) == 0);
                    } else if (pkl == 3U && memcmp(pk, "alg", 3) == 0) {
                        if (!fido_cbor_dec_int(&d, &alg)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                    } else {
                        if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                    }
                }
                if (is_pk && alg == -7) has_es256 = true;
            }
            break;
        }
        case 5:
            if (!fido_cbor_dec_item_raw(&d, &excl_raw, &excl_len)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        case 6: {
            size_t xcnt = 0;
            if (!fido_cbor_dec_map(&d, &xcnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < xcnt; j++) {
                const char *xk = NULL; size_t xkl = 0;
                if (!fido_cbor_dec_text(&d, &xk, &xkl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                if (xkl == 11U && memcmp(xk, "hmac-secret", 11) == 0) {
                    bool hv = false;
                    if (!fido_cbor_dec_bool(&d, &hv)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
                    ext_hmac_secret = hv;
                } else if (xkl == 11U && memcmp(xk, "credProtect", 11) == 0) {
                    uint64_t cp = 0;
                    if (!fido_cbor_dec_uint(&d, &cp) || cp < 1ULL || cp > 3ULL) {
                        resp[0] = CTAP1_ERR_INVALID_PARAMETER; return 1;
                    }
                    ext_cred_protect = (uint8_t)cp;
                } else {
                    if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                }
            }
            break;
        }
        case 7: {
            size_t ocnt = 0;
            if (!fido_cbor_dec_map(&d, &ocnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < ocnt; j++) {
                const char *ok = NULL; size_t okl = 0;
                bool bv = false;
                if (!fido_cbor_dec_text(&d, &ok, &okl) || !fido_cbor_dec_bool(&d, &bv)) {
                    resp[0] = CTAP2_ERR_INVALID_CBOR; return 1;
                }
                if (okl == 2U && memcmp(ok, "rk", 2) == 0) opt_rk = bv;
                else if (okl == 2U && memcmp(ok, "uv", 2) == 0) opt_uv = bv;
                else if (okl == 2U && memcmp(ok, "up", 2) == 0) {
                    if (!bv) { resp[0] = CTAP2_ERR_UNSUPPORTED_OPTION; return 1; }
                }
            }
            break;
        }
        case 8:
            if (!fido_cbor_dec_bytes(&d, &pin_auth, &pin_auth_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 9:
            if (!fido_cbor_dec_uint(&d, &pin_proto)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        default:
            if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        }
    }

    if (!cdh || !has_rp || !has_user) {
        resp[0] = CTAP2_ERR_MISSING_PARAMETER;
        return 1;
    }
    if (!has_es256) {
        resp[0] = CTAP2_ERR_UNSUPPORTED_ALG;
        return 1;
    }

    bool uv_done = false;
    if (pin_auth) {
        if (pin_proto != 1ULL || pin_auth_len != 16U || !ctx->pin_token_valid ||
            !verify_hmac_left16(ctx->pin_token, cdh, 32U, NULL, 0, pin_auth)) {
            resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
            return 1;
        }
        uv_done = true;
    } else if (!ctx->vault || !ctx->vault->unlocked || opt_uv) {
        resp[0] = CTAP2_ERR_PIN_REQUIRED;
        return 1;
    }

    if (!ctx->vault || !ctx->vault->unlocked) {
        resp[0] = CTAP2_ERR_PIN_REQUIRED;
        return 1;
    }

    uint8_t rp_hash[32];
    (void)mbedtls_sha256_ret((const uint8_t *)rp_id, strlen(rp_id), rp_hash, 0);

    /* Check excludeList for already-registered credentials */
    if (excl_raw && excl_len > 0U) {
        fido_cbor_dec_t ed;
        fido_cbor_dec_init(&ed, excl_raw, excl_len);
        size_t ecnt = 0;
        if (fido_cbor_dec_array(&ed, &ecnt)) {
            for (size_t i = 0; i < ecnt; i++) {
                size_t dcnt = 0;
                if (!fido_cbor_dec_map(&ed, &dcnt)) break;
                for (size_t j = 0; j < dcnt; j++) {
                    const char *dk = NULL; size_t dkl = 0;
                    if (!fido_cbor_dec_text(&ed, &dk, &dkl)) break;
                    if (dkl == 2U && memcmp(dk, "id", 2) == 0) {
                        const uint8_t *cidp = NULL; size_t cidl = 0;
                        if (fido_cbor_dec_bytes(&ed, &cidp, &cidl)) {
                            uint8_t tmp_nonce[32];
                            if (fido_vault_unwrap_cred_id(ctx->vault, rp_hash, cidp, cidl, tmp_nonce) == FIDO_OK) {
                                mbedtls_platform_zeroize(tmp_nonce, sizeof(tmp_nonce));
                                resp[0] = CTAP2_ERR_CREDENTIAL_EXCLUDED;
                                return 1;
                            }
                        }
                    } else {
                        (void)fido_cbor_dec_skip(&ed);
                    }
                }
            }
        }
    }

    fido_confirm_res_t cres = ask_user_confirm(ctx, FIDO_CONFIRM_MAKE_CRED,
                                               rp_id, user_name, user_display, opt_rk, uv_done);
    if (cres == FIDO_CONFIRM_DENY)    { resp[0] = CTAP2_ERR_OPERATION_DENIED; return 1; }
    if (cres == FIDO_CONFIRM_TIMEOUT) { resp[0] = CTAP2_ERR_USER_ACTION_TIMEOUT; return 1; }

    uint8_t nonce[32], cid[FIDO_CRED_ID_LEN], pub_x[32], pub_y[32];
    fido_entropy_read(nonce, sizeof(nonce));
    if (fido_vault_wrap_cred_id(ctx->vault, rp_hash, nonce, cid) != FIDO_OK ||
        fido_vault_derive_p256(ctx->vault, rp_hash, nonce, NULL, pub_x, pub_y) != FIDO_OK) {
        mbedtls_platform_zeroize(nonce, sizeof(nonce));
        resp[0] = CTAP2_ERR_OPERATION_DENIED;
        return 1;
    }

    ctx->vault->plain.global_sign_count++;
    uint32_t sc = ctx->vault->plain.global_sign_count;

    if (opt_rk) {
        fido_rk_entry_t rk;
        memset(&rk, 0, sizeof(rk));
        snprintf(rk.rp_id, sizeof(rk.rp_id), "%s", rp_id);
        memcpy(rk.rp_id_hash, rp_hash, 32);
        memcpy(rk.user_id, user_id, user_id_len);
        rk.user_id_len = (uint8_t)user_id_len;
        rk.cred_protect = ext_cred_protect ? ext_cred_protect : FIDO_CRED_PROTECT_OPTIONAL;
        rk.hmac_secret_enabled = ext_hmac_secret ? 1U : 0U;
        snprintf(rk.user_name, sizeof(rk.user_name), "%s", user_name);
        snprintf(rk.user_display, sizeof(rk.user_display), "%s", user_display);
        memcpy(rk.cred_nonce, nonce, 32);
        rk.sign_count = sc;
        rk.created_ts = ctap_now_ms(ctx);
        int urc = fido_vault_upsert_rk(ctx->vault, &rk);
        if (urc == FIDO_ERR_FULL) {
            mbedtls_platform_zeroize(nonce, sizeof(nonce));
            resp[0] = CTAP2_ERR_KEY_STORE_FULL;
            return 1;
        }
    } else {
        (void)fido_vault_save(ctx->vault);
    }

    /* Encode COSE P-256 public key */
    uint8_t cose_buf[96];
    fido_cbor_enc_t ce;
    fido_cbor_enc_init(&ce, cose_buf, sizeof(cose_buf));
    encode_cose_p256_key(&ce, -7, pub_x, pub_y);

    /* Optional CBOR extensions appended to authData when ED bit (0x80) is set */
    uint8_t ext_buf[64];
    size_t ext_len = 0;
    size_t ext_cnt = (ext_cred_protect ? 1U : 0U) + (ext_hmac_secret ? 1U : 0U);
    if (ext_cnt > 0U) {
        fido_cbor_enc_t xe;
        fido_cbor_enc_init(&xe, ext_buf, sizeof(ext_buf));
        fido_cbor_enc_map(&xe, ext_cnt);
        /* Canonical order: "credProtect" (len 11, 'c') before "hmac-secret" (len 11, 'h') */
        if (ext_cred_protect) {
            fido_cbor_enc_text(&xe, "credProtect");
            fido_cbor_enc_uint(&xe, ext_cred_protect);
        }
        if (ext_hmac_secret) {
            fido_cbor_enc_text(&xe, "hmac-secret");
            fido_cbor_enc_bool(&xe, true);
        }
        if (!xe.err) ext_len = xe.len;
    }

    /* Assemble authData = rpIdHash(32) | flags(1) | signCount(4) | aaguid(16) | credIdLen(2) | cid(64) | cose [| ext] */
    uint8_t auth_data[320];
    size_t ad_len = 0;
    memcpy(auth_data + ad_len, rp_hash, 32); ad_len += 32;
    auth_data[ad_len++] = (uint8_t)(0x01U | 0x40U | (uv_done ? 0x04U : 0x00U) | (ext_len > 0U ? 0x80U : 0x00U));
    wr_be32(auth_data + ad_len, sc); ad_len += 4;
    memcpy(auth_data + ad_len, FIDO_ARKEPASS_AAGUID, 16); ad_len += 16;
    wr_be16(auth_data + ad_len, FIDO_CRED_ID_LEN); ad_len += 2;
    memcpy(auth_data + ad_len, cid, FIDO_CRED_ID_LEN); ad_len += FIDO_CRED_ID_LEN;
    memcpy(auth_data + ad_len, cose_buf, ce.len); ad_len += ce.len;
    if (ext_len > 0U) {
        memcpy(auth_data + ad_len, ext_buf, ext_len);
        ad_len += ext_len;
    }

    /* Sign SHA-256(authData || clientDataHash) with RFC 6979 */
    mbedtls_sha256_context sh;
    uint8_t digest[32];
    mbedtls_sha256_init(&sh);
    (void)mbedtls_sha256_starts_ret(&sh, 0);
    (void)mbedtls_sha256_update_ret(&sh, auth_data, ad_len);
    (void)mbedtls_sha256_update_ret(&sh, cdh, 32U);
    (void)mbedtls_sha256_finish_ret(&sh, digest);
    mbedtls_sha256_free(&sh);

    uint8_t sig_der[80];
    size_t sig_len = sizeof(sig_der);
    int src = fido_vault_sign_p256_der(ctx->vault, rp_hash, nonce, digest, sig_der, &sig_len);
    mbedtls_platform_zeroize(nonce, sizeof(nonce));
    if (src != FIDO_OK) {
        resp[0] = CTAP2_ERR_OPERATION_DENIED;
        return 1;
    }

    resp[0] = CTAP2_OK;
    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, resp + 1, cap - 1U);
    fido_cbor_enc_map(&e, 3);
    fido_cbor_enc_uint(&e, 1); fido_cbor_enc_text(&e, "packed");
    fido_cbor_enc_uint(&e, 2); fido_cbor_enc_bytes(&e, auth_data, ad_len);
    fido_cbor_enc_uint(&e, 3);
    fido_cbor_enc_map(&e, 2);
    fido_cbor_enc_text(&e, "alg"); fido_cbor_enc_int(&e, -7);
    fido_cbor_enc_text(&e, "sig"); fido_cbor_enc_bytes(&e, sig_der, sig_len);

    if (e.err) {
        resp[0] = CTAP1_ERR_INVALID_LENGTH;
        return 1;
    }
    return 1U + e.len;
}

static size_t emit_assertion_response(fido_ctap_t *ctx, const fido_ga_candidate_t *cand,
                                      const uint8_t rp_hash[32], const uint8_t cdh[32],
                                      bool uv_done, bool up_done, int num_creds_field,
                                      uint8_t *resp, size_t cap)
{
    ctx->vault->plain.global_sign_count++;
    uint32_t sc = ctx->vault->plain.global_sign_count;
    (void)fido_vault_save(ctx->vault);

    uint8_t ext_buf[96];
    size_t ext_len = 0;
    if (ctx->ga_has_hmac && (ctx->ga_hmac_salt_len == 32U || ctx->ga_hmac_salt_len == 64U)) {
        uint8_t out_plain[64], out_enc[64];
        bool hok = (fido_vault_derive_hmac_secret(ctx->vault, rp_hash, cand->nonce,
                                                  ctx->ga_hmac_salts, out_plain) == FIDO_OK);
        if (hok && ctx->ga_hmac_salt_len == 64U) {
            hok = (fido_vault_derive_hmac_secret(ctx->vault, rp_hash, cand->nonce,
                                                 ctx->ga_hmac_salts + 32, out_plain + 32) == FIDO_OK);
        }
        if (hok) {
            hok = aes256_cbc_zero_iv(true, ctx->ga_hmac_shared, out_plain, out_enc, ctx->ga_hmac_salt_len);
        }
        mbedtls_platform_zeroize(out_plain, sizeof(out_plain));
        if (!hok) {
            resp[0] = CTAP2_ERR_OPERATION_DENIED;
            return 1;
        }
        fido_cbor_enc_t xe;
        fido_cbor_enc_init(&xe, ext_buf, sizeof(ext_buf));
        fido_cbor_enc_map(&xe, 1);
        fido_cbor_enc_text(&xe, "hmac-secret");
        fido_cbor_enc_bytes(&xe, out_enc, ctx->ga_hmac_salt_len);
        mbedtls_platform_zeroize(out_enc, sizeof(out_enc));
        if (!xe.err) ext_len = xe.len;
    }

    uint8_t auth_data[144];
    size_t ad_len = 37U;
    memcpy(auth_data, rp_hash, 32);
    auth_data[32] = (uint8_t)((up_done ? 0x01U : 0x00U) | (uv_done ? 0x04U : 0x00U) | (ext_len > 0U ? 0x80U : 0x00U));
    wr_be32(auth_data + 33, sc);
    if (ext_len > 0U) {
        memcpy(auth_data + ad_len, ext_buf, ext_len);
        ad_len += ext_len;
    }

    mbedtls_sha256_context sh;
    uint8_t digest[32];
    mbedtls_sha256_init(&sh);
    (void)mbedtls_sha256_starts_ret(&sh, 0);
    (void)mbedtls_sha256_update_ret(&sh, auth_data, ad_len);
    (void)mbedtls_sha256_update_ret(&sh, cdh, 32U);
    (void)mbedtls_sha256_finish_ret(&sh, digest);
    mbedtls_sha256_free(&sh);

    uint8_t sig_der[80];
    size_t sig_len = sizeof(sig_der);
    if (fido_vault_sign_p256_der(ctx->vault, rp_hash, cand->nonce, digest, sig_der, &sig_len) != FIDO_OK) {
        resp[0] = CTAP2_ERR_OPERATION_DENIED;
        return 1;
    }

    size_t map_fields = 3U + (cand->has_user ? 1U : 0U) + (num_creds_field > 1 ? 1U : 0U);
    resp[0] = CTAP2_OK;
    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, resp + 1, cap - 1U);
    fido_cbor_enc_map(&e, map_fields);

    /* 1: credential */
    fido_cbor_enc_uint(&e, 1);
    fido_cbor_enc_map(&e, 2);
    fido_cbor_enc_text(&e, "id");   fido_cbor_enc_bytes(&e, cand->cid, FIDO_CRED_ID_LEN);
    fido_cbor_enc_text(&e, "type"); fido_cbor_enc_text(&e, "public-key");

    /* 2: authData */
    fido_cbor_enc_uint(&e, 2);
    fido_cbor_enc_bytes(&e, auth_data, ad_len);

    /* 3: signature */
    fido_cbor_enc_uint(&e, 3);
    fido_cbor_enc_bytes(&e, sig_der, sig_len);

    /* 4: user (for Discoverable Passkeys) */
    if (cand->has_user) {
        fido_cbor_enc_uint(&e, 4);
        size_t ufields = 1U + (cand->user_name[0] ? 1U : 0U) + (cand->user_display[0] ? 1U : 0U);
        fido_cbor_enc_map(&e, ufields);
        fido_cbor_enc_text(&e, "id");
        fido_cbor_enc_bytes(&e, cand->user_id, cand->user_id_len);
        if (cand->user_name[0]) {
            fido_cbor_enc_text(&e, "name");
            fido_cbor_enc_text(&e, cand->user_name);
        }
        if (cand->user_display[0]) {
            fido_cbor_enc_text(&e, "displayName");
            fido_cbor_enc_text(&e, cand->user_display);
        }
    }

    /* 5: numberOfCredentials */
    if (num_creds_field > 1) {
        fido_cbor_enc_uint(&e, 5);
        fido_cbor_enc_uint(&e, (uint64_t)num_creds_field);
    }

    if (e.err) {
        resp[0] = CTAP1_ERR_INVALID_LENGTH;
        return 1;
    }
    return 1U + e.len;
}

static size_t handle_get_assertion(fido_ctap_t *ctx, const uint8_t *req, size_t req_len,
                                   uint8_t *resp, size_t cap)
{
    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, req, req_len);
    size_t mcnt = 0;
    if (!fido_cbor_dec_map(&d, &mcnt)) {
        resp[0] = CTAP2_ERR_INVALID_CBOR;
        return 1;
    }

    char rp_id[64] = {0};
    const uint8_t *cdh = NULL; size_t cdh_len = 0;
    const uint8_t *allow_raw = NULL; size_t allow_len = 0;
    const uint8_t *hs_ka_raw = NULL; size_t hs_ka_len = 0;
    const uint8_t *hs_salt_enc = NULL; size_t hs_salt_enc_len = 0;
    const uint8_t *hs_salt_auth = NULL; size_t hs_salt_auth_len = 0;
    bool has_hmac_ext = false;
    bool opt_up = true, opt_uv = false;
    const uint8_t *pin_auth = NULL; size_t pin_auth_len = 0;
    uint64_t pin_proto = 0;

    for (size_t i = 0; i < mcnt; i++) {
        uint64_t k = 0;
        if (!fido_cbor_dec_uint(&d, &k)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
        switch (k) {
        case 1:
            if (!fido_cbor_dec_text_copy(&d, rp_id, sizeof(rp_id))) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 2:
            if (!fido_cbor_dec_bytes(&d, &cdh, &cdh_len) || cdh_len != 32U) {
                resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1;
            }
            break;
        case 3:
            if (!fido_cbor_dec_item_raw(&d, &allow_raw, &allow_len)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        case 4: {
            size_t xcnt = 0;
            if (!fido_cbor_dec_map(&d, &xcnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < xcnt; j++) {
                const char *xk = NULL; size_t xkl = 0;
                if (!fido_cbor_dec_text(&d, &xk, &xkl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                if (xkl == 11U && memcmp(xk, "hmac-secret", 11) == 0) {
                    size_t hcnt = 0;
                    if (!fido_cbor_dec_map(&d, &hcnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
                    has_hmac_ext = true;
                    for (size_t t = 0; t < hcnt; t++) {
                        uint64_t hk = 0;
                        if (!fido_cbor_dec_uint(&d, &hk)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                        if (hk == 1ULL) {
                            if (!fido_cbor_dec_item_raw(&d, &hs_ka_raw, &hs_ka_len)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                        } else if (hk == 2ULL) {
                            if (!fido_cbor_dec_bytes(&d, &hs_salt_enc, &hs_salt_enc_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
                        } else if (hk == 3ULL) {
                            if (!fido_cbor_dec_bytes(&d, &hs_salt_auth, &hs_salt_auth_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
                        } else if (hk == 4ULL) {
                            uint64_t hp = 0;
                            if (!fido_cbor_dec_uint(&d, &hp) || hp != 1ULL) { resp[0] = CTAP1_ERR_INVALID_PARAMETER; return 1; }
                        } else {
                            if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                        }
                    }
                } else {
                    if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                }
            }
            break;
        }
        case 5: {
            size_t ocnt = 0;
            if (!fido_cbor_dec_map(&d, &ocnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            for (size_t j = 0; j < ocnt; j++) {
                const char *ok = NULL; size_t okl = 0;
                bool bv = false;
                if (!fido_cbor_dec_text(&d, &ok, &okl) || !fido_cbor_dec_bool(&d, &bv)) {
                    resp[0] = CTAP2_ERR_INVALID_CBOR; return 1;
                }
                if (okl == 2U && memcmp(ok, "up", 2) == 0) opt_up = bv;
                else if (okl == 2U && memcmp(ok, "uv", 2) == 0) opt_uv = bv;
            }
            break;
        }
        case 6:
            if (!fido_cbor_dec_bytes(&d, &pin_auth, &pin_auth_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 7:
            if (!fido_cbor_dec_uint(&d, &pin_proto)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        default:
            if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        }
    }

    if (!rp_id[0] || !cdh) {
        resp[0] = CTAP2_ERR_MISSING_PARAMETER;
        return 1;
    }

    bool uv_done = false;
    if (pin_auth) {
        if (pin_proto != 1ULL || pin_auth_len != 16U || !ctx->pin_token_valid ||
            !verify_hmac_left16(ctx->pin_token, cdh, 32U, NULL, 0, pin_auth)) {
            resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
            return 1;
        }
        uv_done = true;
    } else if (!ctx->vault || !ctx->vault->unlocked || opt_uv) {
        resp[0] = CTAP2_ERR_PIN_REQUIRED;
        return 1;
    }

    if (!ctx->vault || !ctx->vault->unlocked) {
        resp[0] = CTAP2_ERR_PIN_REQUIRED;
        return 1;
    }

    uint8_t rp_hash[32];
    (void)mbedtls_sha256_ret((const uint8_t *)rp_id, strlen(rp_id), rp_hash, 0);

    ctx->ga_total = 0;
    ctx->ga_next_idx = 0;
    ctx->ga_has_hmac = false;
    ctx->ga_hmac_salt_len = 0;
    mbedtls_platform_zeroize(ctx->ga_hmac_shared, sizeof(ctx->ga_hmac_shared));
    mbedtls_platform_zeroize(ctx->ga_hmac_salts, sizeof(ctx->ga_hmac_salts));

    if (has_hmac_ext) {
        if (!hs_ka_raw || !hs_salt_enc || !hs_salt_auth ||
            (hs_salt_enc_len != 32U && hs_salt_enc_len != 64U) || hs_salt_auth_len != 16U) {
            resp[0] = CTAP2_ERR_MISSING_PARAMETER;
            return 1;
        }
        uint8_t peer_x[32], peer_y[32], shared[32];
        if (!ctx->ecdh_ready ||
            !decode_cose_p256_key(hs_ka_raw, hs_ka_len, peer_x, peer_y) ||
            !compute_pin_shared_secret(ctx, peer_x, peer_y, shared)) {
            resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
            return 1;
        }
        if (!verify_hmac_left16(shared, hs_salt_enc, hs_salt_enc_len, NULL, 0, hs_salt_auth)) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
            return 1;
        }
        if (!aes256_cbc_zero_iv(false, shared, hs_salt_enc, ctx->ga_hmac_salts, hs_salt_enc_len)) {
            mbedtls_platform_zeroize(shared, sizeof(shared));
            resp[0] = CTAP1_ERR_INVALID_PARAMETER;
            return 1;
        }
        memcpy(ctx->ga_hmac_shared, shared, 32);
        ctx->ga_hmac_salt_len = hs_salt_enc_len;
        ctx->ga_has_hmac = true;
        mbedtls_platform_zeroize(shared, sizeof(shared));
    }

    bool blocked_by_cred_protect = false;

    if (allow_raw && allow_len > 0U) {
        fido_cbor_dec_t ad;
        fido_cbor_dec_init(&ad, allow_raw, allow_len);
        size_t acnt = 0;
        if (!fido_cbor_dec_array(&ad, &acnt)) {
            resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            return 1;
        }
        for (size_t i = 0; i < acnt && ctx->ga_total < (int)FIDO_VAULT_MAX_RK; i++) {
            size_t dcnt = 0;
            if (!fido_cbor_dec_map(&ad, &dcnt)) break;
            for (size_t j = 0; j < dcnt; j++) {
                const char *dk = NULL; size_t dkl = 0;
                if (!fido_cbor_dec_text(&ad, &dk, &dkl)) break;
                if (dkl == 2U && memcmp(dk, "id", 2) == 0) {
                    const uint8_t *cidp = NULL; size_t cidl = 0;
                    if (fido_cbor_dec_bytes(&ad, &cidp, &cidl) && cidl == FIDO_CRED_ID_LEN) {
                        fido_ga_candidate_t *cnd = &ctx->ga_cands[ctx->ga_total];
                        memset(cnd, 0, sizeof(*cnd));
                        if (fido_vault_unwrap_cred_id(ctx->vault, rp_hash, cidp, cidl, cnd->nonce) == FIDO_OK) {
                            uint8_t cp = FIDO_CRED_PROTECT_OPTIONAL;
                            for (uint8_t rki = 0; rki < ctx->vault->plain.rk_count; rki++) {
                                const fido_rk_entry_t *rk = &ctx->vault->plain.rk[rki];
                                if (memcmp(rk->rp_id_hash, rp_hash, 32) == 0 &&
                                    ct_eq(rk->cred_nonce, cnd->nonce, 32)) {
                                    cp = rk->cred_protect ? rk->cred_protect : FIDO_CRED_PROTECT_OPTIONAL;
                                    break;
                                }
                            }
                            if (cp == FIDO_CRED_PROTECT_REQUIRED && !uv_done) {
                                blocked_by_cred_protect = true;
                                mbedtls_platform_zeroize(cnd, sizeof(*cnd));
                            } else {
                                memcpy(cnd->cid, cidp, FIDO_CRED_ID_LEN);
                                cnd->has_user = false;
                                cnd->cred_protect = cp;
                                ctx->ga_total++;
                            }
                        }
                    }
                } else {
                    (void)fido_cbor_dec_skip(&ad);
                }
            }
        }
    } else {
        /* Discoverable Passkeys lookup by rpIdHash */
        int idxs[FIDO_VAULT_MAX_RK];
        int found = fido_vault_find_rks_by_rp(ctx->vault, rp_hash, idxs, (int)FIDO_VAULT_MAX_RK);
        for (int i = 0; i < found; i++) {
            const fido_rk_entry_t *rk = &ctx->vault->plain.rk[idxs[i]];
            uint8_t cp = rk->cred_protect ? rk->cred_protect : FIDO_CRED_PROTECT_OPTIONAL;
            if ((cp == FIDO_CRED_PROTECT_OPTIONAL_WITH_LIST || cp == FIDO_CRED_PROTECT_REQUIRED) && !uv_done) {
                blocked_by_cred_protect = true;
                continue;
            }
            fido_ga_candidate_t *cnd = &ctx->ga_cands[ctx->ga_total];
            memset(cnd, 0, sizeof(*cnd));
            if (fido_vault_wrap_cred_id(ctx->vault, rp_hash, rk->cred_nonce, cnd->cid) == FIDO_OK) {
                memcpy(cnd->nonce, rk->cred_nonce, 32);
                cnd->has_user = true;
                cnd->cred_protect = cp;
                memcpy(cnd->user_id, rk->user_id, rk->user_id_len);
                cnd->user_id_len = rk->user_id_len;
                snprintf(cnd->user_name, sizeof(cnd->user_name), "%s", rk->user_name);
                snprintf(cnd->user_display, sizeof(cnd->user_display), "%s", rk->user_display);
                ctx->ga_total++;
            }
        }
    }

    if (ctx->ga_total == 0) {
        resp[0] = blocked_by_cred_protect ? CTAP2_ERR_PIN_REQUIRED : CTAP2_ERR_NO_CREDENTIALS;
        return 1;
    }

    if (opt_up) {
        const fido_ga_candidate_t *c0 = &ctx->ga_cands[0];
        fido_confirm_res_t cres = ask_user_confirm(ctx, FIDO_CONFIRM_GET_ASSERT,
                                                   rp_id,
                                                   c0->has_user ? c0->user_name : "",
                                                   c0->has_user ? c0->user_display : "",
                                                   c0->has_user, uv_done);
        if (cres == FIDO_CONFIRM_DENY)    { ctx->ga_total = 0; resp[0] = CTAP2_ERR_OPERATION_DENIED; return 1; }
        if (cres == FIDO_CONFIRM_TIMEOUT) { ctx->ga_total = 0; resp[0] = CTAP2_ERR_USER_ACTION_TIMEOUT; return 1; }
    }

    memcpy(ctx->ga_rp_hash, rp_hash, 32);
    memcpy(ctx->ga_cdh, cdh, 32);
    ctx->ga_uv = uv_done;
    ctx->ga_next_idx = 1;

    return emit_assertion_response(ctx, &ctx->ga_cands[0], rp_hash, cdh,
                                   uv_done, opt_up, ctx->ga_total, resp, cap);
}

static size_t handle_get_next_assertion(fido_ctap_t *ctx, uint8_t *resp, size_t cap)
{
    if (!ctx->vault || !ctx->vault->unlocked || ctx->ga_next_idx <= 0 || ctx->ga_next_idx >= ctx->ga_total) {
        resp[0] = CTAP2_ERR_NO_CREDENTIALS;
        return 1;
    }
    int idx = ctx->ga_next_idx++;
    return emit_assertion_response(ctx, &ctx->ga_cands[idx],
                                   ctx->ga_rp_hash, ctx->ga_cdh,
                                   ctx->ga_uv, true, 0, resp, cap);
}

static size_t emit_cm_cred_response(fido_ctap_t *ctx, const fido_rk_entry_t *rk,
                                    int total_creds_field, uint8_t *resp, size_t cap)
{
    uint8_t cid[FIDO_CRED_ID_LEN], pub_x[32], pub_y[32];
    if (fido_vault_wrap_cred_id(ctx->vault, rk->rp_id_hash, rk->cred_nonce, cid) != FIDO_OK ||
        fido_vault_derive_p256(ctx->vault, rk->rp_id_hash, rk->cred_nonce, NULL, pub_x, pub_y) != FIDO_OK) {
        resp[0] = CTAP2_ERR_OPERATION_DENIED;
        return 1;
    }

    size_t fields = 4U + (total_creds_field > 0 ? 1U : 0U);
    resp[0] = CTAP2_OK;
    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, resp + 1, cap - 1U);
    fido_cbor_enc_map(&e, fields);

    /* 6: user */
    fido_cbor_enc_uint(&e, 6);
    size_t ufields = 1U + (rk->user_name[0] ? 1U : 0U) + (rk->user_display[0] ? 1U : 0U);
    fido_cbor_enc_map(&e, ufields);
    fido_cbor_enc_text(&e, "id");
    fido_cbor_enc_bytes(&e, rk->user_id, rk->user_id_len);
    if (rk->user_name[0]) {
        fido_cbor_enc_text(&e, "name");
        fido_cbor_enc_text(&e, rk->user_name);
    }
    if (rk->user_display[0]) {
        fido_cbor_enc_text(&e, "displayName");
        fido_cbor_enc_text(&e, rk->user_display);
    }

    /* 7: credentialID */
    fido_cbor_enc_uint(&e, 7);
    fido_cbor_enc_map(&e, 2);
    fido_cbor_enc_text(&e, "id");   fido_cbor_enc_bytes(&e, cid, FIDO_CRED_ID_LEN);
    fido_cbor_enc_text(&e, "type"); fido_cbor_enc_text(&e, "public-key");

    /* 8: publicKey */
    fido_cbor_enc_uint(&e, 8);
    encode_cose_p256_key(&e, -7, pub_x, pub_y);

    /* 9: totalCredentials (only on enumerateCredentialsBegin) */
    if (total_creds_field > 0) {
        fido_cbor_enc_uint(&e, 9);
        fido_cbor_enc_uint(&e, (uint64_t)total_creds_field);
    }

    /* 10: credProtect */
    fido_cbor_enc_uint(&e, 10);
    fido_cbor_enc_uint(&e, rk->cred_protect ? rk->cred_protect : FIDO_CRED_PROTECT_OPTIONAL);

    if (e.err) {
        resp[0] = CTAP1_ERR_INVALID_LENGTH;
        return 1;
    }
    return 1U + e.len;
}

static size_t handle_cred_mgmt(fido_ctap_t *ctx, const uint8_t *req, size_t req_len,
                               uint8_t *resp, size_t cap)
{
    fido_cbor_dec_t d;
    fido_cbor_dec_init(&d, req, req_len);
    size_t mcnt = 0;
    if (!fido_cbor_dec_map(&d, &mcnt)) {
        resp[0] = CTAP2_ERR_INVALID_CBOR;
        return 1;
    }

    uint64_t sub_cmd = 0, pin_proto = 0;
    const uint8_t *params_raw = NULL; size_t params_len = 0;
    const uint8_t *pin_auth = NULL; size_t pin_auth_len = 0;

    for (size_t i = 0; i < mcnt; i++) {
        uint64_t k = 0;
        if (!fido_cbor_dec_uint(&d, &k)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
        switch (k) {
        case 1:
            if (!fido_cbor_dec_uint(&d, &sub_cmd)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 2:
            if (!fido_cbor_dec_item_raw(&d, &params_raw, &params_len)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        case 3:
            if (!fido_cbor_dec_uint(&d, &pin_proto)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        case 4:
            if (!fido_cbor_dec_bytes(&d, &pin_auth, &pin_auth_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
            break;
        default:
            if (!fido_cbor_dec_skip(&d)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            break;
        }
    }

    if (!ctx->vault || !ctx->vault->unlocked) {
        resp[0] = CTAP2_ERR_PIN_REQUIRED;
        return 1;
    }

    bool need_auth = (sub_cmd == 1ULL || sub_cmd == 2ULL || sub_cmd == 4ULL || sub_cmd == 6ULL);
    if (need_auth || pin_auth != NULL) {
        uint8_t sub_b = (uint8_t)sub_cmd;
        if (pin_proto != 1ULL || !pin_auth || pin_auth_len != 16U || !ctx->pin_token_valid ||
            !verify_hmac_left16(ctx->pin_token, &sub_b, 1U, params_raw, params_len, pin_auth)) {
            resp[0] = CTAP2_ERR_PIN_AUTH_INVALID;
            return 1;
        }
    }

    fido_cbor_enc_t e;
    fido_cbor_enc_init(&e, resp + 1, cap - 1U);

    if (sub_cmd == 1ULL) {
        /* 0x01 getCredsMetadata */
        uint8_t cur = ctx->vault->plain.rk_count;
        uint8_t rem = (cur < FIDO_VAULT_MAX_RK) ? (uint8_t)(FIDO_VAULT_MAX_RK - cur) : 0U;
        resp[0] = CTAP2_OK;
        fido_cbor_enc_map(&e, 2);
        fido_cbor_enc_uint(&e, 1); fido_cbor_enc_uint(&e, cur);
        fido_cbor_enc_uint(&e, 2); fido_cbor_enc_uint(&e, rem);
        return e.err ? 1U : (1U + e.len);
    }

    if (sub_cmd == 2ULL) {
        /* 0x02 enumerateRPsBegin */
        ctx->cm_rp_total = 0;
        ctx->cm_rp_next = 0;
        for (uint8_t i = 0; i < ctx->vault->plain.rk_count; i++) {
            const fido_rk_entry_t *rk = &ctx->vault->plain.rk[i];
            bool dup = false;
            for (int j = 0; j < ctx->cm_rp_total; j++) {
                if (memcmp(ctx->cm_rps[j].rp_id_hash, rk->rp_id_hash, 32) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup && ctx->cm_rp_total < (int)FIDO_VAULT_MAX_RK) {
                snprintf(ctx->cm_rps[ctx->cm_rp_total].rp_id, sizeof(ctx->cm_rps[0].rp_id), "%s", rk->rp_id);
                memcpy(ctx->cm_rps[ctx->cm_rp_total].rp_id_hash, rk->rp_id_hash, 32);
                ctx->cm_rp_total++;
            }
        }
        if (ctx->cm_rp_total == 0) {
            resp[0] = CTAP2_ERR_NO_CREDENTIALS;
            return 1;
        }
        ctx->cm_rp_next = 1;
        resp[0] = CTAP2_OK;
        fido_cbor_enc_map(&e, 3);
        fido_cbor_enc_uint(&e, 3);
        fido_cbor_enc_map(&e, 1);
        fido_cbor_enc_text(&e, "id"); fido_cbor_enc_text(&e, ctx->cm_rps[0].rp_id);
        fido_cbor_enc_uint(&e, 4); fido_cbor_enc_bytes(&e, ctx->cm_rps[0].rp_id_hash, 32);
        fido_cbor_enc_uint(&e, 5); fido_cbor_enc_uint(&e, (uint64_t)ctx->cm_rp_total);
        return e.err ? 1U : (1U + e.len);
    }

    if (sub_cmd == 3ULL) {
        /* 0x03 enumerateRPsGetNextRP */
        if (ctx->cm_rp_next <= 0 || ctx->cm_rp_next >= ctx->cm_rp_total) {
            resp[0] = CTAP2_ERR_NO_CREDENTIALS;
            return 1;
        }
        const fido_cm_rp_t *rp = &ctx->cm_rps[ctx->cm_rp_next++];
        resp[0] = CTAP2_OK;
        fido_cbor_enc_map(&e, 2);
        fido_cbor_enc_uint(&e, 3);
        fido_cbor_enc_map(&e, 1);
        fido_cbor_enc_text(&e, "id"); fido_cbor_enc_text(&e, rp->rp_id);
        fido_cbor_enc_uint(&e, 4); fido_cbor_enc_bytes(&e, rp->rp_id_hash, 32);
        return e.err ? 1U : (1U + e.len);
    }

    if (sub_cmd == 4ULL) {
        /* 0x04 enumerateCredentialsBegin */
        if (!params_raw || params_len == 0U) {
            resp[0] = CTAP2_ERR_MISSING_PARAMETER;
            return 1;
        }
        const uint8_t *rp_hash = NULL; size_t rp_hash_len = 0;
        fido_cbor_dec_t pd;
        fido_cbor_dec_init(&pd, params_raw, params_len);
        size_t pcnt = 0;
        if (!fido_cbor_dec_map(&pd, &pcnt)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
        for (size_t i = 0; i < pcnt; i++) {
            uint64_t pk = 0;
            if (!fido_cbor_dec_uint(&pd, &pk)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            if (pk == 1ULL) {
                if (!fido_cbor_dec_bytes(&pd, &rp_hash, &rp_hash_len) || rp_hash_len != 32U) {
                    resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1;
                }
            } else {
                if (!fido_cbor_dec_skip(&pd)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            }
        }
        if (!rp_hash) { resp[0] = CTAP2_ERR_MISSING_PARAMETER; return 1; }

        int idxs[FIDO_VAULT_MAX_RK];
        int found = fido_vault_find_rks_by_rp(ctx->vault, rp_hash, idxs, (int)FIDO_VAULT_MAX_RK);
        ctx->cm_cred_total = found;
        ctx->cm_cred_next = 0;
        if (found == 0) {
            resp[0] = CTAP2_ERR_NO_CREDENTIALS;
            return 1;
        }
        for (int i = 0; i < found; i++) {
            ctx->cm_creds[i] = ctx->vault->plain.rk[idxs[i]];
        }
        ctx->cm_cred_next = 1;
        return emit_cm_cred_response(ctx, &ctx->cm_creds[0], ctx->cm_cred_total, resp, cap);
    }

    if (sub_cmd == 5ULL) {
        /* 0x05 enumerateCredentialsGetNextCredential */
        if (ctx->cm_cred_next <= 0 || ctx->cm_cred_next >= ctx->cm_cred_total) {
            resp[0] = CTAP2_ERR_NO_CREDENTIALS;
            return 1;
        }
        return emit_cm_cred_response(ctx, &ctx->cm_creds[ctx->cm_cred_next++], 0, resp, cap);
    }

    if (sub_cmd == 6ULL) {
        /* 0x06 deleteCredential */
        if (!params_raw || params_len == 0U) {
            resp[0] = CTAP2_ERR_MISSING_PARAMETER;
            return 1;
        }
        const uint8_t *cid = NULL; size_t cid_len = 0;
        fido_cbor_dec_t pd;
        fido_cbor_dec_init(&pd, params_raw, params_len);
        size_t pcnt = 0;
        if (!fido_cbor_dec_map(&pd, &pcnt)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
        for (size_t i = 0; i < pcnt; i++) {
            uint64_t pk = 0;
            if (!fido_cbor_dec_uint(&pd, &pk)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            if (pk == 2ULL) {
                size_t dcnt = 0;
                if (!fido_cbor_dec_map(&pd, &dcnt)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
                for (size_t j = 0; j < dcnt; j++) {
                    const char *dk = NULL; size_t dkl = 0;
                    if (!fido_cbor_dec_text(&pd, &dk, &dkl)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                    if (dkl == 2U && memcmp(dk, "id", 2) == 0) {
                        if (!fido_cbor_dec_bytes(&pd, &cid, &cid_len)) { resp[0] = CTAP2_ERR_CBOR_UNEXPECTED_TYPE; return 1; }
                    } else {
                        if (!fido_cbor_dec_skip(&pd)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
                    }
                }
            } else {
                if (!fido_cbor_dec_skip(&pd)) { resp[0] = CTAP2_ERR_INVALID_CBOR; return 1; }
            }
        }
        if (!cid || cid_len != FIDO_CRED_ID_LEN) {
            resp[0] = CTAP2_ERR_NO_CREDENTIALS;
            return 1;
        }
        uint8_t tmp_nonce[32];
        for (uint8_t i = 0; i < ctx->vault->plain.rk_count; i++) {
            const fido_rk_entry_t *rk = &ctx->vault->plain.rk[i];
            if (fido_vault_unwrap_cred_id(ctx->vault, rk->rp_id_hash, cid, cid_len, tmp_nonce) == FIDO_OK &&
                ct_eq(tmp_nonce, rk->cred_nonce, 32)) {
                mbedtls_platform_zeroize(tmp_nonce, sizeof(tmp_nonce));
                int drc = fido_vault_del_rk(ctx->vault, i);
                resp[0] = (drc == FIDO_OK) ? CTAP2_OK : CTAP2_ERR_OPERATION_DENIED;
                return 1;
            }
        }
        mbedtls_platform_zeroize(tmp_nonce, sizeof(tmp_nonce));
        resp[0] = CTAP2_ERR_NO_CREDENTIALS;
        return 1;
    }

    resp[0] = CTAP1_ERR_INVALID_PARAMETER;
    return 1;
}

static size_t handle_reset(fido_ctap_t *ctx, uint8_t *resp)
{
    fido_confirm_res_t cres = ask_user_confirm(ctx, FIDO_CONFIRM_RESET, "RESET ALL KEYS", "", "", false, false);
    if (cres == FIDO_CONFIRM_DENY)    { resp[0] = CTAP2_ERR_OPERATION_DENIED; return 1; }
    if (cres == FIDO_CONFIRM_TIMEOUT) { resp[0] = CTAP2_ERR_USER_ACTION_TIMEOUT; return 1; }
    (void)fido_vault_wipe(ctx->vault, ctx->vault_path);
    ctx->pin_token_valid = false;
    ctx->ecdh_ready = false;
    ctx->ga_total = 0;
    ctx->ga_next_idx = 0;
    ctx->ga_has_hmac = false;
    ctx->cm_rp_total = 0;
    ctx->cm_cred_total = 0;
    mbedtls_platform_zeroize(ctx->pin_token, sizeof(ctx->pin_token));
    mbedtls_platform_zeroize(ctx->ecdh_priv, sizeof(ctx->ecdh_priv));
    mbedtls_platform_zeroize(ctx->ga_hmac_shared, sizeof(ctx->ga_hmac_shared));
    mbedtls_platform_zeroize(ctx->ga_hmac_salts, sizeof(ctx->ga_hmac_salts));
    mbedtls_platform_zeroize(ctx->cm_creds, sizeof(ctx->cm_creds));
    resp[0] = CTAP2_OK;
    return 1;
}

static size_t handle_selection(fido_ctap_t *ctx, uint8_t *resp)
{
    fido_confirm_res_t cres = ask_user_confirm(ctx, FIDO_CONFIRM_SELECTION, "ArkEPass Key", "", "", false, false);
    if (cres == FIDO_CONFIRM_DENY)    { resp[0] = CTAP2_ERR_OPERATION_DENIED; return 1; }
    if (cres == FIDO_CONFIRM_TIMEOUT) { resp[0] = CTAP2_ERR_USER_ACTION_TIMEOUT; return 1; }
    resp[0] = CTAP2_OK;
    return 1;
}

static void dispatch_cbor(fido_ctap_t *ctx, uint32_t cid, const uint8_t *req, size_t len)
{
    if (len == 0U) {
        uint8_t st = CTAP1_ERR_INVALID_COMMAND;
        hid_send_msg(ctx, cid, FIDO_HID_CMD_CBOR, &st, 1);
        return;
    }
    uint8_t cmd = req[0];
    const uint8_t *body = req + 1;
    size_t blen = len - 1U;
    size_t rlen = 1;

    switch (cmd) {
    case CTAP2_CMD_GET_INFO:
        rlen = handle_get_info(ctx, ctx->tx_buf, sizeof(ctx->tx_buf));
        break;
    case CTAP2_CMD_CLIENT_PIN:
        rlen = handle_client_pin(ctx, body, blen, ctx->tx_buf, sizeof(ctx->tx_buf));
        break;
    case CTAP2_CMD_MAKE_CREDENTIAL:
        rlen = handle_make_credential(ctx, body, blen, ctx->tx_buf, sizeof(ctx->tx_buf));
        break;
    case CTAP2_CMD_GET_ASSERTION:
        rlen = handle_get_assertion(ctx, body, blen, ctx->tx_buf, sizeof(ctx->tx_buf));
        break;
    case CTAP2_CMD_GET_NEXT_ASSERTION:
        rlen = handle_get_next_assertion(ctx, ctx->tx_buf, sizeof(ctx->tx_buf));
        break;
    case CTAP2_CMD_CRED_MGMT:
    case CTAP2_CMD_CRED_MGMT_PREVIEW:
        rlen = handle_cred_mgmt(ctx, body, blen, ctx->tx_buf, sizeof(ctx->tx_buf));
        break;
    case CTAP2_CMD_RESET:
        rlen = handle_reset(ctx, ctx->tx_buf);
        break;
    case CTAP2_CMD_SELECTION:
        rlen = handle_selection(ctx, ctx->tx_buf);
        break;
    default:
        ctx->tx_buf[0] = CTAP1_ERR_INVALID_COMMAND;
        rlen = 1;
        break;
    }
    hid_send_msg(ctx, cid, FIDO_HID_CMD_CBOR, ctx->tx_buf, rlen);
}

/* ---- U2F / CTAP1 (CTAPHID_MSG) ---- */

static size_t asn1_put_tlv(uint8_t *dst, uint8_t tag, const uint8_t *val, size_t vlen)
{
    size_t pos = 0;
    dst[pos++] = tag;
    if (vlen < 128U) {
        dst[pos++] = (uint8_t)vlen;
    } else if (vlen < 256U) {
        dst[pos++] = 0x81U;
        dst[pos++] = (uint8_t)vlen;
    } else {
        dst[pos++] = 0x82U;
        dst[pos++] = (uint8_t)(vlen >> 8);
        dst[pos++] = (uint8_t)vlen;
    }
    if (vlen > 0U && val) memcpy(dst + pos, val, vlen);
    return pos + vlen;
}

/* Build a minimal standards-compliant self-signed X.509 v3 DER certificate for U2F attestation */
static size_t build_u2f_self_cert(const fido_vault_t *vault,
                                  const uint8_t app_param[32], const uint8_t nonce[32],
                                  const uint8_t pub65[65], uint8_t *out, size_t cap)
{
    static const uint8_t k_ver[] = { 0xA0, 0x03, 0x02, 0x01, 0x02 }; /* v3 */
    static const uint8_t k_ser[] = { 0x02, 0x01, 0x01 };
    static const uint8_t k_sigalg[] = {
        0x30, 0x0A, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02 /* ecdsa-with-SHA256 */
    };
    static const uint8_t k_name[] = {
        0x30, 0x17, 0x31, 0x15, 0x30, 0x13, 0x06, 0x03, 0x55, 0x04, 0x03,
        0x0C, 0x0C, 'A', 'r', 'k', 'E', 'P', 'a', 's', 's', ' ', 'U', '2', 'F'
    };
    static const uint8_t k_val[] = {
        0x30, 0x1E,
        0x17, 0x0D, '2','6','0','1','0','1','0','0','0','0','0','0','Z',
        0x17, 0x0D, '4','9','1','2','3','1','2','3','5','9','5','9','Z'
    };
    static const uint8_t k_spki_alg[] = {
        0x30, 0x13,
        0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01, /* ecPublicKey */
        0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 /* prime256v1 */
    };

    uint8_t bitstr[68];
    bitstr[0] = 0x03; bitstr[1] = 66; bitstr[2] = 0x00;
    memcpy(bitstr + 3, pub65, 65);

    uint8_t spki_in[96];
    memcpy(spki_in, k_spki_alg, sizeof(k_spki_alg));
    memcpy(spki_in + sizeof(k_spki_alg), bitstr, 68);
    uint8_t spki[104];
    size_t spki_len = asn1_put_tlv(spki, 0x30, spki_in, sizeof(k_spki_alg) + 68U);

    uint8_t tbs_body[256];
    size_t p = 0;
    memcpy(tbs_body + p, k_ver, sizeof(k_ver)); p += sizeof(k_ver);
    memcpy(tbs_body + p, k_ser, sizeof(k_ser)); p += sizeof(k_ser);
    memcpy(tbs_body + p, k_sigalg, sizeof(k_sigalg)); p += sizeof(k_sigalg);
    memcpy(tbs_body + p, k_name, sizeof(k_name)); p += sizeof(k_name);
    memcpy(tbs_body + p, k_val, sizeof(k_val)); p += sizeof(k_val);
    memcpy(tbs_body + p, k_name, sizeof(k_name)); p += sizeof(k_name);
    memcpy(tbs_body + p, spki, spki_len); p += spki_len;

    uint8_t tbs[264];
    size_t tbs_len = asn1_put_tlv(tbs, 0x30, tbs_body, p);

    uint8_t digest[32];
    (void)mbedtls_sha256_ret(tbs, tbs_len, digest, 0);
    uint8_t sig_der[80];
    size_t sig_len = sizeof(sig_der);
    if (fido_vault_sign_p256_der(vault, app_param, nonce, digest, sig_der, &sig_len) != FIDO_OK) {
        return 0;
    }

    uint8_t sig_bs[84];
    sig_bs[0] = 0x00;
    memcpy(sig_bs + 1, sig_der, sig_len);
    uint8_t sig_tlv[88];
    size_t sig_tlv_len = asn1_put_tlv(sig_tlv, 0x03, sig_bs, 1U + sig_len);

    uint8_t cert_body[400];
    size_t cp = 0;
    memcpy(cert_body + cp, tbs, tbs_len); cp += tbs_len;
    memcpy(cert_body + cp, k_sigalg, sizeof(k_sigalg)); cp += sizeof(k_sigalg);
    memcpy(cert_body + cp, sig_tlv, sig_tlv_len); cp += sig_tlv_len;

    if (cp + 4U > cap) return 0;
    return asn1_put_tlv(out, 0x30, cert_body, cp);
}

static void dispatch_u2f_msg(fido_ctap_t *ctx, uint32_t cid, const uint8_t *apdu, size_t len)
{
    uint8_t sw[2];
    if (len < 4U) {
        sw[0] = 0x67; sw[1] = 0x00; /* SW_WRONG_LENGTH */
        hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
        return;
    }
    uint8_t ins = apdu[1];
    uint8_t p1  = apdu[2];

    /* Parse ISO 7816-4 short or extended Lc */
    const uint8_t *data = NULL;
    size_t dlen = 0;
    if (len > 4U) {
        if (apdu[4] == 0x00U && len >= 7U) {
            dlen = rd_be16(apdu + 5);
            if (7U + dlen <= len) data = apdu + 7;
        } else {
            dlen = apdu[4];
            if (5U + dlen <= len) data = apdu + 5;
        }
    }

    if (ins == 0x03U) {
        /* U2F_VERSION */
        static const uint8_t ver_resp[] = { 'U', '2', 'F', '_', 'V', '2', 0x90, 0x00 };
        hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, ver_resp, sizeof(ver_resp));
        return;
    }

    if (!ctx->vault || !ctx->vault->unlocked) {
        sw[0] = 0x69; sw[1] = 0x85; /* SW_CONDITIONS_NOT_SATISFIED */
        hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
        return;
    }

    if (ins == 0x01U) {
        /* U2F_REGISTER: challenge[32] || application[32] */
        if (!data || dlen != 64U) {
            sw[0] = 0x67; sw[1] = 0x00;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }
        const uint8_t *chal = data;
        const uint8_t *app  = data + 32;

        if (ask_user_confirm(ctx, FIDO_CONFIRM_U2F_REGISTER, "U2F Register", "", "", false, false) != FIDO_CONFIRM_ACCEPT) {
            sw[0] = 0x69; sw[1] = 0x85;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }

        uint8_t nonce[32], cid_kh[FIDO_CRED_ID_LEN], pub65[65];
        fido_entropy_read(nonce, sizeof(nonce));
        pub65[0] = 0x04U;
        if (fido_vault_wrap_cred_id(ctx->vault, app, nonce, cid_kh) != FIDO_OK ||
            fido_vault_derive_p256(ctx->vault, app, nonce, NULL, pub65 + 1, pub65 + 33) != FIDO_OK) {
            mbedtls_platform_zeroize(nonce, sizeof(nonce));
            sw[0] = 0x6F; sw[1] = 0x00;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }

        uint8_t cert[420];
        size_t cert_len = build_u2f_self_cert(ctx->vault, app, nonce, pub65, cert, sizeof(cert));

        /* U2F register sig over: 0x00 || app(32) || chal(32) || kh(64) || pub65(65) */
        mbedtls_sha256_context sh;
        uint8_t zero = 0x00U, digest[32];
        mbedtls_sha256_init(&sh);
        (void)mbedtls_sha256_starts_ret(&sh, 0);
        (void)mbedtls_sha256_update_ret(&sh, &zero, 1);
        (void)mbedtls_sha256_update_ret(&sh, app, 32);
        (void)mbedtls_sha256_update_ret(&sh, chal, 32);
        (void)mbedtls_sha256_update_ret(&sh, cid_kh, FIDO_CRED_ID_LEN);
        (void)mbedtls_sha256_update_ret(&sh, pub65, 65);
        (void)mbedtls_sha256_finish_ret(&sh, digest);
        mbedtls_sha256_free(&sh);

        uint8_t sig_der[80];
        size_t sig_len = sizeof(sig_der);
        int src = fido_vault_sign_p256_der(ctx->vault, app, nonce, digest, sig_der, &sig_len);
        mbedtls_platform_zeroize(nonce, sizeof(nonce));
        if (src != FIDO_OK || cert_len == 0U) {
            sw[0] = 0x6F; sw[1] = 0x00;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }

        size_t o = 0;
        ctx->tx_buf[o++] = 0x05U;
        memcpy(ctx->tx_buf + o, pub65, 65); o += 65;
        ctx->tx_buf[o++] = (uint8_t)FIDO_CRED_ID_LEN;
        memcpy(ctx->tx_buf + o, cid_kh, FIDO_CRED_ID_LEN); o += FIDO_CRED_ID_LEN;
        memcpy(ctx->tx_buf + o, cert, cert_len); o += cert_len;
        memcpy(ctx->tx_buf + o, sig_der, sig_len); o += sig_len;
        ctx->tx_buf[o++] = 0x90U;
        ctx->tx_buf[o++] = 0x00U;
        hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, ctx->tx_buf, o);
        return;
    }

    if (ins == 0x02U) {
        /* U2F_AUTHENTICATE: challenge[32] || application[32] || khLen(1) || kh[khLen] */
        if (!data || dlen < 65U) {
            sw[0] = 0x67; sw[1] = 0x00;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }
        const uint8_t *chal = data;
        const uint8_t *app  = data + 32;
        size_t kh_len = data[64];
        if (65U + kh_len > dlen) {
            sw[0] = 0x67; sw[1] = 0x00;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }
        uint8_t nonce[32];
        if (fido_vault_unwrap_cred_id(ctx->vault, app, data + 65, kh_len, nonce) != FIDO_OK) {
            sw[0] = 0x6A; sw[1] = 0x80; /* SW_WRONG_DATA (bad key handle) */
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }
        if (p1 == 0x07U) {
            /* check-only: valid key handle -> 0x6985 per U2F spec */
            mbedtls_platform_zeroize(nonce, sizeof(nonce));
            sw[0] = 0x69; sw[1] = 0x85;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }
        if (p1 == 0x03U) {
            if (ask_user_confirm(ctx, FIDO_CONFIRM_U2F_AUTH, "U2F Auth", "", "", false, false) != FIDO_CONFIRM_ACCEPT) {
                mbedtls_platform_zeroize(nonce, sizeof(nonce));
                sw[0] = 0x69; sw[1] = 0x85;
                hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
                return;
            }
        }
        ctx->vault->plain.global_sign_count++;
        uint32_t sc = ctx->vault->plain.global_sign_count;
        (void)fido_vault_save(ctx->vault);

        uint8_t up = 0x01U;
        uint8_t sc_be[4];
        wr_be32(sc_be, sc);

        mbedtls_sha256_context sh;
        uint8_t digest[32];
        mbedtls_sha256_init(&sh);
        (void)mbedtls_sha256_starts_ret(&sh, 0);
        (void)mbedtls_sha256_update_ret(&sh, app, 32);
        (void)mbedtls_sha256_update_ret(&sh, &up, 1);
        (void)mbedtls_sha256_update_ret(&sh, sc_be, 4);
        (void)mbedtls_sha256_update_ret(&sh, chal, 32);
        (void)mbedtls_sha256_finish_ret(&sh, digest);
        mbedtls_sha256_free(&sh);

        uint8_t sig_der[80];
        size_t sig_len = sizeof(sig_der);
        int src = fido_vault_sign_p256_der(ctx->vault, app, nonce, digest, sig_der, &sig_len);
        mbedtls_platform_zeroize(nonce, sizeof(nonce));
        if (src != FIDO_OK) {
            sw[0] = 0x6F; sw[1] = 0x00;
            hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
            return;
        }

        size_t o = 0;
        ctx->tx_buf[o++] = up;
        memcpy(ctx->tx_buf + o, sc_be, 4); o += 4;
        memcpy(ctx->tx_buf + o, sig_der, sig_len); o += sig_len;
        ctx->tx_buf[o++] = 0x90U;
        ctx->tx_buf[o++] = 0x00U;
        hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, ctx->tx_buf, o);
        return;
    }

    sw[0] = 0x6D; sw[1] = 0x00; /* SW_INS_NOT_SUPPORTED */
    hid_send_msg(ctx, cid, FIDO_HID_CMD_MSG, sw, 2);
}

/* ---- CTAPHID Dispatch ---- */

static void dispatch_hid_message(fido_ctap_t *ctx, uint32_t cid, uint8_t cmd,
                                 const uint8_t *payload, size_t len)
{
    ctx->active_cid = cid;

    if (cmd == FIDO_HID_CMD_INIT) {
        if (len != 8U) {
            hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_LEN);
            return;
        }
        uint32_t new_cid = cid;
        if (cid == FIDO_CTAPHID_BROADCAST_CID) {
            new_cid = ctx->next_cid++;
            if (ctx->next_cid == 0U || ctx->next_cid == FIDO_CTAPHID_BROADCAST_CID) {
                ctx->next_cid = 1U;
            }
        }
        uint8_t out[17];
        memcpy(out, payload, 8);
        wr_be32(out + 8, new_cid);
        out[12] = 2U; /* CTAPHID protocol version */
        out[13] = 1U; /* Major device version */
        out[14] = 4U; /* Minor device version */
        out[15] = 0U; /* Build device version */
        out[16] = 0x05U; /* CAP_WINK (0x01) | CAP_CBOR (0x04), CAP_NMSG = 0 (U2F enabled) */
        hid_send_msg(ctx, cid, FIDO_HID_CMD_INIT, out, sizeof(out));
        return;
    }

    if (cid == 0U || cid == FIDO_CTAPHID_BROADCAST_CID) {
        hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_CID);
        return;
    }

    switch (cmd) {
    case FIDO_HID_CMD_PING:
        hid_send_msg(ctx, cid, FIDO_HID_CMD_PING, payload, len);
        break;
    case FIDO_HID_CMD_WINK:
        if (ctx->cb.on_wink) ctx->cb.on_wink(ctx->cb.user);
        hid_send_msg(ctx, cid, FIDO_HID_CMD_WINK, NULL, 0);
        break;
    case FIDO_HID_CMD_CANCEL:
        ctx->rx_active = false;
        break;
    case FIDO_HID_CMD_CBOR:
        dispatch_cbor(ctx, cid, payload, len);
        break;
    case FIDO_HID_CMD_MSG:
        dispatch_u2f_msg(ctx, cid, payload, len);
        break;
    default:
        hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_CMD);
        break;
    }
}

void fido_ctap_init(fido_ctap_t *ctx, fido_vault_t *vault,
                    const char *vault_path, const uint8_t uid16[16],
                    uint32_t kdf_iters,
                    const fido_ctap_callbacks_t *cb)
{
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->vault = vault;
    snprintf(ctx->vault_path, sizeof(ctx->vault_path), "%s",
             (vault_path && vault_path[0]) ? vault_path : FIDO_VAULT_DEFAULT_PATH);
    if (uid16) memcpy(ctx->uid16, uid16, 16);
    ctx->kdf_iters = kdf_iters ? kdf_iters : FIDO_VAULT_DEFAULT_ITERS;
    if (cb) ctx->cb = *cb;
    ctx->next_cid = 0x00010001UL;
}

void fido_ctap_deinit(fido_ctap_t *ctx)
{
    if (!ctx) return;
    mbedtls_platform_zeroize(ctx->ecdh_priv, sizeof(ctx->ecdh_priv));
    mbedtls_platform_zeroize(ctx->pin_token, sizeof(ctx->pin_token));
    mbedtls_platform_zeroize(ctx->ga_hmac_shared, sizeof(ctx->ga_hmac_shared));
    mbedtls_platform_zeroize(ctx->ga_hmac_salts, sizeof(ctx->ga_hmac_salts));
    mbedtls_platform_zeroize(ctx->ga_cands, sizeof(ctx->ga_cands));
    mbedtls_platform_zeroize(ctx->cm_rps, sizeof(ctx->cm_rps));
    mbedtls_platform_zeroize(ctx->cm_creds, sizeof(ctx->cm_creds));
    mbedtls_platform_zeroize(ctx->rx_buf, sizeof(ctx->rx_buf));
    mbedtls_platform_zeroize(ctx->tx_buf, sizeof(ctx->tx_buf));
    ctx->ecdh_ready = false;
    ctx->pin_token_valid = false;
    ctx->ga_has_hmac = false;
    ctx->rx_active = false;
}

void fido_ctap_on_hid_packet(fido_ctap_t *ctx, const uint8_t pkt[FIDO_HID_PACKET_LEN])
{
    if (!ctx || !pkt) return;
    uint32_t cid = rd_be32(pkt);
    uint8_t tag = pkt[4];

    if (cid == 0U) {
        hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_CID);
        return;
    }

    if ((tag & 0x80U) != 0U) {
        /* Initialization packet */
        uint8_t cmd = (uint8_t)(tag & 0x7FU);
        uint16_t bcnt = rd_be16(pkt + 5);

        if (cmd == FIDO_HID_CMD_INIT) {
            /* INIT resets any stale transaction on the same channel */
            if (ctx->rx_active && (ctx->rx_cid == cid || cid == FIDO_CTAPHID_BROADCAST_CID)) {
                ctx->rx_active = false;
            }
            if (bcnt != 8U) {
                hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_LEN);
                return;
            }
            dispatch_hid_message(ctx, cid, cmd, pkt + 7, bcnt);
            return;
        }
        if (cmd == FIDO_HID_CMD_CANCEL) {
            if (ctx->rx_active && ctx->rx_cid == cid) {
                ctx->rx_active = false;
            }
            return;
        }
        if (ctx->rx_active && ctx->rx_cid != cid) {
            hid_send_error(ctx, cid, FIDO_HID_ERR_CHANNEL_BUSY);
            return;
        }
        if (bcnt > FIDO_CTAP_MAX_MSG) {
            ctx->rx_active = false;
            hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_LEN);
            return;
        }
        size_t copy = (bcnt > 57U) ? 57U : bcnt;
        if (copy > 0U) memcpy(ctx->rx_buf, pkt + 7, copy);
        if (copy == bcnt) {
            ctx->rx_active = false;
            dispatch_hid_message(ctx, cid, cmd, ctx->rx_buf, bcnt);
        } else {
            ctx->rx_active = true;
            ctx->rx_cid = cid;
            ctx->rx_cmd = cmd;
            ctx->rx_total = bcnt;
            ctx->rx_got = (uint16_t)copy;
            ctx->rx_next_seq = 0;
            ctx->rx_start_ms = ctap_now_ms(ctx);
        }
    } else {
        /* Continuation packet */
        if (!ctx->rx_active || ctx->rx_cid != cid) {
            return; /* Spurious continuation packet ignored per spec */
        }
        uint8_t seq = tag;
        if (seq != ctx->rx_next_seq) {
            ctx->rx_active = false;
            hid_send_error(ctx, cid, FIDO_HID_ERR_INVALID_SEQ);
            return;
        }
        size_t rem = (size_t)(ctx->rx_total - ctx->rx_got);
        size_t copy = (rem > 59U) ? 59U : rem;
        if (copy > 0U) {
            memcpy(ctx->rx_buf + ctx->rx_got, pkt + 5, copy);
            ctx->rx_got = (uint16_t)(ctx->rx_got + copy);
        }
        ctx->rx_next_seq++;
        if (ctx->rx_got >= ctx->rx_total) {
            uint8_t cmd = ctx->rx_cmd;
            uint16_t total = ctx->rx_total;
            ctx->rx_active = false;
            dispatch_hid_message(ctx, cid, cmd, ctx->rx_buf, total);
        }
    }
}
