#include "fido_vault.h"
#include "fido_argon2.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

#ifdef EPASS_HOST_TEST
#include <sys/stat.h>
#include <time.h>
#else
#include "bsp_lradc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "ff.h"
#include "vfs_storage.h"
#endif

/* ---- Air-Gap Security Lock ---- */

static volatile bool s_fido_sec_lock = false;

void fido_security_lock_set(bool active)
{
    s_fido_sec_lock = active;
}

bool fido_security_lock_is_active(void)
{
    return s_fido_sec_lock;
}

/* ---- Multi-Source Entropy Pool ---- */

static uint8_t  s_entropy_pool[32];
static uint64_t s_entropy_counter = 0;
static bool     s_entropy_seeded = false;

static void entropy_stir(const uint8_t *data, size_t len)
{
    mbedtls_sha256_context ctx;
    uint8_t ctr_le[8];
    s_entropy_counter++;
    for (int i = 0; i < 8; i++) {
        ctr_le[i] = (uint8_t)(s_entropy_counter >> (i * 8));
    }
    mbedtls_sha256_init(&ctx);
    (void)mbedtls_sha256_starts_ret(&ctx, 0);
    (void)mbedtls_sha256_update_ret(&ctx, s_entropy_pool, sizeof(s_entropy_pool));
    (void)mbedtls_sha256_update_ret(&ctx, ctr_le, sizeof(ctr_le));
    if (data && len > 0U) {
        (void)mbedtls_sha256_update_ret(&ctx, data, len);
    }
    (void)mbedtls_sha256_finish_ret(&ctx, s_entropy_pool);
    mbedtls_sha256_free(&ctx);
}

static void entropy_harvest_platform(void)
{
    uint8_t raw[64];
    size_t pos = 0;
    memset(raw, 0, sizeof(raw));

#ifdef EPASS_HOST_TEST
    FILE *uf = fopen("/dev/urandom", "rb");
    if (uf) {
        size_t nr = fread(raw, 1, 32, uf);
        fclose(uf);
        pos += nr;
    }
    uint64_t t1 = (uint64_t)time(NULL);
    uint64_t t2 = (uint64_t)clock();
    memcpy(raw + 32, &t1, sizeof(t1));
    memcpy(raw + 40, &t2, sizeof(t2));
    uintptr_t sp = (uintptr_t)&raw[0];
    memcpy(raw + 48, &sp, sizeof(sp) < 16 ? sizeof(sp) : 16);
    pos = sizeof(raw);
#else
    uint64_t us = bsp_timer_get_us64();
    uint32_t lradc = bsp_lradc_read_raw();
    int gpadc = bsp_gpadc_read_battery_raw();
    uint8_t uid[16];
    memset(uid, 0, sizeof(uid));
    if (!s_entropy_seeded) {
        (void)bsp_spinand_get_unique_id(uid);
    }
    memcpy(raw + pos, &us, sizeof(us)); pos += sizeof(us);
    memcpy(raw + pos, &lradc, sizeof(lradc)); pos += sizeof(lradc);
    memcpy(raw + pos, &gpadc, sizeof(gpadc)); pos += sizeof(gpadc);
    memcpy(raw + pos, uid, sizeof(uid)); pos += sizeof(uid);
    uint64_t us2 = bsp_timer_get_us64();
    memcpy(raw + pos, &us2, sizeof(us2)); pos += sizeof(us2);
#endif
    s_entropy_seeded = true;
    entropy_stir(raw, pos);
    mbedtls_platform_zeroize(raw, sizeof(raw));
}

void fido_entropy_mix(const uint8_t *data, size_t len)
{
    if (!data || len == 0U) return;
    entropy_stir(data, len);
}

void fido_entropy_read(uint8_t *out, size_t len)
{
    if (!out || len == 0U) return;
    entropy_harvest_platform();

    size_t off = 0;
    uint8_t block[32];
    while (off < len) {
        uint8_t tag[8];
        s_entropy_counter++;
        for (int i = 0; i < 8; i++) {
            tag[i] = (uint8_t)(s_entropy_counter >> (i * 8));
        }
        mbedtls_sha256_context ctx;
        mbedtls_sha256_init(&ctx);
        (void)mbedtls_sha256_starts_ret(&ctx, 0);
        (void)mbedtls_sha256_update_ret(&ctx, s_entropy_pool, sizeof(s_entropy_pool));
        (void)mbedtls_sha256_update_ret(&ctx, (const uint8_t *)"FIDO-OUT", 8);
        (void)mbedtls_sha256_update_ret(&ctx, tag, sizeof(tag));
        (void)mbedtls_sha256_finish_ret(&ctx, block);
        mbedtls_sha256_free(&ctx);

        /* Forward-secrecy ratchet */
        entropy_stir(block, 16);

        size_t chunk = len - off;
        if (chunk > sizeof(block)) chunk = sizeof(block);
        memcpy(out + off, block, chunk);
        off += chunk;
    }
    mbedtls_platform_zeroize(block, sizeof(block));
}

/* Provided for mbedTLS MBEDTLS_ENTROPY_HARDWARE_ALT in epass-rtos.elf & host tests.
 * Marked weak so static-linked Lite builds that carry bambu_panel_rtos.c do not collide. */
__attribute__((weak))
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    if (!output || !olen) return -1;
    fido_entropy_read(output, len);
    *olen = len;
    return 0;
}

static int fido_rng_cb(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    fido_entropy_read(buf, len);
    return 0;
}

/* ---- Constant-time compare ---- */

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

/* ---- RFC 5869 HKDF-SHA256 ---- */

int fido_hkdf_sha256(const uint8_t *salt, size_t salt_len,
                     const uint8_t *ikm, size_t ikm_len,
                     const uint8_t *info, size_t info_len,
                     uint8_t *okm, size_t okm_len)
{
    if (!ikm || !okm || okm_len == 0U || okm_len > 255U * 32U) {
        return FIDO_ERR_INVALID;
    }
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return FIDO_ERR_CRYPTO;

    uint8_t zero_salt[32];
    memset(zero_salt, 0, sizeof(zero_salt));
    if (!salt || salt_len == 0U) {
        salt = zero_salt;
        salt_len = sizeof(zero_salt);
    }

    uint8_t prk[32];
    int rc = mbedtls_md_hmac(md, salt, salt_len, ikm, ikm_len, prk);
    if (rc != 0) {
        mbedtls_platform_zeroize(prk, sizeof(prk));
        return FIDO_ERR_CRYPTO;
    }

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    rc = mbedtls_md_setup(&ctx, md, 1);
    if (rc != 0) {
        mbedtls_md_free(&ctx);
        mbedtls_platform_zeroize(prk, sizeof(prk));
        return FIDO_ERR_CRYPTO;
    }

    uint8_t t_prev[32];
    size_t t_prev_len = 0;
    size_t off = 0;
    uint8_t ctr = 1;

    while (off < okm_len) {
        rc = mbedtls_md_hmac_starts(&ctx, prk, sizeof(prk));
        if (rc == 0 && t_prev_len > 0U) {
            rc = mbedtls_md_hmac_update(&ctx, t_prev, t_prev_len);
        }
        if (rc == 0 && info && info_len > 0U) {
            rc = mbedtls_md_hmac_update(&ctx, info, info_len);
        }
        if (rc == 0) {
            rc = mbedtls_md_hmac_update(&ctx, &ctr, 1);
        }
        if (rc == 0) {
            rc = mbedtls_md_hmac_finish(&ctx, t_prev);
        }
        if (rc != 0) {
            mbedtls_md_free(&ctx);
            mbedtls_platform_zeroize(prk, sizeof(prk));
            mbedtls_platform_zeroize(t_prev, sizeof(t_prev));
            return FIDO_ERR_CRYPTO;
        }
        t_prev_len = 32;
        size_t chunk = okm_len - off;
        if (chunk > 32U) chunk = 32U;
        memcpy(okm + off, t_prev, chunk);
        off += chunk;
        ctr++;
    }

    mbedtls_md_free(&ctx);
    mbedtls_platform_zeroize(prk, sizeof(prk));
    mbedtls_platform_zeroize(t_prev, sizeof(t_prev));
    return FIDO_OK;
}

/* ---- Disk I/O abstraction (Host POSIX vs ARM FatFs) ---- */

