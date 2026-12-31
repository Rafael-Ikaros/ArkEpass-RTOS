#include "fido_passvault.h"
#include "fido_argon2.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/platform_util.h"

#ifdef EPASS_HOST_TEST
#include <sys/stat.h>
#else
#include "ff.h"
#include "vfs_storage.h"
#endif

/* ---- Disk Structures ---- */

typedef struct {
    uint8_t  magic[4];   /* "EPPW" */
    uint16_t version;    /* 1 */
    uint16_t flags;      /* 0 */
    uint32_t count;
    uint8_t  iv[12];
    uint8_t  tag[16];
} pv_local_hdr_t;

typedef struct {
    uint8_t  magic[4];   /* "EPPB" */
    uint16_t version;    /* 1 */
    uint16_t flags;      /* 0 */
    uint32_t kdf_iters;
    uint32_t count;
    uint8_t  salt[32];
    uint8_t  iv[12];
    uint8_t  tag[16];
} pv_backup_hdr_t;

#define PV_PLAIN_BYTES       (sizeof(fido_pw_entry_t) * FIDO_PASSVAULT_MAX)
#define PV_LOCAL_DISK_BYTES  (sizeof(pv_local_hdr_t) + PV_PLAIN_BYTES)
#define PV_BACKUP_DISK_BYTES (sizeof(pv_backup_hdr_t) + PV_PLAIN_BYTES)
#define PV_LOCAL_AAD_LEN     offsetof(pv_local_hdr_t, tag)
#define PV_BACKUP_AAD_LEN    offsetof(pv_backup_hdr_t, tag)

static void pv_str_copy(char *dst, size_t dst_cap, const char *src)
{
    if (!dst || dst_cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) n = dst_cap - 1U;
    if (n > 0U) memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---- Platform File I/O Helpers ---- */

static void pv_ensure_parent_dir(const char *path)
{
    if (!path) return;
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) return;
    size_t len = (size_t)(slash - path);
    if (len >= 96U) return;
    char dir[96];
    memcpy(dir, path, len);
    dir[len] = '\0';
#ifdef EPASS_HOST_TEST
    (void)mkdir(dir, 0700);
#else
    (void)f_mkdir(dir);
#endif
}

static int pv_read_exact(const char *path, uint8_t *buf, size_t expected_len)
{
#ifdef EPASS_HOST_TEST
    FILE *fp = fopen(path, "rb");
    if (!fp) return FIDO_ERR_NOT_FOUND;
    size_t nr = fread(buf, 1, expected_len, fp);
    int extra = fgetc(fp);
    fclose(fp);
    if (nr != expected_len || extra != EOF) return FIDO_ERR_CORRUPT;
    return FIDO_OK;
#else
    FIL fil;
    if (f_open(&fil, path, FA_READ) != FR_OK) return FIDO_ERR_NOT_FOUND;
    if ((size_t)f_size(&fil) != expected_len) {
        f_close(&fil);
        return FIDO_ERR_CORRUPT;
    }
    UINT br = 0;
    FRESULT fr = f_read(&fil, buf, (UINT)expected_len, &br);
    f_close(&fil);
    if (fr != FR_OK || (size_t)br != expected_len) return FIDO_ERR_IO;
    return FIDO_OK;
#endif
}

