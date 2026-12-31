#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fido_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ArkEPass Offline Hardware Account Password Vault ("EPPW" / portable backup "EPPB")
 *  - Independent encrypted file (1:/fido/passvault.bin), zero changes to vault.bin format
 *  - Local key derived via HKDF-SHA256 from unlocked master vault + 16B hardware UID
 *  - AES-256-GCM authenticated encryption with header AAD and atomic .tmp + rename persistence
 *  - Portable cross-device encrypted backup (passvault.enc, PBKDF2-HMAC-SHA256(pin, salt), no UID)
 *  - Bulk plaintext importer (Pipe TXT + Chrome/Edge/KeePass/Bitwarden CSV)
 *  - Unbiased CSPRNG strong password generator
 */

#define FIDO_PASSVAULT_MAX               64U
#define FIDO_PASSVAULT_DEFAULT_PATH      "1:/fido/passvault.bin"
#define FIDO_PASSVAULT_SD_PATH           "0:/fido/passvault.bin"
#define FIDO_PASSVAULT_MAGIC             "EPPW"
#define FIDO_PASSVAULT_VERSION           1U
#define FIDO_PASSVAULT_BACKUP_MAGIC      "EPPB"
#define FIDO_PASSVAULT_BACKUP_VERSION_V1 1U
#define FIDO_PASSVAULT_BACKUP_VERSION    2U
#define FIDO_PASSVAULT_GEN_DEFAULT       20U

typedef struct {
    uint8_t used;
    uint8_t append_enter; /* default 1 */
    uint8_t reserved[2];
    char    site[40];
    char    username[64];
    char    password[65];
    char    note[32];
} fido_pw_entry_t;

typedef struct {
    bool            loaded;
    char            path[96];
    uint8_t         key[32];
    fido_pw_entry_t entries[FIDO_PASSVAULT_MAX];
    uint32_t        count;
} fido_passvault_t;

/* Local key derivation bound to unlocked vault & hardware UID */
int  fido_passvault_derive_local_key(const fido_vault_t *vault, uint8_t out_key32[32]);

/* Lifecycle & persistence */
const char *fido_passvault_default_path(void);
int  fido_passvault_open_or_init(fido_passvault_t *pv, const fido_vault_t *vault, const char *path);
int  fido_passvault_save(fido_passvault_t *pv);
void fido_passvault_lock(fido_passvault_t *pv);
int  fido_passvault_wipe(fido_passvault_t *pv, const char *path);

/* CRUD operations (persist atomically on change) */
int  fido_passvault_add_or_update(fido_passvault_t *pv,
                                  const char *site, const char *username,
                                  const char *password, const char *note,
                                  bool append_enter);
int  fido_passvault_delete(fido_passvault_t *pv, size_t idx);
int  fido_passvault_toggle_enter(fido_passvault_t *pv, size_t idx);

/* Unbiased CSPRNG password generator (out must have at least len + 1 bytes) */
int  fido_passvault_gen_password(char *out, size_t len);

/* One-time bulk plaintext importer (Pipe TXT + Chrome/Edge/KeePass/Bitwarden CSV) */
int  fido_passvault_import_text(fido_passvault_t *pv, const char *text, int *out_added);

/* Portable cross-device encrypted backup (PBKDF2-HMAC-SHA256(pin, backup_salt), no UID) */
int  fido_passvault_export_backup(const fido_passvault_t *pv, const char *backup_path,
                                  const char *pin, size_t pin_len, uint32_t kdf_iters);
int  fido_passvault_import_backup(fido_passvault_t *pv, const char *backup_path,
                                  const char *pin, size_t pin_len, int *out_added);

#ifdef __cplusplus
}
#endif