static void vault_ensure_parent_dir(const char *path)
{
    char dir[128];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';
#ifdef EPASS_HOST_TEST
    (void)mkdir(dir, 0700);
#else
    (void)f_mkdir(dir);
#endif
}

const char *fido_vault_default_path(void)
{
#ifndef EPASS_HOST_TEST
    if ((!vfs_storage_is_nand_mounted() || vfs_storage_is_nand_read_only()) &&
        vfs_storage_is_sd_mounted()) {
        return FIDO_VAULT_SD_PATH;
    }
#endif
    return FIDO_VAULT_DEFAULT_PATH;
}

static const char *vault_resolve_path(const char *path)
{
    if (!path || !path[0]) {
        return fido_vault_default_path();
    }
#ifndef EPASS_HOST_TEST
    if (strcmp(path, FIDO_VAULT_DEFAULT_PATH) == 0) {
        return fido_vault_default_path();
    }
#endif
    return path;
}

bool fido_vault_exists(const char *path)
{
    path = vault_resolve_path(path);
#ifdef EPASS_HOST_TEST
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 0;
#else
    FILINFO fno;
    return f_stat(path, &fno) == FR_OK && fno.fsize > 0;
#endif
}

static int vault_read_file_buf(const char *path, uint8_t **out_buf, size_t *out_len)
{
    if (!out_buf || !out_len) return FIDO_ERR_INVALID;
    *out_buf = NULL;
    *out_len = 0;
#ifdef EPASS_HOST_TEST
    FILE *fp = fopen(path, "rb");
    if (!fp) return FIDO_ERR_NOT_FOUND;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return FIDO_ERR_IO; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 65536L) { fclose(fp); return FIDO_ERR_CORRUPT; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return FIDO_ERR_IO; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return FIDO_ERR_IO; }
    size_t nr = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (nr != (size_t)sz) { free(buf); return FIDO_ERR_IO; }
    *out_buf = buf;
    *out_len = (size_t)sz;
    return FIDO_OK;
#else
    FIL fil;
    if (f_open(&fil, path, FA_READ) != FR_OK) return FIDO_ERR_NOT_FOUND;
    FSIZE_t sz = f_size(&fil);
    if (sz == 0 || sz > 65536U) { f_close(&fil); return FIDO_ERR_CORRUPT; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { f_close(&fil); return FIDO_ERR_IO; }
    UINT br = 0;
    FRESULT fr = f_read(&fil, buf, (UINT)sz, &br);
    f_close(&fil);
    if (fr != FR_OK || (size_t)br != (size_t)sz) { free(buf); return FIDO_ERR_IO; }
    *out_buf = buf;
    *out_len = (size_t)sz;
    return FIDO_OK;
#endif
}

static int vault_write_atomic(const char *path, const uint8_t *buf, size_t len)
{
    vault_ensure_parent_dir(path);
    char tmp_path[136];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

#ifdef EPASS_HOST_TEST
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return FIDO_ERR_IO;
    size_t nw = fwrite(buf, 1, len, fp);
    int fl = fflush(fp);
    int cl = fclose(fp);
    if (nw != len || fl != 0 || cl != 0) {
        (void)remove(tmp_path);
        return FIDO_ERR_IO;
    }
    if (rename(tmp_path, path) != 0) {
        (void)remove(tmp_path);
        return FIDO_ERR_IO;
    }
    return FIDO_OK;
#else
    FIL fil;
    if (f_open(&fil, tmp_path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        return FIDO_ERR_IO;
    }
    UINT bw = 0;
    FRESULT fr = f_write(&fil, buf, (UINT)len, &bw);
    if (fr == FR_OK) (void)f_sync(&fil);
    f_close(&fil);
    if (fr != FR_OK || (size_t)bw != len) {
        (void)f_unlink(tmp_path);
        return FIDO_ERR_IO;
    }
    (void)f_unlink(path);
    if (f_rename(tmp_path, path) != FR_OK) {
        (void)f_unlink(tmp_path);
        return FIDO_ERR_IO;
    }
    return FIDO_OK;
#endif
}

static void vault_secure_delete_file(const char *path)
{
    if (!path || !path[0]) return;
    uint8_t zeros[256];
    memset(zeros, 0, sizeof(zeros));
#ifdef EPASS_HOST_TEST
    FILE *fp = fopen(path, "r+b");
    if (fp) {
        if (fseek(fp, 0, SEEK_END) == 0) {
            long sz = ftell(fp);
            if (sz > 0) {
                (void)fseek(fp, 0, SEEK_SET);
                long rem = sz;
                while (rem > 0) {
                    size_t chunk = (rem > (long)sizeof(zeros)) ? sizeof(zeros) : (size_t)rem;
                    (void)fwrite(zeros, 1, chunk, fp);
                    rem -= (long)chunk;
                }
                (void)fflush(fp);
            }
        }
        fclose(fp);
    }
    (void)remove(path);
#else
    FIL fil;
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
#endif
}

/* ---- Legacy Vault v1 Plain Layout (for transparent v1 -> v2 migration) ---- */

typedef struct {
    char     rp_id[64];
    uint8_t  rp_id_hash[32];
    uint8_t  user_id[64];
    uint8_t  user_id_len;
    uint8_t  pad[3];
    char     user_name[64];
    char     user_display[64];
    uint8_t  cred_nonce[32];
    uint32_t sign_count;
    uint64_t created_ts;
} fido_rk_entry_v1_t;

typedef struct {
    char     issuer[32];
    char     account[48];
    uint8_t  secret[64];
    uint8_t  secret_len;
    uint8_t  digits;
    uint8_t  algo;
    uint8_t  pad;
    uint32_t period;
} fido_totp_entry_v1_t;

typedef struct {
    uint8_t              master_seed[32];
    uint32_t             global_sign_count;
    uint8_t              pin_sha256_left16[16];
    uint8_t              rk_count;
    uint8_t              totp_count;
    uint8_t              pad[2];
    fido_rk_entry_v1_t   rk[FIDO_VAULT_MAX_RK];
    fido_totp_entry_v1_t totp[FIDO_VAULT_MAX_TOTP];
} fido_vault_plain_v1_t;

/* ---- Vault Crypto Helpers ---- */

#define VAULT_AAD_LEN     offsetof(fido_vault_header_t, pin_retries)
#define VAULT_DISK_LEN_V1 (sizeof(fido_vault_header_t) + sizeof(fido_vault_plain_v1_t) + 16U)
#define VAULT_DISK_LEN    (sizeof(fido_vault_header_t) + sizeof(fido_vault_plain_t) + 16U)

static int vault_compute_retries_mac(const uint8_t uid16[16],
                                     const uint8_t salt[32],
                                     uint8_t retries,
                                     uint8_t out_mac16[16])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return FIDO_ERR_CRYPTO;
    uint8_t key[48];
    memcpy(key, uid16, 16);
    memcpy(key + 16, salt, 32);

    uint8_t msg[16];
    memcpy(msg, "EPFK-RETRIES-V1", 15);
    msg[15] = retries;

    uint8_t full[32];
    int rc = mbedtls_md_hmac(md, key, sizeof(key), msg, sizeof(msg), full);
    mbedtls_platform_zeroize(key, sizeof(key));
    if (rc != 0) {
        mbedtls_platform_zeroize(full, sizeof(full));
        return FIDO_ERR_CRYPTO;
    }
    memcpy(out_mac16, full, 16);
    mbedtls_platform_zeroize(full, sizeof(full));
    return FIDO_OK;
}

static int vault_derive_kek_pbkdf2(const char *pin, size_t pin_len,
                                   const uint8_t uid16[16],
                                   const uint8_t salt[32],
                                   uint32_t iters,
                                   uint8_t out_kek[32])
{
    if (!pin || pin_len == 0U || pin_len > 128U || iters == 0U) {
        return FIDO_ERR_INVALID;
    }
    uint8_t pwd[144];
    memcpy(pwd, pin, pin_len);
    memcpy(pwd + pin_len, uid16, 16);

    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    int rc = mbedtls_md_setup(&ctx, md, 1);
    if (rc == 0) {
        rc = mbedtls_pkcs5_pbkdf2_hmac(&ctx, pwd, pin_len + 16U,
                                       salt, 32U, iters, 32U, out_kek);
    }
    mbedtls_md_free(&ctx);
    mbedtls_platform_zeroize(pwd, sizeof(pwd));
    return (rc == 0) ? FIDO_OK : FIDO_ERR_CRYPTO;
}