static int pv_write_atomic(const char *path, const uint8_t *buf, size_t len)
{
    pv_ensure_parent_dir(path);
    char tmp_path[112];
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

static void pv_secure_delete_file(const char *path)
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

/* ---- Local Key Derivation & Persistence ---- */

int fido_passvault_derive_local_key(const fido_vault_t *vault, uint8_t out_key32[32])
{
    if (!vault || !vault->unlocked) return FIDO_ERR_LOCKED;
    if (!out_key32) return FIDO_ERR_INVALID;

    static const char info[] = "ARK-FIDO2-PASSVAULT-LOCAL-V1";
    /* Bound to chip 16B UID (salt) + unlocked vault master_seed (protected by master PIN + UID) */
    return fido_hkdf_sha256(vault->uid16, sizeof(vault->uid16),
                            vault->plain.master_seed, sizeof(vault->plain.master_seed),
                            (const uint8_t *)info, sizeof(info) - 1U,
                            out_key32, 32U);
}

static void pv_recount(fido_passvault_t *pv)
{
    uint32_t n = 0;
    for (size_t i = 0; i < FIDO_PASSVAULT_MAX; i++) {
        if (pv->entries[i].used) n++;
    }
    pv->count = n;
}

int fido_passvault_save(fido_passvault_t *pv)
{
    if (!pv || !pv->loaded || !pv->path[0]) return FIDO_ERR_LOCKED;

    pv_recount(pv);
    uint8_t *disk = (uint8_t *)malloc(PV_LOCAL_DISK_BYTES);
    if (!disk) return FIDO_ERR_IO;

    pv_local_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, FIDO_PASSVAULT_MAGIC, 4);
    hdr.version = FIDO_PASSVAULT_VERSION;
    hdr.flags = 0;
    hdr.count = pv->count;
    fido_entropy_read(hdr.iv, sizeof(hdr.iv));

    uint8_t *ct = disk + sizeof(hdr);
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int grc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, pv->key, 256);
    if (grc == 0) {
        grc = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT,
                                        PV_PLAIN_BYTES,
                                        hdr.iv, sizeof(hdr.iv),
                                        (const uint8_t *)&hdr, PV_LOCAL_AAD_LEN,
                                        (const uint8_t *)pv->entries, ct,
                                        sizeof(hdr.tag), hdr.tag);
    }
    mbedtls_gcm_free(&gcm);
    memcpy(disk, &hdr, sizeof(hdr));

    int wrc = (grc == 0) ? pv_write_atomic(pv->path, disk, PV_LOCAL_DISK_BYTES) : FIDO_ERR_CRYPTO;
    mbedtls_platform_zeroize(disk, PV_LOCAL_DISK_BYTES);
    free(disk);
    return wrc;
}

const char *fido_passvault_default_path(void)
{
#ifndef EPASS_HOST_TEST
    if ((!vfs_storage_is_nand_mounted() || vfs_storage_is_nand_read_only()) &&
        vfs_storage_is_sd_mounted()) {
        return FIDO_PASSVAULT_SD_PATH;
    }
#endif
    return FIDO_PASSVAULT_DEFAULT_PATH;
}

static const char *pv_resolve_path(const char *path)
{
    if (!path || !path[0]) {
        return fido_passvault_default_path();
    }
#ifndef EPASS_HOST_TEST
    if (strcmp(path, FIDO_PASSVAULT_DEFAULT_PATH) == 0) {
        return fido_passvault_default_path();
    }
#endif
    return path;
}

