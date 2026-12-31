#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ArkEPass Zero-Trust Hardware Security Key Vault ("EPFK")
 *  - Multi-source entropy pool (timer jitter, LRADC/GPADC noise, SPI-NAND UID, keystroke timing)
 *  - PBKDF2-HMAC-SHA256(pin || uid16, salt, iters) + AES-256-GCM authenticated storage
 *  - Anti-bruteforce retry counter (initial 8; self-wipes on 0) with UID-bound MAC
 *  - Stateless AES-256-GCM Credential ID wrapping bound to rpIdHash (unlimited sites)
 *  - Deterministic P-256 derivation (HKDF-SHA256) + RFC 6979 deterministic ECDSA signing
 *  - Discoverable Passkeys (up to 16) + RFC 6238 TOTP accounts (up to 16)
 *  - Offline Base32+CRC16 paper recovery code
 *  - Air-Gap Hardware Security Lock (blocks remote key injection & screenshot)
 */

#define FIDO_VAULT_MAGIC          "EPFK"
#define FIDO_VAULT_VERSION_V1     1U
#define FIDO_VAULT_VERSION_V2     2U
#define FIDO_VAULT_VERSION        3U
#define FIDO_VAULT_DEFAULT_ITERS  60000U
#define FIDO_VAULT_MAX_RETRIES    8U
#define FIDO_VAULT_MAX_RK         16U
#define FIDO_VAULT_MAX_TOTP       16U
#define FIDO_MAX_STATIC_SLOTS     8U
#define FIDO_STATIC_MIN_LEN       32U
#define FIDO_STATIC_MAX_LEN       64U
#define FIDO_VAULT_DEFAULT_PATH   "1:/fido/vault.bin"
#define FIDO_VAULT_SD_PATH        "0:/fido/vault.bin"
#define FIDO_CRED_ID_LEN          64U  /* magic(4) + iv(12) + ct(32) + tag(16) */
#define FIDO_RECOVERY_STR_MIN_CAP 80U

/* Vault header flags (stored in fido_vault_header_t.flags, covered by AES-GCM AAD) */
#define FIDO_VAULT_FLAG_KDF_ARGON2ID     (1U << 0)
#define FIDO_VAULT_FLAG_PASSPHRASE       (1U << 1)
#define FIDO_VAULT_MEM_MIB_SHIFT         8U
#define FIDO_VAULT_ARGON2_DEFAULT_MIB    8U
#define FIDO_VAULT_ARGON2_DEFAULT_ITERS  3U
#define FIDO_VAULT_ARGON2_FALLBACK_MIB   4U
#define FIDO_VAULT_ARGON2_FALLBACK_ITERS 4U
#define FIDO_VAULT_ARGON2_TEST_KIB       64U

#define FIDO_CRED_PROTECT_OPTIONAL           1U
#define FIDO_CRED_PROTECT_OPTIONAL_WITH_LIST 2U
#define FIDO_CRED_PROTECT_REQUIRED           3U

#define FIDO_TOTP_ALGO_SHA1       0U
#define FIDO_TOTP_ALGO_SHA256     1U

/* Return codes */
#define FIDO_OK                   0
#define FIDO_ERR_INVALID          (-1)
#define FIDO_ERR_IO               (-2)
#define FIDO_ERR_NOT_FOUND        (-3)
#define FIDO_ERR_BAD_PIN          (-4)
#define FIDO_ERR_LOCKED           (-5)
#define FIDO_ERR_WIPED            (-6)
#define FIDO_ERR_CRYPTO           (-7)
#define FIDO_ERR_CORRUPT          (-8)
#define FIDO_ERR_FULL             (-9)
#define FIDO_ERR_BAD_RP           (-10)

typedef struct {
    char     rp_id[64];
    uint8_t  rp_id_hash[32];
    uint8_t  user_id[64];
    uint8_t  user_id_len;
    uint8_t  cred_protect;        /* 1=optional, 2=optionalWithList, 3=uvRequired */
    uint8_t  hmac_secret_enabled; /* 1 if hmac-secret extension enabled */
    uint8_t  pad;
    char     user_name[64];
    char     user_display[64];
    uint8_t  cred_nonce[32];
    uint32_t sign_count;
    uint64_t created_ts;
} fido_rk_entry_t;