static int vault_derive_kek_argon2_exact(const char *pin, size_t pin_len,
                                         const uint8_t uid16[16],
                                         const uint8_t salt[32],
                                         uint32_t mem_kib,
                                         uint32_t iters,
                                         uint8_t out_kek[32])
{
    if (!pin || pin_len == 0U || pin_len > 128U || iters == 0U || mem_kib < 8U) {
        return FIDO_ERR_INVALID;
    }
    uint8_t pwd[144];
    memcpy(pwd, pin, pin_len);
    memcpy(pwd + pin_len, uid16, 16);

#ifndef EPASS_HOST_TEST
    uint64_t t0 = bsp_timer_get_us64();
#endif
    int rc = fido_argon2id_raw(pwd, pin_len + 16U, salt, 32U, iters, mem_kib, 1U, out_kek, 32U);
#ifndef EPASS_HOST_TEST
    uint64_t dt_ms = (bsp_timer_get_us64() - t0) / 1000ULL;
    printf("[fido] Argon2id (%lu KiB x %lu) rc=%d took %llu ms\n",
           (unsigned long)mem_kib, (unsigned long)iters, rc, (unsigned long long)dt_ms);
#endif
    mbedtls_platform_zeroize(pwd, sizeof(pwd));
    if (rc == FIDO_ARGON2_OK) return FIDO_OK;
    return (rc == FIDO_ARGON2_ERR_MEMORY) ? FIDO_ERR_IO : FIDO_ERR_CRYPTO;
}

static int vault_derive_kek_for_hdr(const char *pin, size_t pin_len,
                                    const uint8_t uid16[16],
                                    const fido_vault_header_t *hdr,
                                    uint8_t out_kek[32])
{
    if ((hdr->flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) != 0U) {
        uint32_t mib = (uint32_t)(hdr->flags >> FIDO_VAULT_MEM_MIB_SHIFT) & 0xFFU;
        uint32_t mem_kib = (mib == 0U) ? FIDO_VAULT_ARGON2_TEST_KIB : (mib * 1024U);
        return vault_derive_kek_argon2_exact(pin, pin_len, uid16, hdr->salt,
                                             mem_kib, hdr->kdf_iters, out_kek);
    }
    return vault_derive_kek_pbkdf2(pin, pin_len, uid16, hdr->salt, hdr->kdf_iters, out_kek);
}

static int vault_derive_kek_argon2_adaptive(const char *pin, size_t pin_len,
                                            const uint8_t uid16[16],
                                            const uint8_t salt[32],
                                            uint32_t req_mem_kib,
                                            uint32_t req_iters,
                                            bool passphrase_mode,
                                            uint16_t *out_flags,
                                            uint32_t *out_iters,
                                            uint8_t out_kek[32])
{
    uint32_t mem_kib = req_mem_kib ? req_mem_kib : (FIDO_VAULT_ARGON2_DEFAULT_MIB * 1024U);
    uint32_t iters   = req_iters ? req_iters : FIDO_VAULT_ARGON2_DEFAULT_ITERS;
    uint32_t mib_enc = (mem_kib >= 1024U) ? (mem_kib / 1024U) : 0U;
    if (mib_enc > 0U) mem_kib = mib_enc * 1024U;
    else              mem_kib = FIDO_VAULT_ARGON2_TEST_KIB;

    int rc = vault_derive_kek_argon2_exact(pin, pin_len, uid16, salt, mem_kib, iters, out_kek);
    if (rc == FIDO_ERR_IO && mib_enc > FIDO_VAULT_ARGON2_FALLBACK_MIB) {
        /* Fallback to 4 MiB x 4 passes on memory-constrained boards (e.g. 32 MiB F1C100s) */
        mib_enc = FIDO_VAULT_ARGON2_FALLBACK_MIB;
        mem_kib = mib_enc * 1024U;
        iters   = FIDO_VAULT_ARGON2_FALLBACK_ITERS;
        rc = vault_derive_kek_argon2_exact(pin, pin_len, uid16, salt, mem_kib, iters, out_kek);
    }
    if (rc != FIDO_OK) return rc;

    *out_flags = (uint16_t)(FIDO_VAULT_FLAG_KDF_ARGON2ID |
                            (passphrase_mode ? FIDO_VAULT_FLAG_PASSPHRASE : 0U) |
                            ((mib_enc & 0xFFU) << FIDO_VAULT_MEM_MIB_SHIFT));
    *out_iters = iters;
    return FIDO_OK;
}

static void vault_hash_pin_left16(const char *pin, size_t pin_len, uint8_t out16[16])
{
    uint8_t h[32];
    (void)mbedtls_sha256_ret((const uint8_t *)pin, pin_len, h, 0);
    memcpy(out16, h, 16);
    mbedtls_platform_zeroize(h, sizeof(h));
}

static int vault_encrypt_and_persist(fido_vault_t *vault)
{
    if (!vault || !vault->unlocked || !vault->path[0]) return FIDO_ERR_LOCKED;

    fido_entropy_read(vault->hdr.iv, sizeof(vault->hdr.iv));
    if (vault_compute_retries_mac(vault->uid16, vault->hdr.salt,
                                  vault->hdr.pin_retries,
                                  vault->hdr.pin_retries_mac) != FIDO_OK) {
        return FIDO_ERR_CRYPTO;
    }

    uint8_t *disk = (uint8_t *)malloc(VAULT_DISK_LEN);
    if (!disk) return FIDO_ERR_IO;

    memcpy(disk, &vault->hdr, sizeof(vault->hdr));
    uint8_t *ct = disk + sizeof(vault->hdr);
    uint8_t *tag = ct + sizeof(vault->plain);

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, vault->kek, 256);
    if (rc == 0) {
        rc = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT,
                                       sizeof(vault->plain),
                                       vault->hdr.iv, sizeof(vault->hdr.iv),
                                       (const uint8_t *)&vault->hdr, VAULT_AAD_LEN,
                                       (const uint8_t *)&vault->plain, ct,
                                       16U, tag);
    }
    mbedtls_gcm_free(&gcm);

    int wrc = (rc == 0) ? vault_write_atomic(vault->path, disk, VAULT_DISK_LEN) : FIDO_ERR_CRYPTO;
    mbedtls_platform_zeroize(disk, VAULT_DISK_LEN);
    free(disk);
    return wrc;
}

static bool vault_disk_header_valid(const fido_vault_header_t *hdr, size_t file_len)
{
    if (memcmp(hdr->magic, FIDO_VAULT_MAGIC, 4) != 0) return false;
    if ((hdr->version == FIDO_VAULT_VERSION || hdr->version == FIDO_VAULT_VERSION_V2) &&
        file_len == VAULT_DISK_LEN) {
        return true;
    }
    if (hdr->version == FIDO_VAULT_VERSION_V1 && file_len == VAULT_DISK_LEN_V1) return true;
    return false;
}

int fido_vault_get_retries(const char *path, const uint8_t uid16[16], int *out_retries)
{
    path = vault_resolve_path(path);
    if (!uid16 || !out_retries) return FIDO_ERR_INVALID;

    uint8_t *disk = NULL;
    size_t disk_len = 0;
    int rc = vault_read_file_buf(path, &disk, &disk_len);
    if (rc != FIDO_OK) return rc;
    if (disk_len < sizeof(fido_vault_header_t)) {
        free(disk);
        return FIDO_ERR_CORRUPT;
    }
    fido_vault_header_t hdr;
    memcpy(&hdr, disk, sizeof(hdr));
    free(disk);

    if (!vault_disk_header_valid(&hdr, disk_len)) {
        return FIDO_ERR_CORRUPT;
    }
    uint8_t want_mac[16];
    if (vault_compute_retries_mac(uid16, hdr.salt, hdr.pin_retries, want_mac) != FIDO_OK ||
        !ct_equal(want_mac, hdr.pin_retries_mac, 16)) {
        return FIDO_ERR_CORRUPT;
    }
    *out_retries = (int)hdr.pin_retries;
    return FIDO_OK;
}