int fido_passvault_open_or_init(fido_passvault_t *pv, const fido_vault_t *vault, const char *path)
{
    if (!pv || !vault) return FIDO_ERR_INVALID;
    if (!vault->unlocked) return FIDO_ERR_LOCKED;
    path = pv_resolve_path(path);

    uint8_t key[32];
    int rc = fido_passvault_derive_local_key(vault, key);
    if (rc != FIDO_OK) return rc;

    fido_passvault_lock(pv);
    pv_str_copy(pv->path, sizeof(pv->path), path);
    memcpy(pv->key, key, sizeof(key));
    mbedtls_platform_zeroize(key, sizeof(key));

    uint8_t *disk = (uint8_t *)malloc(PV_LOCAL_DISK_BYTES);
    if (!disk) {
        fido_passvault_lock(pv);
        return FIDO_ERR_IO;
    }

    int rrc = pv_read_exact(pv->path, disk, PV_LOCAL_DISK_BYTES);
    if (rrc == FIDO_ERR_NOT_FOUND) {
        free(disk);
        pv->count = 0;
        pv->loaded = true;
        return fido_passvault_save(pv);
    }
    if (rrc != FIDO_OK) {
        free(disk);
        fido_passvault_lock(pv);
        return rrc;
    }

    pv_local_hdr_t hdr;
    memcpy(&hdr, disk, sizeof(hdr));
    if (memcmp(hdr.magic, FIDO_PASSVAULT_MAGIC, 4) != 0 || hdr.version != FIDO_PASSVAULT_VERSION) {
        free(disk);
        fido_passvault_lock(pv);
        return FIDO_ERR_CORRUPT;
    }

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int grc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, pv->key, 256);
    if (grc == 0) {
        grc = mbedtls_gcm_auth_decrypt(&gcm, PV_PLAIN_BYTES,
                                       hdr.iv, sizeof(hdr.iv),
                                       (const uint8_t *)&hdr, PV_LOCAL_AAD_LEN,
                                       hdr.tag, sizeof(hdr.tag),
                                       disk + sizeof(hdr), (uint8_t *)pv->entries);
    }
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(disk, PV_LOCAL_DISK_BYTES);
    free(disk);

    if (grc != 0) {
        fido_passvault_lock(pv);
        return FIDO_ERR_CRYPTO;
    }

    /* Compact & validate count */
    uint32_t valid = 0;
    for (size_t i = 0; i < FIDO_PASSVAULT_MAX; i++) {
        if (pv->entries[i].used) {
            pv->entries[i].site[sizeof(pv->entries[i].site) - 1U] = '\0';
            pv->entries[i].username[sizeof(pv->entries[i].username) - 1U] = '\0';
            pv->entries[i].password[sizeof(pv->entries[i].password) - 1U] = '\0';
            pv->entries[i].note[sizeof(pv->entries[i].note) - 1U] = '\0';
            if (valid != i) {
                pv->entries[valid] = pv->entries[i];
                mbedtls_platform_zeroize(&pv->entries[i], sizeof(fido_pw_entry_t));
            }
            valid++;
        }
    }
    pv->count = valid;
    pv->loaded = true;
    return FIDO_OK;
}

void fido_passvault_lock(fido_passvault_t *pv)
{
    if (!pv) return;
    mbedtls_platform_zeroize(pv->key, sizeof(pv->key));
    mbedtls_platform_zeroize(pv->entries, sizeof(pv->entries));
    pv->count = 0;
    pv->loaded = false;
}

int fido_passvault_wipe(fido_passvault_t *pv, const char *path)
{
    char target[96];
    target[0] = '\0';
    if (path && path[0]) {
        pv_str_copy(target, sizeof(target), pv_resolve_path(path));
    } else if (pv && pv->path[0]) {
        pv_str_copy(target, sizeof(target), pv->path);
    } else {
        pv_str_copy(target, sizeof(target), fido_passvault_default_path());
    }
    if (pv) {
        fido_passvault_lock(pv);
    }
    pv_secure_delete_file(target);
    return FIDO_OK;
}

/* ---- CRUD ---- */

static int pv_upsert_mem(fido_passvault_t *pv,
                         const char *site, const char *username,
                         const char *password, const char *note,
                         bool append_enter)
{
    if (!pv || !pv->loaded) return FIDO_ERR_LOCKED;
    if (!site || !site[0] || !password || !password[0]) return FIDO_ERR_INVALID;
    const char *user_s = username ? username : "";
    const char *note_s = note ? note : "";

    /* Deduplicate/update by (site + username) */
    for (uint32_t i = 0; i < pv->count && i < FIDO_PASSVAULT_MAX; i++) {
        fido_pw_entry_t *e = &pv->entries[i];
        if (e->used && strcmp(e->site, site) == 0 && strcmp(e->username, user_s) == 0) {
            pv_str_copy(e->password, sizeof(e->password), password);
            if (note_s[0]) pv_str_copy(e->note, sizeof(e->note), note_s);
            e->append_enter = append_enter ? 1U : 0U;
            return FIDO_OK;
        }
    }

    if (pv->count >= FIDO_PASSVAULT_MAX) return FIDO_ERR_FULL;
    fido_pw_entry_t *e = &pv->entries[pv->count++];
    memset(e, 0, sizeof(*e));
    e->used = 1U;
    e->append_enter = append_enter ? 1U : 0U;
    pv_str_copy(e->site, sizeof(e->site), site);
    pv_str_copy(e->username, sizeof(e->username), user_s);
    pv_str_copy(e->password, sizeof(e->password), password);
    pv_str_copy(e->note, sizeof(e->note), note_s);
    return FIDO_OK;
}

