#include "operator_catalog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Compact FIPS-180-4 SHA-256 (zero external deps, host-testable) ---- */

static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32U - n)); }

static const uint32_t s_k256[64] = {
    0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
    0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
    0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
    0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
    0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
    0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
    0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
    0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U
};

static void sha256_transform(uint32_t st[8], const uint8_t blk[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint32_t e = st[4], f = st[5], g = st[6], h = st[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + s_k256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

void epass_sha256_hex(const uint8_t *data, size_t len, char out_hex[65])
{
    uint32_t st[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    uint8_t blk[64];
    size_t off = 0;
    while (off + 64U <= len) {
        sha256_transform(st, data + off);
        off += 64U;
    }
    size_t rem = len - off;
    memset(blk, 0, sizeof(blk));
    if (rem > 0U && data) {
        memcpy(blk, data + off, rem);
    }
    blk[rem] = 0x80U;
    if (rem >= 56U) {
        sha256_transform(st, blk);
        memset(blk, 0, sizeof(blk));
    }
    uint64_t bitlen = (uint64_t)len * 8ULL;
    for (int i = 0; i < 8; i++) {
        blk[56 + i] = (uint8_t)(bitlen >> (56 - i * 8));
    }
    sha256_transform(st, blk);

    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        for (int b = 0; b < 4; b++) {
            uint8_t v = (uint8_t)(st[i] >> (24 - b * 8));
            out_hex[i * 8 + b * 2]     = hex[v >> 4];
            out_hex[i * 8 + b * 2 + 1] = hex[v & 0x0FU];
        }
    }
    out_hex[64] = '\0';
}

size_t operator_catalog_escape_json(const char *src, char *dst, size_t dst_sz)
{
    if (!dst || dst_sz == 0U) return 0U;
    size_t o = 0;
    if (!src) { dst[0] = '\0'; return 0U; }
    while (*src && o + 2U < dst_sz) {
        unsigned char c = (unsigned char)*src++;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c == '\n') {
            dst[o++] = '\\'; dst[o++] = 'n';
        } else if (c == '\r') {
            continue;
        } else if (c < 0x20U) {
            dst[o++] = ' ';
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
    return o;
}

#ifndef EPASS_HOST_TEST

#include "ff.h"
#include "prts/prts.h"
#include "ui_host.h"
#include "vfs_storage.h"

extern prts_t g_prts;

static void extract_parent_dir(const char *file_path, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return;
    out[0] = '\0';
    if (!file_path || !file_path[0]) return;
    snprintf(out, out_sz, "%s", file_path);
    char *slash = strrchr(out, '/');
    if (slash && slash > out) {
        *slash = '\0';
    }
}

size_t operator_catalog_build_json(char *buf, size_t cap)
{
    if (!buf || cap < 32U) return 0U;
    size_t pos = 0;
    pthread_mutex_lock(&g_prts.catalog_lock);
    pos += (size_t)snprintf(buf + pos, cap - pos,
                            "{\"current\":%d,\"count\":%d,\"operators\":[",
                            g_prts.operator_index, g_prts.operator_count);

    for (int i = 0; i < g_prts.operator_count && pos + 160U < cap; i++) {
        const prts_operator_entry_t *op = g_prts.operators[i];
        if (!op) continue;
        char ename[96], edesc[128], rawdir[256], edir[320];
        extract_parent_dir(op->loop_video.path[0] ? op->loop_video.path : op->icon_path,
                           rawdir, sizeof(rawdir));
        operator_catalog_escape_json(op->operator_name, ename, sizeof(ename));
        operator_catalog_escape_json(op->description, edesc, sizeof(edesc));
        operator_catalog_escape_json(rawdir, edir, sizeof(edir));
        const char *src = g_prts.using_fallback ? "builtin" :
                          (op->source == PRTS_SOURCE_SD) ? "sd" : "nand";
        pos += (size_t)snprintf(buf + pos, cap - pos,
                                "%s{\"idx\":%d,\"name\":\"%s\",\"desc\":\"%s\","
                                "\"source\":\"%s\",\"dir\":\"%s\"}",
                                (i > 0) ? "," : "", i, ename, edesc, src, edir);
    }
    pthread_mutex_unlock(&g_prts.catalog_lock);
    if (pos + 4U < cap) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "]}\n");
    }
    return pos;
}

bool operator_catalog_save_cache(void)
{
    vfs_status_t st;
    vfs_storage_get_status(&st);
    if (!st.nand_mounted || st.nand_read_only) {
        return false;
    }
    char *json = (char *)malloc(4096);
    if (!json) return false;
    size_t len = operator_catalog_build_json(json, 4096);

    (void)f_mkdir("1:/assets");
    FIL fil;
    bool ok = false;
    if (f_open(&fil, "1:/assets/.catalog.json", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        UINT bw = 0;
        ok = (f_write(&fil, json, (UINT)len, &bw) == FR_OK && bw == (UINT)len);
        f_close(&fil);
    }
    free(json);
    return ok;
}

static void fatfs_rm_rf(const char *path, int depth)
{
    if (depth > 4) return;
    DIR dir;
    if (f_opendir(&dir, path) != FR_OK) {
        (void)f_unlink(path);
        return;
    }
    FILINFO fno;
    char child[384];
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        int n = snprintf(child, sizeof(child), "%s/%s", path, fno.fname);
        if (n < 0 || (size_t)n >= sizeof(child)) continue;
        if (fno.fattrib & AM_DIR) {
            fatfs_rm_rf(child, depth + 1);
        } else {
            (void)f_unlink(child);
        }
    }
    f_closedir(&dir);
    (void)f_unlink(path);
}

int operator_catalog_delete_index(int idx)
{
    if (idx < 0 || idx >= g_prts.operator_count || g_prts.using_fallback) {
        return -1;
    }
    const prts_operator_entry_t *op = g_prts.operators[idx];
    if (!op) return -1;
    char rawdir[128];
    extract_parent_dir(op->loop_video.path[0] ? op->loop_video.path : op->icon_path,
                       rawdir, sizeof(rawdir));
    if (!rawdir[0]) {
        return -2; /* Cannot delete built-in fallback */
    }
    char fpath[256];
    if (!vfs_resolve_path(rawdir, fpath, sizeof(fpath))) {
        return -1;
    }
    extern void epass_storage_will_modify_path(const char *fatfs_path);
    epass_storage_will_modify_path(fpath);
    fatfs_rm_rf(fpath, 0);

    vfs_status_t vst;
    vfs_storage_get_status(&vst);
    (void)ui_host_reload_catalog(vst.sd_mounted);
    (void)operator_catalog_save_cache();
    return 0;
}

#endif /* !EPASS_HOST_TEST */