bool fido_vault_peek_is_passphrase(const char *path, const uint8_t uid16[16])
{
    path = vault_resolve_path(path);
    if (!uid16) return false;

    uint8_t *disk = NULL;
    size_t disk_len = 0;
    if (vault_read_file_buf(path, &disk, &disk_len) != FIDO_OK) return false;
    if (disk_len < sizeof(fido_vault_header_t)) {
        free(disk);
        return false;
    }
    fido_vault_header_t hdr;
    memcpy(&hdr, disk, sizeof(hdr));
    free(disk);

    if (!vault_disk_header_valid(&hdr, disk_len)) return false;
    uint8_t want_mac[16];
    if (vault_compute_retries_mac(uid16, hdr.salt, hdr.pin_retries, want_mac) != FIDO_OK ||
        !ct_equal(want_mac, hdr.pin_retries_mac, 16)) {
        return false;
    }
    return (hdr.flags & FIDO_VAULT_FLAG_PASSPHRASE) != 0U;
}

uint32_t fido_vault_get_argon2_mem_mib(const fido_vault_t *vault)
{
    if (!vault || !vault->unlocked) return FIDO_VAULT_ARGON2_DEFAULT_MIB;
    if ((vault->hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) == 0U) return 0U;
    uint32_t mib = (uint32_t)(vault->hdr.flags >> FIDO_VAULT_MEM_MIB_SHIFT) & 0xFFU;
    return mib;
}

int fido_vault_create_argon2(fido_vault_t *vault, const char *path,
                             const uint8_t uid16[16],
                             const char *pin, size_t pin_len,
                             uint32_t mem_kib, uint32_t iters,
                             bool passphrase_mode,
                             const uint8_t *optional_seed32)
{
    if (!vault || !uid16 || !pin || pin_len < 4U || pin_len > 63U) {
        return FIDO_ERR_INVALID;
    }
    path = vault_resolve_path(path);

    fido_vault_lock(vault);
    snprintf(vault->path, sizeof(vault->path), "%s", path);
    memcpy(vault->uid16, uid16, 16);

    memcpy(vault->hdr.magic, FIDO_VAULT_MAGIC, 4);
    vault->hdr.version = FIDO_VAULT_VERSION;
    fido_entropy_read(vault->hdr.salt, sizeof(vault->hdr.salt));
    vault->hdr.pin_retries = FIDO_VAULT_MAX_RETRIES;

    uint16_t flags = 0;
    uint32_t actual_iters = 0;
    int rc = vault_derive_kek_argon2_adaptive(pin, pin_len, uid16, vault->hdr.salt,
                                              mem_kib, iters, passphrase_mode,
                                              &flags, &actual_iters, vault->kek);
    if (rc != FIDO_OK) {
        fido_vault_lock(vault);
        return rc;
    }
    vault->hdr.flags = flags;
    vault->hdr.kdf_iters = actual_iters;

    if (optional_seed32) {
        memcpy(vault->plain.master_seed, optional_seed32, 32);
    } else {
        fido_entropy_read(vault->plain.master_seed, 32);
    }
    vault->plain.global_sign_count = 1U;
    vault_hash_pin_left16(pin, pin_len, vault->plain.pin_sha256_left16);
    vault->plain.rk_count = 0;
    vault->plain.totp_count = 0;
    vault->unlocked = true;

    rc = vault_encrypt_and_persist(vault);
    if (rc != FIDO_OK) {
        fido_vault_lock(vault);
    }
    return rc;
}

int fido_vault_create(fido_vault_t *vault, const char *path,
                      const uint8_t uid16[16],
                      const char *pin, size_t pin_len,
                      uint32_t kdf_iters,
                      const uint8_t *optional_seed32)
{
    if (!vault || !uid16 || !pin || pin_len < 4U || pin_len > 63U) {
        return FIDO_ERR_INVALID;
    }
    /* kdf_iters == 0 -> default production Argon2id (8 MiB x 3, fallback 4 MiB x 4) */
    if (kdf_iters == 0U) {
        return fido_vault_create_argon2(vault, path, uid16, pin, pin_len,
                                        0U, 0U, false, optional_seed32);
    }
    /* Explicit non-zero kdf_iters -> legacy PBKDF2 v2 creation (backwards-compat & migration tests) */
    path = vault_resolve_path(path);

    fido_vault_lock(vault);
    snprintf(vault->path, sizeof(vault->path), "%s", path);
    memcpy(vault->uid16, uid16, 16);

    memcpy(vault->hdr.magic, FIDO_VAULT_MAGIC, 4);
    vault->hdr.version = FIDO_VAULT_VERSION_V2;
    vault->hdr.flags = 0;
    vault->hdr.kdf_iters = kdf_iters;
    fido_entropy_read(vault->hdr.salt, sizeof(vault->hdr.salt));
    vault->hdr.pin_retries = FIDO_VAULT_MAX_RETRIES;

    int rc = vault_derive_kek_pbkdf2(pin, pin_len, uid16, vault->hdr.salt, kdf_iters, vault->kek);
    if (rc != FIDO_OK) {
        fido_vault_lock(vault);
        return rc;
    }

    if (optional_seed32) {
        memcpy(vault->plain.master_seed, optional_seed32, 32);
    } else {
        fido_entropy_read(vault->plain.master_seed, 32);
    }
    vault->plain.global_sign_count = 1U;
    vault_hash_pin_left16(pin, pin_len, vault->plain.pin_sha256_left16);
    vault->plain.rk_count = 0;
    vault->plain.totp_count = 0;
    vault->unlocked = true;

    rc = vault_encrypt_and_persist(vault);
    if (rc != FIDO_OK) {
        fido_vault_lock(vault);
    }
    return rc;
}