int fido_passvault_add_or_update(fido_passvault_t *pv,
                                 const char *site, const char *username,
                                 const char *password, const char *note,
                                 bool append_enter)
{
    int rc = pv_upsert_mem(pv, site, username, password, note, append_enter);
    if (rc != FIDO_OK) return rc;
    return fido_passvault_save(pv);
}

int fido_passvault_delete(fido_passvault_t *pv, size_t idx)
{
    if (!pv || !pv->loaded) return FIDO_ERR_LOCKED;
    if (idx >= (size_t)pv->count) return FIDO_ERR_INVALID;
    for (size_t i = idx; i + 1U < (size_t)pv->count; i++) {
        pv->entries[i] = pv->entries[i + 1U];
    }
    pv->count--;
    mbedtls_platform_zeroize(&pv->entries[pv->count], sizeof(fido_pw_entry_t));
    return fido_passvault_save(pv);
}

int fido_passvault_toggle_enter(fido_passvault_t *pv, size_t idx)
{
    if (!pv || !pv->loaded) return FIDO_ERR_LOCKED;
    if (idx >= (size_t)pv->count) return FIDO_ERR_INVALID;
    pv->entries[idx].append_enter = pv->entries[idx].append_enter ? 0U : 1U;
    return fido_passvault_save(pv);
}

/* ---- Strong Random Password Generator ---- */