typedef struct {
    char     issuer[32];
    char     account[48];
    uint8_t  secret[64];
    uint8_t  secret_len;
    uint8_t  digits;  /* 6 or 8 */
    uint8_t  algo;    /* FIDO_TOTP_ALGO_SHA1 / FIDO_TOTP_ALGO_SHA256 */
    uint8_t  is_hotp; /* 0 = TOTP (RFC 6238), 1 = HOTP (RFC 4226) */
    uint32_t period;  /* default 30 (TOTP) */
    uint64_t counter; /* moving counter (HOTP) */
} fido_totp_entry_t;

typedef struct {
    uint8_t used;
    char    label[32];
    char    secret[65];
    uint8_t secret_len;
    uint8_t append_enter;
} fido_static_slot_t;

typedef struct {
    uint8_t            master_seed[32];
    uint32_t           global_sign_count;
    uint8_t            pin_sha256_left16[16];
    uint8_t            rk_count;
    uint8_t            totp_count;
    uint8_t            pad[2];
    fido_rk_entry_t    rk[FIDO_VAULT_MAX_RK];
    fido_totp_entry_t  totp[FIDO_VAULT_MAX_TOTP];
    fido_static_slot_t static_slots[FIDO_MAX_STATIC_SLOTS];
} fido_vault_plain_t;

typedef struct {
    uint8_t  magic[4];           /* "EPFK" */
    uint16_t version;            /* FIDO_VAULT_VERSION (1) */
    uint16_t flags;              /* 0 */
    uint32_t kdf_iters;          /* default 60000 */
    uint8_t  salt[32];
    uint8_t  iv[12];
    uint8_t  pin_retries;        /* 0..8 */
    uint8_t  reserved[3];
    uint8_t  pin_retries_mac[16];
} fido_vault_header_t;

typedef struct {
    char                path[128];
    uint8_t             uid16[16];
    uint8_t             kek[32];
    fido_vault_header_t hdr;
    fido_vault_plain_t  plain;
    bool                unlocked;
} fido_vault_t;

/* ---- Air-Gap Security Lock ---- */
void fido_security_lock_set(bool active);
bool fido_security_lock_is_active(void);

/* ---- Multi-Source Entropy Pool ---- */
void fido_entropy_mix(const uint8_t *data, size_t len);
void fido_entropy_read(uint8_t *out, size_t len);

/* ---- RFC 5869 HKDF-SHA256 ---- */
int fido_hkdf_sha256(const uint8_t *salt, size_t salt_len,
                     const uint8_t *ikm, size_t ikm_len,
                     const uint8_t *info, size_t info_len,
                     uint8_t *okm, size_t okm_len);

/* ---- Vault Lifecycle ---- */
const char *fido_vault_default_path(void);
bool     fido_vault_exists(const char *path);
int      fido_vault_get_retries(const char *path, const uint8_t uid16[16], int *out_retries);
bool     fido_vault_peek_is_passphrase(const char *path, const uint8_t uid16[16]);
uint32_t fido_vault_get_argon2_mem_mib(const fido_vault_t *vault);
int      fido_vault_create_argon2(fido_vault_t *vault, const char *path,
                                  const uint8_t uid16[16],
                                  const char *pin, size_t pin_len,
                                  uint32_t mem_kib, uint32_t iters,
                                  bool passphrase_mode,
                                  const uint8_t *optional_seed32);
int      fido_vault_create(fido_vault_t *vault, const char *path,
                           const uint8_t uid16[16],
                           const char *pin, size_t pin_len,
                           uint32_t kdf_iters,
                           const uint8_t *optional_seed32);
int      fido_vault_unlock(fido_vault_t *vault, const char *path,
                           const uint8_t uid16[16],
                           const char *pin, size_t pin_len,
                           int *out_retries_left);