int fido_vault_unlock(fido_vault_t *vault, const char *path,
                      const uint8_t uid16[16],
                      const char *pin, size_t pin_len,
                      int *out_retries_left)
{
    if (!vault || !uid16 || !pin || pin_len == 0U) return FIDO_ERR_INVALID;
    path = vault_resolve_path(path);

    uint8_t *disk = NULL;
    size_t disk_len = 0;
    int rc = vault_read_file_buf(path, &disk, &disk_len);
    if (rc != FIDO_OK) return rc;
    if (disk_len < sizeof(fido_vault_header_t)) {
        free(disk);
        return FIDO_ERR_CORRUPT;
    }

    fido_vault_header_t hdr;
    memcpy(&hdr, disk, sizeof(hdr));
    if (!vault_disk_header_valid(&hdr, disk_len)) {
        free(disk);
        return FIDO_ERR_CORRUPT;
    }

    uint8_t want_mac[16];
    if (vault_compute_retries_mac(uid16, hdr.salt, hdr.pin_retries, want_mac) != FIDO_OK ||
        !ct_equal(want_mac, hdr.pin_retries_mac, 16)) {
        free(disk);
        return FIDO_ERR_CORRUPT;
    }

    if (hdr.pin_retries == 0U) {
        free(disk);
        vault_secure_delete_file(path);
        if (out_retries_left) *out_retries_left = 0;
        return FIDO_ERR_WIPED;
    }

    uint8_t try_kek[32];
    rc = vault_derive_kek_for_hdr(pin, pin_len, uid16, &hdr, try_kek);
    if (rc != FIDO_OK) {
        free(disk);
        return rc;
    }

    fido_vault_plain_t dec_plain;
    memset(&dec_plain, 0, sizeof(dec_plain));
    const uint8_t *ct = disk + sizeof(hdr);
    bool migrated = false;
    int grc = -1;

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    if (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, try_kek, 256) == 0) {
        if (hdr.version == FIDO_VAULT_VERSION || hdr.version == FIDO_VAULT_VERSION_V2) {
            const uint8_t *tag = ct + sizeof(dec_plain);
            grc = mbedtls_gcm_auth_decrypt(&gcm, sizeof(dec_plain),
                                           hdr.iv, sizeof(hdr.iv),
                                           (const uint8_t *)&hdr, VAULT_AAD_LEN,
                                           tag, 16U,
                                           ct, (uint8_t *)&dec_plain);
        } else {
            fido_vault_plain_v1_t v1;
            memset(&v1, 0, sizeof(v1));
            const uint8_t *tag = ct + sizeof(v1);
            grc = mbedtls_gcm_auth_decrypt(&gcm, sizeof(v1),
                                           hdr.iv, sizeof(hdr.iv),
                                           (const uint8_t *)&hdr, VAULT_AAD_LEN,
                                           tag, 16U,
                                           ct, (uint8_t *)&v1);
            if (grc == 0) {
                memcpy(dec_plain.master_seed, v1.master_seed, 32);
                dec_plain.global_sign_count = v1.global_sign_count;
                memcpy(dec_plain.pin_sha256_left16, v1.pin_sha256_left16, 16);
                dec_plain.rk_count = v1.rk_count <= FIDO_VAULT_MAX_RK ? v1.rk_count : FIDO_VAULT_MAX_RK;
                dec_plain.totp_count = v1.totp_count <= FIDO_VAULT_MAX_TOTP ? v1.totp_count : FIDO_VAULT_MAX_TOTP;
                for (uint8_t i = 0; i < dec_plain.rk_count; i++) {
                    memcpy(dec_plain.rk[i].rp_id, v1.rk[i].rp_id, sizeof(dec_plain.rk[i].rp_id));
                    memcpy(dec_plain.rk[i].rp_id_hash, v1.rk[i].rp_id_hash, 32);
                    memcpy(dec_plain.rk[i].user_id, v1.rk[i].user_id, sizeof(dec_plain.rk[i].user_id));
                    dec_plain.rk[i].user_id_len = v1.rk[i].user_id_len;
                    dec_plain.rk[i].cred_protect = FIDO_CRED_PROTECT_OPTIONAL;
                    dec_plain.rk[i].hmac_secret_enabled = 0;
                    memcpy(dec_plain.rk[i].user_name, v1.rk[i].user_name, sizeof(dec_plain.rk[i].user_name));
                    memcpy(dec_plain.rk[i].user_display, v1.rk[i].user_display, sizeof(dec_plain.rk[i].user_display));
                    memcpy(dec_plain.rk[i].cred_nonce, v1.rk[i].cred_nonce, 32);
                    dec_plain.rk[i].sign_count = v1.rk[i].sign_count;
                    dec_plain.rk[i].created_ts = v1.rk[i].created_ts;
                }
                for (uint8_t i = 0; i < dec_plain.totp_count; i++) {
                    memcpy(dec_plain.totp[i].issuer, v1.totp[i].issuer, sizeof(dec_plain.totp[i].issuer));
                    memcpy(dec_plain.totp[i].account, v1.totp[i].account, sizeof(dec_plain.totp[i].account));
                    memcpy(dec_plain.totp[i].secret, v1.totp[i].secret, sizeof(dec_plain.totp[i].secret));
                    dec_plain.totp[i].secret_len = v1.totp[i].secret_len;
                    dec_plain.totp[i].digits = v1.totp[i].digits;
                    dec_plain.totp[i].algo = v1.totp[i].algo;
                    dec_plain.totp[i].is_hotp = 0;
                    dec_plain.totp[i].period = v1.totp[i].period;
                    dec_plain.totp[i].counter = 0;
                }
                migrated = true;
            }
            mbedtls_platform_zeroize(&v1, sizeof(v1));
        }
    }
    mbedtls_gcm_free(&gcm);

    if (grc != 0) {
        mbedtls_platform_zeroize(try_kek, sizeof(try_kek));
        mbedtls_platform_zeroize(&dec_plain, sizeof(dec_plain));

        /* Wrong PIN: immediately decrement retries & persist; self-wipe at 0 */
        if (hdr.pin_retries > 0U) hdr.pin_retries--;
        if (out_retries_left) *out_retries_left = (int)hdr.pin_retries;

        if (hdr.pin_retries == 0U) {
            free(disk);
            fido_vault_lock(vault);
            vault_secure_delete_file(path);
            return FIDO_ERR_WIPED;
        }
        (void)vault_compute_retries_mac(uid16, hdr.salt, hdr.pin_retries, hdr.pin_retries_mac);
        memcpy(disk, &hdr, sizeof(hdr));
        (void)vault_write_atomic(path, disk, disk_len);
        free(disk);
        return FIDO_ERR_BAD_PIN;
    }

    free(disk);
    fido_vault_lock(vault);
    snprintf(vault->path, sizeof(vault->path), "%s", path);
    memcpy(vault->uid16, uid16, 16);
    memcpy(vault->kek, try_kek, 32);
    vault->hdr = hdr;
    vault->plain = dec_plain;
    vault->unlocked = true;

    mbedtls_platform_zeroize(try_kek, sizeof(try_kek));
    mbedtls_platform_zeroize(&dec_plain, sizeof(dec_plain));

    /* Transparently upgrade legacy PBKDF2 (v1/v2) vaults to Argon2id v3 on unlock */
    if ((vault->hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) == 0U ||
        vault->hdr.version < FIDO_VAULT_VERSION) {
        uint8_t new_salt[32];
        uint8_t new_kek[32];
        uint16_t new_flags = 0;
        uint32_t new_iters = 0;
        bool is_pp = (vault->hdr.flags & FIDO_VAULT_FLAG_PASSPHRASE) != 0U;
        fido_entropy_read(new_salt, sizeof(new_salt));
        if (vault_derive_kek_argon2_adaptive(pin, pin_len, uid16, new_salt,
                                             0U, 0U, is_pp,
                                             &new_flags, &new_iters, new_kek) == FIDO_OK) {
            memcpy(vault->hdr.salt, new_salt, sizeof(new_salt));
            memcpy(vault->kek, new_kek, sizeof(new_kek));
            vault->hdr.version = FIDO_VAULT_VERSION;
            vault->hdr.flags = new_flags;
            vault->hdr.kdf_iters = new_iters;
            migrated = true;
        }
        mbedtls_platform_zeroize(new_kek, sizeof(new_kek));
    }

    /* Reset retry counter to 8 and/or persist upgrade upon successful unlock */
    if (vault->hdr.pin_retries != FIDO_VAULT_MAX_RETRIES || migrated) {
        vault->hdr.pin_retries = FIDO_VAULT_MAX_RETRIES;
        (void)vault_encrypt_and_persist(vault);
    }
    if (out_retries_left) *out_retries_left = (int)vault->hdr.pin_retries;
    return FIDO_OK;
}

int fido_vault_save(fido_vault_t *vault)
{
    return vault_encrypt_and_persist(vault);
}

int fido_vault_change_pin_ex(fido_vault_t *vault,
                             const char *old_pin, size_t old_pin_len,
                             const char *new_pin, size_t new_pin_len,
                             bool passphrase_mode)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!old_pin || !new_pin || old_pin_len == 0U || new_pin_len < 4U || new_pin_len > 63U) {
        return FIDO_ERR_INVALID;
    }

    uint8_t old_h16[16];
    vault_hash_pin_left16(old_pin, old_pin_len, old_h16);
    bool match = ct_equal(old_h16, vault->plain.pin_sha256_left16, 16);
    mbedtls_platform_zeroize(old_h16, sizeof(old_h16));
    if (!match) {
        return FIDO_ERR_BAD_PIN;
    }

    uint8_t new_salt[32];
    uint8_t new_kek[32];
    uint16_t new_flags = 0;
    uint32_t new_iters = 0;
    fido_entropy_read(new_salt, sizeof(new_salt));

    uint32_t req_mem_kib = 0U;
    uint32_t req_iters = 0U;
    if ((vault->hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) != 0U) {
        uint32_t cur_mib = (uint32_t)(vault->hdr.flags >> FIDO_VAULT_MEM_MIB_SHIFT) & 0xFFU;
        if (cur_mib == 0U) {
            req_mem_kib = FIDO_VAULT_ARGON2_TEST_KIB;
            req_iters = vault->hdr.kdf_iters ? vault->hdr.kdf_iters : 1U;
        }
    }

    int rc = vault_derive_kek_argon2_adaptive(new_pin, new_pin_len, vault->uid16, new_salt,
                                              req_mem_kib, req_iters, passphrase_mode,
                                              &new_flags, &new_iters, new_kek);
    if (rc != FIDO_OK) {
        mbedtls_platform_zeroize(new_kek, sizeof(new_kek));
        return rc;
    }

    memcpy(vault->hdr.salt, new_salt, sizeof(new_salt));
    memcpy(vault->kek, new_kek, sizeof(new_kek));
    vault->hdr.version = FIDO_VAULT_VERSION;
    vault->hdr.flags = new_flags;
    vault->hdr.kdf_iters = new_iters;
    vault->hdr.pin_retries = FIDO_VAULT_MAX_RETRIES;
    vault_hash_pin_left16(new_pin, new_pin_len, vault->plain.pin_sha256_left16);
    mbedtls_platform_zeroize(new_kek, sizeof(new_kek));

    return vault_encrypt_and_persist(vault);
}