static const char s_pv_charset[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!@#$%^&*-_=+?";

int fido_passvault_gen_password(char *out, size_t len)
{
    if (!out || len < 8U || len > 64U) return FIDO_ERR_INVALID;
    const size_t nchars = sizeof(s_pv_charset) - 1U;
    const unsigned int limit = (256U / (unsigned int)nchars) * (unsigned int)nchars;
    uint8_t rnd[64];
    size_t got = 0;
    while (got < len) {
        fido_entropy_read(rnd, sizeof(rnd));
        for (size_t i = 0; i < sizeof(rnd) && got < len; i++) {
            if ((unsigned int)rnd[i] < limit) {
                out[got++] = s_pv_charset[rnd[i] % nchars];
            }
        }
    }
    out[len] = '\0';
    mbedtls_platform_zeroize(rnd, sizeof(rnd));
    return FIDO_OK;
}

/* ---- Plaintext Bulk Importer (Pipe TXT + Chrome/Edge/KeePass/Bitwarden CSV) ---- */

static void trim_ws_inplace(char *s)
{
    if (!s) return;
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') start++;
    size_t len = strlen(s + start);
    while (len > 0U && (s[start + len - 1U] == ' ' || s[start + len - 1U] == '\t' ||
                        s[start + len - 1U] == '\r' || s[start + len - 1U] == '\n')) {
        len--;
    }
    if (start > 0U && len > 0U) memmove(s, s + start, len);
    s[len] = '\0';
}

static void extract_host_from_url(const char *url, char *out, size_t cap)
{
    if (!url || !out || cap == 0U) return;
    const char *p = strstr(url, "://");
    p = p ? (p + 3) : url;
    if (strncmp(p, "www.", 4) == 0) p += 4;
    size_t o = 0;
    while (*p && *p != '/' && *p != '?' && *p != ':' && o + 1U < cap) {
        out[o++] = *p++;
    }
    out[o] = '\0';
}

static int parse_csv_line(const char *line, char cols[][80], int max_cols)
{
    int col = 0;
    const char *p = line;
    while (*p && col < max_cols) {
        size_t o = 0;
        if (*p == '"') {
            p++;
            while (*p) {
                if (*p == '"') {
                    if (*(p + 1) == '"') {
                        if (o + 1U < 80U) cols[col][o++] = '"';
                        p += 2;
                    } else {
                        p++;
                        break;
                    }
                } else {
                    if (o + 1U < 80U) cols[col][o++] = *p;
                    p++;
                }
            }
            cols[col][o] = '\0';
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
        } else {
            while (*p && *p != ',') {
                if (o + 1U < 80U) cols[col][o++] = *p;
                p++;
            }
            cols[col][o] = '\0';
            trim_ws_inplace(cols[col]);
            if (*p == ',') p++;
        }
        col++;
        if (*p == '\0' && p > line && *(p - 1) == ',' && col < max_cols) {
            cols[col++][0] = '\0';
            break;
        }
    }
    return col;
}

static bool ci_eq(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

int fido_passvault_import_text(fido_passvault_t *pv, const char *text, int *out_added)
{
    if (!pv || !pv->loaded) return FIDO_ERR_LOCKED;
    if (!text) return FIDO_ERR_INVALID;

    /* Skip optional UTF-8 BOM */
    const unsigned char *u = (const unsigned char *)text;
    if (u[0] == 0xEFU && u[1] == 0xBBU && u[2] == 0xBFU) {
        text += 3;
    }

    int idx_site = -1, idx_url = -1, idx_user = -1, idx_pass = -1, idx_note = -1;
    int added = 0;
    bool changed = false;

    const char *cur = text;
    char line_buf[512];
    char cols[12][80];

    while (*cur) {
        const char *nl = cur;
        while (*nl && *nl != '\n' && *nl != '\r') nl++;
        size_t llen = (size_t)(nl - cur);
        if (llen >= sizeof(line_buf)) llen = sizeof(line_buf) - 1U;
        memcpy(line_buf, cur, llen);
        line_buf[llen] = '\0';
        cur = nl;
        while (*cur == '\r' || *cur == '\n') cur++;

        trim_ws_inplace(line_buf);
        if (line_buf[0] == '\0' || line_buf[0] == '#') continue;

        /* 1. Pipe-delimited format: site|username|password[|note] */
        if (line_buf[0] != '"' && strchr(line_buf, '|') != NULL) {
            char *p1 = strchr(line_buf, '|');
            char *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
            if (!p1 || !p2) continue;
            *p1 = '\0';
            *p2 = '\0';
            char *p3 = strchr(p2 + 1, '|');
            const char *note = "";
            if (p3) {
                *p3 = '\0';
                note = p3 + 1;
            }
            char site[40], user[64], pass[65], nbuf[32];
            pv_str_copy(site, sizeof(site), line_buf);
            pv_str_copy(user, sizeof(user), p1 + 1);
            pv_str_copy(pass, sizeof(pass), p2 + 1);
            pv_str_copy(nbuf, sizeof(nbuf), note);
            trim_ws_inplace(site);
            trim_ws_inplace(user);
            trim_ws_inplace(pass);
            trim_ws_inplace(nbuf);
            if (site[0] && pass[0]) {
                int urc = pv_upsert_mem(pv, site, user, pass, nbuf, true);
                mbedtls_platform_zeroize(pass, sizeof(pass));
                if (urc == FIDO_OK) {
                    added++;
                    changed = true;
                } else if (urc == FIDO_ERR_FULL) {
                    break;
                }
            } else {
                mbedtls_platform_zeroize(pass, sizeof(pass));
            }
            continue;
        }

        /* 2. Standard CSV format */
        if (strchr(line_buf, ',') == NULL) continue;
        memset(cols, 0, sizeof(cols));
        int ncols = parse_csv_line(line_buf, cols, 12);
        if (ncols < 3) continue;

        /* Detect CSV header row */
        bool has_user_hdr = false, has_pass_hdr = false;
        int h_site = -1, h_url = -1, h_user = -1, h_pass = -1, h_note = -1;
        for (int i = 0; i < ncols; i++) {
            if (ci_eq(cols[i], "name") || ci_eq(cols[i], "title") || ci_eq(cols[i], "site")) h_site = i;
            else if (ci_eq(cols[i], "url") || ci_eq(cols[i], "login_uri") || ci_eq(cols[i], "uri")) h_url = i;
            else if (ci_eq(cols[i], "username") || ci_eq(cols[i], "login_username") || ci_eq(cols[i], "user")) { h_user = i; has_user_hdr = true; }
            else if (ci_eq(cols[i], "password") || ci_eq(cols[i], "login_password") || ci_eq(cols[i], "pass")) { h_pass = i; has_pass_hdr = true; }
            else if (ci_eq(cols[i], "note") || ci_eq(cols[i], "notes") || ci_eq(cols[i], "comment")) h_note = i;
        }
        if (has_user_hdr && has_pass_hdr) {
            idx_site = h_site;
            idx_url = h_url;
            idx_user = h_user;
            idx_pass = h_pass;
            idx_note = h_note;
            continue;
        }

        const char *c_site = "", *c_url = "", *c_user = "", *c_pass = "", *c_note = "";
        if (idx_user >= 0 && idx_pass >= 0) {
            if (idx_site >= 0 && idx_site < ncols) c_site = cols[idx_site];
            if (idx_url  >= 0 && idx_url  < ncols) c_url  = cols[idx_url];
            if (idx_user < ncols) c_user = cols[idx_user];
            if (idx_pass < ncols) c_pass = cols[idx_pass];
            if (idx_note >= 0 && idx_note < ncols) c_note = cols[idx_note];
        } else if (ncols >= 4) {
            /* Default Chrome/Edge 4..5 col: name,url,username,password[,note] */
            c_site = cols[0];
            c_url  = cols[1];
            c_user = cols[2];
            c_pass = cols[3];
            if (ncols >= 5) c_note = cols[4];
        } else {
            /* 3-col: site,username,password */
            c_site = cols[0];
            c_user = cols[1];
            c_pass = cols[2];
        }

        char site_final[40];
        if (c_site[0]) {
            pv_str_copy(site_final, sizeof(site_final), c_site);
        } else if (c_url[0]) {
            extract_host_from_url(c_url, site_final, sizeof(site_final));
        } else {
            site_final[0] = '\0';
        }

        if (site_final[0] && c_pass[0]) {
            int urc = pv_upsert_mem(pv, site_final, c_user, c_pass, c_note, true);
            if (urc == FIDO_OK) {
                added++;
                changed = true;
            } else if (urc == FIDO_ERR_FULL) {
                break;
            }
        }
    }

    mbedtls_platform_zeroize(line_buf, sizeof(line_buf));
    mbedtls_platform_zeroize(cols, sizeof(cols));

    if (out_added) *out_added = added;
    if (changed) {
        return fido_passvault_save(pv);
    }
    return FIDO_OK;
}

/* ---- Portable Cross-Device Encrypted Backup (EPPB v2 Argon2id / v1 PBKDF2, NO UID) ---- */

static int pv_derive_backup_key_pbkdf2(const char *pin, size_t pin_len,
                                       const uint8_t salt[32], uint32_t kdf_iters,
                                       uint8_t out_key[32])
{
    if (!pin || pin_len == 0U || pin_len > 128U || kdf_iters == 0U) return FIDO_ERR_INVALID;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return FIDO_ERR_CRYPTO;
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    int rc = mbedtls_md_setup(&ctx, md, 1);
    if (rc == 0) {
        rc = mbedtls_pkcs5_pbkdf2_hmac(&ctx, (const unsigned char *)pin, pin_len,
                                       salt, 32U, kdf_iters, 32U, out_key);
    }
    mbedtls_md_free(&ctx);
    return (rc == 0) ? FIDO_OK : FIDO_ERR_CRYPTO;
}

int fido_passvault_export_backup(const fido_passvault_t *pv, const char *backup_path,
                                 const char *pin, size_t pin_len, uint32_t kdf_iters)
{
    if (!pv || !pv->loaded) return FIDO_ERR_LOCKED;
    if (!backup_path || !backup_path[0] || !pin || pin_len == 0U) return FIDO_ERR_INVALID;

    pv_backup_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, FIDO_PASSVAULT_BACKUP_MAGIC, 4);
    hdr.version = FIDO_PASSVAULT_BACKUP_VERSION;
    hdr.count = pv->count;
    fido_entropy_read(hdr.salt, sizeof(hdr.salt));
    fido_entropy_read(hdr.iv, sizeof(hdr.iv));

    /* kdf_iters in 1..8 -> fast 64 KiB Argon2id (host tests); 0 or >8 -> production 8 MiB x 3 (fallback 4 MiB x 4) */
    uint32_t mem_mib = FIDO_VAULT_ARGON2_DEFAULT_MIB;
    uint32_t mem_kib = mem_mib * 1024U;
    uint32_t iters   = FIDO_VAULT_ARGON2_DEFAULT_ITERS;
    if (kdf_iters >= 1U && kdf_iters <= 8U) {
        mem_mib = 0U;
        mem_kib = FIDO_VAULT_ARGON2_TEST_KIB;
        iters   = kdf_iters;
    }

    uint8_t bkey[32];
    int arc = fido_argon2id_raw((const uint8_t *)pin, pin_len, hdr.salt, sizeof(hdr.salt),
                                iters, mem_kib, 1U, bkey, sizeof(bkey));
    if (arc == FIDO_ARGON2_ERR_MEMORY && mem_mib > FIDO_VAULT_ARGON2_FALLBACK_MIB) {
        mem_mib = FIDO_VAULT_ARGON2_FALLBACK_MIB;
        mem_kib = mem_mib * 1024U;
        iters   = FIDO_VAULT_ARGON2_FALLBACK_ITERS;
        arc = fido_argon2id_raw((const uint8_t *)pin, pin_len, hdr.salt, sizeof(hdr.salt),
                                iters, mem_kib, 1U, bkey, sizeof(bkey));
    }
    if (arc != FIDO_ARGON2_OK) {
        mbedtls_platform_zeroize(bkey, sizeof(bkey));
        return (arc == FIDO_ARGON2_ERR_MEMORY) ? FIDO_ERR_IO : FIDO_ERR_CRYPTO;
    }

    hdr.flags = (uint16_t)(FIDO_VAULT_FLAG_KDF_ARGON2ID | ((mem_mib & 0xFFU) << FIDO_VAULT_MEM_MIB_SHIFT));
    hdr.kdf_iters = iters;

    uint8_t *disk = (uint8_t *)malloc(PV_BACKUP_DISK_BYTES);
    if (!disk) {
        mbedtls_platform_zeroize(bkey, sizeof(bkey));
        return FIDO_ERR_IO;
    }

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int grc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, bkey, 256);
    if (grc == 0) {
        grc = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT,
                                        PV_PLAIN_BYTES,
                                        hdr.iv, sizeof(hdr.iv),
                                        (const uint8_t *)&hdr, PV_BACKUP_AAD_LEN,
                                        (const uint8_t *)pv->entries, disk + sizeof(hdr),
                                        sizeof(hdr.tag), hdr.tag);
    }
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(bkey, sizeof(bkey));
    memcpy(disk, &hdr, sizeof(hdr));

    int wrc = (grc == 0) ? pv_write_atomic(backup_path, disk, PV_BACKUP_DISK_BYTES) : FIDO_ERR_CRYPTO;
    mbedtls_platform_zeroize(disk, PV_BACKUP_DISK_BYTES);
    free(disk);
    return wrc;
}