int      fido_vault_save(fido_vault_t *vault);
int      fido_vault_change_pin(fido_vault_t *vault, const char *old_pin, const char *new_pin);
int      fido_vault_change_pin_len(fido_vault_t *vault,
                                   const char *old_pin, size_t old_pin_len,
                                   const char *new_pin, size_t new_pin_len);
int      fido_vault_change_pin_ex(fido_vault_t *vault,
                                  const char *old_pin, size_t old_pin_len,
                                  const char *new_pin, size_t new_pin_len,
                                  bool passphrase_mode);
void     fido_vault_lock(fido_vault_t *vault);
int      fido_vault_wipe(fido_vault_t *vault, const char *path);

/* ---- Offline Paper Recovery Code (Base32 + CRC16) ---- */
int fido_vault_export_recovery(const uint8_t seed32[32], char *out_str, size_t cap);
int fido_vault_parse_recovery(const char *str, uint8_t out_seed32[32]);

/* ---- Stateless Credential ID Wrapping (AES-256-GCM, AAD=rpIdHash) ---- */
int fido_vault_wrap_cred_id(const fido_vault_t *vault,
                            const uint8_t rp_id_hash[32],
                            const uint8_t nonce[32],
                            uint8_t out_cid[FIDO_CRED_ID_LEN]);
int fido_vault_unwrap_cred_id(const fido_vault_t *vault,
                              const uint8_t rp_id_hash[32],
                              const uint8_t *cid, size_t cid_len,
                              uint8_t out_nonce[32]);

/* ---- Deterministic P-256 Key Derivation & RFC 6979 ECDSA Signing ---- */
int fido_vault_derive_p256(const fido_vault_t *vault,
                           const uint8_t rp_id_hash[32],
                           const uint8_t nonce[32],
                           uint8_t out_priv32[32],
                           uint8_t out_pub_x32[32],
                           uint8_t out_pub_y32[32]);
int fido_vault_sign_p256_der(const fido_vault_t *vault,
                             const uint8_t rp_id_hash[32],
                             const uint8_t nonce[32],
                             const uint8_t hash32[32],
                             uint8_t *out_der,
                             size_t *out_der_len);

/* ---- Discoverable Passkey, TOTP/HOTP, Static Passwords & hmac-secret ---- */
int fido_vault_upsert_rk(fido_vault_t *vault, const fido_rk_entry_t *entry);
int fido_vault_del_rk(fido_vault_t *vault, size_t idx);
int fido_vault_find_rks_by_rp(const fido_vault_t *vault, const uint8_t rp_id_hash[32],
                              int *out_indices, int max_out);
int fido_vault_add_totp(fido_vault_t *vault, const fido_totp_entry_t *entry);
int fido_vault_del_totp(fido_vault_t *vault, size_t idx);
int fido_vault_totp_next_hotp(fido_vault_t *vault, size_t idx, uint32_t *out_code);

int fido_vault_static_generate(fido_vault_t *vault, size_t slot_idx,
                               const char *label, size_t len_32_to_64, bool append_enter);
int fido_vault_static_set(fido_vault_t *vault, size_t slot_idx,
                          const char *label, const char *secret, bool append_enter);
int fido_vault_static_delete(fido_vault_t *vault, size_t slot_idx);

int fido_vault_derive_hmac_secret(const fido_vault_t *vault,
                                  const uint8_t rp_id_hash[32],
                                  const uint8_t cred_nonce[32],
                                  const uint8_t salt32[32],
                                  uint8_t out_hmac32[32]);

/* ---- RFC 4226 HOTP & RFC 6238 TOTP ---- */
int fido_hotp_compute(const uint8_t *secret, size_t secret_len,
                      uint64_t counter, uint8_t digits, uint8_t algo,
                      uint32_t *out_code);
int fido_totp_compute(const uint8_t *secret, size_t secret_len,
                      uint64_t unix_time, uint32_t period,
                      uint8_t digits, uint8_t algo,
                      uint32_t *out_code, uint32_t *out_remaining_sec);

#ifdef __cplusplus
}
#endif