int fido_vault_change_pin_len(fido_vault_t *vault,
                              const char *old_pin, size_t old_pin_len,
                              const char *new_pin, size_t new_pin_len)
{
    bool cur_pp = vault ? ((vault->hdr.flags & FIDO_VAULT_FLAG_PASSPHRASE) != 0U) : false;
    return fido_vault_change_pin_ex(vault, old_pin, old_pin_len, new_pin, new_pin_len, cur_pp);
}

int fido_vault_change_pin(fido_vault_t *vault, const char *old_pin, const char *new_pin)
{
    if (!old_pin || !new_pin) return FIDO_ERR_INVALID;
    return fido_vault_change_pin_len(vault, old_pin, strlen(old_pin), new_pin, strlen(new_pin));
}

void fido_vault_lock(fido_vault_t *vault)
{
    if (!vault) return;
    mbedtls_platform_zeroize(vault->kek, sizeof(vault->kek));
    mbedtls_platform_zeroize(&vault->plain, sizeof(vault->plain));
    mbedtls_platform_zeroize(&vault->hdr, sizeof(vault->hdr));
    vault->unlocked = false;
}

int fido_vault_wipe(fido_vault_t *vault, const char *path)
{
    char target[128];
    target[0] = '\0';
    if (path && path[0]) {
        snprintf(target, sizeof(target), "%s", vault_resolve_path(path));
    } else if (vault && vault->path[0]) {
        snprintf(target, sizeof(target), "%s", vault->path);
    } else {
        snprintf(target, sizeof(target), "%s", fido_vault_default_path());
    }
    if (vault) {
        fido_vault_lock(vault);
    }
    vault_secure_delete_file(target);
    return FIDO_OK;
}

/* ---- Offline Paper Recovery Code (Base32 RFC 4648 + CRC16-CCITT) ---- */

static uint16_t crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000U) crc = (uint16_t)((crc << 1) ^ 0x1021U);
            else               crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static const char s_b32_alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

int fido_vault_export_recovery(const uint8_t seed32[32], char *out_str, size_t cap)
{
    if (!seed32 || !out_str || cap < FIDO_RECOVERY_STR_MIN_CAP) {
        return FIDO_ERR_INVALID;
    }
    uint8_t raw[34];
    memcpy(raw, seed32, 32);
    uint16_t crc = crc16_ccitt(seed32, 32);
    raw[32] = (uint8_t)(crc >> 8);
    raw[33] = (uint8_t)(crc & 0xFFU);

    /* 34 bytes = 272 bits -> 55 Base32 symbols (ceil(272/5)) */
    char syms[56];
    uint32_t acc = 0;
    int bits = 0;
    size_t si = 0;
    for (size_t i = 0; i < sizeof(raw); i++) {
        acc = (acc << 8) | raw[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            syms[si++] = s_b32_alpha[(acc >> bits) & 0x1FU];
        }
    }
    if (bits > 0) {
        syms[si++] = s_b32_alpha[(acc << (5 - bits)) & 0x1FU];
    }
    mbedtls_platform_zeroize(raw, sizeof(raw));

    /* Format as XXXX-XXXX-... */
    size_t oi = 0;
    for (size_t i = 0; i < si; i++) {
        if (i > 0 && (i % 4U) == 0U) {
            if (oi + 1U >= cap) return FIDO_ERR_INVALID;
            out_str[oi++] = '-';
        }
        if (oi + 1U >= cap) return FIDO_ERR_INVALID;
        out_str[oi++] = syms[i];
    }
    out_str[oi] = '\0';
    mbedtls_platform_zeroize(syms, sizeof(syms));
    return FIDO_OK;
}

static int b32_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= '2' && c <= '7') return 26 + (c - '2');
    return -1;
}

int fido_vault_parse_recovery(const char *str, uint8_t out_seed32[32])
{
    if (!str || !out_seed32) return FIDO_ERR_INVALID;

    uint8_t raw[34];
    uint32_t acc = 0;
    int bits = 0;
    size_t bi = 0;
    size_t sym_cnt = 0;

    for (const char *p = str; *p; p++) {
        if (*p == '-' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            continue;
        }
        int v = b32_val(*p);
        if (v < 0) {
            mbedtls_platform_zeroize(raw, sizeof(raw));
            return FIDO_ERR_INVALID;
        }
        sym_cnt++;
        acc = (acc << 5) | (uint32_t)v;
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            if (bi < sizeof(raw)) {
                raw[bi++] = (uint8_t)((acc >> bits) & 0xFFU);
            }
        }
    }

    if (sym_cnt != 55U || bi != sizeof(raw)) {
        mbedtls_platform_zeroize(raw, sizeof(raw));
        return FIDO_ERR_INVALID;
    }
    /* Remaining 3 trailing pad bits must be 0 */
    if ((acc & ((1U << bits) - 1U)) != 0U) {
        mbedtls_platform_zeroize(raw, sizeof(raw));
        return FIDO_ERR_CORRUPT;
    }

    uint16_t got_crc = (uint16_t)(((uint16_t)raw[32] << 8) | raw[33]);
    uint16_t exp_crc = crc16_ccitt(raw, 32);
    if (got_crc != exp_crc) {
        mbedtls_platform_zeroize(raw, sizeof(raw));
        return FIDO_ERR_CORRUPT;
    }

    memcpy(out_seed32, raw, 32);
    mbedtls_platform_zeroize(raw, sizeof(raw));
    return FIDO_OK;
}

/* ---- Stateless Credential ID Wrapping (64 bytes: magic[4] + iv[12] + ct[32] + tag[16]) ---- */

static const uint8_t s_cid_magic[4] = { 'E', 'P', 'C', '1' };

static int vault_derive_wrap_key(const fido_vault_t *vault, uint8_t out_key[32])
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    static const char info[] = "ARK-FIDO2-WRAP-KEY-V1";
    return fido_hkdf_sha256(NULL, 0,
                            vault->plain.master_seed, sizeof(vault->plain.master_seed),
                            (const uint8_t *)info, sizeof(info) - 1U,
                            out_key, 32U);
}

int fido_vault_wrap_cred_id(const fido_vault_t *vault,
                            const uint8_t rp_id_hash[32],
                            const uint8_t nonce[32],
                            uint8_t out_cid[FIDO_CRED_ID_LEN])
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!rp_id_hash || !nonce || !out_cid) return FIDO_ERR_INVALID;

    uint8_t wrap_key[32];
    int rc = vault_derive_wrap_key(vault, wrap_key);
    if (rc != FIDO_OK) return rc;

    uint8_t iv[12];
    fido_entropy_read(iv, sizeof(iv));

    uint8_t aad[36];
    memcpy(aad, s_cid_magic, 4);
    memcpy(aad + 4, rp_id_hash, 32);

    memcpy(out_cid, s_cid_magic, 4);
    memcpy(out_cid + 4, iv, 12);

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int grc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, wrap_key, 256);
    if (grc == 0) {
        grc = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT,
                                        32U, iv, sizeof(iv),
                                        aad, sizeof(aad),
                                        nonce, out_cid + 16,
                                        16U, out_cid + 48);
    }
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(wrap_key, sizeof(wrap_key));
    return (grc == 0) ? FIDO_OK : FIDO_ERR_CRYPTO;
}

int fido_vault_unwrap_cred_id(const fido_vault_t *vault,
                              const uint8_t rp_id_hash[32],
                              const uint8_t *cid, size_t cid_len,
                              uint8_t out_nonce[32])
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!rp_id_hash || !cid || !out_nonce) return FIDO_ERR_INVALID;
    if (cid_len != FIDO_CRED_ID_LEN || memcmp(cid, s_cid_magic, 4) != 0) {
        return FIDO_ERR_BAD_RP;
    }

    uint8_t wrap_key[32];
    int rc = vault_derive_wrap_key(vault, wrap_key);
    if (rc != FIDO_OK) return rc;

    uint8_t aad[36];
    memcpy(aad, s_cid_magic, 4);
    memcpy(aad + 4, rp_id_hash, 32);

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int grc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, wrap_key, 256);
    if (grc == 0) {
        grc = mbedtls_gcm_auth_decrypt(&gcm, 32U,
                                       cid + 4, 12U,
                                       aad, sizeof(aad),
                                       cid + 48, 16U,
                                       cid + 16, out_nonce);
    }
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(wrap_key, sizeof(wrap_key));
    if (grc != 0) {
        mbedtls_platform_zeroize(out_nonce, 32);
        return FIDO_ERR_BAD_RP;
    }
    return FIDO_OK;
}