int fido_passvault_import_backup(fido_passvault_t *pv, const char *backup_path,
                                 const char *pin, size_t pin_len, int *out_added)
{
    if (!pv || !pv->loaded) return FIDO_ERR_LOCKED;
    if (!backup_path || !backup_path[0] || !pin || pin_len == 0U) return FIDO_ERR_INVALID;

    uint8_t *disk = (uint8_t *)malloc(PV_BACKUP_DISK_BYTES);
    if (!disk) return FIDO_ERR_IO;

    int rc = pv_read_exact(backup_path, disk, PV_BACKUP_DISK_BYTES);
    if (rc != FIDO_OK) {
        free(disk);
        return rc;
    }

    pv_backup_hdr_t hdr;
    memcpy(&hdr, disk, sizeof(hdr));
    if (memcmp(hdr.magic, FIDO_PASSVAULT_BACKUP_MAGIC, 4) != 0 ||
        (hdr.version != FIDO_PASSVAULT_BACKUP_VERSION &&
         hdr.version != FIDO_PASSVAULT_BACKUP_VERSION_V1) ||
        hdr.kdf_iters == 0U) {
        free(disk);
        return FIDO_ERR_CORRUPT;
    }

    uint8_t bkey[32];
    if (hdr.version == FIDO_PASSVAULT_BACKUP_VERSION &&
        (hdr.flags & FIDO_VAULT_FLAG_KDF_ARGON2ID) != 0U) {
        uint32_t mib = (uint32_t)(hdr.flags >> FIDO_VAULT_MEM_MIB_SHIFT) & 0xFFU;
        uint32_t mem_kib = (mib == 0U) ? FIDO_VAULT_ARGON2_TEST_KIB : (mib * 1024U);
        int arc = fido_argon2id_raw((const uint8_t *)pin, pin_len, hdr.salt, sizeof(hdr.salt),
                                    hdr.kdf_iters, mem_kib, 1U, bkey, sizeof(bkey));
        rc = (arc == FIDO_ARGON2_OK) ? FIDO_OK
           : ((arc == FIDO_ARGON2_ERR_MEMORY) ? FIDO_ERR_IO : FIDO_ERR_CRYPTO);
    } else {
        rc = pv_derive_backup_key_pbkdf2(pin, pin_len, hdr.salt, hdr.kdf_iters, bkey);
    }
    if (rc != FIDO_OK) {
        mbedtls_platform_zeroize(bkey, sizeof(bkey));
        free(disk);
        return rc;
    }

    fido_pw_entry_t *dec = (fido_pw_entry_t *)malloc(PV_PLAIN_BYTES);
    if (!dec) {
        mbedtls_platform_zeroize(bkey, sizeof(bkey));
        free(disk);
        return FIDO_ERR_IO;
    }

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int grc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, bkey, 256);
    if (grc == 0) {
        grc = mbedtls_gcm_auth_decrypt(&gcm, PV_PLAIN_BYTES,
                                       hdr.iv, sizeof(hdr.iv),
                                       (const uint8_t *)&hdr, PV_BACKUP_AAD_LEN,
                                       hdr.tag, sizeof(hdr.tag),
                                       disk + sizeof(hdr), (uint8_t *)dec);
    }
    mbedtls_gcm_free(&gcm);
    mbedtls_platform_zeroize(bkey, sizeof(bkey));
    mbedtls_platform_zeroize(disk, PV_BACKUP_DISK_BYTES);
    free(disk);

    if (grc != 0) {
        mbedtls_platform_zeroize(dec, PV_PLAIN_BYTES);
        free(dec);
        return FIDO_ERR_BAD_PIN;
    }

    int merged = 0;
    for (size_t i = 0; i < FIDO_PASSVAULT_MAX; i++) {
        if (!dec[i].used) continue;
        dec[i].site[sizeof(dec[i].site) - 1U] = '\0';
        dec[i].username[sizeof(dec[i].username) - 1U] = '\0';
        dec[i].password[sizeof(dec[i].password) - 1U] = '\0';
        dec[i].note[sizeof(dec[i].note) - 1U] = '\0';
        int urc = pv_upsert_mem(pv, dec[i].site, dec[i].username,
                                dec[i].password, dec[i].note,
                                dec[i].append_enter != 0U);
        if (urc == FIDO_OK) {
            merged++;
        } else if (urc == FIDO_ERR_FULL) {
            break;
        }
    }

    mbedtls_platform_zeroize(dec, PV_PLAIN_BYTES);
    free(dec);

    if (out_added) *out_added = merged;
    return fido_passvault_save(pv);
}