/* ---- Deterministic P-256 Derivation & RFC 6979 ECDSA Signing ---- */

static int derive_p256_scalar(const fido_vault_t *vault,
                              const uint8_t rp_id_hash[32],
                              const uint8_t nonce[32],
                              mbedtls_ecp_group *grp,
                              mbedtls_mpi *out_d,
                              uint8_t *opt_priv32)
{
    static const char prefix[] = "ARK-FIDO2-P256-V1";
    uint8_t info[sizeof(prefix) - 1U + 32U + 1U];
    memcpy(info, prefix, sizeof(prefix) - 1U);
    memcpy(info + sizeof(prefix) - 1U, nonce, 32U);

    uint8_t cand[32];
    for (uint32_t attempt = 0; attempt < 32U; attempt++) {
        size_t info_len = sizeof(prefix) - 1U + 32U;
        if (attempt > 0U) {
            info[info_len++] = (uint8_t)attempt;
        }
        int rc = fido_hkdf_sha256(rp_id_hash, 32U,
                                  vault->plain.master_seed, 32U,
                                  info, info_len,
                                  cand, sizeof(cand));
        if (rc != FIDO_OK) {
            mbedtls_platform_zeroize(cand, sizeof(cand));
            return rc;
        }
        if (mbedtls_mpi_read_binary(out_d, cand, sizeof(cand)) != 0) {
            mbedtls_platform_zeroize(cand, sizeof(cand));
            return FIDO_ERR_CRYPTO;
        }
        if (mbedtls_mpi_cmp_int(out_d, 1) >= 0 && mbedtls_mpi_cmp_mpi(out_d, &grp->N) < 0) {
            if (opt_priv32) memcpy(opt_priv32, cand, 32U);
            mbedtls_platform_zeroize(cand, sizeof(cand));
            return FIDO_OK;
        }
    }
    mbedtls_platform_zeroize(cand, sizeof(cand));
    return FIDO_ERR_CRYPTO;
}

int fido_vault_derive_p256(const fido_vault_t *vault,
                           const uint8_t rp_id_hash[32],
                           const uint8_t nonce[32],
                           uint8_t out_priv32[32],
                           uint8_t out_pub_x32[32],
                           uint8_t out_pub_y32[32])
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!rp_id_hash || !nonce) return FIDO_ERR_INVALID;

    mbedtls_ecp_group grp;
    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    int ret = FIDO_ERR_CRYPTO;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        derive_p256_scalar(vault, rp_id_hash, nonce, &grp, &d, out_priv32) == FIDO_OK) {
        if (!out_pub_x32 && !out_pub_y32) {
            ret = FIDO_OK;
        } else if (mbedtls_ecp_mul(&grp, &Q, &d, &grp.G, fido_rng_cb, NULL) == 0) {
            bool ok = true;
            if (out_pub_x32 && mbedtls_mpi_write_binary(&Q.X, out_pub_x32, 32U) != 0) ok = false;
            if (out_pub_y32 && mbedtls_mpi_write_binary(&Q.Y, out_pub_y32, 32U) != 0) ok = false;
            ret = ok ? FIDO_OK : FIDO_ERR_CRYPTO;
        }
    }

    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ret;
}

static size_t encode_der_mpi_32(const mbedtls_mpi *v, uint8_t *out)
{
    uint8_t raw[32];
    (void)mbedtls_mpi_write_binary(v, raw, sizeof(raw));
    size_t i = 0;
    while (i < 31U && raw[i] == 0U) i++;
    bool need_pad = (raw[i] & 0x80U) != 0U;
    size_t vlen = (32U - i) + (need_pad ? 1U : 0U);
    out[0] = 0x02U;
    out[1] = (uint8_t)vlen;
    size_t pos = 2U;
    if (need_pad) out[pos++] = 0x00U;
    memcpy(out + pos, raw + i, 32U - i);
    return 2U + vlen;
}

int fido_vault_sign_p256_der(const fido_vault_t *vault,
                             const uint8_t rp_id_hash[32],
                             const uint8_t nonce[32],
                             const uint8_t hash32[32],
                             uint8_t *out_der,
                             size_t *out_der_len)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!rp_id_hash || !nonce || !hash32 || !out_der || !out_der_len || *out_der_len < 72U) {
        return FIDO_ERR_INVALID;
    }

    mbedtls_ecp_group grp;
    mbedtls_mpi d, r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    int ret = FIDO_ERR_CRYPTO;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        derive_p256_scalar(vault, rp_id_hash, nonce, &grp, &d, NULL) == FIDO_OK) {
        /* RFC 6979 deterministic ECDSA with blinding RNG */
        if (mbedtls_ecdsa_sign_det_ext(&grp, &r, &s, &d, hash32, 32U,
                                       MBEDTLS_MD_SHA256, fido_rng_cb, NULL) == 0) {
            uint8_t rb[36], sb[36];
            size_t rl = encode_der_mpi_32(&r, rb);
            size_t sl = encode_der_mpi_32(&s, sb);
            size_t total = 2U + rl + sl;
            if (total <= *out_der_len) {
                out_der[0] = 0x30U;
                out_der[1] = (uint8_t)(rl + sl);
                memcpy(out_der + 2U, rb, rl);
                memcpy(out_der + 2U + rl, sb, sl);
                *out_der_len = total;
                ret = FIDO_OK;
            }
        }
    }

    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_group_free(&grp);
    return ret;
}

/* ---- Discoverable Passkey & TOTP Vault Tables ---- */

int fido_vault_upsert_rk(fido_vault_t *vault, const fido_rk_entry_t *entry)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!entry) return FIDO_ERR_INVALID;

    /* Replace existing passkey with same (rp_id_hash, user_id) per CTAP2 spec */
    for (uint8_t i = 0; i < vault->plain.rk_count; i++) {
        fido_rk_entry_t *cur = &vault->plain.rk[i];
        if (memcmp(cur->rp_id_hash, entry->rp_id_hash, 32) == 0 &&
            cur->user_id_len == entry->user_id_len &&
            (cur->user_id_len == 0 || memcmp(cur->user_id, entry->user_id, cur->user_id_len) == 0)) {
            *cur = *entry;
            return fido_vault_save(vault);
        }
    }
    if (vault->plain.rk_count >= FIDO_VAULT_MAX_RK) {
        return FIDO_ERR_FULL;
    }
    vault->plain.rk[vault->plain.rk_count++] = *entry;
    return fido_vault_save(vault);
}

int fido_vault_del_rk(fido_vault_t *vault, size_t idx)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (idx >= (size_t)vault->plain.rk_count) return FIDO_ERR_INVALID;
    for (size_t i = idx; i + 1U < (size_t)vault->plain.rk_count; i++) {
        vault->plain.rk[i] = vault->plain.rk[i + 1U];
    }
    vault->plain.rk_count--;
    mbedtls_platform_zeroize(&vault->plain.rk[vault->plain.rk_count], sizeof(fido_rk_entry_t));
    return fido_vault_save(vault);
}

int fido_vault_find_rks_by_rp(const fido_vault_t *vault, const uint8_t rp_id_hash[32],
                              int *out_indices, int max_out)
{
    if (!vault || !vault->unlocked || !rp_id_hash || !out_indices || max_out <= 0) {
        return 0;
    }
    int n = 0;
    /* Most recently created first per CTAP2 spec */
    for (int i = (int)vault->plain.rk_count - 1; i >= 0 && n < max_out; i--) {
        if (memcmp(vault->plain.rk[i].rp_id_hash, rp_id_hash, 32) == 0) {
            out_indices[n++] = i;
        }
    }
    return n;
}

int fido_vault_add_totp(fido_vault_t *vault, const fido_totp_entry_t *entry)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!entry || entry->secret_len == 0U || entry->secret_len > sizeof(entry->secret)) {
        return FIDO_ERR_INVALID;
    }
    if (vault->plain.totp_count >= FIDO_VAULT_MAX_TOTP) {
        return FIDO_ERR_FULL;
    }
    vault->plain.totp[vault->plain.totp_count++] = *entry;
    return fido_vault_save(vault);
}

int fido_vault_del_totp(fido_vault_t *vault, size_t idx)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (idx >= (size_t)vault->plain.totp_count) return FIDO_ERR_INVALID;
    for (size_t i = idx; i + 1U < (size_t)vault->plain.totp_count; i++) {
        vault->plain.totp[i] = vault->plain.totp[i + 1U];
    }
    vault->plain.totp_count--;
    mbedtls_platform_zeroize(&vault->plain.totp[vault->plain.totp_count], sizeof(fido_totp_entry_t));
    return fido_vault_save(vault);
}

int fido_vault_totp_next_hotp(fido_vault_t *vault, size_t idx, uint32_t *out_code)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!out_code || idx >= (size_t)vault->plain.totp_count) return FIDO_ERR_INVALID;
    fido_totp_entry_t *e = &vault->plain.totp[idx];
    if (!e->is_hotp) return FIDO_ERR_INVALID;

    uint32_t code = 0;
    int rc = fido_hotp_compute(e->secret, e->secret_len, e->counter, e->digits, e->algo, &code);
    if (rc != FIDO_OK) return rc;

    e->counter++;
    rc = fido_vault_save(vault);
    if (rc != FIDO_OK) {
        e->counter--;
        return rc;
    }
    *out_code = code;
    return FIDO_OK;
}

/* ---- 8-Slot Static High-Entropy Password Manager ---- */

static const char s_static_charset[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!@#$%^&*-_=+?";

int fido_vault_static_generate(fido_vault_t *vault, size_t slot_idx,
                               const char *label, size_t len_32_to_64, bool append_enter)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (slot_idx >= FIDO_MAX_STATIC_SLOTS ||
        len_32_to_64 < FIDO_STATIC_MIN_LEN || len_32_to_64 > FIDO_STATIC_MAX_LEN) {
        return FIDO_ERR_INVALID;
    }

    const size_t nchars = sizeof(s_static_charset) - 1U;
    const unsigned int limit = (256U / (unsigned int)nchars) * (unsigned int)nchars;
    char pw[FIDO_STATIC_MAX_LEN + 1];
    uint8_t rnd[64];
    size_t got = 0;
    while (got < len_32_to_64) {
        fido_entropy_read(rnd, sizeof(rnd));
        for (size_t i = 0; i < sizeof(rnd) && got < len_32_to_64; i++) {
            if ((unsigned int)rnd[i] < limit) {
                pw[got++] = s_static_charset[rnd[i] % nchars];
            }
        }
    }
    pw[len_32_to_64] = '\0';
    mbedtls_platform_zeroize(rnd, sizeof(rnd));

    int rc = fido_vault_static_set(vault, slot_idx, label, pw, append_enter);
    mbedtls_platform_zeroize(pw, sizeof(pw));
    return rc;
}

int fido_vault_static_set(fido_vault_t *vault, size_t slot_idx,
                          const char *label, const char *secret, bool append_enter)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (slot_idx >= FIDO_MAX_STATIC_SLOTS || !secret) return FIDO_ERR_INVALID;
    size_t slen = strlen(secret);
    if (slen == 0U || slen > FIDO_STATIC_MAX_LEN) return FIDO_ERR_INVALID;

    fido_static_slot_t *s = &vault->plain.static_slots[slot_idx];
    mbedtls_platform_zeroize(s, sizeof(*s));
    s->used = 1U;
    if (label && label[0]) {
        size_t llen = strlen(label);
        if (llen >= sizeof(s->label)) llen = sizeof(s->label) - 1U;
        memcpy(s->label, label, llen);
        s->label[llen] = '\0';
    } else {
        snprintf(s->label, sizeof(s->label), "Slot %u", (unsigned)(slot_idx + 1U));
    }
    memcpy(s->secret, secret, slen);
    s->secret[slen] = '\0';
    s->secret_len = (uint8_t)slen;
    s->append_enter = append_enter ? 1U : 0U;
    return fido_vault_save(vault);
}

int fido_vault_static_delete(fido_vault_t *vault, size_t slot_idx)
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (slot_idx >= FIDO_MAX_STATIC_SLOTS) return FIDO_ERR_INVALID;
    mbedtls_platform_zeroize(&vault->plain.static_slots[slot_idx], sizeof(fido_static_slot_t));
    return fido_vault_save(vault);
}

/* ---- CTAP2.1 hmac-secret Deterministic Derivation ---- */

int fido_vault_derive_hmac_secret(const fido_vault_t *vault,
                                  const uint8_t rp_id_hash[32],
                                  const uint8_t cred_nonce[32],
                                  const uint8_t salt32[32],
                                  uint8_t out_hmac32[32])
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!rp_id_hash || !cred_nonce || !salt32 || !out_hmac32) return FIDO_ERR_INVALID;

    static const char prefix[] = "ARK-FIDO2-HMAC-SECRET-V1";
    uint8_t info[sizeof(prefix) - 1U + 32U];
    memcpy(info, prefix, sizeof(prefix) - 1U);
    memcpy(info + sizeof(prefix) - 1U, cred_nonce, 32U);

    uint8_t cred_random[32];
    int rc = fido_hkdf_sha256(rp_id_hash, 32U,
                              vault->plain.master_seed, 32U,
                              info, sizeof(info),
                              cred_random, sizeof(cred_random));
    mbedtls_platform_zeroize(info, sizeof(info));
    if (rc != FIDO_OK) {
        mbedtls_platform_zeroize(cred_random, sizeof(cred_random));
        return rc;
    }

    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    int hrc = md ? mbedtls_md_hmac(md, cred_random, sizeof(cred_random), salt32, 32U, out_hmac32) : -1;
    mbedtls_platform_zeroize(cred_random, sizeof(cred_random));
    return (hrc == 0) ? FIDO_OK : FIDO_ERR_CRYPTO;
}

/* ---- RFC 4226 HOTP & RFC 6238 TOTP ---- */

int fido_hotp_compute(const uint8_t *secret, size_t secret_len,
                      uint64_t counter, uint8_t digits, uint8_t algo,
                      uint32_t *out_code)
{
    if (!secret || secret_len == 0U || !out_code) return FIDO_ERR_INVALID;
    if (digits != 6U && digits != 8U) digits = 6U;

    mbedtls_md_type_t md_type = (algo == FIDO_TOTP_ALGO_SHA256) ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_SHA1;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(md_type);
    if (!md) return FIDO_ERR_CRYPTO;

    uint8_t msg[8];
    uint64_t step = counter;
    for (int i = 7; i >= 0; i--) {
        msg[i] = (uint8_t)(step & 0xFFU);
        step >>= 8;
    }

    uint8_t mac[32];
    int rc = mbedtls_md_hmac(md, secret, secret_len, msg, sizeof(msg), mac);
    if (rc != 0) {
        mbedtls_platform_zeroize(mac, sizeof(mac));
        return FIDO_ERR_CRYPTO;
    }

    size_t mac_len = (md_type == MBEDTLS_MD_SHA256) ? 32U : 20U;
    size_t off = (size_t)(mac[mac_len - 1U] & 0x0FU);
    uint32_t bin = (((uint32_t)mac[off] & 0x7FU) << 24) |
                   ((uint32_t)mac[off + 1U] << 16) |
                   ((uint32_t)mac[off + 2U] << 8) |
                   (uint32_t)mac[off + 3U];
    mbedtls_platform_zeroize(mac, sizeof(mac));

    uint32_t mod = (digits == 8U) ? 100000000U : 1000000U;
    *out_code = bin % mod;
    return FIDO_OK;
}

int fido_totp_compute(const uint8_t *secret, size_t secret_len,
                      uint64_t unix_time, uint32_t period,
                      uint8_t digits, uint8_t algo,
                      uint32_t *out_code, uint32_t *out_remaining_sec)
{
    if (!secret || secret_len == 0U || !out_code) return FIDO_ERR_INVALID;
    if (period == 0U) period = 30U;
    int rc = fido_hotp_compute(secret, secret_len, unix_time / (uint64_t)period, digits, algo, out_code);
    if (rc != FIDO_OK) return rc;
    if (out_remaining_sec) {
        *out_remaining_sec = period - (uint32_t)(unix_time % (uint64_t)period);
    }
    return FIDO_OK;
}
